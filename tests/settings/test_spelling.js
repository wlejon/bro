// bro.spelling: the system's spell checker, where the system has one.
const { languages, language } = bro.spelling;
assert(Array.isArray(languages), 'languages is a list');
assert(language === '' || languages.includes(language), `the viewer's language is one of them: ${language}`);

const english = languages.find((l) => /^en\b/i.test(l));
if (english) {
    const wrong = bro.spelling.wrong(['the', 'teh', 'house', 'huose', "don't"], english);
    assert(JSON.stringify(wrong) === '["teh","huose"]', `wrong: ${JSON.stringify(wrong)}`);
    const again = bro.spelling.wrong(['the', 'the', 'The', '', 'teh', 'teh', 'cat'], english);
    assert(JSON.stringify(again) === '["teh","teh"]', `words there twice: ${JSON.stringify(again)}`);
    // Many at once say what each says alone, also where wrong ones stand side by side.
    const many = Array.from({ length: 500 }, (_, i) => ['the', 'teh', 'huose', 'house', 'recieve'][i % 5]);
    const found = bro.spelling.wrong(many, english);
    assert(JSON.stringify(found) === JSON.stringify(many.filter((w) => w !== 'the' && w !== 'house')), `of 500: ${found.length}`);
    assert(bro.spelling.suggest('teh', english)[0] === 'the', `teh: ${bro.spelling.suggest('teh', english)}`);
    assert(bro.spelling.suggest('huose', english).includes('house'), `huose: ${bro.spelling.suggest('huose', english)}`);
    assert(bro.spelling.wrong(['teh'], 'en-ZZ').length === 1, 'the nearest English serves for another');
}
assert(bro.spelling.wrong(['teh'], 'xx').length === 0, 'a language it has not finds nothing wrong');
assert(bro.spelling.suggest('teh', 'xx').length === 0, 'and suggests nothing');
assert(bro.spelling.wrong([]).length === 0, 'no words');

let thrown = null;
try { bro.spelling.wrong('teh'); } catch (e) { thrown = e; }
assert(thrown instanceof TypeError, 'a string is not a list of words');
console.log(`spelling: ${languages.length} languages, ${language || 'none'} for the viewer`);
