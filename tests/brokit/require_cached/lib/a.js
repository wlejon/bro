// Cycle: b requires a while a is still loading and sees its partial exports.
exports.loading = true;
const b = require('./b.js');
exports.seenB = b.name;
exports.add = (x, y) => x + y;
exports.loading = false;
