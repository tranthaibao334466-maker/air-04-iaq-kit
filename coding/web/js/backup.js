/*
 * backup.js - Persistent settings (localStorage), Screen Wake Lock and
 * IndexedDB overnight backup/restore helpers.
 */
window.IAQ = window.IAQ || {};

(function (IAQ) {
  'use strict';

  const SETTINGS_KEY = 'iaq-ws-settings';
  const DEFAULTS = {
    baud: 115200, window: 900, showTemp: true, showRh: true,
    good: 800, mid: 1200, baseline: 420, simSpeed: 10, lab: 'DOOR',
    showPm1: false, showPm10: true,
    nightMetric: 'co2', nightSharedY: true,
  };

  const MAX_ACCURATE = 5000; /* SCD41 DS v1.1 Table 1 p3: accuracy spec 400-5000 ppm */
  const PM_STATE = {
    ok: 'đang đo',
    warmup: 'đang khởi động (30 s đầu)',
    nodata: 'không nhận được dữ liệu (kiểm tra dây TX, nguồn 5 V)',
    off: 'chưa bật trong firmware',
  };

  const NIGHT_SEGS = 8;
  const NIGHT_SEG_S = 3600;
  const NIGHT_METRICS = {
    co2:  { unit: 'ppm',   minSpan: 200, zeroFloor: false, fmt: (v) => String(Math.round(v)), src: 'samples', key: 'co2' },
    pm25: { unit: 'µg/m³', minSpan: 20,  zeroFloor: true,  fmt: (v) => String(Math.round(v)), src: 'pm',      key: 'pm25' },
    pm10: { unit: 'µg/m³', minSpan: 20,  zeroFloor: true,  fmt: (v) => String(Math.round(v)), src: 'pm',      key: 'pm10' },
    temp: { unit: '°C',    minSpan: 2,   zeroFloor: false, fmt: (v) => v.toFixed(1),          src: 'samples', key: 'temp' },
    rh:   { unit: '%RH',   minSpan: 6,   zeroFloor: false, fmt: (v) => v.toFixed(1),          src: 'samples', key: 'rh' },
  };

  function loadCfg() {
    try {
      return { ...DEFAULTS, ...JSON.parse(localStorage.getItem(SETTINGS_KEY) || '{}') };
    } catch (e) {
      return { ...DEFAULTS };
    }
  }

  function saveCfg(cfg) {
    try {
      localStorage.setItem(SETTINGS_KEY, JSON.stringify(cfg));
    } catch (e) { /* storage blocked: keep in memory */ }
  }

  IAQ.APP_CONST = {
    DEFAULTS,
    MAX_ACCURATE,
    PM_STATE,
    NIGHT_SEGS,
    NIGHT_SEG_S,
    NIGHT_METRICS,
    loadCfg,
    saveCfg,
  };

  IAQ.createBackup = function createBackup(ctx) {
    const { $, S, cfg } = ctx;

    function updateWakeUi(text) {
      const el = $('nightWakeState');
      if (el) el.textContent = text;
    }

    async function acquireWakeLock() {
      if (!('wakeLock' in navigator)) {
        updateWakeUi('Wake Lock: trình duyệt không hỗ trợ (nhớ tắt Sleep Windows)');
        return;
      }
      if (S.wakeLock || S.wakePending) return;
      S.wakePending = true;
      try {
        const sentinel = await navigator.wakeLock.request('screen');
        S.wakePending = false;
        /* If lab stopped while request() was pending, release immediately. */
        if (!S.labRunning || cfg.lab !== 'NIGHT') {
          try { await sentinel.release(); } catch (e) { /* ignore */ }
          return;
        }
        S.wakeLock = sentinel;
        updateWakeUi('Chống ngủ màn hình: đang bật');
        sentinel.addEventListener('release', () => {
          if (S.wakeLock === sentinel) S.wakeLock = null;
          if (S.labRunning && cfg.lab === 'NIGHT') {
            updateWakeUi('Chống ngủ màn hình: tạm tắt (chuyển tab)');
          } else {
            updateWakeUi('');
          }
        });
      } catch (e) {
        S.wakePending = false;
        updateWakeUi('Wake Lock không bật được (nhớ tắt Sleep Windows)');
      }
    }

    async function releaseWakeLock() {
      if (S.wakeLock) {
        const sentinel = S.wakeLock;
        S.wakeLock = null;
        try { await sentinel.release(); } catch (e) { /* ignore */ }
      }
      updateWakeUi('');
    }

    function openBackupDb() {
      return new Promise((resolve, reject) => {
        if (!window.indexedDB) return reject(new Error('no indexedDB'));
        const req = indexedDB.open('iaq-night-db', 1);
        req.onupgradeneeded = () => {
          if (!req.result.objectStoreNames.contains('backups')) {
            req.result.createObjectStore('backups');
          }
        };
        req.onsuccess = () => resolve(req.result);
        req.onerror = () => reject(req.error);
      });
    }

    async function save() {
      if (S.backupInFlight) return;
      if (!S.session || (!S.session.samples.length && !S.session.pm.length)) return;
      S.backupInFlight = true;
      S.lastBackupWall = Date.now();
      try {
        const db = await openBackupDb();
        await new Promise((resolve, reject) => {
          const tx = db.transaction('backups', 'readwrite');
          tx.objectStore('backups').put({ savedAt: S.lastBackupWall, session: S.session }, 'latest');
          tx.oncomplete = resolve;
          tx.onerror = () => reject(tx.error);
        });
        db.close();
        const d = new Date(S.lastBackupWall);
        const pad = (n) => String(n).padStart(2, '0');
        const el = $('nightBackupState');
        if (el) el.textContent = `Sao lưu: ${pad(d.getHours())}:${pad(d.getMinutes())}`;
        checkBanner();
      } catch (e) {
        const el = $('nightBackupState');
        if (el) el.textContent = 'Sao lưu trình duyệt không khả dụng';
      } finally {
        S.backupInFlight = false;
      }
    }

    async function load() {
      try {
        const db = await openBackupDb();
        const rec = await new Promise((resolve, reject) => {
          const tx = db.transaction('backups', 'readonly');
          const req = tx.objectStore('backups').get('latest');
          req.onsuccess = () => resolve(req.result || null);
          req.onerror = () => reject(req.error);
        });
        db.close();
        return rec;
      } catch (e) {
        return null;
      }
    }

    async function checkBanner() {
      const btn = $('btnRestoreBackup');
      if (!btn) return;
      const rec = await load();
      if (rec && rec.session && (rec.session.samples.length || rec.session.pm.length)) {
        const d = new Date(rec.savedAt);
        const pad = (n) => String(n).padStart(2, '0');
        btn.textContent = `Khôi phục bản sao lưu (${pad(d.getHours())}:${pad(d.getMinutes())}, ${rec.session.samples.length} mẫu)`;
        btn.hidden = false;
      } else {
        btn.hidden = true;
      }
    }

    async function restore() {
      if (S.link) { ctx.toast('Hãy ngắt kết nối trước khi khôi phục bản sao lưu', true); return; }
      const rec = await load();
      if (!rec || !rec.session) { ctx.toast('Không tìm thấy bản sao lưu', true); return; }
      if ((S.session.samples.length || S.session.pm.length) && !S.exported &&
          !confirm('Khôi phục bản sao lưu sẽ thay dữ liệu đang hiển thị. Tiếp tục?')) return;
      S.session = rec.session;
      S.lastMs = null;
      S.tOffset = 0;
      S.nightAutoDone = false;
      S.nightFrozen = true;
      S.readonly = false;
      S.exported = false;
      cfg.lab = 'NIGHT';
      ctx.saveCfg();
      $('prediction').value = (rec.session.meta && rec.session.meta.prediction) || '';
      const b = $('readonlyBanner');
      b.textContent = `Đang xem bản sao lưu (${rec.session.samples.length} mẫu CO₂, ${rec.session.pm.length} mẫu bụi — đã khóa để tránh ghi đè). Hãy bấm "Xuất CSV" để lưu file, hoặc "Xóa dữ liệu đang hiển thị" để bắt đầu phiên mới.`;
      b.hidden = false;
      S.dirty = true;
      ctx.renderLab();
      ctx.toast(`Đã khôi phục ${rec.session.samples.length} mẫu CO₂ và ${rec.session.pm.length} mẫu bụi.`);
    }

    return {
      updateWakeUi,
      acquireWakeLock,
      releaseWakeLock,
      save,
      load,
      checkBanner,
      restore,
    };
  };
})(window.IAQ);
