// An image that is not there, or is none, is named in the log, once: a blank
// box on the page says nothing of why.

const { spawnSync } = require('child_process'), fs = require('fs'), os = require('os'), path = require('path');

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'bro-missing-image-'));
try {
    fs.writeFileSync(path.join(dir, 'torn.png'), 'this is no picture');
    fs.writeFileSync(path.join(dir, 'index.html'), `<img src="gone.png"><img src="gone.png"><img src="torn.png"><img src=""><img>
<div style="width: 9px; height: 9px; background: url(away.png)"></div>`);
    const script = path.join(dir, 'look.js');
    fs.writeFileSync(script, `for (const i of document.images) waitUntil(() => i.complete); flush(); screenshot(${JSON.stringify(path.join(dir, 'page.png').replace(/\\/g, '/'))});`);
    const run = spawnSync(process.execPath, [dir, script], { encoding: 'utf8', timeout: 60000 });
    const told = (run.stdout + run.stderr).split('\n').filter((l) => l.includes('an image cannot be shown'));
    for (const name of ['gone.png', 'torn.png', 'away.png']) {
        assert(told.filter((l) => l.includes(name)).length === 1, `${name} is told of once: ${JSON.stringify(told)}`);
    }
    assert(told.length === 3, `and nothing else: ${JSON.stringify(told)}`);
} finally {
    fs.rmSync(dir, { recursive: true, force: true });
}

console.log('test_missing_image_is_told: passed');
