// A script run on its own (`bro-headless there/one.js`): a relative path is looked for
// in the script's folder, and what is made by one lies there.
const cp = require('child_process');
const fs = require('fs');
const os = require('os');
const path = require('path');

const headless = [process.env.BRO_HEADLESS, process.execPath].filter(Boolean).find((p) => fs.existsSync(p));
assert(headless, 'a bro-headless binary');
const scratch = fs.mkdtempSync(path.join(os.tmpdir(), 'bro_script_alone_'));
const folder = path.join(scratch, 'there'), elsewhere = path.join(scratch, 'elsewhere');
fs.mkdirSync(folder); fs.mkdirSync(elsewhere);
fs.writeFileSync(path.join(folder, 'beside.txt'), 'beside it');
fs.writeFileSync(path.join(folder, 'part.js'), 'module.exports = "required";');
fs.writeFileSync(path.join(folder, 'one.js'), `
    const fs = require('fs');
    fs.mkdirSync('made/deep', { recursive: true });
    fs.writeFileSync('made/deep/a.json', JSON.stringify([fs.readFileSync('beside.txt', 'utf8'), require('./part.js')]));
`);

const made = path.join(folder, 'made', 'deep', 'a.json');
const r = cp.spawnSync(headless, [path.join(folder, 'one.js'), '-e', '1'], {
    cwd: elsewhere, encoding: 'utf8', env: { ...process.env, BRO_APP_HOME: path.join(scratch, 'home') } });
assert(fs.existsSync(made), 'it lies in the folder of the script: ' + (r.stderr || '').slice(-1500));
assert(fs.readFileSync(made, 'utf8') === '["beside it","required"]', fs.readFileSync(made, 'utf8'));
assert(fs.readdirSync(elsewhere).length === 0, 'and nothing where it was started');
fs.rmSync(scratch, { recursive: true, force: true });
