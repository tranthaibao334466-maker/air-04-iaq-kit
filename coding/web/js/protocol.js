/*
 * protocol.js - Parse one text line from the ESP32 into a message object.
 *
 *   "@{json}"            -> the JSON object (t = hello | d | pm | ev | ack | st)
 *   "12,812,26.4,61.2"   -> legacy CSV from older firmware -> {t:"d", legacy:true}
 *   anything else        -> {t:"log", text}
 */
window.IAQ = window.IAQ || {};

IAQ.parseLine = function (line) {
  const text = line.replace(/\r$/, '');
  if (text.startsWith('@{')) {
    try {
      const msg = JSON.parse(text.slice(1));
      if (msg && typeof msg.t === 'string') return msg;
    } catch (e) {
      /* fall through: show as log */
    }
    return { t: 'log', text, bad: true };
  }
  const m = /^(\d+),(\d+),(-?\d+(?:\.\d+)?),(\d+(?:\.\d+)?)$/.exec(text.trim());
  if (m) {
    return {
      t: 'd', legacy: true,
      ms: Number(m[1]) * 1000, lab_ms: -1,
      co2: Number(m[2]), temp: Number(m[3]), rh: Number(m[4]),
    };
  }
  return { t: 'log', text };
};
