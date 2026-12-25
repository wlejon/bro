// URLPattern: named groups, wildcards, a base URL, and what is no pattern.
const books = new URLPattern({ pathname: '/books/:id(\\d+)' });
assert(books.test('https://example.com/books/42') && !books.test('https://example.com/books/x'), 'a group of digits');
assert(books.exec('https://example.com/books/42').pathname.groups.id === '42' && books.hasRegExpGroups, 'its value');
// (Unescaped, a ? after a name makes it optional.)
const files = new URLPattern('/files/*.:ext\\?q=:q', 'https://example.com');
const found = files.exec('https://example.com/files/a/b.png?q=1');
assert(found.pathname.groups[0] === 'a/b' && found.pathname.groups.ext === 'png' && found.search.groups.q === '1', 'a wildcard');
assert(files.exec('http://example.com/files/a.png?q=1') === null && files.hostname === 'example.com', 'another protocol');
assert(new URLPattern({ pathname: '/A' }, { ignoreCase: true }).test({ pathname: '/a' }), 'ignoreCase');
let error = null;
try { new URLPattern('/relative'); } catch (e) { error = e; }
assert(error instanceof TypeError, 'a relative one needs a base');
console.log('url pattern ok');
