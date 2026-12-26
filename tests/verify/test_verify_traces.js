// What bro.verify.run reports can be done again: it starts from the state `reset` leaves, runs every
// issue's trace again before reporting it, says so when one does not come back, and keeps to its time.

document.body.innerHTML = `
<div style="padding:24px;background:#fff;color:#111;font-size:16px">
  <button id="add" style="padding:10px 16px">Add</button>
  <button id="sub" style="padding:10px 16px">Remove</button>
  <button id="ship" style="padding:10px 16px">Ship</button>
  <p id="n"></p>
</div>`;
let qty = 0;
const show = () => { document.getElementById('n').textContent = `Items: ${qty}`; };
document.getElementById('add').onclick = () => { qty++; show(); };
document.getElementById('sub').onclick = () => { if (qty > 0) qty--; show(); };
document.getElementById('ship').onclick = () => { if (qty === 2) qty = -1; show(); };
flush();

const reset = () => { qty = 0; show(); };
const base = {
    reset, seed: 7, ear: false, scene: false, extractState: () => ({ qty }),
    invariants: [{ name: 'not negative', check: (s) => s.qty >= 0 }],
};
const find = (rep) => rep.issues.find((i) => i.kind === 'invariant-violation');

// The app is left with two items: shipping them at once would look like a one-click fault.
for (const strategy of ['bfs', 'mcts', 'coverage']) {
    qty = 2;
    show();
    const rep = bro.verify.run({ ...base, strategy, maxSteps: 60, budgetMs: 20000 });
    const iss = find(rep);
    assert(iss, `${strategy}: the fault three clicks away is found (${rep.transitionsRun} steps, ${rep.elapsedMs} ms)`);
    assert(iss.reproduced === true, `${strategy}: ${JSON.stringify(iss)}`);
    assert(iss.minimalTrace.length === 3, `${strategy}: add, add, ship: ${JSON.stringify(iss.minimalTrace)}`);
}

// With snapshots, a state reached by going on from an earlier one is that state.
{
    const rep = bro.verify.run({ ...base, reset: undefined, strategy: 'mcts', maxSteps: 60, budgetMs: 20000,
        snapshot: () => qty, restore: (q) => { qty = q; show(); } });
    reset();
    for (const i of rep.issues) assert(i.reproduced === true, `snapshots: ${JSON.stringify(i)}`);
}

// Something reset does not put back: the fault is there once, and its trace does not bring it back.
{
    let broken = false, clicks = 0;
    const ship = document.getElementById('ship');
    const was = ship.onclick;
    ship.onclick = () => { broken = ++clicks === 1; };
    const rep = bro.verify.run({ ...base, strategy: 'bfs', maxSteps: 6, budgetMs: 20000,
        reset: () => { reset(); broken = false; }, extractState: () => ({ qty, broken }),
        invariants: [{ name: 'whole', check: (s) => !s.broken }] });
    ship.onclick = was;
    const iss = find(rep);
    assert(iss && iss.reproduced === false, `a fault that happens once: ${JSON.stringify(iss)}`);
}

// Without a way back to the start nothing is run again, and nothing is claimed.
{
    reset();
    const rep = bro.verify.run({ ...base, reset: undefined, strategy: 'coverage', maxSteps: 30, budgetMs: 20000,
        invariants: [{ name: 'under one', check: (s) => s.qty < 1 }] });
    const iss = find(rep);
    assert(iss && !('reproduced' in iss), `no reset: ${JSON.stringify(iss)}`);
}

// The time covers the replays and the shrinking: a run is over soon after it, whatever is left to do.
{
    const slow = { name: 'slow', check: (s) => { wallSleep(40); return s.qty < 1; } };
    const rep = bro.verify.run({ ...base, strategy: 'coverage', maxSteps: 1000, maxStates: 1000, budgetMs: 1500, invariants: [slow] });
    assert(rep.elapsedMs < 4500, `1500 ms asked for, ${rep.elapsedMs} ms taken`);
}

console.log('[OK] test_verify_traces');
