/*
 * labs.js - Lab definitions: guide steps, event buttons, analysis.
 *
 * To add a lab: add an entry to IAQ.LABS with a firmware lab id (the
 * firmware accepts DOOR | YEAST | DUST | FREE; a new id also needs a line in
 * handle_command() in coding/src/main.c) and add its id to IAQ.LAB_ORDER.
 *
 * analyze(samples, events, cfg, pm) returns
 *   { results, overlays (CO2 chart), pmOverlays (PM chart), warnings }.
 * pm = [{t, pm1, pm25, pm10, st, c}] (5 s means, null values while warming up).
 *
 * Analysis numbers are computed from the measured data only. Thresholds and
 * the outdoor baseline are teaching defaults [Giả định], editable in Settings.
 */
window.IAQ = window.IAQ || {};

/* Least-squares line through points [{t, v}] -> {a, b, r2, n} (v = a + b t). */
IAQ.linreg = function (pts) {
  const n = pts.length;
  if (n < 3) return null;
  let st = 0, sv = 0;
  for (const p of pts) { st += p.t; sv += p.v; }
  const mt = st / n, mv = sv / n;
  let stt = 0, stv = 0, svv = 0;
  for (const p of pts) {
    stt += (p.t - mt) ** 2;
    stv += (p.t - mt) * (p.v - mv);
    svv += (p.v - mv) ** 2;
  }
  if (stt === 0) return null;
  const b = stv / stt;
  const a = mv - b * mt;
  const r2 = svv === 0 ? 1 : (stv * stv) / (stt * svv);
  return { a, b, r2, n };
};

/* Sensor response time tau63 = 60 s (SCD41 DS v1.1 Table 1 p3): skip the
 * first part of each segment, where the reading still lags the air. */
IAQ.SETTLE_S = 60;

IAQ.segment = function (samples, tStart, tEnd) {
  return samples.filter((s) => s.t >= tStart && s.t <= tEnd).map((s) => ({ t: s.t, v: s.co2 }));
};

/* min/max without spread (spread overflows the call stack on ~100k items) */
IAQ.minMax = function (arr, key) {
  let lo = Infinity, hi = -Infinity;
  for (const x of arr) { const v = x[key]; if (v < lo) lo = v; if (v > hi) hi = v; }
  return [lo, hi];
};

IAQ.fmtRate = function (ppmPerS) {
  const v = ppmPerS * 60;
  return (v >= 0 ? '+' : '') + v.toFixed(1) + ' ppm/phút';
};

IAQ.LAB_ORDER = ['DOOR', 'YEAST', 'DUST', 'FREE', 'NIGHT'];

/* PMS7003 effective range for PM2.5: 0-500 ug/m3 (DS V2.5, Technical Index). */
IAQ.PM_MAX_RANGE = 500;

/* PM points with a value, between tStart and tEnd. */
IAQ.pmSegment = function (pm, key, tStart, tEnd) {
  return (pm || []).filter((p) => p.t >= tStart && p.t <= tEnd && Number.isFinite(p[key]))
    .map((p) => ({ t: p.t, v: p[key] }));
};

IAQ.mean = function (pts) {
  if (!pts.length) return null;
  let s = 0;
  for (const p of pts) s += p.v;
  return s / pts.length;
};

IAQ.LABS = {
  FREE: {
    id: 'FREE',
    title: 'Đo tự do',
    tag: 'FREE',
    mode: 'FAST',
    intro: 'Quan sát không khí trong phòng. Đánh dấu khi có điều gì thay đổi (người vào, người ra, bật quạt...).',
    question: 'Bạn nghĩ điều gì làm CO₂ trong phòng thay đổi nhiều nhất?',
    steps: [
      'Đặt thiết bị ở giữa phòng, cách người ít nhất 1 m, không thở trực tiếp vào cảm biến.',
      'Ghi dự đoán vào ô bên dưới rồi nhấn "Bắt đầu lab".',
      'Mỗi khi có thay đổi, nhấn nút đánh dấu tương ứng.',
      'Kết thúc lab, xuất CSV và thảo luận: thay đổi nào thấy rõ nhất trên đồ thị?',
    ],
    marks: [
      { code: 'IN', label: 'Có người vào' },
      { code: 'OUT', label: 'Có người ra' },
      { code: 'NOTE', label: 'Ghi chú' },
    ],
    analyze(samples, events, cfg, pm) {
      const out = { results: [], overlays: [], warnings: [] };
      if (samples.length >= 2) {
        const [lo, hi] = IAQ.minMax(samples, 'co2');
        out.results.push(
          { label: 'CO₂ thấp nhất', value: lo + ' ppm' },
          { label: 'CO₂ cao nhất', value: hi + ' ppm' },
          { label: 'Số mẫu đo', value: String(samples.length) },
        );
      }
      const pmv = (pm || []).filter((p) => Number.isFinite(p.pm25));
      if (pmv.length >= 2) {
        const [lo, hi] = IAQ.minMax(pmv, 'pm25');
        out.results.push(
          { label: 'PM2.5 thấp nhất', value: lo + ' µg/m³' },
          { label: 'PM2.5 cao nhất', value: hi + ' µg/m³' },
        );
      }
      return out;
    },
  },

  DOOR: {
    id: 'DOOR',
    title: 'Lab 1: Mở cửa, CO₂ giảm nhanh cỡ nào?',
    tag: 'L1',
    mode: 'FAST',
    intro: 'Cả lớp thở ra CO₂. Khi đóng kín cửa, CO₂ tích tụ. Khi mở cửa, không khí ngoài trời vào. CO₂ sẽ giảm nhanh đến mức nào?',
    question: 'Sau khi mở cửa, bao nhiêu phút thì CO₂ giảm được một nửa khoảng cách về mức ngoài trời? Vì sao?',
    steps: [
      'Ghi dự đoán vào ô bên dưới. Nhấn "Bắt đầu lab" (thiết bị chuyển sang đo mỗi 5 s).',
      'Đóng hết cửa sổ và cửa ra vào, nhấn "Đóng cửa". Lớp học bình thường khoảng 10 phút.',
      'Mở cửa sổ và cửa ra vào, nhấn "Mở cửa". Không đứng chắn trước thiết bị.',
      'Quan sát thêm 10–15 phút, rồi nhấn "Kết thúc lab".',
      'So sánh kết quả với dự đoán. Thảo luận: vì sao lúc đầu CO₂ giảm nhanh rồi chậm dần?',
    ],
    marks: [
      { code: 'CLOSE', label: 'Đóng cửa' },
      { code: 'OPEN', label: 'Mở cửa' },
      { code: 'NOTE', label: 'Ghi chú' },
    ],
    analyze(samples, events, cfg) {
      const out = { results: [], overlays: [], warnings: [] };
      /* last OPEN, the CLOSE just before it, and the CLOSE that ends it */
      const open = [...events].reverse().find((e) => e.code === 'OPEN');
      const close = [...events].reverse().find((e) => e.code === 'CLOSE' && (!open || e.t < open.t));
      const reclose = open ? events.find((e) => e.code === 'CLOSE' && e.t > open.t) : null;
      const openEnd = reclose ? reclose.t : Infinity;
      const B = cfg.baseline;

      if (close) {
        const tEnd = open ? open.t : Infinity;
        const seg = IAQ.segment(samples, close.t + IAQ.SETTLE_S, tEnd);
        const fit = IAQ.linreg(seg);
        if (fit) {
          out.results.push({ label: 'Tốc độ tăng khi đóng cửa', value: IAQ.fmtRate(fit.b) });
          out.overlays.push({ t0: seg[0].t, t1: seg[seg.length - 1].t, a: fit.a, b: fit.b, label: IAQ.fmtRate(fit.b) });
        }
      }
      if (!open) {
        out.warnings.push('Chưa có mốc "Mở cửa": nhấn nút khi mở cửa để tính tốc độ giảm.');
        return out;
      }
      const after = samples.filter((s) => s.t >= open.t && s.t <= openEnd);
      if (after.length < 3) return out;
      /* CO2 at the moment of opening: last sample at or before the event */
      const before = samples.filter((s) => s.t <= open.t);
      const C0 = (before.length ? before[before.length - 1] : after[0]).co2;
      out.results.push({ label: 'CO₂ lúc mở cửa', value: C0 + ' ppm' });

      const seg = IAQ.segment(samples, open.t, Math.min(open.t + 180, openEnd));
      const fit = IAQ.linreg(seg);
      if (fit) {
        out.results.push({ label: 'Tốc độ giảm 3 phút đầu', value: IAQ.fmtRate(fit.b) });
        out.overlays.push({ t0: seg[0].t, t1: seg[seg.length - 1].t, a: fit.a, b: fit.b, label: IAQ.fmtRate(fit.b) });
      }
      if (C0 - B < 100) {
        out.warnings.push(`CO₂ lúc mở cửa chỉ cao hơn mức nền ${B} ppm chưa tới 100 ppm: thời gian giảm một nửa sẽ không đáng tin (sai số cảm biến ±(40 ppm + 5 %)).`);
        return out;
      }
      const half = B + (C0 - B) / 2;
      /* two readings in a row below the half level, so one noisy sample
       * (repeatability +-10 ppm, SCD41 DS Table 1) does not end it early */
      const idx = after.findIndex((s, i) => i + 1 < after.length && s.co2 <= half && after[i + 1].co2 <= half);
      const hit = idx >= 0 ? after[idx] : null;
      if (hit) {
        out.results.push({ label: `Thời gian giảm một nửa (về ${Math.round(half)} ppm)`, value: IAQ.fmtTime(hit.t - open.t) + ' (phút:giây)' });
      } else {
        out.results.push({
          label: `Thời gian giảm một nửa (về ${Math.round(half)} ppm)`,
          value: reclose ? 'cửa đóng lại trước khi giảm được một nửa' : 'chưa tới, chờ thêm',
        });
      }
      out.warnings.push('Cảm biến cần khoảng 60 s để phản ứng với thay đổi (SCD41, Table 1), nên vài phút đầu đường đo trễ hơn không khí thật một chút.');
      return out;
    },
  },

  YEAST: {
    id: 'YEAST',
    title: 'Lab 2: Men bánh mì "thở"',
    tag: 'L2',
    mode: 'FAST',
    intro: 'Men bánh mì là sinh vật sống. Khi ăn đường, men thải ra CO₂ giống như chúng ta thở ra. Nhiệt độ ảnh hưởng thế nào đến tốc độ "thở" của men?',
    question: 'Cốc men với nước ấm hay nước lạnh làm CO₂ trong hộp tăng nhanh hơn? Nhanh hơn khoảng bao nhiêu lần?',
    steps: [
      'Chuẩn bị (gợi ý): hộp nhựa có nắp kín khoảng 2–5 lít đặt vừa thiết bị; 2 cốc nhỏ, mỗi cốc 1 thìa cà phê men + 1 thìa đường; nước ấm (khoảng 35–40 °C, ấm tay, không dùng nước sôi) và nước lạnh.',
      'Ghi dự đoán vào ô bên dưới. Nhấn "Bắt đầu lab".',
      'Đặt thiết bị vào hộp, đóng nắp, nhấn "Đo nền" và đo khoảng 2 phút.',
      'Rót nước ấm vào cốc men, đặt vào hộp, đóng nắp, nhấn "Men + nước ấm". Đo 8–10 phút.',
      'Mở nắp, lấy cốc ra, nhấn "Mở nắp" và chờ CO₂ về gần mức trong phòng.',
      'Lặp lại với nước lạnh và nhấn "Men + nước lạnh". Đo 8–10 phút rồi nhấn "Kết thúc lab".',
      'So sánh hai độ dốc (ppm/phút) với dự đoán của em.',
    ],
    marks: [
      { code: 'BASE', label: 'Đo nền' },
      { code: 'WARM', label: 'Men + nước ấm' },
      { code: 'COLD', label: 'Men + nước lạnh' },
      { code: 'LID_OPEN', label: 'Mở nắp' },
    ],
    analyze(samples, events, cfg) {
      const out = { results: [], overlays: [], warnings: [] };
      const fits = {};
      const names = { BASE: 'Độ dốc nền', WARM: 'Độ dốc nước ấm', COLD: 'Độ dốc nước lạnh' };
      events.forEach((e, i) => {
        if (!names[e.code]) return;
        const next = events.slice(i + 1).find((x) => x.code !== 'NOTE');
        const tEnd = next ? next.t : Infinity;
        const seg = IAQ.segment(samples, e.t + IAQ.SETTLE_S, tEnd);
        const fit = IAQ.linreg(seg);
        if (!fit) {
          const tooShort = !!next;   /* segment is closed and still has < 3 samples */
          out.results.push({
            label: names[e.code],
            value: tooShort ? 'đoạn quá ngắn (cần ít nhất 3 mẫu sau 60 s đầu)' : 'đang chờ thêm dữ liệu (bỏ 60 s đầu)',
          });
          return;
        }
        fits[e.code] = fit;
        out.results.push({ label: names[e.code], value: IAQ.fmtRate(fit.b) + `  (R² = ${fit.r2.toFixed(2)})` });
        out.overlays.push({ t0: seg[0].t, t1: seg[seg.length - 1].t, a: fit.a, b: fit.b, label: IAQ.fmtRate(fit.b) });
      });
      if (fits.WARM && fits.COLD) {
        /* a ratio is only meaningful if both lines are clear rises */
        const ok = fits.WARM.b > 0 && fits.COLD.b * 60 >= 1 && fits.WARM.r2 >= 0.5 && fits.COLD.r2 >= 0.5;
        out.results.push({
          label: 'Ấm nhanh hơn lạnh',
          value: ok ? (fits.WARM.b / fits.COLD.b).toFixed(1) + ' lần'
            : 'không tính (cần cả hai đường tăng rõ: dốc ≥ 1 ppm/phút, R² ≥ 0,5)',
        });
      }
      const maxCo2 = samples.length ? IAQ.minMax(samples, 'co2')[1] : 0;
      if (maxCo2 > cfg.maxAccurate) {
        out.warnings.push(`CO₂ đã vượt ${cfg.maxAccurate} ppm, ngoài dải đo chính xác của SCD41 (400–5000 ppm, Table 1). Mở nắp hộp cho thoáng rồi đo lại với ít men hơn hoặc hộp to hơn.`);
      }
      if (!events.some((e) => e.code === 'WARM' || e.code === 'COLD')) {
        out.warnings.push('Chưa có mốc "Men + nước ấm" hoặc "Men + nước lạnh".');
      }
      return out;
    },
  },

  DUST: {
    id: 'DUST',
    title: 'Lab 3: Lau bảng phấn, bụi bay đi đâu?',
    tag: 'L3',
    mode: 'FAST',
    intro: 'Khi lau bảng phấn, bụi bay vào không khí. Cảm biến bụi đếm các hạt rất nhỏ mà mắt không thấy: PM2.5 là hạt mịn, PM10 gồm cả hạt thô hơn. Hạt nào nhiều hơn, và hạt nào lắng xuống nhanh hơn?',
    question: 'Sau khi lau bảng, PM10 (hạt thô) hay PM2.5 (hạt mịn) tăng nhiều hơn? Loại nào giảm về mức nền nhanh hơn? Vì sao?',
    steps: [
      'Bật thiết bị trước ít nhất 1 phút (cảm biến bụi cần khoảng 30 s để quạt chạy ổn định). Đặt thiết bị trên bàn cách bảng khoảng 1–2 m, tắt quạt trần, đóng cửa.',
      'Ghi dự đoán vào ô bên dưới. Nhấn "Bắt đầu lab", nhấn "Đo nền" và đứng yên khoảng 2 phút.',
      'Một bạn lau bảng phấn (hoặc phủi giẻ lau bảng) khoảng 30 giây, nhấn "Lau bảng / phủi giẻ" lúc bắt đầu. Không phủi bụi thẳng vào mặt ai.',
      'Ngồi yên quan sát 8–10 phút. Muốn so sánh thêm thì sau đó mở cửa và nhấn "Mở cửa".',
      'Nhấn "Kết thúc lab", xuất CSV. So sánh độ tăng và thời gian giảm một nửa của PM2.5 và PM10 với dự đoán.',
    ],
    marks: [
      { code: 'BASE', label: 'Đo nền' },
      { code: 'DUST', label: 'Lau bảng / phủi giẻ' },
      { code: 'OPEN', label: 'Mở cửa' },
      { code: 'NOTE', label: 'Ghi chú' },
    ],
    analyze(samples, events, cfg, pm) {
      const out = { results: [], overlays: [], pmOverlays: [], warnings: [] };
      const dust = [...events].reverse().find((e) => e.code === 'DUST');
      const base = [...events].reverse().find((e) => e.code === 'BASE' && (!dust || e.t < dust.t));
      const stop = dust ? events.find((e) => e.code === 'STOP' && e.t > dust.t) : null;
      const tEnd = stop ? stop.t : Infinity;
      if (!(pm || []).some((p) => Number.isFinite(p.pm25))) {
        out.warnings.push('Chưa có số đo bụi: kiểm tra cảm biến PMS7003 (30 s đầu sau khi bật là thời gian khởi động).');
        return out;
      }
      const name = { pm25: 'PM2.5', pm10: 'PM10' };
      const bases = {};
      if (base) {
        for (const k of ['pm25', 'pm10']) {
          const seg = IAQ.pmSegment(pm, k, base.t, dust ? dust.t : Infinity);
          if (seg.length >= 2) {
            bases[k] = IAQ.mean(seg);
            out.results.push({ label: `Mức nền ${name[k]}`, value: bases[k].toFixed(0) + ' µg/m³' });
          }
        }
        if (!('pm25' in bases)) out.results.push({ label: 'Mức nền', value: 'đang đo (cần ít nhất 2 lần đo 5 s)' });
      } else {
        out.warnings.push('Chưa có mốc "Đo nền": nhấn nút này trước khi lau bảng để có mức so sánh.');
      }
      if (!dust) {
        out.warnings.push('Chưa có mốc "Lau bảng / phủi giẻ".');
        return out;
      }

      const rise = {};
      for (const k of ['pm25', 'pm10']) {
        const seg = IAQ.pmSegment(pm, k, dust.t, tEnd);
        if (seg.length < 2) continue;
        let iPeak = 0;
        seg.forEach((p, i) => { if (p.v > seg[iPeak].v) iPeak = i; });
        const peak = seg[iPeak];
        out.results.push({ label: `Đỉnh ${name[k]}`, value: `${peak.v} µg/m³ (sau ${IAQ.fmtTime(peak.t - dust.t)})` });
        if (peak.v > IAQ.PM_MAX_RANGE) {
          out.warnings.push(`${name[k]} vượt ${IAQ.PM_MAX_RANGE} µg/m³, ngoài dải hiệu dụng của PMS7003 (datasheet V2.5): chỉ dùng để thấy "rất nhiều", không so sánh số.`);
        }
        if (!(k in bases)) continue;
        const B = bases[k];
        rise[k] = peak.v - B;
        out.results.push({ label: `${name[k]} tăng thêm`, value: (rise[k] >= 0 ? '+' : '') + rise[k].toFixed(0) + ' µg/m³' });
        if (k === 'pm25') {
          out.pmOverlays.push({ t0: base.t, t1: Math.min(tEnd, seg[seg.length - 1].t), a: B, b: 0, label: `nền PM2.5 ${B.toFixed(0)}` });
        }
        if (rise[k] < 10) continue;   /* below the +-10 ug/m3 consistency (DS V2.5) */
        const half = B + rise[k] / 2;
        const after = seg.slice(iPeak);
        /* two readings in a row at or below the half level, so one noisy
         * 5 s mean does not end it early */
        const idx = after.findIndex((p, i) => i + 1 < after.length && p.v <= half && after[i + 1].v <= half);
        out.results.push({
          label: `${name[k]} giảm một nửa (về ${half.toFixed(0)})`,
          value: idx >= 0 ? IAQ.fmtTime(after[idx].t - peak.t) + ' sau đỉnh (phút:giây)' : 'chưa tới, chờ thêm',
        });
        if (k === 'pm25') {
          out.pmOverlays.push({ t0: peak.t, t1: Math.min(tEnd, seg[seg.length - 1].t), a: half, b: 0, label: `một nửa ${half.toFixed(0)}` });
        }
      }
      if (rise.pm25 != null && rise.pm10 != null && rise.pm25 >= 10) {
        out.results.push({ label: 'PM10 tăng gấp PM2.5', value: (rise.pm10 / rise.pm25).toFixed(1) + ' lần' });
      }
      if ((rise.pm25 != null && rise.pm25 < 10) || (rise.pm10 != null && rise.pm10 < 10)) {
        out.warnings.push('Độ tăng dưới 10 µg/m³, nhỏ hơn sai số nhất quán ±10 µg/m³ của cảm biến (datasheet V2.5): chưa đủ để kết luận. Thử lau mạnh hơn hoặc đặt thiết bị gần hơn.');
      }
      out.warnings.push('Số đo bụi là ước lượng bằng tán xạ ánh sáng, dùng để so sánh trước và sau trong cùng một buổi, không dùng để đánh giá sức khỏe.');
      return out;
    },
  },

  NIGHT: {
    id: 'NIGHT',
    title: 'Kiểm thử 8 giờ (Qua đêm)',
    tag: '8H',
    mode: null,   /* keep the device's current measurement mode */
    night: true,
    intro: 'Đo liên tục 8 giờ qua đêm và tách thành 8 quãng 1 giờ độc lập. Hết mỗi 1 giờ, thiết bị tự reset mềm cảm biến SCD41 và PMS7003 mà không ngắt kết nối USB; đủ 8 giờ tự dừng và tải CSV.',
    question: 'Ghi chú điều kiện phòng trước khi ngủ (số người, đóng/mở cửa, quạt hoặc điều hòa):',
    steps: [
      'Cắm sạc máy tính và tắt chế độ tự ngủ (Sleep) của hệ điều hành để giữ cổng USB suốt đêm.',
      'Kết nối ESP32 (hoặc bật Giả lập tốc độ x600 để kiểm thử nhanh trong ~48 s). Ghi chú điều kiện phòng vào ô bên dưới.',
      'Nhấn "Bắt đầu lab" (giữ nguyên chế độ đo hiện tại). Chống ngủ màn hình (Wake Lock) và tự sao lưu vào trình duyệt được bật tự động.',
      'Mỗi 1 giờ, cảm biến tự reset mềm (bụi PM có 30 s khởi động lại). Đủ 8 giờ, phiên tự dừng và tải file CSV xuống máy.',
    ],
    marks: [
      { code: 'WINDOW', label: 'Đổi trạng thái cửa' },
      { code: 'FAN', label: 'Bật/tắt quạt/ĐH' },
      { code: 'NOTE', label: 'Ghi chú' },
    ],
    analyze(samples, events, cfg, pm) {
      const out = { results: [], overlays: [], warnings: [] };
      const startEv = events.find((e) => e.code === 'START');
      const t0 = startEv ? startEv.t
        : samples.length ? samples[0].t
        : (pm && pm.length) ? pm[0].t : 0;
      const tMax = t0 + 8 * 3600;
      const s8 = samples.filter((s) => s.t >= t0 && s.t <= tMax);
      const pm8 = (pm || []).filter((p) => p.t >= t0 && p.t <= tMax && Number.isFinite(p.pm25));
      const resets = events.filter((e) => e.code === 'HOUR_RESET' && e.t >= t0 && e.t <= tMax).length;
      if (s8.length >= 2) {
        const [lo, hi] = IAQ.minMax(s8, 'co2');
        const mean = s8.reduce((a, s) => a + s.co2, 0) / s8.length;
        const dur = s8[s8.length - 1].t - s8[0].t;
        out.results.push(
          { label: 'Thời lượng đã đo', value: IAQ.fmtTime(dur) },
          { label: 'CO₂ thấp / TB / cao', value: `${lo} / ${Math.round(mean)} / ${hi} ppm` },
          { label: 'Số lần reset cảm biến (1h)', value: `${resets} / 7` },
          { label: 'Tổng mẫu CO₂', value: String(s8.length) },
        );
      }
      if (pm8.length >= 2) {
        const [lo, hi] = IAQ.minMax(pm8, 'pm25');
        const mean = pm8.reduce((a, p) => a + p.pm25, 0) / pm8.length;
        out.results.push(
          { label: 'PM2.5 thấp / TB / cao', value: `${lo} / ${mean.toFixed(1)} / ${hi} µg/m³` },
        );
      }
      out.warnings.push('Sau mỗi lần reset cảm biến ở mốc 1 giờ, PMS7003 cần 30 s khởi động lại (bỏ khung dữ liệu) và SCD41 cần vài chu kỳ đầu để ổn định.');
      return out;
    },
  },
};

IAQ.markLabel = function (code) {
  if (code === 'START') return 'Bắt đầu';
  if (code === 'STOP') return 'Kết thúc';
  if (code === 'HOUR_RESET') return 'Reset cảm biến (1h)';
  if (code === 'RESET') return 'Reset cảm biến';
  for (const lab of Object.values(IAQ.LABS)) {
    const m = lab.marks.find((x) => x.code === code);
    if (m) return m.label;
  }
  return code;
};
