#include "occupancy.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { TRACK_FREE = 0, TRACK_TENTATIVE, TRACK_CONFIRMED };

#define PI_F 3.14159265f
/* El borde del campo se compara en punto fijo: |x| * 1024 <= y * tan(ángulo) * 1024. */
#define SLOPE_ONE 1024

/* Un objetivo del reporte que pasó los filtros. */
typedef struct {
    int16_t x;
    int16_t y;
    uint8_t slot; /* posición en el reporte, para counted_mask */
    int8_t track; /* objetivo seguido al que se asignó, o -1 */
} detection_t;

void occupancy_default_config(occupancy_config_t *cfg)
{
    if (cfg == NULL) {
        return;
    }
    *cfg = (occupancy_config_t){
        .confirm_ms = 1000,
        .gap_ms = 500,
        .hold_ms = 2500,
        .settle_ms = 300,
        .smooth_ms = 300,
        .freeze_ms = 3000, /* una persona de verdad, aunque esté quieta, no se repite idéntica tanto tiempo */
        .max_range_mm = 6500, /* el radar llega a 6 m: un poco de margen */
        .half_fov_deg = 65,   /* el radar ve ±60° */
        .max_speed_cm_s = 500,
        .gate_mm = 600,
        .gate_growth_mm_s = 1500, /* una persona caminando rápido */
        .gate_max_mm = 2500,
        .margin_mm = 200,
        .still_mm = 200,
    };
}

static bool zone_valid(const occupancy_zone_t *z)
{
    return (z->kind == OCCUPANCY_ZONE_EXCLUDE || z->kind == OCCUPANCY_ZONE_AREA) && z->x_min_mm <= z->x_max_mm &&
           z->y_min_mm <= z->y_max_mm;
}

bool occupancy_init(occupancy_t *occ, const occupancy_config_t *cfg)
{
    if (occ == NULL || cfg == NULL || cfg->n_zones > OCCUPANCY_MAX_ZONES) {
        return false;
    }
    for (size_t i = 0; i < cfg->n_zones; ++i) {
        if (!zone_valid(&cfg->zones[i])) {
            return false;
        }
    }
    const occupancy_line_t *line = &cfg->line;
    const float line_dx = (float)line->x2_mm - (float)line->x1_mm;
    const float line_dy = (float)line->y2_mm - (float)line->y1_mm;
    const int64_t line_len = (int64_t)(sqrtf(line_dx * line_dx + line_dy * line_dy) + 0.5f);
    if (line->enabled && line_len == 0) {
        return false;
    }

    memset(occ, 0, sizeof(*occ));
    occ->cfg = *cfg;
    for (size_t i = 0; i < OCCUPANCY_MAX_ZONES; ++i) {
        occ->cfg.zones[i].name[OCCUPANCY_ZONE_NAME_LEN - 1] = '\0';
    }
    if (occ->cfg.gate_max_mm < occ->cfg.gate_mm) {
        occ->cfg.gate_max_mm = occ->cfg.gate_mm;
    }
    occ->fov_slope_q10 =
        cfg->half_fov_deg >= 90 ? -1 : (int32_t)(tanf((float)cfg->half_fov_deg * PI_F / 180.0f) * SLOPE_ONE + 0.5f);
    occ->line_len_mm = line_len;
    return true;
}

/* Descarta lo que el radar no puede ver: detrás, fuera de alcance o del ángulo, o demasiado rápido. Una trama con
 * un bit cambiado puede traer, por ejemplo, un objetivo en y = -8192. */
static bool plausible(const occupancy_t *occ, const ld2450_target_t *t)
{
    if (t->y_mm <= 0) {
        return false;
    }
    const int64_t x = t->x_mm;
    const int64_t y = t->y_mm;
    const int64_t range = occ->cfg.max_range_mm;
    if (x * x + y * y > range * range) {
        return false;
    }
    const int64_t abs_x = x < 0 ? -x : x;
    if (occ->fov_slope_q10 >= 0 && abs_x * SLOPE_ONE > y * occ->fov_slope_q10) {
        return false;
    }
    return abs(t->speed_cm_s) <= occ->cfg.max_speed_cm_s;
}

static bool in_rect(const occupancy_zone_t *z, int32_t x, int32_t y, int32_t grow)
{
    return x >= z->x_min_mm - grow && x <= z->x_max_mm + grow && y >= z->y_min_mm - grow && y <= z->y_max_mm + grow;
}

static bool excluded(const occupancy_t *occ, int32_t x, int32_t y)
{
    for (size_t i = 0; i < occ->cfg.n_zones; ++i) {
        const occupancy_zone_t *z = &occ->cfg.zones[i];
        if (z->kind == OCCUPANCY_ZONE_EXCLUDE && in_rect(z, x, y, 0)) {
            return true;
        }
    }
    return false;
}

/* Distancia máxima (al cuadrado) a la que se acepta un objetivo para este seguimiento: crece mientras no se lo ve,
 * porque la persona pudo seguir caminando. */
static int64_t gate_sq(const occupancy_t *occ, const occupancy_track_t *tr, int64_t now_ms)
{
    const int64_t missing_ms = now_ms > tr->last_ms ? now_ms - tr->last_ms : 0;
    int64_t gate = occ->cfg.gate_mm + missing_ms * occ->cfg.gate_growth_mm_s / 1000;
    if (gate > occ->cfg.gate_max_mm) {
        gate = occ->cfg.gate_max_mm;
    }
    return gate * gate;
}

/*
 * Asigna objetivos del reporte a los seguimientos en estado @p state: cada vez el par más cercano dentro de la
 * distancia máxima, hasta que no quede ninguno. Primero se llama con los confirmados, así un objetivo nuevo que
 * aparece cerca de una persona contada no le roba la detección.
 */
static void associate(occupancy_t *occ, detection_t *dets, size_t n, bool *matched, uint8_t state, int64_t now_ms)
{
    for (;;) {
        int best_track = -1;
        size_t best_det = 0;
        int64_t best_dist = 0;
        for (int t = 0; t < OCCUPANCY_MAX_TRACKS; ++t) {
            const occupancy_track_t *tr = &occ->tracks[t];
            if (tr->state != state || matched[t]) {
                continue;
            }
            const int64_t limit = gate_sq(occ, tr, now_ms);
            for (size_t d = 0; d < n; ++d) {
                if (dets[d].track >= 0) {
                    continue;
                }
                const int64_t dx = dets[d].x - tr->x_mm;
                const int64_t dy = dets[d].y - tr->y_mm;
                const int64_t dist = dx * dx + dy * dy;
                if (dist <= limit && (best_track < 0 || dist < best_dist)) {
                    best_track = t;
                    best_det = d;
                    best_dist = dist;
                }
            }
        }
        if (best_track < 0) {
            return;
        }
        dets[best_det].track = (int8_t)best_track;
        matched[best_track] = true;
    }
}

static int start_track(occupancy_t *occ, const detection_t *det, int64_t now_ms)
{
    for (int t = 0; t < OCCUPANCY_MAX_TRACKS; ++t) {
        occupancy_track_t *tr = &occ->tracks[t];
        if (tr->state == TRACK_FREE) {
            *tr = (occupancy_track_t){
                .state = TRACK_TENTATIVE,
                .x_mm = det->x,
                .y_mm = det->y,
                .shown_x_mm = det->x,
                .shown_y_mm = det->y,
                .smooth_x_q4 = (int32_t)det->x * 16,
                .smooth_y_q4 = (int32_t)det->y * 16,
                .first_ms = now_ms,
                .last_ms = now_ms,
            };
            occ->stats.tracks_started++;
            return t;
        }
    }
    return -1; /* no hay lugar: se ignora hasta que se libere uno */
}

/*
 * Un objetivo nuevo que se confirma mientras hay una persona contada que no se ve probablemente es esa misma
 * persona: el radar la volvió a encontrar lejos de donde la perdió, o salió una y entró otra. En vez de sumar una
 * más, el nuevo se queda con el lugar de la que no se ve (la más cercana), así el conteo no sube y vuelve a bajar
 * cuando la otra se vence.
 */
static void take_over_held(occupancy_t *occ, int t, const bool *matched)
{
    const occupancy_track_t *tr = &occ->tracks[t];
    int best = -1;
    int64_t best_dist = 0;
    for (int h = 0; h < OCCUPANCY_MAX_TRACKS; ++h) {
        const occupancy_track_t *held = &occ->tracks[h];
        if (h == t || matched[h] || held->state != TRACK_CONFIRMED) {
            continue;
        }
        const int64_t dx = held->x_mm - tr->x_mm;
        const int64_t dy = held->y_mm - tr->y_mm;
        const int64_t dist = dx * dx + dy * dy;
        if (best < 0 || dist < best_dist) {
            best = h;
            best_dist = dist;
        }
    }
    if (best >= 0) {
        occ->tracks[best].state = TRACK_FREE;
        occ->stats.handovers++;
    }
}

static int16_t round_mm(float v)
{
    return (int16_t)(v >= 0.0f ? v + 0.5f : v - 0.5f);
}

/*
 * Posición que se muestra: la del radar suavizada (un promedio exponencial con constante de tiempo smooth_ms) y con
 * una zona muerta de still_mm. Con la persona quieta, el radar igual mueve el punto unos centímetros de una trama a
 * otra, y bastante más si mueve un brazo: el promedio saca el temblor y la zona muerta deja el punto quieto. Cuando
 * camina, el punto la sigue still_mm más atrás. Para seguirla y contarla se usa la posición del radar, sin suavizar.
 */
static void smooth_position(const occupancy_t *occ, occupancy_track_t *tr, int16_t x, int16_t y, int64_t dt_ms)
{
    const int32_t raw_x = (int32_t)x * 16;
    const int32_t raw_y = (int32_t)y * 16;
    if (occ->cfg.smooth_ms == 0) {
        tr->smooth_x_q4 = raw_x;
        tr->smooth_y_q4 = raw_y;
    } else if (dt_ms > 0) {
        /* Cuanto más tiempo pasó desde la trama anterior, más pesa la nueva: no depende de la frecuencia del radar. */
        const int64_t den = (int64_t)occ->cfg.smooth_ms + dt_ms;
        tr->smooth_x_q4 += (int32_t)((int64_t)(raw_x - tr->smooth_x_q4) * dt_ms / den);
        tr->smooth_y_q4 += (int32_t)((int64_t)(raw_y - tr->smooth_y_q4) * dt_ms / den);
    }
    const float dx = (float)tr->smooth_x_q4 / 16.0f - (float)tr->shown_x_mm;
    const float dy = (float)tr->smooth_y_q4 / 16.0f - (float)tr->shown_y_mm;
    const float dist = sqrtf(dx * dx + dy * dy);
    const float still = (float)occ->cfg.still_mm;
    if (dist > still) {
        /* Se acerca justo lo necesario para quedar a still_mm de la suavizada. */
        const float k = (dist - still) / dist;
        tr->shown_x_mm = round_mm((float)tr->shown_x_mm + dx * k);
        tr->shown_y_mm = round_mm((float)tr->shown_y_mm + dy * k);
    }
}

/*
 * Desde cuándo el radar repite este objetivo idéntico (posición y velocidad), comparando con todos los de la trama
 * anterior porque puede cambiarlo de lugar en el reporte. El LD2450 a veces sigue mandando, durante segundos, el
 * último objetivo de alguien que salió por el costado; una persona de verdad, aunque esté quieta, siempre se mueve
 * unos milímetros.
 */
static int64_t repeated_since(const occupancy_t *occ, const ld2450_target_t *t, int64_t now_ms)
{
    for (size_t i = 0; i < LD2450_MAX_TARGETS; ++i) {
        const occupancy_seen_t *s = &occ->seen[i];
        if (s->present && s->x_mm == t->x_mm && s->y_mm == t->y_mm && s->speed_cm_s == t->speed_cm_s) {
            return s->since_ms;
        }
    }
    return now_ms;
}

static void update_areas(const occupancy_t *occ, occupancy_track_t *tr)
{
    for (size_t i = 0; i < occ->cfg.n_zones; ++i) {
        const occupancy_zone_t *z = &occ->cfg.zones[i];
        if (z->kind != OCCUPANCY_ZONE_AREA) {
            continue;
        }
        const uint8_t bit = (uint8_t)(1u << i);
        /* Para entrar hay que estar adentro; para salir, a más de margin_mm del borde. */
        const int32_t grow = (tr->areas & bit) ? occ->cfg.margin_mm : 0;
        if (in_rect(z, tr->x_mm, tr->y_mm, grow)) {
            tr->areas |= bit;
        } else {
            tr->areas &= (uint8_t)~bit;
        }
    }
}

static void push_event(occupancy_result_t *out, occupancy_event_t ev)
{
    if (out->n_events < OCCUPANCY_MAX_EVENTS) {
        out->events[out->n_events++] = ev;
    }
}

/*
 * Lado de la línea de paso en el que está el seguimiento. A menos de margin_mm de la línea se queda el lado que
 * tenía; fuera del largo del segmento se olvida, para que rodear una punta no cuente como un cruce.
 */
static void update_line(occupancy_t *occ, occupancy_track_t *tr, occupancy_result_t *out)
{
    const occupancy_line_t *line = &occ->cfg.line;
    if (!line->enabled) {
        return;
    }
    const int64_t dx = line->x2_mm - line->x1_mm;
    const int64_t dy = line->y2_mm - line->y1_mm;
    const int64_t px = tr->x_mm - line->x1_mm;
    const int64_t py = tr->y_mm - line->y1_mm;
    const int64_t along = dx * px + dy * py; /* proyección sobre el segmento, por el largo */
    if (along < 0 || along > occ->line_len_mm * occ->line_len_mm) {
        tr->side = 0;
        return;
    }
    const int64_t cross = dx * py - dy * px; /* distancia a la línea, por el largo; positiva a la izquierda */
    const int64_t margin = (int64_t)occ->cfg.margin_mm * occ->line_len_mm;
    int8_t side = 0;
    if (cross > margin) {
        side = 1;
    } else if (cross < -margin) {
        side = -1;
    }
    if (side == 0 || side == tr->side) {
        return;
    }
    /* Solo cuentan los cruces de personas confirmadas; mientras se confirma, solo se anota el lado. */
    if (tr->side != 0 && tr->state == TRACK_CONFIRMED) {
        const bool inward = side < 0;
        if (inward) {
            occ->stats.line_in++;
        } else {
            occ->stats.line_out++;
        }
        push_event(out, (occupancy_event_t){.type = OCCUPANCY_EVENT_LINE, .inward = inward});
    }
    tr->side = side;
}

/* Pasa @p raw al valor publicado solo si se mantiene settle_ms. Devuelve true si cambió y deja el anterior en
 * @p prev. */
static bool settle(occupancy_settle_t *s, uint8_t raw, int64_t now_ms, uint32_t settle_ms, uint8_t *prev)
{
    if (raw == s->value) {
        s->pending = false;
        return false;
    }
    if (!s->pending || raw != s->candidate) {
        s->pending = true;
        s->candidate = raw;
        s->since_ms = now_ms;
    }
    if (now_ms - s->since_ms < (int64_t)settle_ms) {
        return false;
    }
    *prev = s->value;
    s->value = raw;
    s->pending = false;
    return true;
}

void occupancy_update(occupancy_t *occ, const ld2450_report_t *report, int64_t now_ms, occupancy_result_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (occ == NULL || report == NULL) {
        return;
    }
    occ->stats.frames++;

    detection_t dets[LD2450_MAX_TARGETS];
    size_t n = 0;
    occupancy_seen_t seen[LD2450_MAX_TARGETS] = {0};
    for (uint8_t slot = 0; slot < LD2450_MAX_TARGETS; ++slot) {
        if (!(report->present_mask & (1u << slot))) {
            continue;
        }
        const ld2450_target_t *t = &report->targets[slot];
        const int64_t since_ms = repeated_since(occ, t, now_ms);
        seen[slot] = (occupancy_seen_t){
            .present = true, .x_mm = t->x_mm, .y_mm = t->y_mm, .speed_cm_s = t->speed_cm_s, .since_ms = since_ms};
        out->x_mm[slot] = t->x_mm;
        out->y_mm[slot] = t->y_mm;
        if (!plausible(occ, t)) {
            occ->stats.rejected++;
        } else if (excluded(occ, t->x_mm, t->y_mm)) {
            occ->stats.excluded++;
        } else if (occ->cfg.freeze_ms > 0 && now_ms - since_ms >= (int64_t)occ->cfg.freeze_ms) {
            /* No se asigna a nadie: la persona que tenía se deja de ver y se vence después de hold_ms. */
            occ->stats.frozen++;
        } else {
            dets[n++] = (detection_t){.x = t->x_mm, .y = t->y_mm, .slot = slot, .track = -1};
        }
    }
    memcpy(occ->seen, seen, sizeof(seen));

    bool matched[OCCUPANCY_MAX_TRACKS] = {false};
    associate(occ, dets, n, matched, TRACK_CONFIRMED, now_ms);
    associate(occ, dets, n, matched, TRACK_TENTATIVE, now_ms);
    for (size_t d = 0; d < n; ++d) {
        if (dets[d].track >= 0) {
            occupancy_track_t *tr = &occ->tracks[dets[d].track];
            smooth_position(occ, tr, dets[d].x, dets[d].y, now_ms - tr->last_ms);
            tr->x_mm = dets[d].x;
            tr->y_mm = dets[d].y;
            tr->last_ms = now_ms;
        } else {
            const int t = start_track(occ, &dets[d], now_ms);
            if (t >= 0) {
                dets[d].track = (int8_t)t;
                matched[t] = true;
            }
        }
    }

    for (int t = 0; t < OCCUPANCY_MAX_TRACKS; ++t) {
        occupancy_track_t *tr = &occ->tracks[t];
        if (tr->state == TRACK_FREE) {
            continue;
        }
        if (matched[t]) {
            if (tr->state == TRACK_TENTATIVE && now_ms - tr->first_ms >= (int64_t)occ->cfg.confirm_ms) {
                tr->state = TRACK_CONFIRMED;
                occ->stats.tracks_confirmed++;
                take_over_held(occ, t, matched);
            }
            update_areas(occ, tr);
            update_line(occ, tr, out);
            continue;
        }
        /* No se lo vio en esta trama: uno nuevo tiene que verse casi seguido; una persona contada sigue contada un
         * rato, quieta en su último lugar, porque el radar a veces la pierde unas tramas. */
        const bool tentative = tr->state == TRACK_TENTATIVE;
        const uint32_t limit = tentative ? occ->cfg.gap_ms : occ->cfg.hold_ms;
        if (now_ms - tr->last_ms > (int64_t)limit) {
            if (tentative) {
                occ->stats.tracks_dropped++;
            }
            tr->state = TRACK_FREE;
        }
    }

    uint8_t raw = 0;
    uint8_t zone_raw[OCCUPANCY_MAX_ZONES] = {0};
    /* occupancy_init() ya rechaza más zonas que OCCUPANCY_MAX_ZONES; el tope explícito es para que el compilador lo
     * sepa (con -O2 avisa de una escritura fuera de zone_raw) y por si alguien cambia esa validación. */
    const size_t n_zones = occ->cfg.n_zones < OCCUPANCY_MAX_ZONES ? occ->cfg.n_zones : OCCUPANCY_MAX_ZONES;
    for (int t = 0; t < OCCUPANCY_MAX_TRACKS; ++t) {
        const occupancy_track_t *tr = &occ->tracks[t];
        if (tr->state != TRACK_CONFIRMED) {
            continue;
        }
        raw++;
        for (size_t i = 0; i < n_zones; ++i) {
            if (tr->areas & (1u << i)) {
                zone_raw[i]++;
            }
        }
    }
    for (size_t d = 0; d < n; ++d) {
        if (dets[d].track < 0) {
            continue;
        }
        const occupancy_track_t *tr = &occ->tracks[dets[d].track];
        out->x_mm[dets[d].slot] = tr->shown_x_mm;
        out->y_mm[dets[d].slot] = tr->shown_y_mm;
        if (tr->state == TRACK_CONFIRMED) {
            out->counted_mask |= (uint8_t)(1u << dets[d].slot);
        }
    }

    uint8_t prev = 0;
    if (settle(&occ->count, raw, now_ms, occ->cfg.settle_ms, &prev)) {
        push_event(out, (occupancy_event_t){.type = OCCUPANCY_EVENT_COUNT, .count = raw, .prev = prev});
    }
    for (size_t i = 0; i < n_zones; ++i) {
        if (occ->cfg.zones[i].kind == OCCUPANCY_ZONE_AREA &&
            settle(&occ->zones[i], zone_raw[i], now_ms, occ->cfg.settle_ms, &prev)) {
            push_event(out, (occupancy_event_t){
                                .type = OCCUPANCY_EVENT_ZONE, .zone = (uint8_t)i, .count = zone_raw[i], .prev = prev});
        }
    }
}

uint8_t occupancy_count(const occupancy_t *occ)
{
    return occ == NULL ? 0 : occ->count.value;
}

uint8_t occupancy_zone_count(const occupancy_t *occ, size_t zone)
{
    if (occ == NULL || zone >= occ->cfg.n_zones || occ->cfg.zones[zone].kind != OCCUPANCY_ZONE_AREA) {
        return 0;
    }
    return occ->zones[zone].value;
}

void occupancy_get_stats(const occupancy_t *occ, occupancy_stats_t *out)
{
    if (occ != NULL && out != NULL) {
        *out = occ->stats;
    }
}

/* --- Texto de zonas -------------------------------------------------------- */

static const char *skip_spaces(const char *p)
{
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    return p;
}

/* Lee "x1,y1,x2,y2" en mm. Devuelve el puntero después del último número o NULL. */
static const char *parse_coords(const char *p, int16_t v[4])
{
    for (int i = 0; i < 4; ++i) {
        p = skip_spaces(p);
        if (i > 0) {
            if (*p != ',') {
                return NULL;
            }
            p = skip_spaces(p + 1);
        }
        char *end = NULL;
        const long value = strtol(p, &end, 10);
        if (end == p || value < INT16_MIN || value > INT16_MAX) {
            return NULL;
        }
        v[i] = (int16_t)value;
        p = end;
    }
    return skip_spaces(p);
}

static bool name_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

static bool starts_with(const char *p, const char *prefix)
{
    return strncmp(p, prefix, strlen(prefix)) == 0;
}

bool occupancy_parse_zones(const char *text, occupancy_config_t *cfg)
{
    if (text == NULL || cfg == NULL) {
        return false;
    }
    occupancy_zone_t zones[OCCUPANCY_MAX_ZONES];
    memset(zones, 0, sizeof(zones));
    uint8_t n_zones = 0;
    occupancy_line_t line = {0};

    const char *p = skip_spaces(text);
    while (*p != '\0') {
        int16_t v[4];
        if (starts_with(p, "line")) {
            p = skip_spaces(p + 4);
            if (line.enabled || *p != '=' || (p = parse_coords(p + 1, v)) == NULL) {
                return false;
            }
            line = (occupancy_line_t){.enabled = true, .x1_mm = v[0], .y1_mm = v[1], .x2_mm = v[2], .y2_mm = v[3]};
            if (v[0] == v[2] && v[1] == v[3]) {
                return false;
            }
        } else {
            if (n_zones == OCCUPANCY_MAX_ZONES) {
                return false;
            }
            occupancy_zone_t *z = &zones[n_zones];
            if (starts_with(p, "exclude")) {
                z->kind = OCCUPANCY_ZONE_EXCLUDE;
                p = skip_spaces(p + 7);
            } else if (starts_with(p, "area:")) {
                z->kind = OCCUPANCY_ZONE_AREA;
                p += 5;
                size_t len = 0;
                while (name_char(p[len])) {
                    if (len == OCCUPANCY_ZONE_NAME_LEN - 1) {
                        return false;
                    }
                    z->name[len] = p[len];
                    ++len;
                }
                if (len == 0) {
                    return false;
                }
                p = skip_spaces(p + len);
            } else {
                return false;
            }
            if (*p != '=' || (p = parse_coords(p + 1, v)) == NULL) {
                return false;
            }
            z->x_min_mm = v[0] < v[2] ? v[0] : v[2];
            z->x_max_mm = v[0] < v[2] ? v[2] : v[0];
            z->y_min_mm = v[1] < v[3] ? v[1] : v[3];
            z->y_max_mm = v[1] < v[3] ? v[3] : v[1];
            ++n_zones;
        }
        if (*p == ';') {
            p = skip_spaces(p + 1);
        } else if (*p != '\0') {
            return false;
        }
    }

    memcpy(cfg->zones, zones, sizeof(zones));
    cfg->n_zones = n_zones;
    cfg->line = line;
    return true;
}
