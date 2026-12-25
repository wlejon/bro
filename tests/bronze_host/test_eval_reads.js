// eval() of text that only reads (eval_reads.cpp) is answered without a
// compile, and as a compile would answer it.
globalThis.evalReadsBox = {
    list: [{ text: 'first' }, { text: 'second' }],
    'odd name': 7,
    nothing: null,
    get bad() { throw new RangeError('from the getter'); },
};

function thrown(code) {
    try { eval(code); } catch (e) { return e; }
    return null;
}

assert(eval('evalReadsBox') === evalReadsBox, 'a global');
assert(eval(' evalReadsBox.list[1].text ; ') === 'second', 'a path of members');
assert(eval('evalReadsBox["odd name"]') === 7, 'a quoted member');
assert(eval('evalReadsBox.list.length') === 2, 'an array\'s length');
assert(eval('"abc".length') === 3 && eval("'abc'[1]") === 'b', 'members of a string');
assert(eval('evalReadsBox.missing') === undefined, 'a member that is not there');

const list = eval('[evalReadsBox.list[0], -1, 0x1F, 1.5e2, "s", null, true, undefined, []]');
assert(Array.isArray(list) && list.length === 9, 'an array literal');
assert(list[0] === evalReadsBox.list[0] && list[1] === -1 && list[2] === 31 && list[3] === 150, 'its first items');
assert(list[4] === 's' && list[5] === null && list[6] === true && list[7] === undefined, 'its other items');
assert(Object.is(eval('-0'), -0), 'negative zero');

assert(thrown('evalReadsBox.bad') instanceof RangeError, 'what a getter throws');
assert(thrown('evalReadsBox.nothing.x') instanceof TypeError, 'a member of null');
assert(thrown('evalReadsNoSuchGlobal') instanceof ReferenceError, 'a name that is no global');
assert(thrown('evalReadsBox.') instanceof SyntaxError, 'text that does not parse');

// Everything else is compiled.
assert(eval('evalReadsBox.list.length + 1') === 3, 'an operator');
assert(eval('evalReadsBox.list.map((x) => x.text).join()') === 'first,second', 'a call');
assert(eval('[1, , 3]').length === 3, 'a hole');
assert(eval('typeof evalReadsNoSuchGlobal') === 'undefined', 'typeof');
