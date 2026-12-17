// Throws as it loads: the require() caller gets this RangeError as it was,
// and the module is not cached, so the next require runs it again.
globalThis.__throwsRan = (globalThis.__throwsRan || 0) + 1;
throw new RangeError('out of range ' + globalThis.__throwsRan);
