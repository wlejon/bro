// A module loaded by import() that imports, back, the module the import() is
// written in: it gets that module's instance and every export of it.
//
// The host compiles each import() it answers as a stand-in entry,
// `import * as ns from "<specifier>"`, named after the referrer so that a
// relative specifier resolves from the referrer's folder. It used to be named
// AS the referrer: the loaded module's `import ... from "../registry.js"` then
// reached that stand-in (same path, the entry, no exports) and failed with
// "module .../registry.js has no export named 'helper'".
import { load } from "./script_fixtures/dynamic_back/registry.js";

let member = null, failed = null;
load("member").then((m) => { member = m; }, (e) => { failed = e; });
assert(waitUntil(() => member || failed, { timeoutMs: 10000 }), "import() never settled");
assert(!failed, "import() of a member that imports its registry back failed: " + (failed && failed.message));
assert(member.said === "registry:member", "member.said is " + member.said);
assert(member.sees === "registry function", "the member saw " + member.sees + " of its registry");
