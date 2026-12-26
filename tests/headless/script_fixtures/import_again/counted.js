globalThis.countedRuns = (globalThis.countedRuns || 0) + 1;
export let count = 0;
export function add(each) { for (let i = 0; i < 100; i++) count += each(i); return count; }
