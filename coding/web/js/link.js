/*
 * link.js - Serial / Simulator connection lifecycle, command/ACK protocol,
 * inbound message dispatch and device panel controls.
 */
window.IAQ = window.IAQ || {};

(function (IAQ) {
  'use strict';

  IAQ.createLinkManager = function createLinkManager(ctx) {
    const { $, S, cfg, backup, nightView } = ctx;
    const { PM_STATE } = IAQ.APP_CONST;

    function setConnState() {
      const el = $('connState');
      if (!S.link) {
        el.className = 'chip off';
        el.textContent = 'Chưa kết nối';
      } else if (S.isSim) {
        el.className = 'chip sim';
        el.textContent = 'Giả lập x' + cfg.simSpeed;
      } else {
        el.className = 'chip on';
        el.textContent = S.proto ? 'Đã kết nối' : 'Đã kết nối (chờ dữ liệu)';
      }
      $('btnConnect').hidden = !!S.link;
      $('btnSim').hidden = !!S.link;
      $('btnDisconnect').hidden = !S.link;
      $('baud').disabled = !!S.link;
      const canCmd = !!S.link && S.proto;
      document.querySelectorAll('[data-proto]').forEach((b) => { b.disabled = !canCmd; });
      $('protoBanner').hidden = !(S.link && S.legacySeen && !S.proto);
      ctx.updateLabButtons();
    }

    function sendCmd(cmd, timeoutMs) {
      if (!S.link) return Promise.reject(new Error('Chưa kết nối'));
      const id = S.nextId++;
      const line = `${id} ${cmd}\n`;
      ctx.logRaw('> ' + line.trim());
      return new Promise((resolve, reject) => {
        const timer = setTimeout(() => {
          S.pending.delete(id);
          S.late.set(id, cmd);
          if (S.late.size > 50) S.late.delete(S.late.keys().next().value);
          reject(new Error(`Thiết bị không trả lời lệnh "${cmd}" (có thể đang bận)`));
        }, timeoutMs || 8000);
        S.pending.set(id, {
          resolve: (m) => { clearTimeout(timer); resolve(m); },
          reject: (e) => { clearTimeout(timer); reject(e); },
        });
        S.link.write(line).catch((e) => {
          S.pending.delete(id);
          clearTimeout(timer);
          reject(e);
        });
      });
    }

    /* send and turn a negative ack into an error */
    async function command(cmd, timeoutMs) {
      const ack = await sendCmd(cmd, timeoutMs);
      if (!ack.ok) throw new Error(ack.msg || 'Thiết bị từ chối lệnh');
      return ack;
    }

    function renderStatus() {
      const st = S.status;
      const tb = $('statusTable');
      if (!st) { tb.innerHTML = ''; return; }
      const rows = [
        ['Firmware', st.fw],
        ['Số serial SCD41', st.serial],
        ['Chế độ đo', (st.mode === 'lp' ? 'Tiết kiệm' : st.mode === 'fast' ? 'Nhanh' : st.mode) + ` (mỗi ${st.period_s} s)`],
        ['Bù nhiệt độ', st.offset + ' °C'],
        ['Tự hiệu chuẩn ASC', st.asc ? 'bật' : 'tắt'],
        ['Độ cao', st.alt + ' m'],
        ['Lab trên thiết bị', st.lab || '(không)'],
        ['Đã chạy ở chế độ hiện tại', st.run_s + ' s'],
      ];
      if (st.pm_st != null) {
        rows.push(
          ['Cảm biến bụi PMS7003', PM_STATE[st.pm_st] || st.pm_st],
          ['Khung PM hợp lệ / lỗi / tràn bộ đệm', `${st.pm_ok} / ${st.pm_err} / ${st.pm_ovf}`],
        );
      }
      tb.innerHTML = rows.map(([k, v]) => `<tr><td>${k}</td><td>${String(v ?? '')
        .replace(/[<>&]/g, (c) => ({ '<': '&lt;', '>': '&gt;', '&': '&amp;' }[c]))}</td></tr>`).join('');
      $('btnModeFast').classList.toggle('active', st.mode === 'fast');
      $('btnModeLp').classList.toggle('active', st.mode === 'lp');
      $('vMode').textContent = `Chế độ ${st.mode === 'lp' ? 'tiết kiệm' : 'nhanh'}, mỗi ${st.period_s} s`;
    }

    function onLine(line) {
      ctx.logRaw(line);
      onMessage(IAQ.parseLine(line));
    }

    function onMessage(m) {
      switch (m.t) {
        case 'hello':
          S.proto = true;
          S.session.meta.fw = m.fw;
          if (S.labRunning) {
            S.labRunning = false;
            if (cfg.lab === 'NIGHT') { backup.releaseWakeLock(); backup.save(); }
            ctx.toast('Thiết bị vừa khởi động lại nên lab trên thiết bị đã dừng. Hãy bắt đầu lại lab.', true);
          }
          S.helloSeen = true;
          setConnState();
          sendCmd('STATUS').catch(() => {});
          break;
        case 'd': {
          if (S.readonly || S.nightFrozen) return;
          if (m.legacy) {
            if (!S.legacySeen) { S.legacySeen = true; setConnState(); }
          } else if (!S.proto) {
            S.proto = true;
            setConnState();
          }
          const t = ctx.tFromMs(m.ms);
          S.lastWall = Date.now();
          S.session.samples.push({ t, ms: m.ms, labMs: m.lab_ms, co2: m.co2, temp: m.temp, rh: m.rh, wall: S.lastWall });
          S.exported = false;
          S.dirty = true;
          break;
        }
        case 'pm': {
          if (S.readonly || S.nightFrozen) return;
          if (!S.proto) { S.proto = true; setConnState(); }
          const t = ctx.tFromMs(m.ms);
          const val = (v) => (Number.isFinite(v) ? v : null);
          S.session.pm.push({
            t, ms: m.ms, labMs: m.lab_ms, st: m.st, n: m.n,
            pm1: val(m.pm1), pm25: val(m.pm25), pm10: val(m.pm10),
            c: Array.isArray(m.c) ? m.c : null, wall: Date.now(),
          });
          S.lastPmWall = Date.now();
          S.exported = false;
          S.dirty = true;
          break;
        }
        case 'ev': {
          if (S.readonly || S.nightFrozen) return;
          if (S.labStarting && m.code === 'STOP') return;   /* old lab closed by LAB START */
          const t = ctx.tFromMs(m.ms);
          S.session.events.push({ t, ms: m.ms, labMs: m.lab_ms, code: m.code, label: IAQ.markLabel(m.code), wall: Date.now() });
          S.exported = false;
          S.dirty = true;
          if (cfg.lab === 'NIGHT' && m.code === 'HOUR_RESET') {
            backup.save();
          }
          if (cfg.lab === 'NIGHT' && m.code === 'STOP' && S.labRunning && !S.labBusy) {
            nightView.handleComplete();
          }
          break;
        }
        case 'ack': {
          const p = S.pending.get(m.id);
          if (p) {
            S.pending.delete(m.id);
            p.resolve(m);
          } else if (S.late.has(m.id)) {
            /* the device did run it, just late: re-read its state */
            const cmd = S.late.get(m.id);
            S.late.delete(m.id);
            ctx.toast(`Thiết bị trả lời trễ lệnh "${cmd}": ${m.ok ? 'đã thực hiện' : m.msg}`, !m.ok);
            sendCmd('STATUS').catch(() => {});
          } else if (!m.ok) {
            ctx.toast('Thiết bị báo lỗi: ' + m.msg, true);
          }
          break;
        }
        case 'st':
          S.proto = true;
          S.status = m;
          if (m.fw) S.session.meta.fw = m.fw;
          /* the device is the reference for whether a lab is running
           * (skip while LAB START/STOP is in flight) */
          if (!S.labBusy && !S.readonly && S.labRunning !== !!m.lab) {
            const wasNight = S.labRunning && cfg.lab === 'NIGHT';
            S.labRunning = !!m.lab;
            if (m.lab && IAQ.LABS[m.lab] && m.lab !== cfg.lab) { cfg.lab = m.lab; ctx.saveCfg(); ctx.renderLab(); }
            if (S.labRunning && cfg.lab === 'NIGHT') {
              S.nightAutoDone = false;
              S.nightFrozen = false;
              backup.acquireWakeLock();
            } else if (wasNight && !S.labRunning) {
              backup.releaseWakeLock();
              backup.save();
            }
            S.dirty = true;
          }
          renderStatus();
          setConnState();
          break;
        default:
          break;
      }
    }

    async function connect(sim) {
      if (S.readonly) {
        if (!confirm('Đang xem file CSV. Kết nối sẽ đóng file này. Tiếp tục?')) return;
        S.readonly = false;
        $('readonlyBanner').hidden = true;
        ctx.newSession();
      }
      const link = sim ? new IAQ.SimDevice(cfg.simSpeed) : new IAQ.SerialLink(Number(cfg.baud));
      link.onLine = onLine;
      link.onClose = (reason) => {
        S.link = null;
        S.proto = false;
        S.legacySeen = false;
        for (const p of S.pending.values()) p.reject(new Error('Mất kết nối'));
        S.pending.clear();
        if (S.labRunning) {
          S.labRunning = false;
          if (cfg.lab === 'NIGHT') { backup.releaseWakeLock(); backup.save(); }
          ctx.toast('Mất kết nối khi lab đang chạy. Dữ liệu đã đo vẫn còn trên màn hình: hãy xuất CSV.', true);
        } else {
          ctx.toast(reason);
        }
        setConnState();
      };
      try {
        await link.connect();
      } catch (e) {
        if (e && e.name === 'NotFoundError') return; /* user closed the port picker */
        ctx.toast('Không mở được cổng: ' + e.message, true);
        return;
      }
      S.link = link;
      S.isSim = !!sim;
      S.lastMs = null;   /* tFromMs() then places new data after the existing data */
      S.helloSeen = false;
      S.late.clear();
      setConnState();
      ctx.toast(sim ? 'Đã bật thiết bị giả lập (số liệu giả định)' : 'Đã mở cổng. Đang chờ dữ liệu từ ESP32...');
      /* old firmware never answers; a board reset on open also sends "hello",
       * which triggers another STATUS */
      setTimeout(() => { if (S.link === link && !S.helloSeen) sendCmd('STATUS').catch(() => {}); }, sim ? 50 : 1500);
    }

    async function disconnect() {
      const btn = $('btnDisconnect');
      if (btn.disabled) return;
      btn.disabled = true;
      const wasNightRunning = S.labRunning && cfg.lab === 'NIGHT';
      S.labBusy = true;
      try {
        if (S.labRunning && S.proto) {
          try { await sendCmd('LAB STOP', 1500); } catch (e) { /* ignore */ }
          S.labRunning = false;
        }
        if (wasNightRunning) {
          backup.releaseWakeLock();
          backup.save();
        }
        if (S.link) await S.link.disconnect();
      } finally {
        S.labBusy = false;
        btn.disabled = false;
      }
    }

    async function setMode(m) {
      try { await command('MODE ' + m); ctx.toast('Đã đổi chế độ đo'); } catch (e) { ctx.toast(e.message, true); }
    }

    async function resetSensors() {
      ctx.toast('Đang reset mềm SCD41 và PMS7003 (~2,5 s)...');
      try {
        const ack = await command('RESET', 10000);
        ctx.toast('Đã reset cảm biến (' + ack.msg + ')');
      } catch (e) {
        ctx.toast(e.message, true);
      }
    }

    async function runFrc() {
      const ppm = Math.round(Number($('frcPpm').value));
      if (!(ppm >= 400 && ppm <= 2000)) { ctx.toast('Giá trị FRC phải trong 400–2000 ppm', true); return; }
      if (!confirm(`Hiệu chuẩn cảm biến về ${ppm} ppm?\n\nChỉ làm khi thiết bị đang ở ngoài trời hoặc nơi thật thoáng, đã đo liên tục ít nhất 3 phút, không ai thở gần cảm biến. Hiệu chuẩn sai sẽ làm mọi số đo sau đó bị lệch.`)) return;
      ctx.toast('Đang hiệu chuẩn... (khoảng 5 s)');
      try {
        const ack = await command('FRC ' + ppm, 15000);
        ctx.toast(ack.msg);
      } catch (e) {
        ctx.toast(e.message, true);
      }
    }

    return {
      setConnState,
      connect,
      disconnect,
      sendCmd,
      command,
      renderStatus,
      setMode,
      resetSensors,
      runFrc,
    };
  };
})(window.IAQ);
