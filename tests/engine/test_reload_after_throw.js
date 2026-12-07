// A reload after one that threw is judged on its own scripts. The script host
// keeps a failure flag of its own beside the engine's, and a page's scripts are
// judged failed when either is set; a reload cleared only the engine's, so one
// reload that threw (a syntax error saved mid-edit) left every reload after it
// reporting "a script of the reloaded page threw at its top level" with no
// error logged, until the app was restarted.
//
// Driven like test_reload_module_registry.js: an inner bro-headless boots a
// generated app that reloads itself twice, the second load throwing at its top
// level and the third clean.

const cp = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');

const root = path.join(os.tmpdir(), 'bro-reload-throw-' + process.pid);
const app = path.join(root, 'app');
fs.rmSync(root, { recursive: true, force: true });
fs.mkdirSync(app, { recursive: true });

const extraPath = path.join(app, 'extra.js');
fs.writeFileSync(path.join(app, 'index.html'),
    '<!DOCTYPE html><html><head><title>boot</title></head><body>' +
    '<script src="main.js"></script><script src="extra.js"></script></body></html>');
fs.writeFileSync(extraPath, '');
fs.writeFileSync(path.join(app, 'main.js'),
    'const stage = Number(process.env.BRO_RELOAD_THROW_STAGE || 0);\n' +
    'process.env.BRO_RELOAD_THROW_STAGE = String(stage + 1);\n' +
    'document.title = "stage" + stage;\n' +
    'if (stage === 0) {\n' +
    '  require("fs").writeFileSync(' + JSON.stringify(extraPath) + ', "throw new Error(\'second load throws\');\\n");\n' +
    '  location.reload();\n' +
    '} else if (stage === 1) {\n' +
    '  require("fs").writeFileSync(' + JSON.stringify(extraPath) + ', "");\n' +
    '  location.reload();\n' +
    '}\n');

const env = Object.assign({}, process.env);
delete env.BRO_RELOAD_THROW_STAGE;
const run = cp.spawnSync(process.execPath, [app, '-e', "console.log('TITLE=' + document.title)"],
                         { encoding: 'utf8', env });
const out = String(run.stdout) + String(run.stderr);
fs.rmSync(root, { recursive: true, force: true });

const title = /TITLE=(\S+)/.exec(out);
assert(title, 'inner run printed its title:\n' + out.slice(-1500));
assert(title[1] === 'stage2', 'the page reloaded twice, got ' + title[1] + '\n' + out.slice(-1500));
const failures = out.split('\n').filter((l) => l.indexOf('App reload failed') >= 0);
assert(/second load throws/.test(out), 'the second load threw:\n' + out.slice(-1500));
assert(failures.length === 1,
       'only the reload that threw is reported as failed, got ' + failures.length + ':\n' +
       failures.join('\n'));

console.log('a reload after one that threw is judged on its own OK');
