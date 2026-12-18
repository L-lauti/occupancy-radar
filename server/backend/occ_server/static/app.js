// Página de gestión de la flota. Sin dependencias: DOM, fetch y server-sent events.
// Todo texto que viene del servidor o de un dispositivo se inserta con textContent, nunca como HTML.
"use strict";

const SVG_NS = "http://www.w3.org/2000/svg";
const HISTORY_SECONDS = 300;
const RADAR_RANGE_MM = 6000; // alcance del LD2450
const RADAR_FOV_DEG = 60; // ±60° de azimut

const state = {
  user: null,
  devices: new Map(),
  firmware: [],
  alerts: [],
  history: new Map(), // id -> [{t, count}] armado con la telemetría en vivo
  detail: null, // {id, events, logs, commands}
  source: null,
};

// --- utilidades de DOM ------------------------------------------------------------------------------

function setAttrs(el, attrs) {
  for (const [key, value] of Object.entries(attrs || {})) {
    if (value === null || value === undefined || value === false) continue;
    if (key === "text") el.textContent = value;
    else if (key.startsWith("on")) el.addEventListener(key.slice(2), value);
    else el.setAttribute(key, value === true ? "" : String(value));
  }
}

function appendAll(el, children) {
  for (const child of children.flat(Infinity)) {
    if (child === null || child === undefined || child === false) continue;
    el.append(child instanceof Node ? child : String(child));
  }
}

function h(tag, attrs, ...children) {
  const el = document.createElement(tag);
  setAttrs(el, attrs);
  appendAll(el, children);
  return el;
}

function s(tag, attrs, ...children) {
  const el = document.createElementNS(SVG_NS, tag);
  setAttrs(el, attrs);
  appendAll(el, children);
  return el;
}

// Íconos de trazo, 24 × 24: cada uno es una lista de [etiqueta, atributos].
const ICONS = {
  radar: [["path", { d: "M8.5 15.5a5 5 0 0 1 7 0M5.6 12.6a9 9 0 0 1 12.8 0M2.8 9.8a13 13 0 0 1 18.4 0" }],
    ["circle", { cx: 12, cy: 19, r: 1.6, fill: "currentColor", stroke: "none" }]],
  chip: [["rect", { x: 7, y: 7, width: 10, height: 10, rx: 2 }], ["path", { d: "M10 3v3M14 3v3M10 18v3M14 18v3M3 10h3M3 14h3M18 10h3M18 14h3" }]],
  wifi: [["path", { d: "M4.5 10a10.6 10.6 0 0 1 15 0M7.6 13.2a6.2 6.2 0 0 1 8.8 0" }],
    ["circle", { cx: 12, cy: 17, r: 1.3, fill: "currentColor", stroke: "none" }]],
  clock: [["circle", { cx: 12, cy: 12, r: 8.5 }], ["path", { d: "M12 7.5V12l3 2" }]],
  temp: [["path", { d: "M10 13.5V5a2 2 0 0 1 4 0v8.5a4 4 0 1 1-4 0z" }], ["path", { d: "M12 9v7" }]],
  memory: [["rect", { x: 3.5, y: 7, width: 17, height: 10, rx: 2 }], ["path", { d: "M7.5 10.5v3M11 10.5v3M14.5 10.5v3M7 17v2.5M17 17v2.5" }]],
  queue: [["path", { d: "M5 7h14M5 12h14M5 17h9" }]],
  people: [["circle", { cx: 12, cy: 8, r: 3.5 }], ["path", { d: "M5 20a7 7 0 0 1 14 0" }]],
  bell: [["path", { d: "M6 16v-5a6 6 0 0 1 12 0v5l1.5 2h-15z" }], ["path", { d: "M10 20.5a2 2 0 0 0 4 0" }]],
  plus: [["path", { d: "M12 5v14M5 12h14" }]],
  back: [["path", { d: "M19 12H5M11 6l-6 6 6 6" }]],
};

function icon(name) {
  return s("svg", {
    viewBox: "0 0 24 24", "aria-hidden": "true", fill: "none", stroke: "currentColor",
    "stroke-width": 1.8, "stroke-linecap": "round", "stroke-linejoin": "round",
  }, ICONS[name].map(([tag, attrs]) => s(tag, attrs)));
}

// Imagen de cada tipo de dispositivo. Para usar una foto real alcanza con dejarla en static/devices/
// y cambiar la ruta acá. Los tipos sin imagen propia usan la del nodo radar.
const DEVICE_IMAGES = {
  "radar-node": "/static/devices/radar-node.svg",
};

function deviceImage(type) {
  return h("img", { src: DEVICE_IMAGES[type] || DEVICE_IMAGES["radar-node"], alt: "", width: 480, height: 320 });
}

function toast(message) {
  const box = document.getElementById("toast");
  const item = h("div", { text: message });
  box.append(item);
  setTimeout(() => item.remove(), 5000);
}

// --- formato ----------------------------------------------------------------------------------------

// Reloj de 24 h: en una tabla de logs "17:40:52" se lee mejor que "05:40:52 p. m.".
const timeFmt = new Intl.DateTimeFormat("es-AR", {
  hour: "2-digit", minute: "2-digit", second: "2-digit", hourCycle: "h23",
});
const dateTimeFmt = new Intl.DateTimeFormat("es-AR", {
  day: "2-digit", month: "2-digit", hour: "2-digit", minute: "2-digit", second: "2-digit", hourCycle: "h23",
});

function fmtTime(ts) {
  return ts ? timeFmt.format(new Date(ts * 1000)) : "–";
}

function fmtDateTime(ts) {
  return ts ? dateTimeFmt.format(new Date(ts * 1000)) : "–";
}

// La hora sola si es de hoy; si no, también la fecha.
function fmtWhen(ts) {
  if (!ts) return "–";
  const date = new Date(ts * 1000);
  return date.toDateString() === new Date().toDateString() ? timeFmt.format(date) : dateTimeFmt.format(date);
}

function fmtAgo(ts) {
  if (!ts) return "nunca";
  const sec = Math.max(0, Math.round(Date.now() / 1000 - ts));
  if (sec < 5) return "recién";
  if (sec < 60) return `hace ${sec} s`;
  if (sec < 3600) return `hace ${Math.floor(sec / 60)} min`;
  if (sec < 86400) return `hace ${Math.floor(sec / 3600)} h`;
  return fmtDateTime(ts);
}

// Eventos del dispositivo: los de la lógica de ocupación con nombre; cualquier otro, por su tipo.
function eventName(e) {
  if (e.type === "count_changed") return "Cambio de ocupación";
  if (e.type === "zone_changed") return "Cambio en una zona";
  if (e.type === "line_crossed") return e.dir === "in" ? "Entrada" : "Salida";
  return e.type;
}

function eventDetail(e) {
  if (e.type === "count_changed") return `${e.prev} → ${e.count}`;
  if (e.type === "zone_changed") return `${e.zone}: ${e.prev} → ${e.count}`;
  if (e.type === "line_crossed") return "por la línea de paso";
  return "";
}

function fmtDuration(sec) {
  if (sec === null || sec === undefined) return "–";
  const d = Math.floor(sec / 86400);
  const hh = Math.floor((sec % 86400) / 3600);
  const mm = Math.floor((sec % 3600) / 60);
  if (d) return `${d} d ${hh} h`;
  if (hh) return `${hh} h ${mm} min`;
  return `${mm} min ${Math.floor(sec % 60)} s`;
}

function fmtBytes(n) {
  if (n === null || n === undefined) return "–";
  return n >= 1024 * 1024 ? `${(n / 1024 / 1024).toFixed(2)} MB` : `${Math.round(n / 1024)} KB`;
}

function fmtMeters(mm) {
  return mm === null || mm === undefined ? "–" : `${(mm / 1000).toFixed(2)} m`;
}

function statusBadge(kind, label, icon) {
  return h("span", { class: `status ${kind}` }, h("span", { class: "icon", "aria-hidden": "true", text: icon }), label);
}

function deviceStatus(dev) {
  if (dev.state === "online") return statusBadge("good", "En línea", "✓");
  if (dev.state === "offline") return statusBadge("serious", "Desconectado", "✕");
  return statusBadge("neutral", "Sin conectar todavía", "·");
}

const COMMAND_LABELS = {
  reboot: "Reiniciar",
  identify: "Identificar",
  radar_reset: "Reiniciar radar",
  ota: "Actualizar firmware",
  crash: "Provocar falla de prueba",
};

function commandStatus(rec) {
  switch (rec.status) {
    case "done": return statusBadge("good", "Listo", "✓");
    case "failed": return statusBadge("critical", "Falló", "✕");
    case "in_progress": {
      const pct = rec.progress ?? 0;
      const bar = h("span", { class: "meter", role: "progressbar", "aria-valuenow": pct, "aria-valuemin": 0, "aria-valuemax": 100 }, h("span"));
      bar.firstChild.style.width = `${pct}%`;
      return h("span", {}, bar, `${pct} %`);
    }
    case "accepted": return statusBadge("neutral", "Aceptado", "·");
    default: return statusBadge("neutral", "Enviado", "·");
  }
}

function alertBadge(level) {
  if (level === "warning") return statusBadge("warning", "Atención", "!");
  if (level === "critical") return statusBadge("critical", "Crítica", "✕");
  return statusBadge("neutral", "Info", "i");
}

// --- API --------------------------------------------------------------------------------------------

class ApiError extends Error {
  constructor(message, status) {
    super(message);
    this.status = status;
  }
}

async function api(path, { method = "GET", json, body, raw = false } = {}) {
  const headers = { "X-Requested-With": "occ" };
  if (json !== undefined) {
    headers["Content-Type"] = "application/json";
    body = JSON.stringify(json);
  }
  const res = await fetch(path, { method, headers, body, credentials: "same-origin" });
  if (!res.ok) {
    let message = `Error ${res.status}`;
    try {
      const data = await res.json();
      if (typeof data.detail === "string") message = data.detail;
      else if (Array.isArray(data.detail) && data.detail[0]) message = data.detail[0].msg;
    } catch (_) { /* respuesta sin JSON */ }
    if (res.status === 401 && !path.startsWith("/api/login")) {
      state.user = null;
      boot();
    }
    throw new ApiError(message, res.status);
  }
  return raw ? res : res.json();
}

async function run(action, okMessage) {
  try {
    const result = await action();
    if (okMessage) toast(okMessage);
    return result;
  } catch (err) {
    toast(err.message || String(err));
    return undefined;
  }
}

// Confirmación con un diálogo de la página en lugar del confirm() del navegador. El foco arranca en
// «Cancelar», y Esc también cancela.
function confirmDialog({ title, text, confirmLabel, danger = false }) {
  return new Promise((resolve) => {
    let answer = false;
    const dialog = h("dialog", { class: "dialog confirm", "aria-labelledby": "confirm-title" },
      h("h2", { id: "confirm-title", text: title }),
      h("p", { text }),
      h("div", { class: "actions" },
        h("button", { type: "button", class: "secondary", text: "Cancelar", onclick: () => dialog.close() }),
        h("button", {
          type: "button", class: danger ? "danger-solid" : null, text: confirmLabel,
          onclick: () => { answer = true; dialog.close(); },
        })));
    dialog.addEventListener("close", () => { dialog.remove(); resolve(answer); });
    document.body.append(dialog);
    dialog.showModal();
  });
}

// --- datos en vivo ----------------------------------------------------------------------------------

// Si la lógica de ocupación del dispositivo cuenta al objetivo como persona. Un firmware viejo no lo
// dice (null): se lo toma como contado, como antes.
const isCounted = (t) => t.counted !== false;

// Al abrir la página el buffer está vacío: se arma con los cambios de ocupación que guardó el servidor,
// para que el gráfico muestre los últimos minutos y no solo lo que llegó desde que se abrió. Va la hora del
// nodo (`ts`): un evento que esperó en la cola del nodo mientras no había broker llega tarde, pero pasó antes.
function seedHistory(id, events) {
  const cutoff = Date.now() / 1000 - HISTORY_SECONDS;
  const changes = events
    .filter((e) => e.type === "count_changed")
    .map((e) => ({ t: e.ts || e.rx, count: e.count, prev: e.prev }))
    .sort((a, b) => a.t - b.t);
  const before = changes.filter((c) => c.t < cutoff).pop();
  const inside = changes.filter((c) => c.t >= cutoff);
  const seeded = [];
  if (before) seeded.push({ t: cutoff, count: before.count });
  else if (inside.length && inside[0].prev !== undefined) seeded.push({ t: cutoff, count: inside[0].prev });
  for (const c of inside) seeded.push({ t: c.t, count: c.count });
  const live = state.history.get(id) || [];
  const merged = seeded.concat(live).sort((a, b) => a.t - b.t);
  state.history.set(id, merged);
}

function pushHistory(id, data) {
  const list = state.history.get(id) || [];
  list.push({ t: data.rx, count: data.count });
  const cutoff = Date.now() / 1000 - HISTORY_SECONDS;
  // El último punto que sale de la ventana queda en el borde, para que el escalón empiece en -5 min.
  let dropped = null;
  while (list.length && list[0].t < cutoff) dropped = list.shift();
  if (dropped && (!list.length || list[0].t > cutoff)) list.unshift({ t: cutoff, count: dropped.count });
  state.history.set(id, list);
}

function startLive() {
  if (state.source) state.source.close();
  const source = new EventSource("/api/live");
  source.onmessage = (ev) => {
    let msg;
    try { msg = JSON.parse(ev.data); } catch (_) { return; }
    onLive(msg);
  };
  state.source = source;
}

function onLive({ type, device, data }) {
  const dev = device ? state.devices.get(device) : null;
  const detail = state.detail && state.detail.id === device ? state.detail : null;
  if (dev && data && data.rx) dev.last_seen = data.rx;
  switch (type) {
    case "status":
      if (data) state.devices.set(device, data);
      break;
    case "removed":
      state.devices.delete(device);
      state.history.delete(device);
      break;
    case "telemetry":
      if (dev) dev.telemetry = data;
      pushHistory(device, data);
      break;
    case "diag":
      if (dev) dev.diag = data;
      break;
    case "event":
      if (detail) detail.events = [data, ...detail.events].slice(0, 100);
      break;
    case "log":
      if (detail) detail.logs = [data, ...detail.logs].slice(0, 200);
      break;
    case "command":
      if (detail) {
        const others = detail.commands.filter((c) => c.id !== data.id);
        detail.commands = [data, ...others].sort((a, b) => b.created_at - a.created_at);
      }
      break;
    case "commands": // se borró el historial: llegan los que quedaron en curso
      if (detail) detail.commands = data || [];
      break;
    case "coredump": // llegó entero el volcado de una falla
      if (detail) detail.coredumps = [data, ...detail.coredumps.filter((c) => c.sha256 !== data.sha256)].slice(0, 5);
      break;
    case "coredumps": // alguien borró uno
      if (detail) detail.coredumps = data || [];
      break;
    case "alert":
      state.alerts = [data, ...state.alerts].slice(0, 200);
      break;
    default:
      return;
  }
  view.update(type, device);
}

// --- vistas -----------------------------------------------------------------------------------------

const main = () => document.getElementById("main");
let view = { update() {} };

function setView(node, controller = {}) {
  const el = main();
  el.replaceChildren(node);
  view = { update() {}, ...controller };
}

function pageHead(title, sub, ...extra) {
  return h("div", { class: "page-head" },
    h("div", {}, h("h1", { text: title }), sub instanceof Node ? sub : h("p", { class: "sub", text: sub })),
    h("span", { class: "spacer" }), ...extra);
}

function missing(value) {
  return value === null || value === undefined;
}

function markNav(routeName) {
  for (const a of document.querySelectorAll("#nav a")) {
    if (a.dataset.route === routeName) a.setAttribute("aria-current", "page");
    else a.removeAttribute("aria-current");
  }
}

function authView({ setup }) {
  document.getElementById("sidebar").hidden = true;
  const error = h("p", { class: "notice", hidden: true });
  const fields = [
    setup ? h("label", {}, "Código de instalación", h("input", { name: "code", required: true, autocomplete: "off", placeholder: "ABCD-EFGH" })) : null,
    h("label", {}, "Usuario", h("input", { name: "username", required: true, autocomplete: "username" })),
    h("label", {}, "Contraseña", h("input", {
      name: "password", type: "password", required: true,
      autocomplete: setup ? "new-password" : "current-password", minlength: setup ? 10 : null,
    })),
  ];
  const form = h("form", {}, ...fields, error, h("button", { type: "submit", text: setup ? "Crear usuario" : "Entrar" }));
  form.addEventListener("submit", async (ev) => {
    ev.preventDefault();
    const data = Object.fromEntries(new FormData(form));
    try {
      const res = await api(setup ? "/api/setup" : "/api/login", { method: "POST", json: data });
      state.user = res.user;
      boot();
    } catch (err) {
      error.textContent = err.message;
      error.hidden = false;
    }
  });
  const intro = setup
    ? h("p", { class: "muted" }, "Primera vez: creá el usuario administrador. El código de instalación aparece en el log del servicio ",
      h("span", { class: "mono", text: "api" }), " (", h("span", { class: "mono", text: "docker compose logs api" }), ").")
    : h("p", { class: "muted", text: "Gestión de la flota de radares." });
  setView(h("div", { class: "auth" }, h("div", { class: "card" },
    h("div", { class: "logo" }, icon("radar")),
    h("h1", { text: setup ? "Crear el primer usuario" : "Iniciar sesión" }), intro, form)));
  form.querySelector("input").focus();
}

// Flota -----------------------------------------------------------------------------------------------

function fleetView() {
  markNav("flota");
  const sub = h("p", { class: "sub" });
  const stats = h("div", { class: "stats" });
  const grid = h("div", { class: "devices" });
  const cards = new Map();

  function renderStats() {
    const devices = [...state.devices.values()];
    const online = devices.filter((d) => d.state === "online");
    const people = online.reduce((sum, d) => sum + (d.telemetry ? d.telemetry.count : 0), 0);
    const dayAgo = Date.now() / 1000 - 86400;
    const warnings = state.alerts.filter((a) => a.level !== "info" && a.ts >= dayAgo).length;
    sub.textContent = devices.length === 1 ? "1 dispositivo registrado" : `${devices.length} dispositivos registrados`;
    stats.replaceChildren(
      stat("people", "Personas detectadas ahora", String(people), "suma de los radares en línea", true),
      stat("wifi", "Dispositivos en línea", `${online.length} de ${devices.length}`),
      stat("bell", "Alertas en las últimas 24 h", String(warnings), "sin contar las informativas"),
    );
  }

  function renderCards() {
    const devices = [...state.devices.values()].sort((a, b) => (a.name || a.id).localeCompare(b.name || b.id));
    cards.clear();
    if (!devices.length) {
      grid.replaceChildren(h("div", { class: "card empty-state" },
        deviceImage("radar-node"),
        h("h2", { text: "Todavía no hay dispositivos" }),
        h("p", { class: "muted", text: "Dalo de alta acá y cargale al nodo el .zip que se descarga." }),
        addButton()));
      return;
    }
    grid.replaceChildren(...devices.map((dev) => {
      const card = deviceCard(dev);
      cards.set(dev.id, card);
      return card.node;
    }));
  }

  function updateCards() {
    for (const [id, card] of cards) {
      const dev = state.devices.get(id);
      if (dev) card.update(dev);
    }
  }

  const node = h("div", {},
    pageHead("Flota", sub, addButton()),
    stats,
    h("div", { class: "section-title" }, h("h2", { text: "Dispositivos" })),
    grid);
  renderStats();
  renderCards();
  let pending = false;
  setView(node, {
    update(type, device) {
      if ((type === "status" && !cards.has(device)) || type === "removed") {
        renderCards();
        renderStats();
        return;
      }
      if (pending) return;
      pending = true;
      // La telemetría llega dos veces por segundo por dispositivo: alcanza con redibujar una.
      setTimeout(() => {
        pending = false;
        renderStats();
        updateCards();
      }, 500);
    },
    tick() { updateCards(); },
  });
}

function addButton() {
  return h("button", { type: "button", onclick: openAddDialog },
    h("span", { class: "plus" }, icon("plus")), "Agregar dispositivo");
}

// Tarjeta de un dispositivo: la imagen, el estado y tres datos. Se actualiza en el lugar, sin recrear el
// link, para no perder un clic que llegue justo cuando entra telemetría.
function deviceCard(dev) {
  const badge = h("div", { class: "badge" });
  const name = h("h3");
  const idLine = h("div", { class: "mono" });
  const people = h("dd");
  const fw = h("dd", { class: "mono" });
  const seen = h("dd");
  const node = h("a", { class: "device-card", href: `#/dispositivo/${dev.id}` },
    h("div", { class: "media" }, deviceImage(dev.type), badge),
    h("div", { class: "device-body" }, name, idLine,
      h("dl", { class: "specs" },
        h("div", {}, h("dt", { text: "Personas" }), people),
        h("div", {}, h("dt", { text: "Firmware" }), fw),
        h("div", {}, h("dt", { text: "Último dato" }), seen))));

  function update(d) {
    node.classList.toggle("offline", d.state !== "online");
    badge.replaceChildren(deviceStatus(d));
    name.textContent = d.name || d.id;
    idLine.textContent = d.type ? `${d.id} · ${d.type}` : d.id;
    people.textContent = d.state === "online" && d.telemetry ? String(d.telemetry.count) : "–";
    fw.textContent = d.fw || "–";
    seen.textContent = fmtAgo(d.last_seen);
  }

  update(dev);
  return { node, update };
}

function stat(iconName, label, value, note, accent = false) {
  return h("div", { class: accent ? "stat accent" : "stat" },
    h("div", { class: "ico" }, icon(iconName)),
    h("div", {},
      h("div", { class: "label", text: label }),
      h("div", { class: "value", text: value }),
      note ? h("div", { class: "note", text: note }) : null));
}

function chip(iconName, label, value, note) {
  return h("div", { class: "chip" },
    h("div", { class: "ico" }, icon(iconName)),
    h("div", {},
      h("div", { class: "label", text: label }),
      h("div", { class: "value", text: value }),
      note ? h("div", { class: "note", text: note }) : null));
}

async function openAddDialog() {
  const dialog = document.getElementById("add-dialog");
  const form = document.getElementById("add-form");
  const result = document.getElementById("add-result");
  form.reset();
  result.hidden = true;
  document.getElementById("add-submit").disabled = false;
  dialog.showModal();
}

function setupAddDialog() {
  const dialog = document.getElementById("add-dialog");
  const form = document.getElementById("add-form");
  const result = document.getElementById("add-result");
  const submit = document.getElementById("add-submit");
  document.getElementById("add-cancel").addEventListener("click", () => dialog.close());
  form.addEventListener("submit", async (ev) => {
    ev.preventDefault();
    const data = Object.fromEntries(new FormData(form));
    if (!data.id) delete data.id;
    submit.disabled = true;
    try {
      const res = await api("/api/devices", { method: "POST", json: data, raw: true });
      const id = res.headers.get("X-Device-Id");
      const blob = await res.blob();
      const url = URL.createObjectURL(blob);
      const a = h("a", { href: url, download: `${id}.zip` });
      document.body.append(a);
      a.click();
      a.remove();
      setTimeout(() => URL.revokeObjectURL(url), 10000);
      result.replaceChildren(
        "Se dio de alta ", h("strong", { class: "mono", text: id }), " y se descargó ", h("span", { class: "mono", text: `${id}.zip` }),
        ". Tiene la clave privada del dispositivo y no se puede volver a descargar: guardalo en un lugar seguro y no lo subas al repositorio.");
      result.hidden = false;
      const dev = await api(`/api/devices/${id}`);
      state.devices.set(id, dev);
      view.update("status", id);
    } catch (err) {
      result.textContent = err.message;
      result.hidden = false;
      submit.disabled = false;
    }
  });
}

// Detalle de un dispositivo --------------------------------------------------------------------------

async function deviceView(id) {
  markNav("flota");
  let dev;
  try {
    const [d, events, logs, commands, firmware, coredumps] = await Promise.all([
      api(`/api/devices/${id}`),
      api(`/api/devices/${id}/events?limit=100`),
      api(`/api/devices/${id}/logs?limit=200`),
      api(`/api/devices/${id}/commands`),
      api("/api/firmware"),
      api(`/api/devices/${id}/coredumps`),
    ]);
    dev = d;
    state.devices.set(id, dev);
    state.firmware = firmware;
    state.detail = { id, events, logs, commands, coredumps };
    seedHistory(id, events);
  } catch (err) {
    setView(h("div", {}, backLink(), h("p", { text: err.message })));
    return;
  }

  const title = h("div", { class: "hero-title" });
  const chips = h("div", { class: "chips" });
  const diagNote = h("p", { class: "muted", text: "Todavía no llegó ningún diagnóstico." });
  const count = h("div", { class: "count-card" });
  const radar = radarChart();
  const history = historyChart();
  const targets = h("div");
  const actions = h("div", { class: "toolbar" });
  const ota = h("div", { class: "toolbar" });
  const clearButton = h("button", { type: "button", class: "danger small", text: "Borrar historial", onclick: () => clearHistory() });
  const historyHead = h("div", { class: "section-head" }, h("h3", { text: "Historial" }), clearButton);
  const commands = h("div", { class: "table-wrap scroll" });
  const events = h("div", { class: "table-wrap scroll" });
  const logs = h("div", { class: "table-wrap scroll" });
  const crashButton = h("button", { type: "button", class: "danger small", text: COMMAND_LABELS.crash, onclick: () => crashNow() });
  const crashes = h("div");

  const current = () => state.devices.get(id) || dev;

  function renderHead() {
    const d = current();
    title.replaceChildren(
      h("div", {}, h("h1", { text: d.name || d.id }), h("div", { class: "mono", text: d.type ? `${d.id} · ${d.type}` : d.id })),
      deviceStatus(d),
      h("span", { class: "spacer" }),
      h("button", { type: "button", class: "danger", text: "Dar de baja", onclick: () => removeDevice(d) }),
    );
  }

  function renderLive() {
    const d = current();
    const tel = d.state === "online" ? d.telemetry : null;
    count.replaceChildren(
      h("div", { class: "label", text: "Personas ahora" }),
      h("div", { class: "big", text: tel ? String(tel.count) : "–" }),
      h("div", { class: "note", text: tel ? `actualizado ${fmtAgo(tel.rx)}` : "sin datos en vivo" }),
    );
    radar.update(tel ? tel.targets : []);
    history.update(state.history.get(id) || []);
    const list = tel ? tel.targets : [];
    targets.replaceChildren(list.length
      ? h("table", {},
        h("thead", {}, h("tr", {}, ["#", "Se cuenta", "x", "y", "Distancia", "Velocidad"].map((t, i) => h("th", { class: i > 1 ? "num" : null, text: t })))),
        h("tbody", {}, list.map((t, i) => h("tr", { class: isCounted(t) ? null : "muted" },
          h("td", { text: String(i + 1) }),
          h("td", { text: t.counted === null || t.counted === undefined ? "–" : t.counted ? "sí" : "no" }),
          h("td", { class: "num", text: fmtMeters(t.x) }),
          h("td", { class: "num", text: fmtMeters(t.y) }),
          h("td", { class: "num", text: fmtMeters(Math.hypot(t.x || 0, t.y || 0)) }),
          h("td", { class: "num", text: t.speed === null ? "–" : `${t.speed} cm/s` }),
        ))))
      : h("p", { class: "muted", text: "Sin objetivos en el campo del radar." }));
  }

  function renderDiag() {
    const d = current();
    const g = d.diag || {};
    diagNote.hidden = Boolean(d.diag);
    chips.replaceChildren(
      chip("chip", "Firmware", g.fw || d.fw || "–"),
      chip("wifi", "Señal Wi-Fi", missing(g.rssi) ? "–" : `${g.rssi} dBm`),
      chip("clock", "Encendido hace", fmtDuration(g.uptime_s), g.reset_reason ? `último reinicio: ${g.reset_reason}` : null),
      chip("memory", "Memoria libre mínima", fmtBytes(g.heap_min)),
      chip("temp", "Temperatura del chip", missing(g.temp_c) ? "–" : `${Number(g.temp_c).toFixed(1)} °C`),
      chip("queue", "Cola de eventos", missing(g.queue_len) ? "–" : String(g.queue_len),
        missing(g.queue_len) ? null : (g.dropped ? `descartados: ${g.dropped}` : "sin descartes")),
    );
  }

  function renderActions() {
    const d = current();
    const online = d.state === "online";
    const cmds = d.cmds || [];
    actions.replaceChildren(...["identify", "reboot", "radar_reset"].map((cmd) => h("button", {
      type: "button", class: "secondary", text: COMMAND_LABELS[cmd],
      disabled: !online || !cmds.includes(cmd),
      title: !online ? "El dispositivo no está conectado" : null,
      onclick: () => run(() => api(`/api/devices/${id}/commands`, { method: "POST", json: { cmd } }), `${COMMAND_LABELS[cmd]}: enviado`),
    })));
    const compatible = state.firmware.filter((f) => f.project === d.type);
    const select = h("select", { name: "firmware", "aria-label": "Firmware" },
      compatible.length
        ? compatible.map((f) => h("option", { value: f.sha256, text: `${f.version} · ${f.chip} · ${fmtBytes(f.size)}` }))
        : h("option", { value: "", text: "No hay firmware subido para este tipo" }));
    const button = h("button", {
      type: "button", text: "Actualizar firmware",
      disabled: !online || !cmds.includes("ota") || !compatible.length,
      onclick: async () => {
        const fw = compatible.find((f) => f.sha256 === select.value);
        if (!fw) return;
        const ok = await confirmDialog({
          title: "¿Actualizar el firmware?",
          text: `${d.name || d.id} pasa de la ${d.fw || "?"} a la ${fw.version}. Se reinicia y, si la versión nueva ` +
            "no pasa la autoverificación, vuelve sola a la anterior.",
          confirmLabel: "Actualizar",
        });
        if (ok) run(() => api(`/api/devices/${id}/ota`, { method: "POST", json: { sha256: fw.sha256 } }), "Actualización enviada");
      },
    });
    ota.replaceChildren(select, button, h("a", { href: "#/firmware", class: "muted", text: "Subir firmware" }));
  }

  async function clearHistory() {
    const d = current();
    const ok = await confirmDialog({
      title: "¿Borrar el historial de comandos?",
      text: `Se borran los comandos de ${d.name || d.id} que ya terminaron; los que siguen en curso quedan. ` +
        "No se puede deshacer.",
      confirmLabel: "Borrar historial",
      danger: true,
    });
    if (!ok) return;
    const res = await run(() => api(`/api/devices/${id}/commands`, { method: "DELETE" }));
    if (!res) return;
    state.detail.commands = res.kept;
    renderCommands();
    const left = res.kept.length;
    toast(left ? `Historial borrado. ${left === 1 ? "Queda 1" : `Quedan ${left}`} en curso.` : "Historial borrado.");
  }

  function renderCommands() {
    const list = state.detail.commands;
    clearButton.disabled = !list.length;
    clearButton.title = list.length ? "" : "No hay comandos en el historial";
    commands.replaceChildren(list.length
      ? h("table", {},
        h("thead", {}, h("tr", {}, ["Hora y usuario", "Comando", "Estado", "Detalle"].map((t) => h("th", { text: t })))),
        h("tbody", {}, list.map((c) => h("tr", {},
          h("td", { class: "nowrap" },
            h("div", { class: "muted", title: fmtDateTime(c.created_at), text: fmtWhen(c.created_at) }),
            h("div", { class: "sub", text: c.user })),
          h("td", { text: c.cmd === "ota" ? `${COMMAND_LABELS.ota} a ${c.args.version}` : (COMMAND_LABELS[c.cmd] || c.cmd) }),
          h("td", {}, commandStatus(c)),
          h("td", { text: c.detail || "" }),
        ))))
      : h("p", { class: "muted", text: "Todavía no se mandó ningún comando." }));
  }

  // Los volcados que mandó el dispositivo después de una falla. El botón de la falla de prueba aparece
  // solo si el firmware lo anuncia (la compilación de pruebas).
  function renderCrashes() {
    const d = current();
    const cmds = d.cmds || [];
    crashButton.hidden = !cmds.includes("crash");
    crashButton.disabled = d.state !== "online";
    crashButton.title = d.state === "online" ? "" : "El dispositivo no está conectado";
    const list = state.detail.coredumps;
    crashes.replaceChildren(list.length
      ? h("div", {}, list.map((c) => crashItem(c)),
        h("p", { class: "muted crash-help" },
          "Para leer un volcado hace falta el ELF de la misma compilación: ",
          h("code", { text: "idf.py coredump-info --core <archivo> --core-format raw" }), "."))
      : h("p", { class: "muted", text: "Sin fallas registradas." }));
  }

  function crashItem(c) {
    const build = state.firmware.find((f) => f.elf_sha256 && c.elf_sha256 && f.elf_sha256.startsWith(c.elf_sha256));
    const where = [`pc ${c.pc}`, c.addr ? `dirección ${c.addr}` : null, fmtBytes(c.size)].filter(Boolean).join(" · ");
    const bt = c.backtrace || [];
    return h("div", { class: "crash" },
      h("div", { class: "crash-head" },
        h("div", { class: "crash-title" },
          h("strong", { text: c.reason || "Motivo desconocido" }),
          c.task ? h("span", {}, " en la tarea ", h("span", { class: "mono", text: c.task })) : null,
          h("div", { class: "sub", title: fmtDateTime(c.rx), text: `${fmtWhen(c.rx)} · firmware ${c.fw || "desconocido"}` })),
        h("div", { class: "toolbar" },
          h("button", { type: "button", class: "secondary small", text: "Descargar", onclick: () => downloadCrash(c) }),
          h("button", { type: "button", class: "danger small", text: "Borrar", onclick: () => deleteCrash(c) }))),
      h("div", { class: "sub mono", text: where }),
      h("div", { class: "sub", text: build
        ? `Compilación: la del firmware ${build.version} que está subido.`
        : `Compilación ${c.elf_sha256}: no está entre los firmware subidos.` }),
      bt.length
        ? h("details", { class: "table-view" },
          h("summary", { text: c.backtrace_corrupted ? "Backtrace (cortado)" : "Backtrace" }),
          h("pre", { class: "mono", text: bt.join(" ") }))
        : null);
  }

  async function downloadCrash(c) {
    const res = await run(() => api(`/api/devices/${id}/coredumps/${c.sha256}`, { raw: true }));
    if (!res) return;
    const match = /filename="([^"]+)"/.exec(res.headers.get("Content-Disposition") || "");
    const url = URL.createObjectURL(await res.blob());
    const link = h("a", { href: url, download: match ? match[1] : `${id}-coredump.bin` });
    document.body.append(link);
    link.click();
    link.remove();
    setTimeout(() => URL.revokeObjectURL(url), 10000);
  }

  async function deleteCrash(c) {
    const ok = await confirmDialog({
      title: "¿Borrar este core dump?",
      text: `Se borra el volcado de la falla del ${fmtDateTime(c.rx)}. No se puede deshacer.`,
      confirmLabel: "Borrar",
      danger: true,
    });
    if (!ok) return;
    if (await run(() => api(`/api/devices/${id}/coredumps/${c.sha256}`, { method: "DELETE" }), "Core dump borrado")) {
      state.detail.coredumps = state.detail.coredumps.filter((x) => x.sha256 !== c.sha256);
      renderCrashes();
    }
  }

  async function crashNow() {
    const d = current();
    const ok = await confirmDialog({
      title: "¿Provocar una falla de prueba?",
      text: `${d.name || d.id} se cuelga a propósito: se reinicia, vuelve a conectarse y manda el core dump de la ` +
        "falla. Sirve para probar que el volcado llega entero.",
      confirmLabel: "Provocar falla",
      danger: true,
    });
    if (ok) run(() => api(`/api/devices/${id}/commands`, { method: "POST", json: { cmd: "crash" } }), "Falla de prueba enviada");
  }

  function renderEvents() {
    const list = state.detail.events;
    events.replaceChildren(list.length
      ? h("table", {},
        h("thead", {}, h("tr", {}, ["Hora", "seq", "Evento", "Detalle"].map((t, i) => h("th", { class: i === 1 ? "num" : null, text: t })))),
        h("tbody", {}, list.map((e) => h("tr", {},
          h("td", { class: "muted", text: fmtTime(e.ts || e.rx) }),
          h("td", { class: "num mono", text: String(e.seq) }),
          h("td", { text: eventName(e) }),
          h("td", { text: eventDetail(e) }),
        ))))
      : h("p", { class: "muted", text: "Sin eventos." }));
  }

  function renderLogs() {
    const list = state.detail.logs;
    logs.replaceChildren(list.length
      ? h("table", {},
        h("thead", {}, h("tr", {}, ["Hora", "Nivel", "Origen", "Mensaje"].map((t) => h("th", { text: t })))),
        h("tbody", {}, list.map((l) => h("tr", {},
          h("td", { class: "muted mono", text: fmtTime(l.ts || l.rx) }),
          h("td", { class: l.level === "error" ? "level-error" : "muted", text: l.level }),
          h("td", { class: "mono", text: l.tag }),
          h("td", { class: "log-msg mono", text: l.msg }),
        ))))
      : h("p", { class: "muted", text: "Sin logs." }));
  }

  const node = h("div", {},
    backLink(),
    h("section", { class: "card device-hero" },
      h("div", { class: "media" }, deviceImage(dev.type)),
      h("div", { class: "hero-info" }, title, chips, diagNote),
      count),
    // Dos columnas que se apilan cada una por su lado, sin huecos entre tarjetas; la última de cada
    // columna se estira hasta el final. En pantallas chicas queda una sola, en el orden de order-N.
    h("div", { class: "detail-grid" },
      h("div", { class: "detail-col" },
        h("div", { class: "card order-1" },
          h("header", {}, h("h2", { text: "Campo del radar" }), h("span", { class: "muted", text: "vista desde arriba · LD2450: ±60°, hasta 6 m" })),
          radar.node,
          h("p", { class: "muted radar-note", text: "Un círculo hueco es algo que el radar ve pero no se cuenta: un reflejo, una zona excluida o alguien que recién aparece." }),
          h("details", { class: "table-view", open: true }, h("summary", { text: "Objetivos como tabla" }), targets)),
        h("div", { class: "card fill order-5" }, h("h2", { text: "Logs" }), logs)),
      h("div", { class: "detail-col" },
        h("div", { class: "card order-2" },
          h("header", {}, h("h2", { text: "Ocupación" }), h("span", { class: "muted", text: "últimos 5 minutos" })),
          history.node,
          h("details", { class: "table-view" }, h("summary", { text: "Ver como tabla" }), history.table)),
        h("div", { class: "card order-3" }, h("h2", { text: "Comandos" }), actions, ota, historyHead, commands),
        h("div", { class: "card order-4" },
          h("header", {}, h("h2", { text: "Fallas" }), h("span", { class: "spacer" }), crashButton),
          h("p", { class: "muted", text: "El core dump de cada falla que reinició al dispositivo. Se guardan los últimos 5." }),
          crashes),
        h("div", { class: "card fill order-6" }, h("h2", { text: "Eventos" }), events))));

  renderHead();
  renderLive();
  renderDiag();
  renderActions();
  renderCommands();
  renderCrashes();
  renderEvents();
  renderLogs();

  setView(node, {
    update(type, device) {
      if (type === "alert" || device !== id) return;
      if (type === "removed") {
        location.hash = "#/flota";
      } else if (type === "status") {
        if (!state.devices.has(id)) return;
        renderHead();
        renderActions();
        renderCrashes();
        renderDiag();
        renderLive();
      } else if (type === "telemetry") renderLive();
      else if (type === "diag") renderDiag();
      else if (type === "command" || type === "commands") renderCommands();
      else if (type === "coredump" || type === "coredumps") renderCrashes();
      else if (type === "event") renderEvents();
      else if (type === "log") renderLogs();
    },
    tick() { renderLive(); },
  });
}

function backLink() {
  return h("a", { class: "back", href: "#/flota" }, icon("back"), "Flota");
}

async function removeDevice(dev) {
  const ok = await confirmDialog({
    title: `¿Dar de baja ${dev.name || dev.id}?`,
    text: `Se borran el historial y los datos de ${dev.id}. Si sigue encendido, el broker lo deja conectarse ` +
      "(todavía no hay revocación de certificados), pero sus mensajes se descartan.",
    confirmLabel: "Dar de baja",
    danger: true,
  });
  if (!ok) return;
  const res = await run(() => api(`/api/devices/${dev.id}`, { method: "DELETE" }), `${dev.id} dado de baja`);
  if (res) {
    state.devices.delete(dev.id);
    location.hash = "#/flota";
  }
}

// Mapa del radar: vista desde arriba, con el sensor abajo al centro. ---------------------------------

function radarChart() {
  const W = 560, H = 330, cx = W / 2, cy = H - 22;
  const scale = (H - 40) / RADAR_RANGE_MM;
  const fov = (RADAR_FOV_DEG * Math.PI) / 180;
  const px = (x, y) => [cx + x * scale, cy - y * scale];
  const polar = (r, a) => [cx + r * Math.sin(a), cy - r * Math.cos(a)];

  const rMax = RADAR_RANGE_MM * scale;
  const [lx, ly] = polar(rMax, -fov);
  const [rx, ry] = polar(rMax, fov);
  const grid = s("g");
  grid.append(s("path", { class: "fov", d: `M${cx},${cy} L${lx},${ly} A${rMax},${rMax} 0 0 1 ${rx},${ry} Z` }));
  for (let m = 1; m <= 6; m++) {
    const r = m * 1000 * scale;
    const [ax, ay] = polar(r, -fov);
    const [bx, by] = polar(r, fov);
    grid.append(s("path", { class: m === 6 ? "axis" : "gridline", d: `M${ax},${ay} A${r},${r} 0 0 1 ${bx},${by}` }));
    if (m % 2 === 0) grid.append(s("text", { class: "tick", x: bx + 6, y: by + 4, text: `${m} m` }));
  }
  grid.append(s("line", { class: "axis", x1: cx, y1: cy, x2: lx, y2: ly }));
  grid.append(s("line", { class: "axis", x1: cx, y1: cy, x2: rx, y2: ry }));
  grid.append(s("rect", { class: "sensor", x: cx - 14, y: cy, width: 28, height: 6, rx: 2 }));
  grid.append(s("text", { class: "tick", x: cx, y: cy + 18, "text-anchor": "middle", text: "radar" }));

  const marks = s("g");
  const svg = s("svg", { viewBox: `0 0 ${W} ${H + 4}`, role: "img", "aria-label": "Posición de las personas detectadas por el radar" }, grid, marks);
  const tip = h("div", { class: "tooltip", hidden: true });
  const node = h("div", { class: "chart" }, svg, tip);
  let points = [];
  let pointer = null;

  function showTip() {
    if (!pointer || !points.length) { tip.hidden = true; return; }
    let best = null, bestD = Infinity;
    for (const p of points) {
      const d = Math.hypot(p.sx - pointer.x, p.sy - pointer.y);
      if (d < bestD) { best = p; bestD = d; }
    }
    if (!best || bestD > 24) { tip.hidden = true; return; }
    const t = best.t;
    tip.replaceChildren(
      h("strong", { text: `${fmtMeters(Math.hypot(t.x || 0, t.y || 0))} del radar` }),
      h("div", { class: "muted", text: `${isCounted(t) ? "Persona" : "Objetivo"} ${best.i + 1} · x ${fmtMeters(t.x)}, y ${fmtMeters(t.y)}` }),
      isCounted(t) ? null : h("div", { class: "muted", text: "no se cuenta como persona" }),
      h("div", { class: "muted", text: t.speed === null ? "" : `velocidad ${t.speed} cm/s` }));
    const box = svg.getBoundingClientRect();
    const k = box.width / W;
    tip.hidden = false;
    tip.style.left = `${best.sx * k + 14}px`;
    tip.style.top = `${best.sy * k - 10}px`;
  }

  svg.addEventListener("pointermove", (ev) => {
    const box = svg.getBoundingClientRect();
    const k = W / box.width;
    pointer = { x: (ev.clientX - box.left) * k, y: (ev.clientY - box.top) * k };
    showTip();
  });
  svg.addEventListener("pointerleave", () => { pointer = null; tip.hidden = true; });

  function update(targets) {
    points = (targets || []).filter((t) => t.x !== null && t.y !== null).map((t, i) => {
      const [sx, sy] = px(t.x, t.y);
      return { t, i, sx, sy };
    });
    marks.replaceChildren(...points.flatMap((p) => [
      s("circle", { class: isCounted(p.t) ? "dot" : "dot ghost", cx: p.sx, cy: p.sy, r: 6 }),
      s("text", { class: "dot-label", x: p.sx + 10, y: p.sy + 4, text: String(p.i + 1) }),
    ]));
    const counted = points.filter((p) => isCounted(p.t)).length;
    svg.setAttribute("aria-label", points.length
      ? `Radar: ${points.length} objetivo(s), ${counted} contado(s) como persona. Detalle en la tabla de objetivos.`
      : "Radar: sin objetivos a la vista.");
    showTip();
  }

  return { node, update };
}

// Ocupación en el tiempo: escalones de la cantidad de personas, con cursor y tabla. -----------------

function historyChart() {
  const W = 420, H = 170, left = 28, right = 10, top = 10, bottom = 24;
  const plotW = W - left - right, plotH = H - top - bottom;
  const grid = s("g");
  const area = s("path", { class: "area" });
  const line = s("path", { class: "line" });
  const cross = s("line", { class: "crosshair", y1: top, y2: top + plotH, visibility: "hidden" });
  const dot = s("circle", { class: "dot", r: 4, visibility: "hidden" });
  const svg = s("svg", { viewBox: `0 0 ${W} ${H}`, role: "img", "aria-label": "Cantidad de personas en los últimos 5 minutos" }, grid, area, line, cross, dot);
  const tip = h("div", { class: "tooltip", hidden: true });
  const node = h("div", { class: "chart" }, svg, tip);
  const table = h("div", { class: "table-wrap scroll" });
  let data = [], now = 0, yMax = 3;
  const xOf = (t) => left + ((t - (now - HISTORY_SECONDS)) / HISTORY_SECONDS) * plotW;
  const yOf = (c) => top + plotH - (c / yMax) * plotH;

  function drawGrid() {
    grid.replaceChildren();
    for (let c = 0; c <= yMax; c++) {
      const y = yOf(c);
      grid.append(s("line", { class: c === 0 ? "axis" : "gridline", x1: left, x2: left + plotW, y1: y, y2: y }));
      grid.append(s("text", { class: "tick", x: left - 8, y: y + 4, "text-anchor": "end", text: String(c) }));
    }
    for (let m = 5; m >= 0; m--) {
      const x = left + ((HISTORY_SECONDS - m * 60) / HISTORY_SECONDS) * plotW;
      const label = m === 0 ? "ahora" : `−${m} min`;
      grid.append(s("text", { class: "tick", x, y: H - 6, "text-anchor": m === 0 ? "end" : "middle", text: label }));
    }
  }

  function showAt(clientX) {
    if (!data.length) return;
    const box = svg.getBoundingClientRect();
    const xv = (clientX - box.left) * (W / box.width);
    const t = now - HISTORY_SECONDS + ((xv - left) / plotW) * HISTORY_SECONDS;
    let p = data[0];
    for (const q of data) { if (q.t <= t) p = q; else break; }
    if (t < data[0].t) { hide(); return; }
    const x = Math.min(Math.max(xv, left), left + plotW);
    cross.setAttribute("x1", x); cross.setAttribute("x2", x); cross.setAttribute("visibility", "visible");
    dot.setAttribute("cx", x); dot.setAttribute("cy", yOf(p.count)); dot.setAttribute("visibility", "visible");
    tip.replaceChildren(h("strong", { text: `${p.count} ${p.count === 1 ? "persona" : "personas"}` }),
      h("div", { class: "muted" }, h("span", { class: "key" }), fmtTime(t)));
    const k = box.width / W;
    tip.hidden = false;
    tip.style.left = `${Math.min(x * k + 12, box.width - 130)}px`;
    tip.style.top = `${top * k}px`;
  }

  function hide() {
    cross.setAttribute("visibility", "hidden");
    dot.setAttribute("visibility", "hidden");
    tip.hidden = true;
  }

  let lastX = null;
  svg.addEventListener("pointermove", (ev) => { lastX = ev.clientX; showAt(lastX); });
  svg.addEventListener("pointerleave", () => { lastX = null; hide(); });

  function update(points) {
    data = points;
    now = Date.now() / 1000;
    const maxSeen = data.reduce((m, p) => Math.max(m, p.count), 0);
    const newMax = Math.max(3, maxSeen);
    if (newMax !== yMax || !grid.firstChild) { yMax = newMax; drawGrid(); }
    // El último valor anterior a la ventana se dibuja desde el borde izquierdo (-5 min).
    const start = now - HISTORY_SECONDS;
    const prior = data.filter((p) => p.t < start).pop();
    const visible = (prior ? [{ t: start, count: prior.count }] : []).concat(data.filter((p) => p.t >= start));
    if (!visible.length) {
      line.setAttribute("d", ""); area.setAttribute("d", "");
      table.replaceChildren(h("p", { class: "muted", text: "Sin datos todavía." }));
      return;
    }
    let d = `M${xOf(visible[0].t)},${yOf(visible[0].count)}`;
    for (let i = 1; i < visible.length; i++) {
      d += ` H${xOf(visible[i].t)} V${yOf(visible[i].count)}`;
    }
    d += ` H${xOf(now)}`;
    line.setAttribute("d", d);
    area.setAttribute("d", `${d} V${yOf(0)} H${xOf(visible[0].t)} Z`);
    if (lastX !== null) showAt(lastX);

    // Tabla: solo los cambios de cantidad, el más reciente primero.
    const changes = [];
    for (const p of visible) if (!changes.length || changes[changes.length - 1].count !== p.count) changes.push(p);
    table.replaceChildren(h("table", {},
      h("thead", {}, h("tr", {}, h("th", { text: "Desde" }), h("th", { class: "num", text: "Personas" }))),
      h("tbody", {}, changes.reverse().map((p) => h("tr", {}, h("td", { text: fmtTime(p.t) }), h("td", { class: "num", text: String(p.count) }))))));
  }

  return { node, table, update };
}

// Firmware --------------------------------------------------------------------------------------------

async function firmwareView() {
  markNav("firmware");
  const list = h("div", { class: "table-wrap" });

  function render() {
    list.replaceChildren(state.firmware.length
      ? h("table", {},
        h("thead", {}, h("tr", {}, ["Proyecto", "Versión", "Chip", "Tamaño", "ESP-IDF", "sha256", "Subido", ""].map((t, i) => h("th", { class: i === 3 ? "num" : null, text: t })))),
        h("tbody", {}, state.firmware.map((f) => h("tr", {},
          h("td", { text: f.project }),
          h("td", { class: "mono", text: f.version }),
          h("td", { text: f.chip }),
          h("td", { class: "num", text: fmtBytes(f.size) }),
          h("td", { class: "mono", text: f.idf_version }),
          h("td", { class: "mono", title: f.sha256, text: `${f.sha256.slice(0, 12)}…` }),
          h("td", { class: "muted", text: `${fmtDateTime(f.uploaded_at)} · ${f.uploaded_by}` }),
          h("td", {}, h("button", {
            type: "button", class: "link", text: "Borrar",
            onclick: async () => {
              const ok = await confirmDialog({
                title: `¿Borrar el firmware ${f.version}?`,
                text: `Se borra la imagen de ${f.project} ${f.version} (${f.chip}). Para volver a ofrecerla ` +
                  "hay que subirla de nuevo.",
                confirmLabel: "Borrar firmware",
                danger: true,
              });
              if (!ok) return;
              if (await run(() => api(`/api/firmware/${f.sha256}`, { method: "DELETE" }), "Firmware borrado")) {
                state.firmware = state.firmware.filter((x) => x.sha256 !== f.sha256);
                render();
              }
            },
          })),
        ))))
      : h("p", { class: "empty", text: "Todavía no se subió ningún firmware." }));
  }

  const input = h("input", { type: "file", name: "file", accept: ".bin", required: true });
  const button = h("button", { type: "submit", text: "Subir" });
  const form = h("form", { class: "toolbar" }, input, button);
  form.addEventListener("submit", async (ev) => {
    ev.preventDefault();
    if (!input.files.length) return;
    const body = new FormData();
    body.append("file", input.files[0]);
    button.disabled = true;
    const rec = await run(() => api("/api/firmware", { method: "POST", body }));
    button.disabled = false;
    if (rec) {
      toast(`Se subió ${rec.project} ${rec.version}`);
      state.firmware = [rec, ...state.firmware];
      form.reset();
      render();
    }
  });

  setView(h("div", {},
    pageHead("Firmware", "Imágenes para actualizar los dispositivos por OTA"),
    h("div", { class: "card" },
      h("h2", { text: "Subir una imagen" }),
      h("p", { class: "muted" },
        "La imagen de app que genera ", h("span", { class: "mono", text: "idf.py build" }), " (por ejemplo ",
        h("span", { class: "mono", text: "build/radar-node.bin" }),
        "). El servidor lee el proyecto, la versión y el chip del propio archivo y solo la ofrece a dispositivos de ese tipo. ",
        "Las imágenes se firman en la PC: la página no tiene las claves de firma."),
      form),
    h("div", { class: "card" }, h("h2", { text: "Disponibles" }), list)));
  render();
  const fresh = await run(() => api("/api/firmware"));
  if (fresh) { state.firmware = fresh; render(); }
}

// Alertas ---------------------------------------------------------------------------------------------

async function alertsView() {
  markNav("alertas");
  const list = h("div", { class: "table-wrap" });

  function render() {
    list.replaceChildren(state.alerts.length
      ? h("table", {},
        h("thead", {}, h("tr", {}, ["Hora", "Nivel", "Dispositivo", "Mensaje"].map((t) => h("th", { text: t })))),
        h("tbody", {}, state.alerts.map((a) => h("tr", {},
          h("td", { class: "muted", text: fmtDateTime(a.ts) }),
          h("td", {}, alertBadge(a.level)),
          h("td", {}, a.device && state.devices.has(a.device) ? h("a", { class: "mono", href: `#/dispositivo/${a.device}`, text: a.device }) : h("span", { class: "mono", text: a.device || "–" })),
          h("td", { text: a.message }),
        ))))
      : h("p", { class: "empty", text: "Sin alertas." }));
  }

  setView(h("div", {}, pageHead("Alertas", "Altas, bajas, conexiones y fallas de la flota"), h("div", { class: "card" }, list)),
    { update(type) { if (type === "alert") render(); } });
  render();
  const fresh = await run(() => api("/api/alerts?limit=200"));
  if (fresh) { state.alerts = fresh; render(); }
}

// --- arranque y ruteo -------------------------------------------------------------------------------

function route() {
  if (!state.user) return;
  const hash = location.hash || "#/flota";
  const device = hash.match(/^#\/dispositivo\/([a-z0-9][a-z0-9-]{2,31})$/);
  state.detail = null;
  if (device) deviceView(device[1]);
  else if (hash === "#/firmware") firmwareView();
  else if (hash === "#/alertas") alertsView();
  else fleetView();
}

async function boot() {
  let session;
  try {
    session = await api("/api/session");
  } catch (err) {
    setView(h("p", { text: `No se pudo conectar con el servidor: ${err.message}` }));
    return;
  }
  state.user = session.user;
  if (!state.user) {
    if (state.source) { state.source.close(); state.source = null; }
    authView({ setup: session.setup_required });
    return;
  }
  document.getElementById("sidebar").hidden = false;
  const avatar = document.getElementById("user-name");
  avatar.textContent = state.user.slice(0, 1).toUpperCase();
  avatar.dataset.label = state.user;
  avatar.setAttribute("aria-label", `Sesión iniciada como ${state.user}`);
  const [devices, alerts] = await Promise.all([api("/api/devices"), api("/api/alerts?limit=200")]);
  state.devices = new Map(devices.map((d) => [d.id, d]));
  state.alerts = alerts;
  startLive();
  route();
}

window.addEventListener("hashchange", route);
document.addEventListener("DOMContentLoaded", () => {
  setupAddDialog();
  document.getElementById("logout").addEventListener("click", async () => {
    await run(() => api("/api/logout", { method: "POST" }));
    state.user = null;
    location.hash = "";
    boot();
  });
  // Refresca los "hace N s" y la ventana de 5 minutos aunque no lleguen mensajes.
  setInterval(() => { if (view.tick) view.tick(); }, 5000);
  boot();
});
