// import() of a written path, of a module that imports one with a top-level
// await: the program waits for both before it reads the namespace.
const ns = await import("./script_fixtures/import_waits/user.js");
assert(ns.B === 4, "B is " + ns.B);
