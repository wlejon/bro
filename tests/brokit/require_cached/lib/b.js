const a = require('./a.js');
exports.name = 'b';
exports.seenA = a.loading ? 'partial' : 'done';
