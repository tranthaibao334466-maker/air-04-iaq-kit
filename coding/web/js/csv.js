/*
 * csv.js - Export a session to CSV and read it back (view only).
 *
 * Format:
 *   # iaq-ws session            comment lines "# key=value"
 *   # lab=DOOR
 *   time_iso,t_s,ms,lab_ms,co2_ppm,temp_c,rh_pct,pm1_ugm3,pm25_ugm3,pm10_ugm3,pm_st,n03,n05,n10,n25,n50,n100,event
 *   2026-12-07T08:00:05.000Z,5.0,5000,-1,812,26.41,61.20,,,,,,,,,,,          <- CO2 row
 *   2026-12-07T08:00:06.000Z,6.0,6000,-1,,,,8,12,15,ok,1520,450,80,10,2,0,  <- PM row (5 s mean)
 *   2026-12-07T08:03:00.000Z,180.0,180000,0,,,,,,,,,,,,,,OPEN                <- event row
 *
 * PM columns: PMS7003 "atmospheric" values in ug/m3; n03..n100 = particles
 * per 0.1 L larger than 0.3/0.5/1.0/2.5/5.0/10 um. A PM row with pm_st
 * warmup/nodata has empty values.
 *
 * Also reads older files without PM columns and the old firmware CSV
 * "t_s,co2_ppm,temp_c,rh_pct".
 */
window.IAQ = window.IAQ || {};

IAQ.COUNT_COLS = ['n03', 'n05', 'n10', 'n25', 'n50', 'n100'];

IAQ.toCsv = function (session) {
  const clean = (v) => String(v == null ? '' : v).replace(/[\r\n]+/g, ' / ');
  const lines = ['# iaq-ws session'];
  for (const [k, v] of Object.entries(session.meta || {})) {
    if (v !== '' && v != null) lines.push(`# ${k}=${clean(v)}`);
  }
  lines.push(['time_iso', 't_s', 'ms', 'lab_ms', 'co2_ppm', 'temp_c', 'rh_pct',
    'pm1_ugm3', 'pm25_ugm3', 'pm10_ugm3', 'pm_st', ...IAQ.COUNT_COLS, 'event'].join(','));
  const rows = [
    ...session.samples.map((s) => ({ ...s, kind: 0 })),
    ...(session.pm || []).map((p) => ({ ...p, kind: 1 })),
    ...session.events.map((e) => ({ ...e, kind: 2 })),
  ].sort((a, b) => a.t - b.t || a.kind - b.kind);
  const f2 = (v) => (Number.isFinite(v) ? v.toFixed(2) : '');
  const num = (v) => (Number.isFinite(v) ? String(v) : '');
  const noPm = ['', '', '', '', ...IAQ.COUNT_COLS.map(() => '')];
  for (const r of rows) {
    const iso = r.wall ? new Date(r.wall).toISOString() : '';
    const base = [iso, r.t.toFixed(1), r.ms ?? '', r.labMs ?? -1];
    if (r.kind === 0) {
      lines.push([...base, r.co2, f2(r.temp), f2(r.rh), ...noPm, ''].join(','));
    } else if (r.kind === 1) {
      const c = Array.isArray(r.c) ? r.c : [];
      lines.push([...base, '', '', '', num(r.pm1), num(r.pm25), num(r.pm10), r.st || '',
        ...IAQ.COUNT_COLS.map((_, i) => num(c[i])), ''].join(','));
    } else {
      lines.push([...base, '', '', '', ...noPm, r.code].join(','));
    }
  }
  return '﻿' + lines.join('\r\n') + '\r\n';
};

IAQ.fromCsv = function (text) {
  const meta = {};
  const samples = [];
  const pm = [];
  const events = [];
  let cols = null;
  for (let raw of text.replace(/^﻿/, '').split(/\r?\n/)) {
    const line = raw.trim();
    if (!line) continue;
    if (line.startsWith('#')) {
      const m = /^#\s*([\w-]+)=(.*)$/.exec(line);
      if (m) meta[m[1]] = m[2];
      continue;
    }
    const f = line.split(',');
    if (!cols) {
      if (!f.includes('co2_ppm')) throw new Error('Không thấy cột co2_ppm: không phải file CSV của dashboard này');
      cols = Object.fromEntries(f.map((name, i) => [name.trim(), i]));
      continue;
    }
    const get = (name) => (cols[name] != null ? f[cols[name]] : undefined);
    const num = (name) => {
      const v = get(name);
      return v === undefined || v === '' ? null : Number(v);
    };
    const t = num('t_s');
    if (!Number.isFinite(t)) continue;
    const iso = get('time_iso');
    const wall = iso ? Date.parse(iso) : null;
    const ev = (get('event') || '').trim();
    const ms = num('ms');
    const labMs = num('lab_ms') ?? -1;
    const pmSt = (get('pm_st') || '').trim();
    if (ev) {
      events.push({ t, ms, labMs, code: ev, label: IAQ.markLabel(ev), wall });
    } else if (pmSt || Number.isFinite(num('pm25_ugm3'))) {
      const v = (name) => (Number.isFinite(num(name)) ? num(name) : null);
      const c = IAQ.COUNT_COLS.map(v);
      pm.push({
        t, ms, labMs, st: pmSt || 'ok', wall,
        pm1: v('pm1_ugm3'), pm25: v('pm25_ugm3'), pm10: v('pm10_ugm3'),
        c: c.every((x) => x == null) ? null : c,
      });
    } else {
      /* keep only complete rows: a hand-edited file may have blanks */
      const co2 = num('co2_ppm'), temp = num('temp_c'), rh = num('rh_pct');
      if ([co2, temp, rh].every(Number.isFinite)) samples.push({ t, ms, labMs, co2, temp, rh, wall });
    }
  }
  if (!cols) throw new Error('File rỗng hoặc thiếu dòng tiêu đề');
  return { meta, samples, pm, events };
};

IAQ.download = function (filename, text) {
  const blob = new Blob([text], { type: 'text/csv;charset=utf-8' });
  const a = document.createElement('a');
  a.href = URL.createObjectURL(blob);
  a.download = filename;
  document.body.appendChild(a);
  a.click();
  setTimeout(() => { URL.revokeObjectURL(a.href); a.remove(); }, 1000);
};
