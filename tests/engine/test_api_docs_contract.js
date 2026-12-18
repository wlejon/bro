// Verifies that every top-level `bro.<ns>` namespace and `bro.<fn>` function
// declared in docs/bro.d.ts actually exists on `bro` at runtime.
// Catches phantom namespaces and doc-vs-binding drift.

(async function () {
    const fs = require('fs');
    const path = require('path');

    const repoRoot = path.resolve(bro.appDir, '..', '..');
    const dtsPath = path.join(repoRoot, 'docs', 'bro.d.ts');
    assert(fs.existsSync(dtsPath), 'docs/bro.d.ts exists at ' + dtsPath);

    const src = fs.readFileSync(dtsPath, 'utf8');
    const nsBlockMatch = src.match(/declare namespace bro \{([\s\S]*?)\n\}/);
    assert(nsBlockMatch !== null, 'found declare namespace bro block');
    const block = nsBlockMatch[1];

    const declaredNamespaces = [];
    const declaredFunctions = [];
    const declaredConsts = [];

    for (const line of block.split(/\r?\n/)) {
        let m = line.match(/^  export const ([A-Za-z_][A-Za-z0-9_]*): \{$/);
        if (m) {
            declaredNamespaces.push(m[1]);
            continue;
        }
        m = line.match(/^  export function ([A-Za-z_][A-Za-z0-9_]*)\(/);
        if (m) {
            declaredFunctions.push(m[1]);
            continue;
        }
        m = line.match(/^  export const ([A-Za-z_][A-Za-z0-9_]*): (?!\{)/);
        if (m) {
            declaredConsts.push(m[1]);
        }
    }

    assert(declaredNamespaces.length >= 50,
        'expected >=50 documented bro.* namespaces, got ' + declaredNamespaces.length);
    assert(declaredFunctions.length >= 8,
        'expected >=8 documented top-level bro.* functions, got ' + declaredFunctions.length);

    // Platform-specific namespaces that only exist on certain OSes.
    const platformOptional = new Set(['seat', 'wl', 'remote', 'steam']);

    const missingNs = [];
    for (const ns of declaredNamespaces) {
        if (platformOptional.has(ns)) continue;
        const val = bro[ns];
        if (val === undefined || val === null || (typeof val !== 'object' && typeof val !== 'function')) {
            missingNs.push(ns + ' (' + typeof val + ')');
        }
    }

    const missingFns = [];
    for (const fn of declaredFunctions) {
        if (typeof bro[fn] !== 'function') {
            missingFns.push(fn + ' (' + typeof bro[fn] + ')');
        }
    }

    const missingConsts = [];
    for (const c of declaredConsts) {
        if (bro[c] === undefined) {
            missingConsts.push(c);
        }
    }

    assert(missingNs.length === 0,
        'documented bro.* namespaces missing at runtime: ' + missingNs.join(', '));
    assert(missingFns.length === 0,
        'documented bro.* functions missing at runtime: ' + missingFns.join(', '));
    assert(missingConsts.length === 0,
        'documented bro.* constants missing at runtime: ' + missingConsts.join(', '));

    console.log(
        'PASS: test_api_docs_contract (' +
        declaredNamespaces.length + ' namespaces, ' +
        declaredFunctions.length + ' functions, ' +
        declaredConsts.length + ' constants verified)'
    );
})();
