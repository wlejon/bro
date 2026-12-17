const a = require('./lib/a.js');
postMessage(a.add(20, 22) + ':' + require('./lib/b.js').seenA);
