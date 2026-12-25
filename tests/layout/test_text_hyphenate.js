// bro.text.hyphenate: the parts a word may be divided into, by the rules `hyphens: auto` goes by.
const whole = (w, lang) => bro.text.hyphenate(w, lang).join('');

for (const w of ['typography', 'considerable', 'Winter', '“considerable,”', 'a', '']) assert(whole(w) === w, `the parts of "${w}" are the word: ${JSON.stringify(bro.text.hyphenate(w))}`);

const parts = bro.text.hyphenate('considerable', 'en');
assert(parts.length > 1, 'a long word is divided: ' + JSON.stringify(parts));
assert(parts.every((p) => p.length > 0), 'no part is empty: ' + JSON.stringify(parts));
assert(JSON.stringify(bro.text.hyphenate('considerable')) === JSON.stringify(parts), 'English where no language is said');
assert(bro.text.hyphenate('cat').length === 1, 'a short word is not divided');

// A language there are no rules for: at soft hyphens only, and they stay.
assert(bro.text.hyphenate('considerable', 'xx').length === 1, 'no rules, no division');
const soft = bro.text.hyphenate('consid\u00aderable', 'xx');
assert(soft.length === 2 && soft.join('') === 'consid\u00aderable', 'divided at its soft hyphen: ' + JSON.stringify(soft));

console.log('PASS');
