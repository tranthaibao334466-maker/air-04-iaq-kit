/*
 * app.js - Dashboard state, session clock, lab/CSV controls, main render loop
 * and event wiring.
 *
 * Delegates:
 *   backup.js     - settings persistence, Wake Lock, IndexedDB backup/restore
 *   night_view.js - overnight 8-hour charts and auto-completion flow
 *   link.js       - Serial/Sim connection, command/ACK protocol, device panel
 */
(function () {
  'use strict';
  const $ = (id) => document.getElementById(id);
  const { MAX_ACCURATE, PM_STATE, NIGHT_SEGS, NIGHT_SEG_S } = IAQ.APP_CONST;

  const cfg = IAQ.APP_CONST.loadCfg();
  const saveCfg = () => IAQ.APP_CONST.saveCfg(cfg);

  /* ---------------- state ---------------- */
  const S = {
    link: null,
    isSim: false,
    proto: false,         /* device speaks the "@{json}" protocol */
    legacySeen: false,
    status: null,
    nextId: 1,
    pending: new Map(),
    late: new Map(),      /* id -> command text, for acks that arrive after the timeout */
    labRunning: false,
    readonly: false,
    exported: true,
    tOffset: 0,
    lastMs: null,
    lastWall: 0,
    hoverT: null,
    nightHoverS: null,
    nightHidden: Array(NIGHT_SEGS).fill(false),
    nightAutoDone: false,
    nightFrozen: false,
    wakeLock: null,
    wakePending: false,
    backupInFlight: false,
    lastBackupWall: 0,
    dirty: true,
    session: null,
  };

  /* ---------------- session & time helpers ---------------- */
  function newSession() {
    S.session = { samples: [], pm: [], events: [], meta: { lab: cfg.lab, prediction: $('prediction').value, fw: '' } };
    S.nightFrozen = false;
    S.nightAutoDone = false;
    S.exported = true;
    S.dirty = true;
    const bk = $('nightBackupState');
    if (bk) bk.textContent = '';
  }

  /* latest time already on the session axis (samples or events) */
  function lastSessionT() {
    const ss = S.session.samples, ev = S.session.events;
    const a = ss.length ? ss[ss.length - 1].t : null;
    const b = ev.length ? ev[ev.length - 1].t : null;
    return a == null ? b : b == null ? a : Math.max(a, b);
  }

  /*
   * device ms -> continuous session seconds. The device clock restarts at
   * 0 on every reboot (also when opening the port resets the board), so:
   *  - first message after (re)connect: never go back before existing data
   *  - ms going backwards while connected: device rebooted, shift forward
   */
  function tFromMs(ms) {
    if (S.lastMs == null) {
      const ss = S.session.samples;
      /* gap is measured from the last sample, so add it to that sample's t */
      const lastT = ss.length ? ss[ss.length - 1].t : lastSessionT();
      if (lastT != null) {
        /* keep the real outage length (wall clock since the last sample),
         * so the chart breaks the line and analysis does not bridge it */
        const speed = S.isSim ? cfg.simSpeed : 1;
        const gap = S.lastWall ? (Date.now() - S.lastWall) / 1000 * speed : 1;
        const floor = Math.max(lastSessionT() + 1, lastT + gap);
        S.tOffset = Math.max(S.tOffset, floor - ms / 1000);
      }
    } else if (ms < S.lastMs - 2000) {
      S.tOffset += S.lastMs / 1000 + 5;
    }
    S.lastMs = ms;
    return S.tOffset + ms / 1000;
  }

  /* host-side estimate of "now" on the session time axis */
  function localNowT() {
    const ss = S.session.samples;
    if (!ss.length) return 0;
    const speed = S.isSim ? cfg.simSpeed : 1;
    return ss[ss.length - 1].t + (Date.now() - S.lastWall) / 1000 * speed;
  }

  /* ---------------- UI helpers ---------------- */
  let toastTimer = null;
  function toast(msg, isErr) {
    const el = $('toast');
    el.textContent = msg;
    el.className = 'toast' + (isErr ? ' err' : '');
    el.hidden = false;
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => { el.hidden = true; }, isErr ? 6000 : 3000);
  }

  const rawLines = [];
  function logRaw(line) {
    rawLines.push(line);
    if (rawLines.length > 300) rawLines.shift();
    const pre = $('rawLog');
    if (pre.closest('details').open) {
      pre.textContent = rawLines.join('\n');
      pre.scrollTop = pre.scrollHeight;
    }
  }

  /* ---------------- module instances ---------------- */
  const backup = IAQ.createBackup({ $, S, cfg, saveCfg, toast, renderLab });
  const nightView = IAQ.createNightView({ $, S, cfg, backup, updateLabButtons, exportCsv, toast });
  const linkMgr = IAQ.createLinkManager({
    $, S, cfg, saveCfg, toast, logRaw, newSession, tFromMs,
    updateLabButtons, renderLab, backup, nightView,
  });

  /* ---------------- labs ---------------- */
  const lab = () => IAQ.LABS[cfg.lab] || IAQ.LABS.DOOR;

  function renderLab() {
    const L = lab();
    const tabs = $('labTabs');
    tabs.innerHTML = '';
    const names = { DOOR: 'Lab 1: Cửa', YEAST: 'Lab 2: Men', DUST: 'Lab 3: Bụi phấn', FREE: 'Tự do', NIGHT: 'Kiểm thử 8h' };
    for (const id of IAQ.LAB_ORDER) {
      const b = document.createElement('button');
      b.textContent = names[id] || id;
      b.className = id === cfg.lab ? 'sel' : '';
      b.disabled = S.labRunning || S.readonly;
      b.onclick = () => { cfg.lab = id; saveCfg(); S.session.meta.lab = id; renderLab(); S.dirty = true; };
      tabs.appendChild(b);
    }
    $('labTitle').textContent = L.title;
    $('labIntro').textContent = L.intro;
    $('labQuestion').textContent = L.question;
    const ol = $('labSteps');
    ol.innerHTML = '';
    for (const s of L.steps) {
      const li = document.createElement('li');
      li.textContent = s;
      ol.appendChild(li);
    }
    const mb = $('markButtons');
    mb.innerHTML = '';
    for (const mk of L.marks) {
      const b = document.createElement('button');
      b.textContent = mk.label;
      b.dataset.code = mk.code;
      b.onclick = () => mark(mk.code);
      mb.appendChild(b);
    }
    const isNight = cfg.lab === 'NIGHT';
    $('stdChartsCo2').hidden = isNight;
    $('stdChartsPm').hidden = isNight;
    $('nightView').hidden = !isNight;
    if (isNight) backup.checkBanner();
    updateLabButtons();
  }

  function updateLabButtons() {
    const live = !!S.link && !S.readonly;
    $('btnLabStart').disabled = !live || S.labRunning;
    $('btnLabStop').disabled = !S.labRunning;
    document.querySelectorAll('#markButtons button').forEach((b) => { b.disabled = !live; });
    document.querySelectorAll('#labTabs button').forEach((b) => { b.disabled = S.labRunning || S.readonly; });
  }

  async function startLab() {
    const L = lab();
    if ((S.session.samples.length || S.session.pm.length) && !S.exported &&
        !confirm('Bắt đầu lab mới sẽ xóa dữ liệu đang hiển thị (chưa xuất CSV). Tiếp tục?')) return;
    $('readonlyBanner').hidden = true;
    newSession();
    S.session.meta.lab = L.id;
    S.session.meta.started = new Date().toISOString();
    S.labBusy = true;
    S.labStarting = true;
    S.nightAutoDone = false;
    S.nightFrozen = false;
    S.nightHidden = Array(NIGHT_SEGS).fill(false);
    try {
      if (S.proto) {
        if (L.mode) await linkMgr.command('MODE ' + L.mode);
        await linkMgr.command('LAB START ' + L.id);
      } else {
        S.session.events.push({ t: localNowT(), code: 'START', label: 'Bắt đầu', labMs: 0, wall: Date.now() });
      }
      S.labRunning = true;
      if (L.night) {
        backup.acquireWakeLock();
      }
      toast('Đã bắt đầu ' + L.title);
    } catch (e) {
      toast(e.message, true);
    }
    S.labBusy = false;
    S.labStarting = false;
    updateLabButtons();
    S.dirty = true;
  }

  async function stopLab() {
    S.labBusy = true;
    try {
      if (S.proto && S.link) await linkMgr.command('LAB STOP');
      else S.session.events.push({ t: localNowT(), code: 'STOP', label: 'Kết thúc', wall: Date.now() });
    } catch (e) {
      toast(e.message, true);
    }
    S.labRunning = false;
    S.labBusy = false;
    if (cfg.lab === 'NIGHT') {
      backup.releaseWakeLock();
      backup.save();
    }
    updateLabButtons();
    S.dirty = true;
    toast('Đã kết thúc lab. Nhớ xuất CSV để lưu dữ liệu.');
  }

  async function mark(code) {
    if (!S.link) return;
    if (!S.labRunning) toast('Lưu ý: chưa bấm "Bắt đầu lab", mốc vẫn được ghi.');
    try {
      if (S.proto) {
        await linkMgr.command('MARK ' + code);
      } else {
        S.session.events.push({ t: localNowT(), code, label: IAQ.markLabel(code), wall: Date.now() });
        S.dirty = true;
      }
    } catch (e) {
      toast(e.message, true);
    }
  }

  /* ---------------- data panel ---------------- */
  function exportCsv() {
    const s = S.session;
    if (!s.samples.length && !s.pm.length && !s.events.length) { toast('Chưa có dữ liệu để xuất', true); return; }
    s.meta.prediction = $('prediction').value;
    s.meta.thresholds = `${cfg.good}/${cfg.mid}`;
    s.meta.baseline = cfg.baseline;
    if (S.isSim) s.meta.source = 'simulator (so lieu gia dinh)';
    const d = new Date();
    const pad = (n) => String(n).padStart(2, '0');
    const name = `iaq-${(s.meta.lab || 'lab').toLowerCase()}-${d.getFullYear()}${pad(d.getMonth() + 1)}${pad(d.getDate())}-${pad(d.getHours())}${pad(d.getMinutes())}.csv`;
    IAQ.download(name, IAQ.toCsv(s));
    S.exported = true;
    toast('Đã xuất ' + name);
  }

  function importCsv(file) {
    if (S.link) { toast('Hãy ngắt kết nối trước khi mở file CSV', true); return; }
    if ((S.session.samples.length || S.session.pm.length) && !S.exported &&
        !confirm('Mở file sẽ thay dữ liệu đang hiển thị (chưa xuất CSV). Tiếp tục?')) return;
    const reader = new FileReader();
    reader.onload = () => {
      try {
        const r = IAQ.fromCsv(String(reader.result));
        if (!r.samples.length && !r.pm.length) throw new Error('File không có mẫu đo nào');
        S.session = { samples: r.samples, pm: r.pm, events: r.events, meta: r.meta };
        S.nightFrozen = false;
        if (r.meta.lab && IAQ.LABS[r.meta.lab]) cfg.lab = r.meta.lab;
        $('prediction').value = r.meta.prediction || '';
        S.readonly = true;
        S.exported = true;
        const b = $('readonlyBanner');
        b.textContent = `Đang xem file "${file.name}" (chỉ xem, ${r.samples.length} mẫu CO₂, ${r.pm.length} mẫu bụi, ${r.events.length} mốc). Nhấn "Xóa dữ liệu đang hiển thị" để quay lại đo trực tiếp.`;
        b.hidden = false;
        $('window').value = '0';
        cfg.window = 0;
        renderLab();
        S.dirty = true;
      } catch (e) {
        toast('Không đọc được file: ' + e.message, true);
      }
    };
    reader.readAsText(file, 'utf-8');
  }

  function clearData() {
    if ((S.session.samples.length || S.session.pm.length) && !S.exported && !confirm('Xóa dữ liệu chưa xuất CSV?')) return;
    S.readonly = false;
    $('readonlyBanner').hidden = true;
    newSession();
    renderLab();
  }

  /* ---------------- standard charts & readouts ---------------- */
  const chartCo2 = new IAQ.Chart($('chartCo2'));
  const chartEnv = new IAQ.Chart($('chartEnv'));
  const chartPm = new IAQ.Chart($('chartPm'));

  function viewRange() {
    const ss = S.session.samples;
    const pm = S.session.pm;
    const ev = S.session.events;
    const start = ev.find((e) => e.code === 'START');
    const first = Math.min(ss.length ? ss[0].t : Infinity, pm.length ? pm[0].t : Infinity);
    const lastS = Math.max(ss.length ? ss[ss.length - 1].t : 0, pm.length ? pm[pm.length - 1].t : 0);
    const last = Math.max(lastS, ev.length ? ev[ev.length - 1].t : 0);
    const xBase = start ? start.t : Number.isFinite(first) ? first : 0;
    const w = Number(cfg.window);
    let t0, t1;
    if (!Number.isFinite(first)) {
      t0 = 0;
      t1 = w > 0 ? w : 60;
    } else if (w > 0) {
      t0 = Math.max(first, last - w);
      t1 = t0 + w;
    } else {
      t0 = first;
      t1 = Math.max(last, first + 60);
    }
    return { t0, t1, xBase };
  }

  function renderCounts(p) {
    const tb = $('countTable');
    if (!p || !Array.isArray(p.c)) {
      tb.innerHTML = '<tr><td>Chưa có số liệu</td></tr>';
      return;
    }
    const sizes = ['> 0,3 µm', '> 0,5 µm', '> 1,0 µm', '> 2,5 µm', '> 5,0 µm', '> 10 µm'];
    tb.className = 'status counts';
    tb.innerHTML = '<tr>' + sizes.map((x) => `<td>${x}</td>`).join('') + '</tr>' +
      '<tr>' + p.c.map((v) => `<td><b>${Number(v)}</b></td>`).join('') + '</tr>';
  }

  function render() {
    const s = S.session;
    const ss = s.samples;
    const last = ss[ss.length - 1];
    const L = lab();

    /* readouts */
    if (last) {
      $('vCo2').textContent = last.co2;
      $('vTemp').textContent = Number.isFinite(last.temp) ? last.temp.toFixed(1) : '--.-';
      $('vRh').textContent = Number.isFinite(last.rh) ? last.rh.toFixed(1) : '--.-';
      const lv = $('vLevel');
      /* same rule as the OLED (ui.c co2_level: <= GOOD_MAX, <= MID_MAX) */
      const cls = last.co2 <= cfg.good ? 'good' : last.co2 <= cfg.mid ? 'mid' : 'high';
      lv.className = 'level ' + cls;
      lv.textContent = { good: 'Thấp', mid: 'Trung bình', high: 'Cao' }[cls] +
        (last.co2 > MAX_ACCURATE ? ' (ngoài dải chính xác)' : '');
    } else {
      $('vCo2').textContent = '----';
      $('vTemp').textContent = '--.-';
      $('vRh').textContent = '--.-';
      $('vLevel').innerHTML = '&nbsp;';
    }

    /* PM readouts: last 5 s window */
    const lastPm = s.pm[s.pm.length - 1];
    const fmtPm = (v) => (Number.isFinite(v) ? String(v) : '--');
    const pmOk = lastPm && lastPm.st === 'ok' && Number.isFinite(lastPm.pm25);
    $('vPm25').textContent = pmOk ? fmtPm(lastPm.pm25) : '--';
    $('vPm1').textContent = pmOk ? fmtPm(lastPm.pm1) : '--';
    $('vPm10').textContent = pmOk ? fmtPm(lastPm.pm10) : '--';
    $('vPmState').textContent = !lastPm ? 'chưa có dữ liệu bụi'
      : pmOk ? (lastPm.pm25 > IAQ.PM_MAX_RANGE ? 'ngoài dải hiệu dụng 0–500' : 'đang đo')
        : (PM_STATE[lastPm.st] || lastPm.st);
    renderCounts(pmOk ? lastPm : null);

    const range = viewRange();
    const analysis = L.analyze(ss, s.events, { baseline: Number(cfg.baseline), maxAccurate: MAX_ACCURATE }, s.pm);
    if (cfg.lab === 'NIGHT') {
      nightView.render();
    } else {
      const view = {
        ...range,
        samples: ss,
        events: s.events,
        overlays: analysis.overlays,
        good: Number(cfg.good),
        mid: Number(cfg.mid),
        maxAccurate: MAX_ACCURATE,
        showTemp: cfg.showTemp,
        showRh: cfg.showRh,
        hoverT: S.hoverT,
      };
      chartCo2.drawCo2(view);
      const envCanvas = $('chartEnv');
      envCanvas.hidden = !(cfg.showTemp || cfg.showRh);
      if (!envCanvas.hidden) chartEnv.drawEnv(view);
      chartPm.drawPm({
        ...view,
        pm: s.pm,
        pmOverlays: analysis.pmOverlays,
        showPm1: cfg.showPm1,
        showPm10: cfg.showPm10,
        pmMaxRange: IAQ.PM_MAX_RANGE,
        pmEmptyText: lastPm && lastPm.st !== 'ok' ? 'Cảm biến bụi: ' + (PM_STATE[lastPm.st] || lastPm.st) : 'Chưa có dữ liệu bụi',
      });
    }

    /* results */
    const res = $('results');
    if (analysis.results.length) {
      res.innerHTML = '<div class="res-grid">' + analysis.results.map((r) =>
        `<div class="res"><div class="k">${r.label}</div><div class="v">${r.value}</div></div>`).join('') + '</div>';
    } else {
      res.innerHTML = '<span class="small">Kết quả sẽ hiện ở đây khi có đủ dữ liệu và các mốc sự kiện.</span>';
    }
    $('warnings').innerHTML = analysis.warnings.map((w) => `<li>${w}</li>`).join('');
    $('dataInfo').textContent = `${ss.length} mẫu CO₂, ${s.pm.length} mẫu bụi, ${s.events.length} mốc` + (S.exported ? '' : ' (chưa xuất)');
  }

  function tick() {
    /* update-age, lab clock: once per second */
    const ss = S.session.samples;
    const age = $('vAge');
    if (S.readonly) {
      age.textContent = 'file CSV';
      age.className = 'age';
    } else if (ss.length && S.link) {
      const sec = Math.round((Date.now() - S.lastWall) / 1000);
      const period = S.status ? S.status.period_s : 5;
      const speed = S.isSim ? cfg.simSpeed : 1;
      age.textContent = sec + ' s trước';
      age.className = 'age' + (sec * speed > period * 3 + 5 ? ' stale' : '');
    } else {
      age.textContent = 'chưa có';
      age.className = 'age';
    }
    const pmAge = $('vPmAge');
    if (S.readonly) {
      pmAge.textContent = 'file CSV';
      pmAge.className = 'age';
    } else if (S.session.pm.length && S.link) {
      const sec = Math.round((Date.now() - S.lastPmWall) / 1000);
      const speed = S.isSim ? cfg.simSpeed : 1;
      pmAge.textContent = sec + ' s trước';
      pmAge.className = 'age' + (sec * speed > 20 ? ' stale' : '');
    } else {
      pmAge.textContent = 'chưa có';
      pmAge.className = 'age';
    }
    if (S.labRunning && cfg.lab === 'NIGHT' && Date.now() - S.lastBackupWall >= 60000) {
      /* periodic backup every 60 s even if START event was dropped */
      backup.save();
    }
    const evs = S.session.events;
    const iStart = evs.findIndex((e) => e.code === 'START');
    const start = iStart >= 0 ? evs[iStart] : null;
    if (start && (S.labRunning || S.readonly)) {
      const stop = evs.slice(iStart + 1).find((e) => e.code === 'STOP');
      const end = S.readonly ? (stop ? stop.t : ss.length ? ss[ss.length - 1].t : start.t) : localNowT();
      const elapsed = Math.max(0, end - start.t);
      $('labClock').textContent = IAQ.fmtTime(elapsed);
      if (S.labRunning && cfg.lab === 'NIGHT' && !S.proto && elapsed >= NIGHT_SEGS * NIGHT_SEG_S) {
        /* fallback auto-stop in legacy CSV mode (firmware with proto stops itself) */
        S.session.events.push({ t: end, code: 'STOP', label: 'Kết thúc', wall: Date.now() });
        nightView.handleComplete();
      }
    } else if (!S.labRunning) {
      $('labClock').textContent = start ? $('labClock').textContent : '--:--';
    }
  }

  function loop() {
    requestAnimationFrame(loop);   /* schedule first: an exception must not stop redraws */
    if (S.dirty) {
      S.dirty = false;
      try { render(); } catch (e) { console.error('render failed', e); }
    }
  }

  /* ---------------- wiring ---------------- */
  function init() {
    if (!IAQ.serialSupported()) {
      $('noSerial').hidden = false;
      $('btnConnect').disabled = true;
    }
    $('baud').value = String(cfg.baud);
    $('window').value = String(cfg.window);
    $('showTemp').checked = cfg.showTemp;
    $('showRh').checked = cfg.showRh;
    $('showPm1').checked = cfg.showPm1;
    $('showPm10').checked = cfg.showPm10;
    $('setGood').value = cfg.good;
    $('setMid').value = cfg.mid;
    $('setBaseline').value = cfg.baseline;
    $('setSimSpeed').value = String(cfg.simSpeed);
    $('nightMetric').value = cfg.nightMetric;
    $('nightSharedY').checked = cfg.nightSharedY;

    nightView.initDom();
    newSession();

    $('btnConnect').onclick = () => linkMgr.connect(false);
    $('btnSim').onclick = () => linkMgr.connect(true);
    $('btnDisconnect').onclick = linkMgr.disconnect;
    $('baud').onchange = (e) => { cfg.baud = Number(e.target.value); saveCfg(); };
    $('btnLabStart').onclick = startLab;
    $('btnLabStop').onclick = stopLab;
    $('prediction').oninput = (e) => { S.session.meta.prediction = e.target.value; };
    $('btnModeFast').onclick = () => linkMgr.setMode('FAST');
    $('btnModeLp').onclick = () => linkMgr.setMode('LP');
    $('btnStatus').onclick = () => linkMgr.command('STATUS').catch((e) => toast(e.message, true));
    $('btnResetSensors').onclick = linkMgr.resetSensors;
    $('btnFrc').onclick = linkMgr.runFrc;
    $('btnRestoreBackup').onclick = backup.restore;
    $('btnExport').onclick = exportCsv;
    $('fileCsv').onchange = (e) => { if (e.target.files[0]) importCsv(e.target.files[0]); e.target.value = ''; };
    $('btnClear').onclick = clearData;

    const bindCfg = (id, key, conv) => {
      $(id).onchange = (e) => {
        cfg[key] = conv(e.target);
        saveCfg();
        S.dirty = true;
        if (key === 'simSpeed' && S.link && S.isSim) { S.link.speed = cfg.simSpeed; linkMgr.setConnState(); }
      };
    };
    bindCfg('window', 'window', (el) => Number(el.value));
    bindCfg('showTemp', 'showTemp', (el) => el.checked);
    bindCfg('showRh', 'showRh', (el) => el.checked);
    bindCfg('showPm1', 'showPm1', (el) => el.checked);
    bindCfg('showPm10', 'showPm10', (el) => el.checked);
    bindCfg('setGood', 'good', (el) => Number(el.value));
    bindCfg('setMid', 'mid', (el) => Number(el.value));
    bindCfg('setBaseline', 'baseline', (el) => Number(el.value));
    bindCfg('setSimSpeed', 'simSpeed', (el) => Number(el.value));
    bindCfg('nightMetric', 'nightMetric', (el) => el.value);
    bindCfg('nightSharedY', 'nightSharedY', (el) => el.checked);

    document.addEventListener('visibilitychange', () => {
      if (document.visibilityState === 'visible' && S.labRunning && cfg.lab === 'NIGHT') {
        backup.acquireWakeLock();
      }
    });

    for (const [canvas, chart] of [[$('chartCo2'), chartCo2], [$('chartEnv'), chartEnv], [$('chartPm'), chartPm]]) {
      canvas.addEventListener('mousemove', (e) => {
        const r = canvas.getBoundingClientRect();
        S.hoverT = chart.tOf(e.clientX - r.left);
        S.dirty = true;
      });
      canvas.addEventListener('mouseleave', () => { S.hoverT = null; S.dirty = true; });
    }
    $('rawLog').closest('details').addEventListener('toggle', () => {
      $('rawLog').textContent = rawLines.join('\n');
    });
    window.addEventListener('resize', () => { S.dirty = true; });
    window.addEventListener('beforeunload', (e) => {
      if ((S.session.samples.length || S.session.pm.length) && !S.exported) { e.preventDefault(); e.returnValue = ''; }
    });

    renderLab();
    linkMgr.setConnState();
    setInterval(tick, 1000);
    requestAnimationFrame(loop);

    /* for debugging in the console */
    window.IAQ.state = S;
  }

  init();
})();
