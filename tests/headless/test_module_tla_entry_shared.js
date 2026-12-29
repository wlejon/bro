// A driver script importing a page module that is still at a top-level
// `await` gets the page's instance once it has finished.
//
// The driver waits for the page's modules to finish, as an importer of a module
// still evaluating asynchronously waits for it; with a second instance of one an
// app with an `await` at its top would boot twice, one copy drawing beside the
// other.
import { phase, setPhase } from "/app/module_tla/main.js";

assert(
  globalThis.__moduleTlaRuns === 1,
  "module_tla/main.js top level ran " + globalThis.__moduleTlaRuns +
    " times; the driver must bind the page's instance"
);

assert(phase === "done", "the page module's top level had not finished: phase is " + phase);

setPhase("driven");
assert(phase === "driven", "the module's `let` did not update here: " + phase);

console.log("MODULE TLA ENTRY SHARED OK");
