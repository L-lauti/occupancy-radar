/* fsync() y fileno() son de POSIX: con -std=c11 hay que pedirlos. */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "event_queue.h"

#include <string.h>

#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

/*
 * Registro: largo del texto (u16), seq (u32) y CRC-32 (u32) de los dos campos
 * anteriores más el texto, todo little endian; después el texto y un NUL.
 */
#define HEADER_BYTES 10
#define CRC_OFFSET 6

/* "ack": el último seq confirmado o descartado (u32) y su CRC-32 (u32). */
#define ACK_NAME "ack"
#define ACK_BYTES 8

/* La carpeta, "/q63" o "/ack" y el NUL, con margen para que el compilador no se queje de snprintf. */
#define PATH_LEN (EVENT_QUEUE_DIR_MAX + 16)

static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint16_t get_u16(const uint8_t *p)
{
    return (uint16_t)((unsigned)p[0] | ((unsigned)p[1] << 8));
}

static uint32_t get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint32_t event_queue_crc32(uint32_t crc, const void *data, size_t len)
{
    const uint8_t *p = data;
    crc = ~crc;
    while (len-- > 0) {
        crc ^= *p++;
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

/* ---- Registros ----------------------------------------------------------- */

static size_t record_encode(uint8_t *dst, uint32_t seq, const char *payload, uint16_t len)
{
    put_u16(dst, len);
    put_u32(dst + 2, seq);
    memcpy(dst + HEADER_BYTES, payload, len);
    dst[HEADER_BYTES + len] = '\0';
    uint32_t crc = event_queue_crc32(0, dst, CRC_OFFSET);
    crc = event_queue_crc32(crc, dst + HEADER_BYTES, len);
    put_u32(dst + CRC_OFFSET, crc);
    return HEADER_BYTES + (size_t)len + 1;
}

/* Lee el registro que empieza en @p off. Devuelve lo que ocupa, o 0 si ahí no hay uno válido. */
static size_t record_at(const uint8_t *buf, size_t size, size_t off, event_queue_record_t *out)
{
    if (off > size || size - off < HEADER_BYTES + 2) {
        return 0;
    }
    const uint16_t len = get_u16(buf + off);
    const size_t total = HEADER_BYTES + (size_t)len + 1;
    if (len == 0 || len > EVENT_QUEUE_PAYLOAD_MAX || size - off < total) {
        return 0;
    }
    const uint8_t *payload = buf + off + HEADER_BYTES;
    if (payload[len] != '\0' || memchr(payload, '\0', len) != NULL) {
        return 0;
    }
    uint32_t crc = event_queue_crc32(0, buf + off, CRC_OFFSET);
    crc = event_queue_crc32(crc, payload, len);
    if (crc != get_u32(buf + off + CRC_OFFSET)) {
        return 0;
    }
    out->seq = get_u32(buf + off + 2);
    out->payload = (const char *)payload;
    out->len = len;
    return total;
}

typedef struct {
    uint16_t records;
    uint16_t unacked;
    uint32_t first_seq;
    uint32_t last_seq;
    size_t first_unacked_off;
} scan_t;

/*
 * Recorre los registros válidos de un archivo. Se para en el primero roto o
 * fuera de orden: lo que sigue se ignora (un corte de luz en plena escritura
 * deja, como mucho, el último registro a medias).
 */
static scan_t scan(const event_queue_t *q, const uint8_t *buf, size_t size)
{
    scan_t s = {0};
    size_t off = 0;
    size_t rec_size;
    event_queue_record_t r;
    while ((rec_size = record_at(buf, size, off, &r)) > 0) {
        if (s.records > 0 && r.seq <= s.last_seq) {
            break;
        }
        if (s.records == 0) {
            s.first_seq = r.seq;
        }
        s.last_seq = r.seq;
        s.records++;
        if (!q->has_acked || r.seq > q->acked) {
            if (s.unacked == 0) {
                s.first_unacked_off = off;
            }
            s.unacked++;
        }
        off += rec_size;
    }
    if (s.unacked == 0) {
        s.first_unacked_off = off;
    }
    return s;
}

/* ---- Archivos ------------------------------------------------------------ */

static void slot_path(const event_queue_t *q, unsigned slot, char *out)
{
    snprintf(out, PATH_LEN, "%s/q%02u", q->dir, slot);
}

static void ack_path(const event_queue_t *q, char *out)
{
    snprintf(out, PATH_LEN, "%s/%s", q->dir, ACK_NAME);
}

/* Lee hasta @p max bytes. Devuelve cuántos leyó, o -1 si el archivo no existe. */
static long read_file(const char *path, uint8_t *buf, size_t max)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return -1;
    }
    const size_t n = fread(buf, 1, max, f);
    fclose(f);
    return (long)n;
}

/* En LittleFS, fflush() deja los datos en el buffer del archivo: recién fsync() los escribe en la flash. */
static bool sync_file(FILE *f)
{
    if (fflush(f) != 0) {
        return false;
    }
#if defined(_WIN32)
    return _commit(_fileno(f)) == 0;
#else
    return fsync(fileno(f)) == 0;
#endif
}

static void ack_read(event_queue_t *q)
{
    char path[PATH_LEN];
    ack_path(q, path);
    uint8_t buf[ACK_BYTES + 1];
    if (read_file(path, buf, sizeof(buf)) != ACK_BYTES || event_queue_crc32(0, buf, 4) != get_u32(buf + 4)) {
        return; /* no está o está roto: se reenvía todo lo que haya, el servidor descarta lo repetido */
    }
    q->acked = q->acked_saved = get_u32(buf);
    q->has_acked = q->has_saved = true;
}

/* LittleFS escribe el archivo nuevo aparte y lo cambia de una vez: un corte deja el viejo o el nuevo. */
static bool ack_write(event_queue_t *q)
{
    char path[PATH_LEN];
    ack_path(q, path);
    uint8_t buf[ACK_BYTES];
    put_u32(buf, q->acked);
    put_u32(buf + 4, event_queue_crc32(0, buf, 4));
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        return false;
    }
    bool ok = fwrite(buf, 1, sizeof(buf), f) == sizeof(buf) && sync_file(f);
    ok = fclose(f) == 0 && ok;
    if (ok) {
        q->acked_saved = q->acked;
        q->has_saved = true;
    }
    return ok;
}

static void note_last(event_queue_t *q, uint32_t seq)
{
    if (!q->has_last || seq > q->last_seq) {
        q->last_seq = seq;
        q->has_last = true;
    }
}

static void note_acked(event_queue_t *q, uint32_t seq)
{
    if (!q->has_acked || seq > q->acked) {
        q->acked = seq;
        q->has_acked = true;
    }
}

/* ---- La cola -------------------------------------------------------------- */

/* El archivo abierto para escribir es siempre el último. */
static bool head_is_tail(const event_queue_t *q)
{
    return q->tail != NULL && q->n_files == 1;
}

static const uint8_t *head_data(const event_queue_t *q, size_t *size)
{
    if (head_is_tail(q)) {
        *size = q->tail_bytes;
        return q->tail_buf;
    }
    *size = q->head_bytes;
    return q->head_buf;
}

static bool slot_in_use(const event_queue_t *q, unsigned slot)
{
    for (uint16_t i = 0; i < q->n_files; ++i) {
        if (q->files[i].slot == slot) {
            return true;
        }
    }
    return false;
}

static void remove_head_file(event_queue_t *q)
{
    if (head_is_tail(q)) {
        fclose(q->tail);
        q->tail = NULL;
    }
    char path[PATH_LEN];
    slot_path(q, q->files[0].slot, path);
    remove(path);
    q->n_files--;
    memmove(&q->files[0], &q->files[1], (size_t)q->n_files * sizeof(q->files[0]));
    q->head_bytes = 0;
    q->head_off = 0;
}

/* Política de cola llena: se pierde lo más viejo, y se cuenta. */
static void drop_head_file(event_queue_t *q)
{
    const event_queue_file_t *f = &q->files[0];
    q->dropped += f->unacked;
    if (f->unacked > 0) {
        note_acked(q, f->last_seq);
    }
    remove_head_file(q);
}

/*
 * Deja listo el archivo más viejo: si no es el abierto, lo lee a head_buf y se
 * para en el primer evento sin confirmar. Un archivo que no se puede leer o
 * que ya no tiene nada pendiente se borra.
 */
static void load_head(event_queue_t *q)
{
    q->head_bytes = 0;
    q->head_off = 0;
    while (q->n_files > 0 && !head_is_tail(q)) {
        char path[PATH_LEN];
        slot_path(q, q->files[0].slot, path);
        const long n = read_file(path, q->head_buf, q->file_bytes);
        if (n > 0) {
            const scan_t s = scan(q, q->head_buf, (size_t)n);
            if (s.unacked > 0) {
                q->head_bytes = (uint16_t)n;
                q->head_off = (uint16_t)s.first_unacked_off;
                q->files[0].unacked = s.unacked;
                return;
            }
        }
        drop_head_file(q);
    }
}

/* Borra los archivos del principio que ya no tienen nada sin confirmar (menos el abierto). */
static void collect(event_queue_t *q)
{
    bool removed = false;
    while (q->n_files > 0 && q->files[0].unacked == 0 && !head_is_tail(q)) {
        remove_head_file(q);
        removed = true;
    }
    if (removed) {
        load_head(q);
    }
}

static void close_tail(event_queue_t *q)
{
    if (q->tail == NULL) {
        return;
    }
    const bool was_head = head_is_tail(q);
    fclose(q->tail);
    q->tail = NULL;
    if (q->tail_bytes == 0) {
        /* No llegó a tener ningún evento. */
        char path[PATH_LEN];
        slot_path(q, q->files[q->n_files - 1].slot, path);
        remove(path);
        q->n_files--;
        return;
    }
    if (was_head) {
        /* Era también el más viejo: se sigue leyendo desde head_buf. */
        memcpy(q->head_buf, q->tail_buf, q->tail_bytes);
        q->head_bytes = q->tail_bytes;
    }
}

/* Abre un archivo nuevo para escribir, en el lugar que sigue del anillo. */
static bool start_tail(event_queue_t *q)
{
    close_tail(q);
    collect(q);
    for (;;) {
        const unsigned slot = q->n_files > 0 ? (q->files[q->n_files - 1].slot + 1u) % q->n_slots : 0;
        if (slot_in_use(q, slot)) {
            /* Dio la vuelta: la cola está llena. */
            drop_head_file(q);
            load_head(q);
            continue;
        }
        char path[PATH_LEN];
        slot_path(q, slot, path);
        FILE *f = fopen(path, "wb");
        if (f == NULL) {
            q->write_errors++;
            if (q->n_files == 0) {
                return false;
            }
            /* Puede faltar lugar en la partición: se libera lo más viejo y se prueba otra vez. */
            drop_head_file(q);
            load_head(q);
            continue;
        }
        q->files[q->n_files++] = (event_queue_file_t){.slot = (uint8_t)slot};
        q->tail = f;
        q->tail_bytes = 0;
        if (q->n_files == 1) {
            q->head_off = 0;
        }
        return true;
    }
}

static bool append(event_queue_t *q, uint32_t seq, const char *payload, uint16_t len)
{
    uint8_t *rec = q->tail_buf + q->tail_bytes;
    const size_t size = record_encode(rec, seq, payload, len);
    if (fwrite(rec, 1, size, q->tail) != size || !sync_file(q->tail)) {
        return false;
    }
    event_queue_file_t *f = &q->files[q->n_files - 1];
    if (q->tail_bytes == 0) {
        f->first_seq = seq;
    }
    f->last_seq = seq;
    f->unacked++;
    q->tail_bytes = (uint16_t)(q->tail_bytes + size);
    return true;
}

bool event_queue_open(event_queue_t *q, const event_queue_config_t *cfg)
{
    if (q == NULL || cfg == NULL || cfg->dir == NULL || strlen(cfg->dir) >= EVENT_QUEUE_DIR_MAX || cfg->files < 2 ||
        cfg->files > EVENT_QUEUE_FILES_MAX || cfg->file_bytes < EVENT_QUEUE_RECORD_OVERHEAD + EVENT_QUEUE_PAYLOAD_MAX ||
        cfg->file_bytes > EVENT_QUEUE_FILE_BYTES_MAX) {
        return false;
    }
    memset(q, 0, sizeof(*q));
    strcpy(q->dir, cfg->dir);
    q->n_slots = cfg->files;
    q->file_bytes = cfg->file_bytes;

    ack_read(q);
    if (q->has_acked) {
        note_last(q, q->acked);
    }
    for (unsigned slot = 0; slot < q->n_slots; ++slot) {
        char path[PATH_LEN];
        slot_path(q, slot, path);
        const long n = read_file(path, q->head_buf, q->file_bytes);
        if (n < 0) {
            continue;
        }
        const scan_t s = scan(q, q->head_buf, (size_t)n);
        if (s.records > 0) {
            note_last(q, s.last_seq);
        }
        if (s.unacked == 0) {
            remove(path); /* vacío, roto o ya confirmado */
            continue;
        }
        /* Ordenados por seq: el anillo pudo haber dado la vuelta. */
        uint16_t i = q->n_files;
        while (i > 0 && q->files[i - 1].first_seq > s.first_seq) {
            q->files[i] = q->files[i - 1];
            --i;
        }
        q->files[i] = (event_queue_file_t){
            .slot = (uint8_t)slot, .unacked = s.unacked, .first_seq = s.first_seq, .last_seq = s.last_seq};
        q->n_files++;
    }
    load_head(q);
    q->recovered = event_queue_len(q);
    return true;
}

bool event_queue_push(event_queue_t *q, uint32_t seq, const char *payload)
{
    const size_t len = payload != NULL ? strlen(payload) : 0;
    if (len == 0 || len > EVENT_QUEUE_PAYLOAD_MAX || (q->has_last && seq <= q->last_seq)) {
        q->dropped++;
        return false;
    }
    const size_t size = EVENT_QUEUE_RECORD_OVERHEAD + len;
    /* Si una escritura falla, el archivo queda como está y el evento va a uno nuevo. */
    for (int attempt = 0; attempt < 2; ++attempt) {
        if ((q->tail == NULL || q->tail_bytes + size > q->file_bytes) && !start_tail(q)) {
            break;
        }
        if (append(q, seq, payload, (uint16_t)len)) {
            note_last(q, seq);
            return true;
        }
        q->write_errors++;
        close_tail(q);
    }
    q->dropped++;
    return false;
}

bool event_queue_peek(const event_queue_t *q, size_t index, event_queue_record_t *out)
{
    if (q->n_files == 0 || index >= q->files[0].unacked) {
        return false;
    }
    size_t size;
    const uint8_t *data = head_data(q, &size);
    size_t off = q->head_off;
    for (size_t i = 0;; ++i) {
        const size_t rec_size = record_at(data, size, off, out);
        if (rec_size == 0) {
            return false;
        }
        if (i == index) {
            return true;
        }
        off += rec_size;
    }
}

bool event_queue_pop(event_queue_t *q, uint32_t seq)
{
    event_queue_record_t r;
    if (!event_queue_peek(q, 0, &r) || r.seq != seq) {
        return false;
    }
    q->head_off = (uint16_t)(q->head_off + EVENT_QUEUE_RECORD_OVERHEAD + r.len);
    q->files[0].unacked--;
    note_acked(q, seq);
    collect(q);
    return true;
}

bool event_queue_save(event_queue_t *q)
{
    if (!q->has_acked || (q->has_saved && q->acked_saved == q->acked)) {
        return true;
    }
    return ack_write(q);
}

void event_queue_close(event_queue_t *q)
{
    event_queue_save(q);
    close_tail(q);
}

bool event_queue_last_seq(const event_queue_t *q, uint32_t *out)
{
    if (q->has_last) {
        *out = q->last_seq;
    }
    return q->has_last;
}

uint32_t event_queue_len(const event_queue_t *q)
{
    uint32_t len = 0;
    for (uint16_t i = 0; i < q->n_files; ++i) {
        len += q->files[i].unacked;
    }
    return len;
}

void event_queue_get_stats(const event_queue_t *q, event_queue_stats_t *out)
{
    *out = (event_queue_stats_t){
        .len = event_queue_len(q),
        .files = q->n_files,
        .dropped = q->dropped,
        .recovered = q->recovered,
        .write_errors = q->write_errors,
    };
}
