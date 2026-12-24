/*
 * serial.js - Web Serial transport (Chrome / Edge on a computer).
 *
 * Interface shared with SimDevice (sim.js):
 *   connect(), disconnect(), write(text), onLine(line), onClose(reason)
 */
window.IAQ = window.IAQ || {};

IAQ.serialSupported = function () {
  return 'serial' in navigator;
};

IAQ.SerialLink = class {
  constructor(baudRate) {
    this.baudRate = baudRate;
    this.port = null;
    this.reader = null;
    this.readClosed = null;
    this.onLine = () => {};
    this.onClose = () => {};
    this._closing = false;
    this._wq = Promise.resolve();   /* serialises writes (one writer lock at a time) */
    this._onDisconnect = async (ev) => {
      if (ev.target !== this.port) return;
      this._closing = true;
      try { if (this.reader) await this.reader.cancel(); } catch (e) { /* ignore */ }
      try { if (this.readClosed) await this.readClosed; } catch (e) { /* ignore */ }
      await this._wq;
      try { if (this.port) await this.port.close(); } catch (e) { /* ignore */ }
      this._finish('Đã rút cáp USB');
    };
  }

  get name() { return 'ESP32 (USB)'; }

  async connect() {
    /* Must be called from a user gesture (button click). */
    this.port = await navigator.serial.requestPort();
    await this.port.open({ baudRate: this.baudRate, bufferSize: 4096 });
    /*
     * ESP32 DevKit boards wire DTR/RTS to EN/GPIO0 through two transistors
     * (auto-reset circuit). Releasing both lets the chip run the app instead
     * of sitting in reset or in the ROM bootloader.
     */
    try {
      await this.port.setSignals({ dataTerminalReady: false, requestToSend: false });
    } catch (e) {
      console.warn('setSignals failed', e);
    }
    navigator.serial.addEventListener('disconnect', this._onDisconnect);
    this._readLoop();
  }

  /*
   * Web Serial ends the current readable stream on a non-fatal error
   * (framing, break, buffer overrun) and offers a fresh port.readable.
   * Keep reading from the new stream; stop only when readable is null
   * (fatal: cable gone) or we are closing.
   */
  async _readLoop() {
    let buf = '';
    let lastErr = '';
    let restarts = 0;
    while (this.port && this.port.readable && !this._closing) {
      const decoder = new TextDecoderStream();
      this.readClosed = this.port.readable.pipeTo(decoder.writable).catch(() => {});
      this.reader = decoder.readable.getReader();
      try {
        while (true) {
          const { value, done } = await this.reader.read();
          if (done) break;
          restarts = 0;
          buf += value;
          let i;
          while ((i = buf.indexOf('\n')) >= 0) {
            const line = buf.slice(0, i);
            buf = buf.slice(i + 1);
            if (line.length) this.onLine(line);
          }
          if (buf.length > 4096) buf = ''; /* garbage without newlines */
        }
      } catch (e) {
        lastErr = e.message;
        console.warn('serial read error, reopening stream', e);
      } finally {
        try { this.reader.releaseLock(); } catch (e) { /* ignore */ }
      }
      await this.readClosed;
      buf = '';
      if (++restarts > 20) break;   /* stream keeps failing immediately */
    }
    if (!this._closing) {
      try { if (this.port) await this.port.close(); } catch (e) { /* ignore */ }
      this._finish(lastErr ? 'Lỗi đọc cổng: ' + lastErr : 'Cổng đã đóng');
    }
  }

  write(text) {
    const job = this._wq.then(async () => {
      if (!this.port || !this.port.writable) throw new Error('Chưa kết nối');
      const writer = this.port.writable.getWriter();
      try {
        await writer.write(new TextEncoder().encode(text));
      } finally {
        writer.releaseLock();
      }
    });
    this._wq = job.catch(() => {});
    return job;
  }

  async disconnect() {
    this._closing = true;
    try { if (this.reader) await this.reader.cancel(); } catch (e) { /* ignore */ }
    try { if (this.readClosed) await this.readClosed; } catch (e) { /* ignore */ }
    await this._wq;   /* close() fails while a write still holds the writer lock */
    try { if (this.port) await this.port.close(); } catch (e) { console.warn('port.close failed', e); }
    this._finish('Đã ngắt kết nối');
  }

  _finish(reason) {
    navigator.serial.removeEventListener('disconnect', this._onDisconnect);
    const had = this.port !== null;
    this.port = null;
    this.reader = null;
    if (had) this.onClose(reason);
  }
};
