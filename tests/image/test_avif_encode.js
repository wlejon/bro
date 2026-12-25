// bro writes AVIF with an AV1 still encoder of its own. Every file here is read
// back by the decoder images go through (dav1d), so a wrong symbol anywhere
// shows as a wrong picture: exactly the same pixels where lossless was asked
// for, and close ones otherwise. The table at the end sets its sizes beside
// JPEG's and WebP's at the same distance from the original.

// A picture with what real ones have: slow gradients, a disc's edge, a fine
// pattern, noise, and hard lines as text has.
function picture(w, h, { alpha = false, noise = 6, seed = 7 } = {}) {
  const px = new Uint8Array(w * h * 4);
  let s = seed >>> 0;
  const rnd = () => ((s = (Math.imul(s, 1664525) + 1013904223) >>> 0) >>> 8) / 0xffffff;
  for (let y = 0; y < h; y++) {
    for (let x = 0; x < w; x++) {
      const i = (y * w + x) * 4;
      const u = x / w, v = y / h;
      let r = 60 + 150 * u + 20 * Math.sin(v * 9), g = 90 + 90 * v + 25 * Math.sin(u * 7 + v * 3), b = 190 - 120 * u * v;
      const d = Math.hypot(x - w * 0.6, y - h * 0.4) / Math.min(w, h);
      if (d < 0.25) { r = 220 - 300 * d; g = 80 + 100 * d; b = 50; }
      if (v > 0.7) { const t = 14 * Math.sin(x * 0.9) * Math.sin(y * 0.7); r += t; g += t; b += t; }
      if (u < 0.3 && v < 0.35 && ((x >> 1) % 5 === 0 || y % 11 === 0)) r = g = b = 20;
      const n = (rnd() - 0.5) * noise;
      const put = (k, c) => { px[i + k] = Math.max(0, Math.min(255, Math.round(c + n))); };
      put(0, r); put(1, g); put(2, b);
      px[i + 3] = alpha ? Math.max(0, Math.min(255, Math.round(255 * (1.3 - 2.2 * d)))) : 255;
    }
  }
  return px;
}

function rgbOf(px) {
  const out = new Uint8Array(px.length / 4 * 3);
  for (let i = 0, k = 0; i < px.length; i += 4) { out[k++] = px[i]; out[k++] = px[i + 1]; out[k++] = px[i + 2]; }
  return out;
}

// Over the colour channels, or over alpha alone.
function psnr(a, b, alpha = false) {
  let sum = 0, n = 0;
  for (let i = 0; i < a.length; i += 4) {
    for (let c = alpha ? 3 : 0; c < (alpha ? 4 : 3); c++) { const d = a[i + c] - b[i + c]; sum += d * d; n++; }
  }
  return sum ? 10 * Math.log10(255 * 255 * n / sum) : Infinity;
}

const firstOff = (a, b) => { for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return i; return -1; };

function back(bytes, w, h, what) {
  const img = bro.image.decodeOriented(bytes);
  assert(img.width === w && img.height === h, `${what}: reads back as ${img.width}x${img.height} ${img.error || ''}`);
  return img.pixels;
}

if (bro.image.canDecode('image/avif') !== 'probably') {
  skipTest('this build has no AV1 decoder: ' + bro.image.decodeSupport('image/avif').reason);
} else {
  // ── Lossless: the same bytes back ───────────────────────────────────────────
  for (const [w, h, depth, alpha, noise] of [
    [1, 1, 8, false, 0], [7, 5, 8, false, 4], [8, 8, 8, true, 0], [64, 64, 8, false, 6],
    [65, 33, 8, true, 6], [130, 97, 10, true, 3], [96, 80, 8, false, 255],
  ]) {
    const px = picture(w, h, { alpha, noise });
    const file = bro.image.encodeAvif(px, w, h, 4, { lossless: true, depth });
    const what = `lossless ${w}x${h}, ${depth} bit${alpha ? ', alpha' : ''}`;
    const at = firstOff(px, back(file, w, h, what));
    assert(at < 0, `${what}: byte ${at} differs`);
  }

  // ── Lossy, in every layout ─────────────────────────────────────────────────
  for (const [w, h] of [[1, 1], [3, 17], [31, 9], [100, 75], [200, 136]]) {
    for (const depth of [8, 10]) {
      for (const fullColour of [false, true]) {
        const px = picture(w, h, { alpha: true });
        const file = bro.image.encodeAvif(px, w, h, 4, { quality: 90, depth, fullColour });
        const what = `${w}x${h}, ${depth} bit, ${fullColour ? '4:4:4' : '4:2:0'}`;
        const got = back(file, w, h, what);
        const color = psnr(px, got), cover = psnr(px, got, true);
        // (Half the colour is gone in 4:2:0, which a picture three wide shows most.)
        assert(color > (fullColour ? 34 : w < 16 ? 22 : 28), `${what}: ${color.toFixed(1)} dB`);
        assert(cover > 36, `${what}: alpha ${cover.toFixed(1)} dB`);
        const info = bro.image.readHeifInfo(file);
        assert(info.mime === 'image/avif' && info.codec === 'av01' && info.bitDepth === depth && info.fullRange,
               `${what}: ${JSON.stringify(info)}`);
      }
    }
  }

  // Noise from end to end: large coefficients, coded the long way.
  {
    const px = picture(120, 90, { noise: 400 });
    const got = back(bro.image.encodeAvif(px, 120, 90, 4, { quality: 98, fullColour: true }), 120, 90, 'noise');
    assert(psnr(px, got) > 38, `noise at quality 98: ${psnr(px, got).toFixed(1)} dB`);
  }

  // One colour is a few bytes, and is that colour.
  {
    const px = new Uint8Array(256 * 256 * 4);
    for (let i = 0; i < px.length; i += 4) px.set([192, 48, 32, 255], i);
    const file = bro.image.encodeAvif(px, 256, 256, 4, { quality: 60 });
    const got = back(file, 256, 256, 'one colour');
    assert(file.length < 600, `one colour takes ${file.length} bytes`);
    assert([192, 48, 32, 255].every((v, k) => Math.abs(got[k] - v) <= 3), `one colour is ${got.slice(0, 4)}`);
  }

  // Large enough to be cut into tiles, each coded on its own.
  {
    const w = 1100, h = 1030;
    const px = picture(w, h);
    const file = bro.image.encodeAvif(px, w, h, 4, { quality: 80 });
    const db = psnr(px, back(file, w, h, 'tiles'));
    assert(db > 32, `tiles: ${db.toFixed(1)} dB`);
  }

  // Grey and RGB pixels.
  {
    const grey = new Uint8Array(40 * 30).map((_, i) => (i % 40) * 6);
    const got = back(bro.image.encodeAvif(grey, 40, 30, 1, { lossless: true }), 40, 30, 'grey');
    assert(grey.every((v, i) => got[i * 4] === v && got[i * 4 + 2] === v && got[i * 4 + 3] === 255), 'one channel is grey');
    const px = picture(40, 30);
    const rgb = back(bro.image.encodeAvif(rgbOf(px), 40, 30, 3, { lossless: true }), 40, 30, 'RGB');
    assert(firstOff(px, rgb) < 0, 'three channels are opaque RGB');
  }

  // ── What it refuses ─────────────────────────────────────────────────────────
  const refuses = (what, name, fn) => {
    let e = null;
    try { fn(); } catch (x) { e = x; }
    assert(e && e.name === name, `${what}: ${e ? e.name + ': ' + e.message : 'nothing thrown'}`);
  };
  const four = new Uint8Array(16);
  refuses('no width', 'RangeError', () => bro.image.encodeAvif(four, 0, 2, 4));
  refuses('two channels', 'RangeError', () => bro.image.encodeAvif(four, 2, 2, 2));
  refuses('too few bytes', 'RangeError', () => bro.image.encodeAvif(four, 3, 2, 4));
  refuses('12 bits', 'RangeError', () => bro.image.encodeAvif(four, 2, 2, 4, { depth: 12 }));
  refuses('quality 101', 'RangeError', () => bro.image.encodeAvif(four, 2, 2, 4, { quality: 101 }));
  refuses('floats', 'TypeError', () => bro.image.encodeAvif(new Float32Array(16), 2, 2, 4));

  // ── A canvas's ──────────────────────────────────────────────────────────────
  const canvas = document.createElement('canvas');
  canvas.width = 90;
  canvas.height = 70;
  const g = canvas.getContext('2d');
  g.fillStyle = '#2060c0';
  g.fillRect(0, 0, 90, 70);
  g.fillStyle = '#f0c020';
  g.fillRect(30, 20, 30, 30);
  const drawn = g.getImageData(0, 0, 90, 70).data;
  for (const type of ['image/avif', 'image/webp']) {
    const blobOf = (q) => new Promise((done) => canvas.toBlob(done, type, q));
    const blob = await blobOf(0.8);
    assert(blob && blob.type === type, `toBlob('${type}') gives ${blob && blob.type}`);
    const near = back(new Uint8Array(await blob.arrayBuffer()), 90, 70, type);
    assert(psnr(drawn, near) > 28, `${type} at 0.8: ${psnr(drawn, near).toFixed(1)} dB`);
    const whole = back(new Uint8Array(await (await blobOf(1)).arrayBuffer()), 90, 70, type);
    assert(firstOff(drawn, whole) < 0, `${type} at quality 1 loses nothing`);
    assert(canvas.toDataURL(type).startsWith(`data:${type};base64,`), `toDataURL('${type}')`);
  }
  const off = new OffscreenCanvas(32, 32);
  off.getContext('2d').fillRect(0, 0, 32, 32);
  assert((await off.convertToBlob({ type: 'image/avif' })).type === 'image/avif', 'convertToBlob makes an AVIF');

  // ── Size against distance, beside JPEG and WebP ─────────────────────────────
  const W = 320, H = 240;
  const photo = picture(W, H, { noise: 5 });
  const curve = (label, qualities, make) => {
    const points = qualities.map((q) => {
      const bytes = make(q);
      return { q, size: bytes.length, db: psnr(photo, back(bytes, W, H, label)) };
    });
    for (const p of points) console.log(`${label.padEnd(12)} q${String(p.q).padStart(3)}  ${String(p.size).padStart(7)} bytes  ${p.db.toFixed(2)} dB`);
    return points;
  };
  const jpeg = curve('jpeg', [30, 50, 70, 85, 95], (q) => bro.image.encodeJpeg(rgbOf(photo), W, H, 3, q));
  curve('webp', [30, 50, 70, 85, 95], (q) => bro.image.encodeSmall(photo, W, H, 4, 'webp', { quality: q }));
  const avif = curve('avif', [20, 40, 60, 80, 95], (q) => bro.image.encodeAvif(photo, W, H, 4, { quality: q }));
  curve('avif 10 bit', [20, 40, 60, 80, 95], (q) => bro.image.encodeAvif(photo, W, H, 4, { quality: q, depth: 10 }));
  curve('avif 4:4:4', [20, 40, 60, 80, 95], (q) => bro.image.encodeAvif(photo, W, H, 4, { quality: q, fullColour: true }));
  for (let i = 1; i < avif.length; i++) {
    assert(avif[i].size > avif[i - 1].size && avif[i].db > avif[i - 1].db,
           `more quality is more bytes and a nearer picture: q${avif[i].q}`);
  }
  // The JPEG size at an AVIF's distance, between the two JPEGs round it.
  let compared = 0;
  for (const a of avif) {
    for (let i = 1; i < jpeg.length; i++) {
      const lo = jpeg[i - 1], hi = jpeg[i];
      if (a.db < lo.db || a.db > hi.db) continue;
      const t = (a.db - lo.db) / (hi.db - lo.db);
      const same = Math.exp(Math.log(lo.size) * (1 - t) + Math.log(hi.size) * t);
      console.log(`at ${a.db.toFixed(2)} dB an AVIF is ${(100 * a.size / same).toFixed(0)}% of a JPEG`);
      // (Colour at half size bounds what 4:2:0 can reach: near that bound bytes buy nothing.)
      if (a.q < 90) assert(a.size < same, `an AVIF of ${a.db.toFixed(1)} dB is ${a.size} bytes, a JPEG ${same.toFixed(0)}`);
      compared++;
      break;
    }
  }
  assert(compared > 0, 'some AVIF lies between two of the JPEGs');
}
