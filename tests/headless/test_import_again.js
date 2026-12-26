// import() of a path made at run time: the module runs once, every later
// import() of it gives the same namespace (by whatever spelling), live, and a
// CommonJS file gives its exports each time.
let done = false, failed = null;
const dir = "./script_fixtures/import_again/";
(async () => {
    const names = ["counted", "common"];
    const first = await import(dir + names[0] + ".js");
    assert(first.add((i) => i & 1) === 50, "add gave " + first.count);
    for (const path of [dir + names[0] + ".js", "./script_fixtures/../script_fixtures/import_again/" + names[0] + ".js"]) {
        const again = await import(path);
        assert(again === first, "another namespace for " + path);
        assert(again.count === 50, "count is " + again.count);
    }
    assert(globalThis.countedRuns === 1, "the module ran " + globalThis.countedRuns + " times");
    for (let i = 0; i < 2; i++) {
        const common = await import(dir + names[1] + ".js");
        assert(common.default && common.default.word === "common", "CommonJS import " + i);
    }
    let missing = null;
    await import(dir + "nothing" + ".js").catch((e) => { missing = e; });
    assert(missing instanceof Error, "a missing file did not reject");
})().then(() => { done = true; }, (e) => { failed = e; });
assert(waitUntil(() => done || failed, { timeoutMs: 10000 }), "never settled");
assert(!failed, String(failed && failed.stack));
