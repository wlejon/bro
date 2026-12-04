// An external module ENTRY of the page whose top level awaits, for
// tests/headless/test_module_tla_entry_shared.js.
//
// It is still suspended at its `await` when a driver script starts (the
// timer outlasts the page's first frame), so it has not yet published itself
// to the realm's module registry. A driver importing it must wait for it to
// finish and bind this instance, not compile and run a second one. Every
// driver of this page waits for it, so the timer is kept shorter than
// module_entry's 50 ms one, which test_module_live_bindings.js reads before.
// `__moduleTlaRuns` counts evaluations of this top level.
globalThis.__moduleTlaRuns = (globalThis.__moduleTlaRuns || 0) + 1;

export let phase = "awaiting";

await new Promise((resolve) => setTimeout(resolve, 20));

phase = "done";

export function setPhase(v) {
  phase = v;
}
