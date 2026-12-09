// Verify bro.lua (brasslua on the shared Brass GC heap) end-to-end.
assert(bro.lua && bro.lua.available === true, 'bro.lua must be available');

// 1. Direct evaluation & multi-return
const sum = bro.lua.eval('return 19 + 23');
assert(sum === 42, 'bro.lua.eval basic arithmetic: ' + sum);

const multi = bro.lua.eval('return 7, "ok", true', { multiReturn: true });
assert(Array.isArray(multi) && multi.length === 3 && multi[0] === 7 && multi[1] === 'ok' && multi[2] === true,
    'multiReturn: ' + JSON.stringify(multi));

// 2. One-Heap JS <-> Lua shared object mutation
const state = { x: 10, y: 20, label: 'init' };
bro.lua.setGlobal('jsState', state);
const after = bro.lua.eval(`
    jsState.x = jsState.x + 15
    jsState.y = jsState.y * 2
    jsState.label = "from-lua"
    return jsState.x + jsState.y
`);
assert(after === 65, 'Lua mutated JS object sum: ' + after);
assert(state.x === 25 && state.y === 40 && state.label === 'from-lua',
    'JS sees in-place mutation from Lua on shared heap: ' + JSON.stringify(state));

// 3. Lua 5.4 coroutines across multiple JS-driven ticks + execution tiers
for (const tier of ['interp', 'baseline', 'auto']) {
    const r = bro.lua.eval(`
        local co = coroutine.create(function()
            local acc = 0
            for i = 1, 5 do
                acc = acc + i
                coroutine.yield(acc)
            end
            return acc
        end)
        local last = 0
        for step = 1, 5 do
            local ok, v = coroutine.resume(co)
            assert(ok)
            last = v
        end
        return last
    `, { tier, sourceName: 'coro_' + tier });
    assert(r === 15, 'coroutine result under tier ' + tier + ': ' + r);
}

// 4. getGlobal + memoryKb + clean error propagation
bro.lua.eval('my_global_num = 1234');
assert(bro.lua.getGlobal('my_global_num') === 1234, 'getGlobal roundtrip');
assert(typeof bro.lua.memoryKb() === 'number' && bro.lua.memoryKb() >= 0, 'memoryKb returns number');

let caught = false;
try {
    bro.lua.eval('this is not valid lua !!!');
} catch (e) {
    caught = true;
}
assert(caught, 'Lua syntax error must throw JS exception');

console.log('test_bro_lua OK');
