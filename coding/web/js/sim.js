/*
 * sim.js - Simulated ESP32 that speaks the same line protocol as the firmware.
 * Lets the dashboard be tried without hardware.
 *
 * Số liệu giả định – thay bằng dữ liệu thật. The room/box model below is a
 * simple illustration, NOT a validated model of any real room or yeast culture.
 *
 *   Room  : dC/dt = G - k (C - C_out)    k small (door closed) or large (open)
 *   Yeast : sealed box, dC/dt = r         r depends on WARM / COLD marker
 *   Sensor: first-order lag, tau 60 s (SCD41 DS Table 1 p3), noise +-8 ppm
 *   Dust  : background + a fine and a coarse puff. "DUST" (wiping the
 *           chalkboard) adds mostly coarse particles; coarse ones settle
 *           faster; an open door removes both faster. Illustrative only.
 *   PMS7003: no data for the first 30 s (warm-up), then one "pm" message
 *           every 5 s like the firmware.
 */
window.IAQ = window.IAQ || {};

IAQ.SimDevice = class {
  constructor(speed) {
    this.speed = speed || 1;           /* simulated seconds per real second */
    this.onLine = () => {};
    this.onClose = () => {};
    this._timer = null;
  }

  get name() { return 'Thiết bị giả lập'; }

  async connect() {
    this._closed = false;
    this.simMs = 0;
    this.modeStartMs = 0;
    this.lowPower = false;
    this.lab = '';
    this.labStartMs = 0;
    this.nightSeg = 0;                 /* 1..8 while NIGHT lab runs */
    this.pmWarmupUntilMs = 30000;      /* restarted on hourly soft reset */
    this.out = 425;                    /* outdoor CO2 [Giả định] */
    this.room = 900;                   /* true room CO2 */
    this.box = 0;                      /* yeast box CO2 above room, 0 = no box */
    this.yeastRate = 0;                /* ppm per second in the box */
    this.door = 'closed';
    this.reading = this.room;          /* sensor output (lagged) */
    this.nextSampleMs = 5000;
    this.pmBgFine = 12;                /* ug/m3 PM2.5 background [Giả định] */
    this.pmBgCoarse = 8;               /* ug/m3 extra in PM10 [Giả định] */
    this.pmFine = 0;                   /* puff above background */
    this.pmCoarse = 0;
    this.nextPmMs = 5000;
    this.pmFrames = 0;
    this._emit({ t: 'hello', fw: 'sim/0.1', mode: 'fast' });
    let last = performance.now();
    this._timer = setInterval(() => {
      const now = performance.now();
      const dt = Math.min(5, (now - last) / 1000) * this.speed;
      last = now;
      this._step(dt);
    }, 100);
  }

  async disconnect() {
    this._closed = true;
    clearInterval(this._timer);
    this._timer = null;
    this.onClose('Đã tắt giả lập');
  }

  _emit(obj) {
    const line = '@' + JSON.stringify(obj);
    setTimeout(() => { if (!this._closed) this.onLine(line); }, 5);
  }

  _labMs() { return this.lab ? this.simMs - this.labStartMs : -1; }

  _step(dtS) {
    const sub = Math.max(1, Math.ceil(dtS));
    const h = dtS / sub;
    for (let i = 0; i < sub; i++) {
      /* room: 25 students' worth of CO2 generation, door controls exchange */
      let G = this.lab === 'YEAST' ? 0.05 : 1.2;             /* ppm/s */
      let k = this.door === 'open' ? 1 / 240 : 1 / 3000;     /* 1/s */
      if (this.lab === 'NIGHT') {
        /* illustrative overnight bedroom curve (1-2 sleepers, slight breeze variation) [Giả định] */
        const hr = Math.max(0, (this.simMs - this.labStartMs) / 3600000);
        G = 0.22 + 0.08 * Math.sin(hr * 1.1);
        k = this.door === 'open' ? 1 / 400 : 1 / 4200;
      }
      this.room += h * (G - k * (this.room - this.out));
      if (this.box > 0 || this.yeastRate > 0) {
        this.box += h * this.yeastRate;
      }
      const target = this.room + this.box;
      this.reading += (target - this.reading) * (h / 60);    /* tau = 60 s */
      /* dust: settling + air exchange, 1/s [Giả định] */
      const open = this.door === 'open';
      this.pmFine -= h * this.pmFine * (open ? 1 / 300 : 1 / 1200);
      this.pmCoarse -= h * this.pmCoarse * (open ? 1 / 120 : 1 / 240);
      this.simMs += h * 1000;
      /* emit due samples first so STOP is never emitted before earlier readings */
      while (this.simMs >= this.nextPmMs || this.simMs >= this.nextSampleMs) {
        if (this.nextPmMs <= this.nextSampleMs) this._emitPm();
        else this._emitSample();
      }
      /* overnight 8-hour schedule: soft-reset sensors every 1h, auto-stop at 8h */
      if (this.lab === 'NIGHT' && this.nightSeg >= 1) {
        const elapsedS = (this.simMs - this.labStartMs) / 1000;
        if (elapsedS >= 8 * 3600) {
          this._emit({ t: 'ev', ms: Math.round(this.simMs), lab_ms: Math.round(this.simMs - this.labStartMs), code: 'STOP' });
          this.lab = '';
          this.nightSeg = 0;
        } else if (elapsedS >= this.nightSeg * 3600) {
          this.nightSeg = Math.floor(elapsedS / 3600) + 1;
          this._softResetSensors(this.simMs);
          this._emit({ t: 'ev', ms: Math.round(this.simMs), lab_ms: Math.round(this.simMs - this.labStartMs), code: 'HOUR_RESET' });
        }
      }
    }
  }

  _softResetSensors(atMs) {
    /* mimic ~2.5 s SCD41 reinit + PMS7003 sleep/wake + 30 s PM warm-up */
    this.pmWarmupUntilMs = atMs + 32000;
    const period = this.lowPower ? 30000 : 5000;
    this.nextSampleMs = Math.max(this.nextSampleMs, atMs + period);
    this.nextPmMs = Math.max(this.nextPmMs, atMs + 5000);
  }

  _emitPm() {
    const t = Math.round(this.nextPmMs);
    const labMs = this.lab ? Math.round(this.nextPmMs - this.labStartMs) : -1;
    if (this.nextPmMs < this.pmWarmupUntilMs) {
      this._emit({ t: 'pm', ms: t, lab_ms: labMs, st: 'warmup', n: 0, pm1: null, pm25: null, pm10: null, c: null });
    } else {
      const noise = () => (Math.random() - 0.5) * 2;
      const fine = this.pmBgFine + this.pmFine;
      const pm25 = Math.max(0, Math.round(fine + 0.12 * this.pmCoarse + noise()));
      const pm10 = Math.max(pm25, Math.round(fine + this.pmBgCoarse + this.pmCoarse + noise()));
      const pm1 = Math.max(0, Math.min(pm25, Math.round(0.65 * fine + noise())));
      /* particle counts per 0.1 L, rough shape of a room aerosol [Giả định] */
      const n25 = Math.round(1.2 * (pm10 - pm25) + 4);
      const c = [Math.round(110 * pm1 + 300), Math.round(32 * pm25 + 80), Math.round(6 * pm25 + 10),
        n25, Math.round(0.25 * n25), Math.round(0.05 * n25)];
      this.pmFrames += 3;
      this._emit({ t: 'pm', ms: t, lab_ms: labMs, st: 'ok', n: 3, pm1, pm25, pm10, c });
    }
    this.nextPmMs += 5000;
  }

  _emitSample() {
    const noise = (Math.random() - 0.5) * 16;
    const co2 = Math.max(0, Math.round(this.reading + noise));
    const temp = 27 + 0.6 * Math.sin(this.simMs / 600000) + (Math.random() - 0.5) * 0.1;
    const rh = 62 - (this.door === 'open' ? 3 : 0) + (Math.random() - 0.5) * 0.4;
    this._emit({
      t: 'd', ms: Math.round(this.nextSampleMs), lab_ms: this.lab ? Math.round(this.nextSampleMs - this.labStartMs) : -1,
      co2, temp: +temp.toFixed(2), rh: +rh.toFixed(2),
    });
    this.nextSampleMs += this.lowPower ? 30000 : 5000;
  }

  async write(text) {
    for (const raw of text.split('\n')) {
      const line = raw.trim();
      if (line) this._command(line);
    }
  }

  _ack(id, ok, msg) { this._emit({ t: 'ack', id, ok, msg }); }

  _command(line) {
    const [idStr, cmdRaw, a1Raw, a2Raw] = line.split(/\s+/);
    const id = /^\d+$/.test(idStr || '') ? Number(idStr) : -1;
    if (id < 0 || !cmdRaw) return this._ack(-1, false, 'cu phap: <id> <CMD> [args]');
    const cmd = (cmdRaw || '').toUpperCase();
    const a1 = (a1Raw || '').toUpperCase();
    const a2 = (a2Raw || '').toUpperCase();
    const ms = Math.round(this.simMs);
    switch (cmd) {
      case 'PING':
        return this._ack(id, true, 'pong');
      case 'STATUS':
        this._status();
        return this._ack(id, true, 'status');
      case 'LAB':
        if (a1 === 'START' && ['DOOR', 'YEAST', 'DUST', 'FREE', 'NIGHT'].includes(a2)) {
          if (this.lab) this._emit({ t: 'ev', ms, lab_ms: this._labMs(), code: 'STOP' });
          this.lab = a2;
          this.labStartMs = this.simMs;
          this.nightSeg = a2 === 'NIGHT' ? 1 : 0;
          this.door = 'closed';
          this.box = 0;
          this.yeastRate = 0;
          if (a2 === 'DOOR') this.room = 650;
          if (a2 === 'NIGHT') { this.room = 550; this.reading = 550; }
          this._emit({ t: 'ev', ms, lab_ms: 0, code: 'START' });
          return this._ack(id, true, a2);
        }
        if (a1 === 'STOP') {
          if (this.lab) this._emit({ t: 'ev', ms, lab_ms: this._labMs(), code: 'STOP' });
          this.lab = '';
          this.nightSeg = 0;
          this.yeastRate = 0;   /* students take the yeast cup out at the end */
          this.box = 0;
          return this._ack(id, true, 'lab stopped');
        }
        if (a1 === 'START') return this._ack(id, false, 'lab: DOOR | YEAST | DUST | FREE | NIGHT');
        return this._ack(id, false, 'lenh khong ho tro');
      case 'RESET':
        this._softResetSensors(this.simMs);
        this._emit({ t: 'ev', ms, lab_ms: this._labMs(), code: 'RESET' });
        return this._ack(id, true, 'sensors reset');
      case 'MARK':
        if (!/^[A-Z0-9_]{1,10}$/.test(a1)) return this._ack(id, false, 'MARK: 1-10 ky tu A-Z 0-9 _');
        if (a1 === 'OPEN') this.door = 'open';
        if (a1 === 'CLOSE') this.door = 'closed';
        if (a1 === 'BASE' && this.lab === 'YEAST') { this.box = 1; this.yeastRate = 0; }
        if (a1 === 'DUST') { this.pmFine += 25; this.pmCoarse += 160; }   /* wiping chalk [Giả định] */
        if (a1 === 'IN') this.pmCoarse += 12;                              /* people stir dust */
        if (a1 === 'WARM') { this.box = Math.max(this.box, 1); this.yeastRate = 2.0; }   /* ppm/s */
        if (a1 === 'COLD') { this.box = Math.max(this.box, 1); this.yeastRate = 0.4; }
        if (a1 === 'LID_OPEN') { this.yeastRate = 0; this.box = 0; }
        this._emit({ t: 'ev', ms, lab_ms: this._labMs(), code: a1 });
        return this._ack(id, true, a1);
      case 'MODE':
        if (a1 !== 'FAST' && a1 !== 'LP') return this._ack(id, false, 'MODE: FAST | LP');
        if ((a1 === 'LP') !== this.lowPower) {
          this.lowPower = a1 === 'LP';
          this.modeStartMs = this.simMs;
          this.nextSampleMs = this.simMs + (this.lowPower ? 30000 : 5000);
        }
        this._ack(id, true, this.lowPower ? 'lp' : 'fast');
        return this._status();
      case 'FRC': {
        const target = a1 ? (/^\d+$/.test(a1) ? Number(a1) : -1) : 420;
        if (target < 400 || target > 2000) {
          return this._ack(id, false, 'FRC: ppm trong 400-2000');
        }
        const run = Math.floor((this.simMs - this.modeStartMs) / 1000);
        if (run < 180) {
          return setTimeout(() => this._ack(id, false, `FRC: can chay >= 180 s, con ${180 - run} s`), 800);
        }
        const corr = Math.round(target - this.reading);
        this.reading = target;
        this.room = target;
        this.modeStartMs = this.simMs;
        return setTimeout(() => this._ack(id, true, `FRC ok: muc tieu ${target} ppm, hieu chinh ${corr >= 0 ? '+' : ''}${corr} ppm`), 1500);
      }
      default:
        return this._ack(id, false, 'lenh khong ho tro');
    }
  }

  _status() {
    this._emit({
      t: 'st', fw: 'sim/0.1', serial: 'SIM000000000', mode: this.lowPower ? 'lp' : 'fast',
      period_s: this.lowPower ? 30 : 5, offset: 4.0, asc: 1, alt: 10, lab: this.lab,
      lab_ms: this._labMs(), run_s: Math.floor((this.simMs - this.modeStartMs) / 1000),
      pm_st: this.simMs < this.pmWarmupUntilMs ? 'warmup' : 'ok', pm_ok: this.pmFrames, pm_err: 0, pm_ovf: 0,
    });
  }
};
