// Web fonts: WOFF and WOFF2 in @font-face (a file, a data: URL, format() and
// tech() hints) and from bytes in FontFace. The files are made here from a TTF,
// their tables compressed as they are; bro_woff_test packs with WOFF2's glyph
// transforms.

const fs = require('fs');
const path = require('path');
const zlib = require('zlib');

const dir = path.join(process.env.BRO_APP_DIR, '..', 'style', 'font_face_app', 'ui', 'fonts');
const ttf = fs.readFileSync(path.join(dir, fs.readdirSync(dir).filter((n) => /\.ttf$/i.test(n)).sort()[0]));

function u32(v) { return [(v >>> 24) & 255, (v >>> 16) & 255, (v >>> 8) & 255, v & 255]; }
function u16(v) { return [(v >>> 8) & 255, v & 255]; }
const view = new DataView(ttf.buffer, ttf.byteOffset, ttf.byteLength);
const tables = [];
for (let i = 0; i < view.getUint16(4); i++) {
  const at = 12 + 16 * i;
  tables.push({ tag: ttf.subarray(at, at + 4), sum: view.getUint32(at + 4),
    bytes: ttf.subarray(view.getUint32(at + 8), view.getUint32(at + 8) + view.getUint32(at + 12)) });
}
const name = (t) => t.tag.toString('latin1');

function woff1() {
  let at = 44 + 20 * tables.length;
  const directory = [], data = [];
  for (const t of tables) {
    let packed = zlib.deflateSync(t.bytes);
    if (packed.length >= t.bytes.length) packed = t.bytes;
    directory.push(...t.tag, ...u32(at), ...u32(packed.length), ...u32(t.bytes.length), ...u32(t.sum));
    const padded = Buffer.alloc((packed.length + 3) & ~3);
    padded.set(packed);
    data.push(padded);
    at += padded.length;
  }
  return Buffer.concat([Buffer.from([0x77, 0x4f, 0x46, 0x46, ...ttf.subarray(0, 4), ...u32(at), ...u16(tables.length), 0, 0,
    ...u32(ttf.length), 0, 1, 0, 0, ...new Array(20).fill(0), ...directory]), ...data]);
}

function base128(v) {
  const out = [v & 127];
  while ((v >>>= 7)) out.unshift(128 | (v & 127));
  return out;
}
function woff2() {
  const order = tables.filter((t) => name(t) !== 'loca');
  order.splice(order.findIndex((t) => name(t) === 'glyf') + 1, 0, tables.find((t) => name(t) === 'loca'));
  const directory = [];
  for (const t of order) {
    const outlines = name(t) === 'glyf' || name(t) === 'loca';   // (3: not transformed)
    directory.push(63 | (outlines ? 3 << 6 : 0), ...t.tag, ...base128(t.bytes.length));
  }
  const packed = zlib.brotliCompressSync(Buffer.concat(order.map((t) => t.bytes)), { params: { [zlib.constants.BROTLI_PARAM_QUALITY]: 5 } });
  return Buffer.concat([Buffer.from([0x77, 0x4f, 0x46, 0x32, ...ttf.subarray(0, 4), ...u32(48 + directory.length + packed.length),
    ...u16(order.length), 0, 0, ...u32(ttf.length), ...u32(packed.length), 0, 1, 0, 0, ...new Array(20).fill(0), ...directory]), packed]);
}

const root = document.createElement('div');
document.body.appendChild(root);
function width(family) {
  root.innerHTML = `<span style="font: 40px ${family}, monospace">iiiiWWWW</span>`;
  return root.firstChild.getBoundingClientRect().width;
}
function rule(family, src) {
  const style = document.createElement('style');
  style.textContent = `@font-face { font-family: ${family}; src: ${src}; }`;
  document.head.appendChild(style);
  return width(family);
}
const url = (file) => file.replace(/\\/g, '/');
const mono = width('NoSuchFamily');
const plain = rule('Plain', `url("${url(path.join(dir, fs.readdirSync(dir).filter((n) => /\.ttf$/i.test(n)).sort()[0]))}")`);
assert(Math.abs(plain - mono) > 5, 'the TTF itself');
const close = (w) => Math.abs(w - plain) < 0.01;

for (const [kind, bytes] of [['woff', woff1()], ['woff2', woff2()]]) {
  const face = new FontFace('Bytes' + kind, bytes);
  assert(face.status === 'loaded', kind + ': FontFace from bytes');
  document.fonts.add(face);
  assert(close(width('Bytes' + kind)), kind + ': and it is drawn');

  const data = `data:font/${kind};base64,${bytes.toString('base64')}`;
  assert(close(rule('Data' + kind, `url("${data}") format("${kind}")`)), kind + ': a data: URL');
  assert(close(rule('Bare' + kind, `url(${data}) format(${kind})`)), kind + ': one without quotes');

  const file = path.join(require('os').tmpdir(), `bro-test-${process.pid}.${kind}`);
  fs.writeFileSync(file, bytes);
  assert(close(rule('File' + kind, `url("${url(file)}") format("${kind}") tech(variations)`)), kind + ': a file, with hints');
  fs.unlinkSync(file);

  // What a hint rules out is not tried, and what follows it is.
  assert(rule('Not' + kind, `url("${data}") format("embedded-opentype")`) === mono, kind + ': a format there is not');
  assert(rule('NoTech' + kind, `url("${data}") format("${kind}") tech(incremental-patch)`) === mono, kind + ': a tech there is not');
  assert(close(rule('Second' + kind, `url("no/such.${kind}") format("${kind}"), url("${data}") format("${kind}")`)), kind + ': the second source');

  // Cut or damaged it is no font.
  for (let n = 0; n < bytes.length; n += Math.ceil(bytes.length / 12)) {
    assert(new FontFace('Cut', bytes.subarray(0, n)).status === 'error', kind + ': cut at ' + n);
  }
  for (let k = 1; k < 30; k++) {
    const damaged = Buffer.from(bytes);
    for (let i = k; i < damaged.length; i += 1 + k * 97) damaged[i] ^= k * 7;
    new FontFace('Damaged', damaged).loaded.catch(() => {});
  }
}
console.log('woff: ok');
