/*
 * night_view.js - Overnight 8-hour dashboard view (combined 8-segment chart,
 * 8 hourly cards, shared/individual Y scaling and auto-completion flow).
 */
window.IAQ = window.IAQ || {};

(function (IAQ) {
  'use strict';

  IAQ.createNightView = function createNightView(ctx) {
    const { $, S, cfg, backup } = ctx;
    const { MAX_ACCURATE, NIGHT_SEGS, NIGHT_SEG_S, NIGHT_METRICS } = IAQ.APP_CONST;

    const chartNightAll = new IAQ.Chart($('chartNightAll'));
    chartNightAll.pad.r = 18;
    const nightCharts = [];
    const nightLegendBtns = [];
    let nightLegendAllBtn = null;

    function initDom() {
      const leg = $('nightLegend');
      leg.innerHTML = '';
      for (let k = 0; k < NIGHT_SEGS; k++) {
        const b = document.createElement('button');
        b.innerHTML = `<i class="night-dot" style="background:${IAQ.NIGHT_COLORS[k]}"></i>Giờ ${k + 1}`;
        b.onclick = () => { S.nightHidden[k] = !S.nightHidden[k]; S.dirty = true; };
        leg.appendChild(b);
        nightLegendBtns.push(b);
      }
      nightLegendAllBtn = document.createElement('button');
      nightLegendAllBtn.textContent = 'Ẩn hết';
      nightLegendAllBtn.onclick = () => {
        const hide = !S.nightHidden.some(Boolean);
        S.nightHidden = Array(NIGHT_SEGS).fill(hide);
        S.dirty = true;
      };
      leg.appendChild(nightLegendAllBtn);

      const grid = $('nightGrid');
      grid.innerHTML = '';
      for (let k = 0; k < NIGHT_SEGS; k++) {
        const card = document.createElement('div');
        card.className = 'card night-cell';
        card.innerHTML =
          `<div class="night-cell-head">` +
            `<span class="night-cell-title"><i class="night-dot" style="background:${IAQ.NIGHT_COLORS[k]}"></i><span id="nightTitle${k}">Giờ ${k + 1}</span></span>` +
            `<span class="night-cell-stats" id="nightStats${k}">--</span>` +
          `</div>` +
          `<canvas id="chartNight${k}" class="chart-night-cell"></canvas>`;
        grid.appendChild(card);
        const canvas = $('chartNight' + k);
        const ch = new IAQ.Chart(canvas);
        ch.pad.r = 18;
        nightCharts.push(ch);
        canvas.addEventListener('mousemove', (e) => {
          const r = canvas.getBoundingClientRect();
          const t = ch.tOf(e.clientX - r.left);
          if (!Number.isFinite(t)) return;
          S.nightHoverS = Math.min(NIGHT_SEG_S, Math.max(0, t));
          S.dirty = true;
        });
        canvas.addEventListener('mouseleave', () => { S.nightHoverS = null; S.dirty = true; });
      }
      const allCanvas = $('chartNightAll');
      allCanvas.addEventListener('mousemove', (e) => {
        const r = allCanvas.getBoundingClientRect();
        const t = chartNightAll.tOf(e.clientX - r.left);
        if (!Number.isFinite(t)) return;
        S.nightHoverS = Math.min(NIGHT_SEG_S, Math.max(0, t));
        S.dirty = true;
      });
      allCanvas.addEventListener('mouseleave', () => { S.nightHoverS = null; S.dirty = true; });
    }

    function nightYBounds(pts, meta) {
      let lo = Infinity, hi = -Infinity;
      for (const p of pts) { if (p.v < lo) lo = p.v; if (p.v > hi) hi = p.v; }
      if (!Number.isFinite(lo)) {
        if (meta.zeroFloor) return [0, 50];
        if (meta.key === 'co2') return [400, 1000];
        return [0, meta.minSpan];
      }
      if (meta.zeroFloor) {
        return [0, Math.ceil(Math.max(meta.minSpan, hi * 1.15) / 10) * 10];
      }
      if (meta.key === 'co2') {
        const span = Math.max(meta.minSpan, hi - lo);
        return [Math.max(0, Math.floor((lo - span * 0.1) / 50) * 50), Math.ceil((hi + span * 0.15) / 50) * 50];
      }
      const mid = (lo + hi) / 2;
      const half = Math.max(meta.minSpan, hi - lo) / 2 * 1.2;
      return [mid - half, mid + half];
    }

    function fmtClockHHMM(ms) {
      const d = new Date(ms);
      return String(d.getHours()).padStart(2, '0') + ':' + String(d.getMinutes()).padStart(2, '0');
    }

    function render() {
      const s = S.session;
      const metricKey = NIGHT_METRICS[cfg.nightMetric] ? cfg.nightMetric : 'co2';
      const meta = NIGHT_METRICS[metricKey];
      const startEv = s.events.find((e) => e.code === 'START');
      const firstS = s.samples.length ? s.samples[0] : null;
      const firstPm = s.pm.length ? s.pm[0] : null;
      let t0 = 0, wall0 = null;
      if (startEv) {
        t0 = startEv.t;
        wall0 = startEv.wall || null;
      } else if (firstS && firstPm) {
        const src = firstS.t <= firstPm.t ? firstS : firstPm;
        t0 = src.t;
        wall0 = src.wall || null;
      } else if (firstS) {
        t0 = firstS.t;
        wall0 = firstS.wall || null;
      } else if (firstPm) {
        t0 = firstPm.t;
        wall0 = firstPm.wall || null;
      }
      const srcArr = meta.src === 'pm' ? s.pm : s.samples;

      const slices = Array.from({ length: NIGHT_SEGS }, (_, k) => ({
        idx: k,
        shortLabel: `Giờ ${k + 1}`,
        color: IAQ.NIGHT_COLORS[k],
        hidden: !!S.nightHidden[k],
        pts: [],
        events: [],
      }));

      const maxSpan = NIGHT_SEGS * NIGHT_SEG_S;
      for (const row of srcArr) {
        const v = row[meta.key];
        if (!Number.isFinite(v)) continue;
        const dt = row.t - t0;
        if (dt < 0 || dt > maxSpan) continue;
        const k = Math.min(NIGHT_SEGS - 1, Math.floor(dt / NIGHT_SEG_S));
        slices[k].pts.push({ t: dt - k * NIGHT_SEG_S, v });
      }
      for (const e of s.events) {
        if (e.code === 'START' || e.code === 'STOP' || e.code === 'HOUR_RESET') continue;
        const dt = e.t - t0;
        if (dt < 0 || dt > maxSpan) continue;
        const k = Math.min(NIGHT_SEGS - 1, Math.floor(dt / NIGHT_SEG_S));
        slices[k].events.push({ ...e, t: dt - k * NIGHT_SEG_S });
      }

      /* Update existing legend buttons without rebuilding DOM */
      for (let k = 0; k < NIGHT_SEGS; k++) {
        if (nightLegendBtns[k]) nightLegendBtns[k].classList.toggle('muted', !!S.nightHidden[k]);
      }
      if (nightLegendAllBtn) {
        nightLegendAllBtn.textContent = S.nightHidden.some(Boolean) ? 'Hiện tất cả' : 'Ẩn hết';
      }

      /* Global Y bounds for combined chart (and shared-Y individual charts) */
      const visiblePts = [];
      const allPts = [];
      for (const sl of slices) {
        for (const p of sl.pts) {
          allPts.push(p);
          if (!sl.hidden) visiblePts.push(p);
        }
      }
      const [multiMin, multiMax] = nightYBounds(visiblePts.length ? visiblePts : allPts, meta);
      const [sharedMin, sharedMax] = nightYBounds(allPts, meta);

      chartNightAll.drawNightMulti({
        series: slices,
        metric: metricKey,
        unit: meta.unit,
        fmt: meta.fmt,
        yMin: multiMin,
        yMax: multiMax,
        good: Number(cfg.good),
        mid: Number(cfg.mid),
        maxAccurate: MAX_ACCURATE,
        pmMaxRange: IAQ.PM_MAX_RANGE,
        hoverS: S.nightHoverS,
      });

      /* Progress text */
      const activeCount = slices.filter((sl) => sl.pts.length > 0).length;
      $('nightProgress').textContent = activeCount ? `Đã có dữ liệu ${activeCount}/${NIGHT_SEGS} quãng` : 'Chưa có dữ liệu 8h';

      /* 8 individual charts */
      for (let k = 0; k < NIGHT_SEGS; k++) {
        const sl = slices[k];
        const titleEl = $('nightTitle' + k);
        const statsEl = $('nightStats' + k);
        if (wall0) {
          const a = fmtClockHHMM(wall0 + k * NIGHT_SEG_S * 1000);
          const b = fmtClockHHMM(wall0 + (k + 1) * NIGHT_SEG_S * 1000);
          titleEl.textContent = `Giờ ${k + 1} (${a}–${b})`;
        } else {
          titleEl.textContent = `Giờ ${k + 1} (${k}h–${k + 1}h)`;
        }
        if (sl.pts.length) {
          let lo = Infinity, hi = -Infinity, sum = 0;
          for (const p of sl.pts) { if (p.v < lo) lo = p.v; if (p.v > hi) hi = p.v; sum += p.v; }
          const mean = sum / sl.pts.length;
          statsEl.textContent = `min ${meta.fmt(lo)} · TB ${meta.fmt(mean)} · max ${meta.fmt(hi)} ${meta.unit}`;
        } else {
          statsEl.textContent = '--';
        }
        const [yMin, yMax] = cfg.nightSharedY ? [sharedMin, sharedMax] : nightYBounds(sl.pts, meta);
        nightCharts[k].drawNightSingle({
          pts: sl.pts,
          events: sl.events,
          color: sl.color,
          shortLabel: sl.shortLabel,
          metric: metricKey,
          unit: meta.unit,
          fmt: meta.fmt,
          yMin,
          yMax,
          good: Number(cfg.good),
          mid: Number(cfg.mid),
          maxAccurate: MAX_ACCURATE,
          pmMaxRange: IAQ.PM_MAX_RANGE,
          hoverS: S.nightHoverS,
        });
      }
    }

    function handleComplete() {
      if (S.nightAutoDone) return;
      S.nightAutoDone = true;
      S.nightFrozen = true;
      S.labRunning = false;
      backup.releaseWakeLock();
      const s = S.session;
      s.meta.prediction = $('prediction').value;
      s.meta.thresholds = `${cfg.good}/${cfg.mid}`;
      s.meta.baseline = cfg.baseline;
      if (S.isSim) s.meta.source = 'simulator (so lieu gia dinh)';
      backup.save();
      $('labClock').textContent = IAQ.fmtTime(NIGHT_SEGS * NIGHT_SEG_S);
      const b = $('readonlyBanner');
      b.textContent = `Hoàn thành đo qua đêm 8 giờ (${s.samples.length} mẫu CO₂, ${s.pm.length} mẫu bụi — dữ liệu đã khóa và sao lưu). Nếu trình duyệt chặn tự động tải file, hãy bấm "Xuất CSV" bên dưới.`;
      b.hidden = false;
      ctx.updateLabButtons();
      S.dirty = true;
      if (s.samples.length || s.pm.length) {
        ctx.exportCsv();
        ctx.toast('Hoàn thành đo qua đêm 8 giờ! File CSV đã tự động tải xuống (hoặc bấm "Xuất CSV" nếu bị trình duyệt chặn).');
      } else {
        ctx.toast('Đã kết thúc phiên 8 giờ.');
      }
    }

    return {
      initDom,
      render,
      handleComplete,
    };
  };
})(window.IAQ);
