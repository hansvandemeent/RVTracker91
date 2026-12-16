/* Trail card: location history for the last x hours, with order and direction. */
const LEAFLET = "https://cdnjs.cloudflare.com/ajax/libs/leaflet/1.9.4/";

function loadLeaflet() {
  if (window.L?.map) return Promise.resolve(window.L);
  window.__trailLeaflet ||= new Promise((resolve, reject) => {
    const s = document.createElement("script");
    s.src = LEAFLET + "leaflet.min.js";
    s.onload = () => resolve(window.L);
    s.onerror = () => { window.__trailLeaflet = null; reject(new Error("Could not load Leaflet")); };
    document.head.appendChild(s);
  });
  return window.__trailLeaflet;
}

// Metres between two points, and compass bearing from a to b.
const rad = (d) => (d * Math.PI) / 180;
function distance(a, b) {
  const h = Math.sin(rad(b.lat - a.lat) / 2) ** 2 +
    Math.cos(rad(a.lat)) * Math.cos(rad(b.lat)) * Math.sin(rad(b.lon - a.lon) / 2) ** 2;
  return 12742000 * Math.asin(Math.sqrt(h));
}
function bearing(a, b) {
  const y = Math.sin(rad(b.lon - a.lon)) * Math.cos(rad(b.lat));
  const x = Math.cos(rad(a.lat)) * Math.sin(rad(b.lat)) -
    Math.sin(rad(a.lat)) * Math.cos(rad(b.lat)) * Math.cos(rad(b.lon - a.lon));
  return (Math.atan2(y, x) * 180) / Math.PI;
}
// Blue (oldest) to red (newest).
const color = (f) => `hsl(${220 + 140 * f}, 80%, 48%)`;

class TrailCard extends HTMLElement {
  static getStubConfig(hass) {
    return { entity: Object.keys(hass.states).find((e) => e.startsWith("device_tracker.")) || "" };
  }

  static getConfigElement() { return document.createElement("trail-card-editor"); }

  setConfig(config) {
    if (!config.entity) throw new Error("Set an entity with latitude and longitude attributes");
    this._config = { hours: 6, max_hours: 48, min_distance: 25, max_accuracy: 100, height: 400, ...config };
    this._hours = this._config.hours;
    this._seq = 0;
    this._last = null;
    this._fit = true;
    this._map?.remove();
    this._map = null;
    this._build();
  }

  set hass(hass) {
    this._hass = hass;
    const state = hass.states[this._config.entity];
    if (state && state.last_updated !== this._last) {
      this._last = state.last_updated;
      this._refresh();
    }
  }

  getCardSize() { return 8; }

  connectedCallback() {
    this._observer = new ResizeObserver(() => this._map?.invalidateSize());
    if (this._mapEl) this._observer.observe(this._mapEl);
  }
  disconnectedCallback() { this._observer?.disconnect(); }

  _build() {
    const c = this._config;
    const root = this.shadowRoot || this.attachShadow({ mode: "open" });
    const fs = /^\d*\.?\d+(px|rem|em|%|pt)$/.test(String(c.font_size ?? "").trim()) ? String(c.font_size).trim() : "";
    root.innerHTML = `
      <link rel="stylesheet" href="${LEAFLET}leaflet.min.css">
      <style>
        ha-card { overflow: hidden; }
        ${fs ? `.bar, #info, .leaflet-container, .leaflet-popup-content { font-size: ${fs}; }` : ""}
        #map { height: ${Number(c.height)}px; isolation: isolate; }
        #wrap { position: relative; }
        .bar { position: absolute; left: 8px; right: 8px; bottom: 8px; z-index: 1000; display: flex; gap: 8px;
          align-items: center; padding: 0 10px; height: 26px; font-size: 12px; border-radius: 13px; color: var(--primary-text-color);
          background: color-mix(in srgb, var(--card-background-color, #fff) 88%, transparent);
          box-shadow: 0 1px 3px rgba(0, 0, 0, .3); }
        input { flex: 1; min-width: 0; height: 18px; margin: 0; accent-color: var(--primary-color); }
        #info[hidden] { display: none; }
        #info { padding: 0 16px 12px; color: var(--secondary-text-color); }
        .dot, .arrow { display: grid; place-items: center; }
        .dot { border-radius: 50%; color: #fff; font: 600 11px sans-serif; border: 2px solid #fff; }
        .arrow svg { filter: drop-shadow(0 0 1px #fff); }
      </style>
      <ha-card>
        <div id="wrap">
          <div id="map"></div>
          <div class="bar">
            <input type="range" min="1" max="${Number(c.max_hours)}" value="${Number(c.hours)}" aria-label="Hours of history">
            <span id="hours">${Number(c.hours)} h</span>
          </div>
        </div>
        <div id="info" ${c.show_info === false ? "hidden" : ""}>Loading…</div>
      </ha-card>`;
    this._mapEl = root.getElementById("map");
    this._info = root.getElementById("info");
    this._observer?.disconnect();
    this._observer?.observe(this._mapEl);
    const slider = root.querySelector("input");
    slider.oninput = () => (root.getElementById("hours").textContent = `${slider.value} h`);
    slider.onchange = () => { this._hours = Number(slider.value); this._fit = true; this._refresh(); };
  }

  // Street and city for a point, looked up when its popup opens (OpenStreetMap Nominatim, cached).
  async _address(p, el) {
    if (this._config.geocode === false || el.dataset.done) return;
    const key = `${p.lat.toFixed(5)},${p.lon.toFixed(5)}`;
    const cache = (window.__trailAddr ||= (() => {
      try { return new Map(JSON.parse(localStorage.getItem("trail-card-addr") || "[]")); } catch { return new Map(); }
    })());
    if (!cache.has(key)) {
      el.textContent = "Looking up address…";
      try {
        const lang = this._hass.locale?.language || "en";
        const r = await fetch(`https://nominatim.openstreetmap.org/reverse?format=jsonv2&zoom=18&addressdetails=1&accept-language=${encodeURIComponent(lang)}&lat=${p.lat}&lon=${p.lon}`);
        if (!r.ok) throw new Error(r.status);
        const j = await r.json();
        const a = j.address || {};
        const street = [a.road || a.pedestrian || a.footway || a.path || a.cycleway, a.house_number].filter(Boolean).join(" ");
        const place = a.city || a.town || a.village || a.hamlet || a.municipality;
        cache.set(key, [street, place].filter(Boolean).join(", ") || j.display_name || "No address found");
        try { localStorage.setItem("trail-card-addr", JSON.stringify([...cache].slice(-500))); } catch { /* storage full or blocked */ }
      } catch {
        el.textContent = "Address unavailable";
        return; // not marked done, so reopening the popup retries
      }
    }
    el.textContent = cache.get(key);
    el.dataset.done = "1";
  }

  async _refresh() {
    const seq = ++this._seq;
    const c = this._config;
    try {
      const [L, history] = await Promise.all([
        loadLeaflet(),
        this._hass.callWS({
          type: "history/history_during_period",
          start_time: new Date(Date.now() - this._hours * 3600000).toISOString(),
          end_time: new Date().toISOString(),
          entity_ids: [c.entity],
          significant_changes_only: false,
          minimal_response: false,
          no_attributes: false,
        }),
      ]);
      if (seq !== this._seq) return; // a newer request replaced this one

      if (!this._map) {
        this._map = L.map(this._mapEl, { attributionControl: false }).setView([52.1, 5.3], 7);
        L.control.attribution({ position: "topright" }).addTo(this._map); // keep the credit clear of the slider
        L.tileLayer(c.tile_url || "https://tile.openstreetmap.org/{z}/{x}/{y}.png", {
          attribution: "© OpenStreetMap contributors",
          referrerPolicy: "origin", // OSM rejects requests without a referrer
          maxZoom: 19,
        }).addTo(this._map);
        this._layer = L.layerGroup().addTo(this._map);
      }

      const points = [];
      for (const s of history[c.entity] || []) {
        const a = s.a || {};
        if (a.latitude == null || a.longitude == null || a.gps_accuracy > c.max_accuracy) continue;
        const p = { lat: a.latitude, lon: a.longitude, time: new Date((s.lu ?? s.lc) * 1000) };
        const prev = points[points.length - 1];
        if (!prev || distance(prev, p) >= c.min_distance) points.push(p);
      }
      this._draw(L, points);
    } catch (err) {
      if (seq === this._seq) this._info.textContent = `Could not load history: ${err.message || err}`;
    }
  }

  _draw(L, points) {
    this._layer.clearLayers();
    if (!points.length) {
      this._info.textContent = "No locations in this period. Try more hours.";
      return;
    }
    const loc = this._hass.locale || {};
    const fmt = (d) => d.toLocaleString(loc.language, {
      dateStyle: "medium", timeStyle: "short", hourCycle: "h23",
      timeZone: loc.time_zone === "server" ? this._hass.config?.time_zone : undefined,
    });
    const icon = (className, html, size, style = "") => L.divIcon({
      className: "", iconSize: [size, size],
      html: `<div class="${className}" style="width:${size}px;height:${size}px;${style}">${html}</div>`,
    });
    let total = 0;
    points.forEach((p, i) => {
      const f = points.length > 1 ? i / (points.length - 1) : 1;
      const next = points[i + 1];
      if (next) {
        const length = distance(p, next);
        total += length;
        L.polyline([[p.lat, p.lon], [next.lat, next.lon]], { color: color(f), weight: 4 }).addTo(this._layer);
        if (length > 60) {
          const svg = `<svg width="16" height="16" viewBox="0 0 16 16" style="transform:rotate(${bearing(p, next)}deg)"><path d="M8 1L14 14L8 11L2 14Z" fill="${color(f)}"/></svg>`;
          L.marker([(p.lat + next.lat) / 2, (p.lon + next.lon) / 2],
            { icon: icon("arrow", svg, 16), interactive: false }).addTo(this._layer);
        }
      }
      const popup = document.createElement("div");
      const when = document.createElement("div");
      when.textContent = fmt(p.time);
      const addr = document.createElement("div");
      popup.append(when, addr);
      const marker = L.marker([p.lat, p.lon], {
        icon: icon("dot", i + 1, next ? 20 : 28, `background:${color(f)}`),
        zIndexOffset: i,
      }).bindPopup(popup, { minWidth: 0, maxWidth: 360 }).addTo(this._layer);
      // The address arrives after the popup opened, so let Leaflet re-measure it.
      marker.on("popupopen", () => this._address(p, addr).then(() => marker.getPopup()?.update()));
    });
    this._info.textContent =
      `${points.length} points, ${(total / 1000).toFixed(1)} km, ${fmt(points[0].time)} to ${fmt(points[points.length - 1].time)}`;
    if (this._fit) {
      this._map.fitBounds(points.map((p) => [p.lat, p.lon]), { padding: [30, 30], maxZoom: 16 });
      this._fit = false;
    }
  }
}

// Visual editor shown in the card's configuration dialog.
const FIELDS = [
  ["entity", "Entity (with latitude and longitude attributes)", { entity: {} }, true],
  ["hours", "Hours of history to start with", { number: { min: 1, max: 168, mode: "box" } }],
  ["max_hours", "Slider maximum (hours)", { number: { min: 1, max: 168, mode: "box" } }],
  ["min_distance", "Minimum distance between points (m)", { number: { min: 0, max: 1000, mode: "box" } }],
  ["max_accuracy", "Ignore GPS fixes less accurate than (m)", { number: { min: 1, max: 1000, mode: "box" } }],
  ["height", "Map height (px)", { number: { min: 150, max: 1500, mode: "box" } }],
  ["geocode", "Show street and city in point popups", { boolean: {} }],
  ["font_size", "Font size of text (e.g. 11px, 0.8rem)", { text: {} }],
  ["show_info", "Show points, distance and period below the map", { boolean: {} }],
];

class TrailCardEditor extends HTMLElement {
  setConfig(config) { this._config = config; this._render(); }
  set hass(hass) { this._hass = hass; this._render(); }

  _render() {
    if (!this._config || !this._hass) return;
    if (!this._form) {
      this._form = document.createElement("ha-form");
      this._form.schema = FIELDS.map(([name, , selector, required]) => ({ name, required: !!required, selector: selector }));
      this._form.computeLabel = (field) => FIELDS.find(([n]) => n === field.name)?.[1] ?? field.name;
      this._form.addEventListener("value-changed", (ev) => {
        ev.stopPropagation();
        this.dispatchEvent(new CustomEvent("config-changed", {
          detail: { config: { ...this._config, ...ev.detail.value } }, bubbles: true, composed: true,
        }));
      });
      this.append(this._form);
    }
    this._form.hass = this._hass;
    this._form.data = { hours: 6, max_hours: 48, min_distance: 25, max_accuracy: 100, height: 400, geocode: true, show_info: true, ...this._config };
  }
}

customElements.define("trail-card", TrailCard);
customElements.define("trail-card-editor", TrailCardEditor);
window.customCards = window.customCards || [];
window.customCards.push({ type: "trail-card", name: "Trail card", description: "Location history with order and direction" });
