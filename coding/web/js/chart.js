/*
 * chart.js - Small canvas chart, no library.
 *
 * IAQ.Chart draws one panel. The page uses three panels sharing the time axis:
 *   - CO2 panel   : CO2 line, threshold bands, event lines, regression overlays
 *   - T/RH panel  : temperature (left axis) and humidity (right axis)
 *   - PM panel    : PM2.5 (+ PM10, PM1), event lines, baseline overlays
 */
window.IAQ = window.IAQ || {};

IAQ.niceTicks = function (min, max, count) {
  const span = max - min || 1;
  const raw = span / Math.max(1, count);
  const mag = Math.pow(10, Math.floor(Math.log10(raw)));
  const norm = raw / mag;
  const step = (norm < 1.5 ? 1 : norm < 3 ? 2 : norm < 7 ? 5 : 10) * mag;
  const ticks = [];
  for (let v = Math.ceil(min / step) * step; v <= max + step * 1e-9; v += step) ticks.push(+v.toFixed(10));
  return { ticks, step };
};

IAQ.fmtTime = function (s) {
  const sign = s < 0 ? '-' : '';
  s = Math.abs(Math.round(s));
  const h = Math.floor(s / 3600);
  const m = Math.floor((s % 3600) / 60);
  const sec = s % 60;
  const mm = String(m).padStart(h ? 2 : 1, '0');
  return sign + (h ? h + ':' : '') + mm + ':' + String(sec).padStart(2, '0');
};

IAQ.COLORS = {
  co2: '#1d4e89',
  temp: '#d9480f',
  rh: '#0b7a75',
  pm25: '#8a3b12',
  pm10: '#c98a2e',
  pm1: '#5c7c8a',
  event: '#6b6b6b',
  overlay: '#7b2cbf',
  grid: '#e4e7eb',
  axis: '#4a4f55',
  good: 'rgba(46, 160, 67, 0.10)',
  mid: 'rgba(240, 180, 0, 0.14)',
  high: 'rgba(214, 51, 51, 0.12)',
  over: 'rgba(120, 120, 120, 0.18)',
};

/* 8 distinct colors for the 8 overnight 1-hour segments */
IAQ.NIGHT_COLORS = [
  '#1d4e89', '#d9480f', '#2b8a3e', '#7b2cbf',
  '#e67700', '#0b7a75', '#c2255c', '#495057',
];

IAQ.Chart = class {
  constructor(canvas) {
    this.canvas = canvas;
    this.ctx = canvas.getContext('2d');
    this.pad = { l: 58, r: 58, t: 30, b: 26 };
    this.t0 = 0;
    this.t1 = 1;
    this.w = 0;
    this.h = 0;
  }

  _resize() {
    const dpr = window.devicePixelRatio || 1;
    const w = this.canvas.clientWidth;
    const h = this.canvas.clientHeight;
    if (!w || !h) { this.w = 0; this.h = 0; return false; }
    if (this.canvas.width !== Math.round(w * dpr) || this.canvas.height !== Math.round(h * dpr)) {
      this.canvas.width = Math.round(w * dpr);
      this.canvas.height = Math.round(h * dpr);
    }
    this.ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    this.w = w;
    this.h = h;
    return true;
  }

  /* x pixel <-> time */
  xOf(t) { return this.pad.l + (t - this.t0) / (this.t1 - this.t0) * (this.w - this.pad.l - this.pad.r); }
  tOf(x) { return this.t0 + (x - this.pad.l) / (this.w - this.pad.l - this.pad.r) * (this.t1 - this.t0); }

  _yScale(min, max) {
    const top = this.pad.t;
    const bot = this.h - this.pad.b;
    return (v) => bot - (v - min) / (max - min || 1) * (bot - top);
  }

  _frame(xBase) {
    const c = this.ctx;
    c.clearRect(0, 0, this.w, this.h);
    c.font = '12px system-ui, sans-serif';
    /* vertical time grid */
    const { ticks } = IAQ.niceTicks(this.t0 - xBase, this.t1 - xBase, Math.max(2, Math.floor(this.w / 110)));
    c.strokeStyle = IAQ.COLORS.grid;
    c.fillStyle = IAQ.COLORS.axis;
    c.textAlign = 'center';
    c.lineWidth = 1;
    for (const tv of ticks) {
      const x = this.xOf(tv + xBase);
      if (x < this.pad.l - 0.5 || x > this.w - this.pad.r + 0.5) continue;
      c.beginPath(); c.moveTo(x, this.pad.t); c.lineTo(x, this.h - this.pad.b); c.stroke();
      c.fillText(IAQ.fmtTime(tv), x, this.h - this.pad.b + 16);
    }
    c.strokeStyle = IAQ.COLORS.axis;
    c.strokeRect(this.pad.l, this.pad.t, this.w - this.pad.l - this.pad.r, this.h - this.pad.t - this.pad.b);
  }

  _yAxis(min, max, side, color, unit) {
    const c = this.ctx;
    const y = this._yScale(min, max);
    const { ticks } = IAQ.niceTicks(min, max, Math.max(2, Math.floor(this.h / 45)));
    c.fillStyle = color;
    c.textAlign = side === 'left' ? 'right' : 'left';
    c.textBaseline = 'middle';
    const x = side === 'left' ? this.pad.l - 6 : this.w - this.pad.r + 6;
    for (const v of ticks) {
      const py = y(v);
      if (side === 'left') {
        c.strokeStyle = IAQ.COLORS.grid;
        c.beginPath(); c.moveTo(this.pad.l, py); c.lineTo(this.w - this.pad.r, py); c.stroke();
      }
      c.fillText(String(Math.round(v * 10) / 10), x, py);
    }
    c.textBaseline = 'alphabetic';
    c.textAlign = side === 'left' ? 'left' : 'right';
    c.fillText(unit, side === 'left' ? 4 : this.w - 4, 12);
    return y;
  }

  _line(samples, key, y, color, width) {
    const c = this.ctx;
    c.save();
    c.beginPath();
    c.rect(this.pad.l, this.pad.t, this.w - this.pad.l - this.pad.r, this.h - this.pad.t - this.pad.b);
    c.clip();
    c.strokeStyle = color;
    c.lineWidth = width || 2;
    c.lineJoin = 'round';
    c.beginPath();
    let started = false;
    let prevT = null;
    for (const s of samples) {
      const v = s[key];
      if (v == null || Number.isNaN(v)) { started = false; continue; }
      /* break the line across big gaps (device reset, unplug) */
      if (prevT !== null && s.t - prevT > 120) started = false;
      const px = this.xOf(s.t);
      const py = y(v);
      if (started) c.lineTo(px, py); else c.moveTo(px, py);
      started = true;
      prevT = s.t;
    }
    c.stroke();
    if (samples.length < 40) {
      c.fillStyle = color;
      for (const s of samples) {
        if (s[key] == null) continue;
        c.beginPath(); c.arc(this.xOf(s.t), y(s[key]), 2.5, 0, Math.PI * 2); c.fill();
      }
    }
    c.restore();
  }

  _events(events, labels) {
    const c = this.ctx;
    c.save();
    c.setLineDash([5, 4]);
    c.strokeStyle = IAQ.COLORS.event;
    c.fillStyle = '#222';
    c.font = 'bold 12px system-ui, sans-serif';
    c.textAlign = 'left';
    let lastX = -1e9;
    let row = 0;
    for (const e of events) {
      const x = this.xOf(e.t);
      if (x < this.pad.l || x > this.w - this.pad.r) continue;
      c.beginPath(); c.moveTo(x, this.pad.t); c.lineTo(x, this.h - this.pad.b); c.stroke();
      if (labels) {
        row = x - lastX < 90 ? (row + 1) % 3 : 0;
        lastX = x;
        c.fillText(e.label || e.code, x + 3, this.pad.t + 13 + row * 14);
      }
    }
    c.restore();
  }

  _hover(hoverT, lines) {
    if (hoverT == null || hoverT < this.t0 || hoverT > this.t1) return;
    const c = this.ctx;
    const x = this.xOf(hoverT);
    c.save();
    c.strokeStyle = 'rgba(0,0,0,0.45)';
    c.beginPath(); c.moveTo(x, this.pad.t); c.lineTo(x, this.h - this.pad.b); c.stroke();
    if (lines.length) {
      c.font = '13px system-ui, sans-serif';
      const wBox = Math.max(...lines.map((l) => c.measureText(l.text).width)) + 16;
      const hBox = lines.length * 18 + 8;
      let bx = x + 10;
      if (bx + wBox > this.w - this.pad.r) bx = x - 10 - wBox;
      bx = Math.max(2, bx);
      const by = this.pad.t + 6;
      c.fillStyle = 'rgba(255,255,255,0.95)';
      c.strokeStyle = '#999';
      c.fillRect(bx, by, wBox, hBox);
      c.strokeRect(bx, by, wBox, hBox);
      lines.forEach((l, i) => {
        c.fillStyle = l.color || '#222';
        c.fillText(l.text, bx + 8, by + 18 + i * 18);
      });
    }
    c.restore();
  }

  static nearest(samples, t) {
    let best = null;
    let bd = Infinity;
    for (const s of samples) {
      const d = Math.abs(s.t - t);
      if (d < bd) { bd = d; best = s; }
    }
    return best;
  }

  /* ---------------- CO2 panel ---------------- */
  drawCo2(view) {
    this._resize();
    this.t0 = view.t0; this.t1 = view.t1;
    const vis = view.samples.filter((s) => s.t >= this.t0 - 10 && s.t <= this.t1 + 10);
    let lo = Infinity, hi = -Infinity;
    for (const s of vis) { lo = Math.min(lo, s.co2); hi = Math.max(hi, s.co2); }
    if (!Number.isFinite(lo)) { lo = 400; hi = 1000; }
    const span = Math.max(200, hi - lo);
    const min = Math.max(0, Math.floor((lo - span * 0.1) / 50) * 50);
    const max = Math.ceil((hi + span * 0.15) / 50) * 50;

    this._frame(view.xBase);
    const c = this.ctx;
    const y = this._yScale(min, max);
    /* threshold bands [Giả định: teaching aids, not health limits] */
    const band = (a, b, color) => {
      const ya = y(Math.min(Math.max(a, min), max));
      const yb = y(Math.min(Math.max(b, min), max));
      if (ya === yb) return;
      c.fillStyle = color;
      c.fillRect(this.pad.l, yb, this.w - this.pad.l - this.pad.r, ya - yb);
    };
    band(min, view.good, IAQ.COLORS.good);
    band(view.good, view.mid, IAQ.COLORS.mid);
    band(view.mid, Math.min(max, view.maxAccurate), IAQ.COLORS.high);
    if (max > view.maxAccurate) band(view.maxAccurate, max, IAQ.COLORS.over);

    this._yAxis(min, max, 'left', IAQ.COLORS.co2, 'CO₂ ppm');
    this._events(view.events, true);
    this._overlays(view.overlays, y);

    this._line(view.samples, 'co2', y, IAQ.COLORS.co2, 2.2);

    if (!view.samples.length) {
      c.fillStyle = '#777';
      c.textAlign = 'center';
      c.font = '15px system-ui, sans-serif';
      c.fillText('Chưa có dữ liệu: kết nối thiết bị, bật giả lập hoặc mở file CSV', this.w / 2, this.h / 2);
    }

    if (view.hoverT != null) {
      const s = IAQ.Chart.nearest(vis, view.hoverT);
      const lines = s ? [
        { text: 't = ' + IAQ.fmtTime(s.t - view.xBase) },
        { text: 'CO₂: ' + s.co2 + ' ppm', color: IAQ.COLORS.co2 },
      ] : [];
      this._hover(s ? s.t : null, lines);
    }
  }

  /* dashed straight lines v = a + b t (regressions, baselines) with labels */
  _overlays(overlays, y) {
    const c = this.ctx;
    c.save();
    c.setLineDash([8, 5]);
    c.lineWidth = 2.5;
    c.strokeStyle = IAQ.COLORS.overlay;
    c.fillStyle = IAQ.COLORS.overlay;
    c.font = 'bold 12px system-ui, sans-serif';
    c.beginPath();
    c.rect(this.pad.l, this.pad.t, this.w - this.pad.l - this.pad.r, this.h - this.pad.t - this.pad.b);
    c.clip();
    c.textAlign = 'left';
    for (const o of overlays || []) {
      const a = Math.max(o.t0, this.t0), b = Math.min(o.t1, this.t1);
      if (b <= a) continue;
      c.beginPath(); c.moveTo(this.xOf(a), y(o.a + o.b * a)); c.lineTo(this.xOf(b), y(o.a + o.b * b)); c.stroke();
      if (o.label) {
        /* label at the middle of the visible part, kept inside the plot */
        const tm = (a + b) / 2;
        const wl = c.measureText(o.label).width;
        const lx = Math.min(Math.max(this.xOf(tm) + 6, this.pad.l + 4), this.w - this.pad.r - wl - 4);
        const ly = Math.min(Math.max(y(o.a + o.b * tm) - 8, this.pad.t + 40), this.h - this.pad.b - 6);
        c.fillStyle = 'rgba(255,255,255,0.85)';
        c.fillRect(lx - 2, ly - 12, wl + 4, 16);
        c.fillStyle = IAQ.COLORS.overlay;
        c.fillText(o.label, lx, ly);
      }
    }
    c.restore();
  }

  /* ---------------- PM panel ---------------- */
  drawPm(view) {
    this._resize();
    this.t0 = view.t0; this.t1 = view.t1;
    const pm = view.pm || [];
    const keys = ['pm25'];
    if (view.showPm10) keys.push('pm10');
    if (view.showPm1) keys.push('pm1');
    const vis = pm.filter((p) => p.t >= this.t0 - 10 && p.t <= this.t1 + 10);
    let hi = -Infinity;
    for (const p of vis) for (const k of keys) if (Number.isFinite(p[k])) hi = Math.max(hi, p[k]);
    for (const o of view.pmOverlays || []) hi = Math.max(hi, o.a);
    /* start at 0: zero dust is a meaningful level; small values are not magnified */
    const max = Number.isFinite(hi) ? Math.ceil(Math.max(20, hi * 1.15) / 10) * 10 : 50;
    const min = 0;

    this._frame(view.xBase);
    const c = this.ctx;
    const y = this._yScale(min, max);
    if (max > view.pmMaxRange) {
      /* above the effective range 0-500 ug/m3 (PMS7003 DS V2.5, Technical Index) */
      const ya = y(view.pmMaxRange), yb = y(max);
      c.fillStyle = IAQ.COLORS.over;
      c.fillRect(this.pad.l, yb, this.w - this.pad.l - this.pad.r, ya - yb);
    }
    this._yAxis(min, max, 'left', IAQ.COLORS.pm25, 'µg/m³');
    this._events(view.events, true);
    this._overlays(view.pmOverlays, y);
    if (view.showPm1) this._line(pm, 'pm1', y, IAQ.COLORS.pm1, 1.6);
    if (view.showPm10) this._line(pm, 'pm10', y, IAQ.COLORS.pm10, 1.8);
    this._line(pm, 'pm25', y, IAQ.COLORS.pm25, 2.4);

    if (!pm.some((p) => Number.isFinite(p.pm25))) {
      c.fillStyle = '#777';
      c.textAlign = 'center';
      c.font = '15px system-ui, sans-serif';
      c.fillText(view.pmEmptyText || 'Chưa có dữ liệu bụi', this.w / 2, this.h / 2);
    }

    if (view.hoverT != null) {
      const p = IAQ.Chart.nearest(vis.filter((q) => Number.isFinite(q.pm25)), view.hoverT);
      const lines = p ? [
        { text: 't = ' + IAQ.fmtTime(p.t - view.xBase) },
        { text: 'PM2.5: ' + p.pm25 + ' µg/m³', color: IAQ.COLORS.pm25 },
        { text: 'PM10: ' + p.pm10 + ' µg/m³', color: IAQ.COLORS.pm10 },
        { text: 'PM1: ' + p.pm1 + ' µg/m³', color: IAQ.COLORS.pm1 },
      ] : [];
      this._hover(p ? p.t : null, lines);
    }
  }

  /* ---------------- T / RH panel ---------------- */
  drawEnv(view) {
    this._resize();
    this.t0 = view.t0; this.t1 = view.t1;
    const vis = view.samples.filter((s) => s.t >= this.t0 - 10 && s.t <= this.t1 + 10);
    const range = (key, minSpan) => {
      let lo = Infinity, hi = -Infinity;
      for (const s of vis) { if (s[key] != null) { lo = Math.min(lo, s[key]); hi = Math.max(hi, s[key]); } }
      if (!Number.isFinite(lo)) return [0, minSpan];
      const mid = (lo + hi) / 2;
      const half = Math.max(minSpan, hi - lo) / 2 * 1.2;
      return [mid - half, mid + half];
    };
    this._frame(view.xBase);
    this._events(view.events, false);
    let yT = null, yH = null;
    if (view.showTemp) {
      const [a, b] = range('temp', 2);
      yT = this._yAxis(a, b, 'left', IAQ.COLORS.temp, '°C');
      this._line(view.samples, 'temp', yT, IAQ.COLORS.temp, 2);
    }
    if (view.showRh) {
      const [a, b] = range('rh', 6);
      yH = this._yAxis(a, b, 'right', IAQ.COLORS.rh, '%RH');
      this._line(view.samples, 'rh', yH, IAQ.COLORS.rh, 2);
    }
    if (view.hoverT != null) {
      const s = IAQ.Chart.nearest(vis, view.hoverT);
      const lines = [];
      if (s && view.showTemp && Number.isFinite(s.temp)) lines.push({ text: 'T: ' + s.temp.toFixed(1) + ' °C', color: IAQ.COLORS.temp });
      if (s && view.showRh && Number.isFinite(s.rh)) lines.push({ text: 'RH: ' + s.rh.toFixed(1) + ' %', color: IAQ.COLORS.rh });
      this._hover(s ? s.t : null, lines);
    }
  }

  /* ---------------- Overnight 8-hour panels ---------------- */
  _nightFrame() {
    const c = this.ctx;
    c.clearRect(0, 0, this.w, this.h);
    c.font = '12px system-ui, sans-serif';
    c.strokeStyle = IAQ.COLORS.grid;
    c.fillStyle = IAQ.COLORS.axis;
    c.textAlign = 'center';
    c.lineWidth = 1;
    /* Fixed 0..60 min ticks every 10 min (or 15 min on narrow cells) */
    const stepMin = this.w < 360 ? 15 : 10;
    for (let m = 0; m <= 60; m += stepMin) {
      const x = this.xOf(m * 60);
      c.beginPath(); c.moveTo(x, this.pad.t); c.lineTo(x, this.h - this.pad.b); c.stroke();
      c.fillText(m + 'p', x, this.h - this.pad.b + 16);
    }
    c.strokeStyle = IAQ.COLORS.axis;
    c.strokeRect(this.pad.l, this.pad.t, this.w - this.pad.l - this.pad.r, this.h - this.pad.t - this.pad.b);
  }

  _nightBands(view, min, max, y) {
    const c = this.ctx;
    const band = (a, b, color) => {
      const ya = y(Math.min(Math.max(a, min), max));
      const yb = y(Math.min(Math.max(b, min), max));
      if (ya === yb) return;
      c.fillStyle = color;
      c.fillRect(this.pad.l, yb, this.w - this.pad.l - this.pad.r, ya - yb);
    };
    if (view.metric === 'co2') {
      band(min, view.good, IAQ.COLORS.good);
      band(view.good, view.mid, IAQ.COLORS.mid);
      band(view.mid, Math.min(max, view.maxAccurate), IAQ.COLORS.high);
      if (max > view.maxAccurate) band(view.maxAccurate, max, IAQ.COLORS.over);
    } else if ((view.metric === 'pm25' || view.metric === 'pm10') && max > view.pmMaxRange) {
      band(view.pmMaxRange, max, IAQ.COLORS.over);
    }
  }

  /* Combined chart: up to 8 hourly lines overlaid on 0..3600 s (0..60 min) */
  drawNightMulti(view) {
    if (!this._resize()) return;
    this.t0 = 0; this.t1 = 3600;
    const [min, max] = [view.yMin, view.yMax];
    this._nightFrame();
    const y = this._yScale(min, max);
    this._nightBands(view, min, max, y);
    this._yAxis(min, max, 'left', IAQ.COLORS.axis, view.unit);

    let any = false;
    let hasData = false;
    for (const ser of view.series) {
      if (ser.pts.length) hasData = true;
      if (ser.hidden || !ser.pts.length) continue;
      any = true;
      this._line(ser.pts, 'v', y, ser.color, 2);
    }
    if (!any) {
      const c = this.ctx;
      c.fillStyle = '#777';
      c.textAlign = 'center';
      c.font = '15px system-ui, sans-serif';
      c.fillText(hasData ? 'Đang ẩn tất cả các quãng (bấm "Hiện tất cả" để xem)'
        : 'Chưa có dữ liệu: kết nối ESP32 hoặc bật Giả lập rồi nhấn "Bắt đầu lab"', this.w / 2, this.h / 2);
    }
    if (view.hoverS != null && Number.isFinite(view.hoverS) && any) {
      const sRound = Math.min(3600, Math.max(0, Math.round(view.hoverS)));
      const mm = Math.floor(sRound / 60);
      const ss = String(sRound % 60).padStart(2, '0');
      const lines = [{ text: `Phút ${mm}:${ss}` }];
      for (const ser of view.series) {
        if (ser.hidden || !ser.pts.length) continue;
        const p = IAQ.Chart.nearest(ser.pts, view.hoverS);
        if (p && Math.abs(p.t - view.hoverS) <= 90) {
          lines.push({ text: `${ser.shortLabel}: ${view.fmt(p.v)} ${view.unit}`, color: ser.color });
        }
      }
      this._hover(view.hoverS, lines);
    }
  }

  /* Single 1-hour slice chart (0..3600 s) */
  drawNightSingle(view) {
    if (!this._resize()) return;
    this.t0 = 0; this.t1 = 3600;
    const [min, max] = [view.yMin, view.yMax];
    this._nightFrame();
    const y = this._yScale(min, max);
    this._nightBands(view, min, max, y);
    this._yAxis(min, max, 'left', view.color, view.unit);
    if (view.events && view.events.length) this._events(view.events, true);
    if (view.pts.length) {
      this._line(view.pts, 'v', y, view.color, 2);
    } else {
      const c = this.ctx;
      c.fillStyle = '#999';
      c.textAlign = 'center';
      c.font = '13px system-ui, sans-serif';
      c.fillText(view.emptyText || 'Chưa tới quãng này', this.w / 2, this.h / 2);
    }
    if (view.hoverS != null && Number.isFinite(view.hoverS) && view.pts.length) {
      const p = IAQ.Chart.nearest(view.pts, view.hoverS);
      if (p && Math.abs(p.t - view.hoverS) <= 90) {
        const sRound = Math.min(3600, Math.max(0, Math.round(p.t)));
        const mm = Math.floor(sRound / 60);
        const ss = String(sRound % 60).padStart(2, '0');
        this._hover(p.t, [
          { text: `Phút ${mm}:${ss}` },
          { text: `${view.shortLabel}: ${view.fmt(p.v)} ${view.unit}`, color: view.color },
        ]);
      }
    }
  }
};
