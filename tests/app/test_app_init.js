// Tests for `bro --version`, `bro --list-templates`, and `bro --init` CLI
// scaffolding, plus booting the newly added `physics` starter skeleton.

const cp = require('child_process');
const fs = require('fs');
const path = require('path');
const os = require('os');

const isWin = process.platform === 'win32';
const headless = [process.env.BRO_HEADLESS, process.execPath].filter(Boolean).find((p) => fs.existsSync(p));
assert(headless, 'a bro-headless binary');
const binDir = path.dirname(headless);
const windowed = path.join(binDir, isWin ? 'bro.exe' : 'bro');

if (!fs.existsSync(windowed)) {
    skipTest('no windowed bro beside ' + headless);
} else {
    run();
}

function run() {
    const scratch = path.join(os.tmpdir(), 'bro_init_test_' + process.pid + '_' + Date.now());
    fs.mkdirSync(scratch, { recursive: true });

    const runCli = (args) => cp.spawnSync(windowed, args, {
        cwd: scratch,
        encoding: 'utf8',
    });

    try {
        // 1. --version
        const ver = runCli(['--version']);
        assert(ver.status === 0, '--version exit 0: ' + ver.stderr);
        assert(ver.stdout.trim().startsWith('bro '), '--version output: ' + ver.stdout);

        // 2. --list-templates
        const list = runCli(['--list-templates']);
        assert(list.status === 0, '--list-templates exit 0: ' + list.stderr);
        for (const tmpl of ['blank', 'canvas2d', 'physics', 'scene3d', 'ai', 'headless-tool']) {
            assert(list.stdout.includes(tmpl + '\t'), 'template listed: ' + tmpl + '\n' + list.stdout);
        }

        // 3. --init default (blank)
        const helloDir = path.join(scratch, 'my-hello');
        const initBlank = runCli(['--init', helloDir]);
        assert(initBlank.status === 0, '--init blank exit 0: ' + initBlank.stderr);
        assert(fs.existsSync(path.join(helloDir, 'index.html')), 'blank index.html');
        assert(fs.existsSync(path.join(helloDir, 'jsconfig.json')), 'blank jsconfig.json');
        assert(fs.existsSync(path.join(helloDir, 'AGENTS.md')), 'blank AGENTS.md');
        assert(fs.existsSync(path.join(helloDir, 'tests', 'verify.js')), 'blank tests/verify.js');
        const blankManifest = JSON.parse(fs.readFileSync(path.join(helloDir, 'bro.json'), 'utf8'));
        assert(blankManifest.name === 'my-hello', 'manifest name updated: ' + blankManifest.name);
        assert(blankManifest.title === 'my-hello', 'manifest title updated: ' + blankManifest.title);
        const verifyBlank = cp.spawnSync(headless, [helloDir, path.join(helloDir, 'tests', 'verify.js')], {
            cwd: scratch,
            encoding: 'utf8',
        });
        assert(verifyBlank.status === 0, 'blank tests/verify.js failed:\n' + verifyBlank.stdout + '\n' + verifyBlank.stderr);

        // 4. Refuse non-empty directory
        const refuse = runCli(['--init', helloDir]);
        assert(refuse.status !== 0, '--init should fail on non-empty dir');

        // 5. Refuse unknown template
        const badTmpl = runCli(['--init', path.join(scratch, 'bad'), '--template', 'nonexistent']);
        assert(badTmpl.status !== 0, '--init should fail on unknown template');

        // 6. --init --template physics and boot it in bro-headless
        const physDir = path.join(scratch, 'phys-demo');
        const initPhys = runCli(['--init', physDir, '--template', 'physics']);
        assert(initPhys.status === 0, '--init physics exit 0: ' + initPhys.stderr);
        assert(fs.existsSync(path.join(physDir, 'app.js')), 'physics app.js');

        const boot = cp.spawnSync(headless, [physDir, '-e', 'advanceTime(100); console.log("PHYS_OK:" + document.title);'], {
            cwd: scratch,
            encoding: 'utf8',
        });
        assert(boot.status === 0, 'physics skeleton headless boot failed:\n' + boot.stdout + '\n' + boot.stderr);
        assert((boot.stdout + boot.stderr).includes('PHYS_OK:'), 'expected PHYS_OK output');

        console.log('test_app_init: PASS');
    } finally {
        fs.rmSync(scratch, { recursive: true, force: true });
    }
}
