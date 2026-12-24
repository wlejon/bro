// The page's own partial raster (Engine::replayAppLayers) is its whole
// raster, pixel for pixel: what it draws in the damage is what a whole one has
// there. Runs tests/layout/page_partial_verify.js in a child
// bro-headless at 1280x800.

const cp = require('child_process');
const path = require('path');

const driver = path.join(process.env.BRO_APP_DIR, '..', 'layout', 'page_partial_verify.js');
const exeName = process.platform === 'win32' ? 'bro-headless.exe' : 'bro-headless';
const exe = path.join(process.env.BRO_EXE_DIR, exeName);
const r = cp.spawnSync(exe, ['--width', '1280', '--height', '800', process.env.BRO_APP_DIR, driver],
                       { encoding: 'utf8', env: process.env });
const out = (r.stdout || '') + (r.stderr || '');
const line = out.split(/\r?\n/).find((l) => l.includes('PAGE_PARTIAL'));
assert(r.status === 0, `the run passed (exit ${r.status})\n` +
       out.split(/\r?\n/).filter((l) => /ASSERT|PAGE_PARTIAL|ERROR/.test(l)).join('\n'));
if (line) console.log(line.slice(line.indexOf('PAGE_PARTIAL')));
