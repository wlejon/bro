// bro.pdf.print with `forms` (docs/pdf-api.js): controls as fields that can be
// filled in; and page labels, which are the numbers the pages say.

const style = document.createElement('style');
style.textContent = `
    body { width: auto; height: auto; font: 16px/20px sans-serif; }
    input, select, textarea { font: 16px sans-serif; }
    #text { text-align: right; color: #c00000; }
    #turned { transform: rotate(20deg); }
    #bare { appearance: none; width: 12px; height: 12px; }
    .roman { page: front; }
    .text { page: main; counter-reset: page 1; }
    @page { size: 6in 7in; margin: 48px; }
    @page front { @bottom-center { content: counter(page, lower-roman); } }
    @page main { @bottom-center { content: counter(page); } }
`;
document.head.appendChild(style);
const root = document.getElementById('root');
root.innerHTML = `
    <form>
        <p><label>Full name <input id="text" name="person.name" value="Zoë" maxlength="40" required></label></p>
        <p><label>City <input name="person.city" value="Oslo"></label></p>
        <p><label>Secret <input type="password" name="secret" value="swordfish"></label></p>
        <p><label>Notes <textarea name="notes" readonly>One
Two</textarea></label></p>
        <p><label>Land <select name="land"><option value="no">Norway</option><option value="pt" selected>Portugal</option><option disabled>Else</option></select></label></p>
        <p><label><input type="checkbox" name="extra" value="tea" checked> Tea</label> <label><input type="checkbox" name="extra" value="milk"> Milk</label></p>
        <p><label><input type="radio" name="size" value="s"> Small</label> <label><input type="radio" name="size" value="l" checked> Large</label></p>
        <p><input id="turned" name="turned" value="Aslant" aria-label="Turned"></p>
        <p><input id="bare" type="checkbox" name="bare" aria-label="Bare"> <input type="submit" value="Send"></p>
    </form>`;
flush();

const options = { forms: true, title: 'Form', language: 'en' };
const bytes = bro.pdf.print(document, options);
{
    const pdf = bro.pdf.open(bytes);
    const fields = pdf.fields, said = JSON.stringify(fields, null, 1);
    const named = (name) => fields.filter((f) => f.name === name);
    const one = (name) => { assert(named(name).length === 1, `one ${name} in ${said}`); return named(name)[0]; };

    const name = one('person.name');
    assert(name.type === 'text' && name.value === 'Zoë' && name.label === 'Full name', said);
    assert(name.required && !name.readOnly && name.maxLength === 40 && name.page === 1, said);
    assert(one('person.city').value === 'Oslo', said);
    assert(!one('secret').value, 'a password stays out of the file');
    assert(one('notes').multiline && one('notes').readOnly && one('notes').value === 'One\nTwo', said);
    const land = one('land');
    assert(land.type === 'choice' && [land.value].flat().join() === 'pt', said);
    assert(land.options.map((o) => `${o.value} ${o.text}`).join() === 'no Norway,pt Portugal', said);
    assert(one('extra').checked && one('extra').value === 'tea', said);
    assert(!one('extra-2').checked && one('extra-2').value === 'milk', 'boxes of one name are each their own');
    const size = named('size');
    assert(size.length === 2 && size.map((f) => `${f.value} ${f.checked}`).join() === 's false,l true', said);
    assert(named('turned').length === 0 && named('bare').length === 0 && fields.length === 9, `others are drawn: ${said}`);

    // As large as the control inside its border, in points.
    const { clientWidth, clientHeight } = document.getElementById('text');
    assert(Math.abs(name.width - clientWidth * 0.75) < 1 && Math.abs(name.height - clientHeight * 0.75) < 1,
        `${name.width} by ${name.height} of ${clientWidth} by ${clientHeight} px`);
    assert(pdf.page(1).text().includes('Aslant'), 'one that is turned is drawn');

    pdf.fill({ 'person.city': 'Lima', land: 'no', 'extra-2': true, size: 's' });
    const again = pdf.fields, now = (n) => again.filter((f) => f.name === n);
    assert(now('person.city')[0].value === 'Lima' && [now('land')[0].value].flat().join() === 'no', 'it can be filled in');
    assert(now('extra-2')[0].checked && now('size').map((f) => f.checked).join() === 'true,false', 'and its buttons pressed');
}

// ── As before without it, and the same each time ──
assert(bro.pdf.open(bro.pdf.print(document, { title: 'Form' })).fields.length === 0, 'no fields unless asked');
{
    const twice = bro.pdf.print(document, options);
    assert(twice.length === bytes.length && twice.every((b, i) => b === bytes[i]), 'the same bytes');
}

// ── To the standards ──
{
    const r = bro.pdf.validate(bro.pdf.print(document, { ...options, archive: true }), { as: ['PDF/A-2a', 'PDF/UA-1'] });
    assert(r.valid, JSON.stringify(r.problems, null, 1));
}

// ── Page labels ──
{
    const labels = () => {
        const pdf = bro.pdf.open(bro.pdf.print(document));
        return Array.from({ length: pdf.pageCount }, (_, i) => pdf.page(i + 1).label).join();
    };
    root.innerHTML = '<p>One</p><p style="break-before: page">Two</p>';
    flush();
    assert(['1,2', ','].includes(labels()), `plain numbers: ${labels()}`);
    root.innerHTML = `<div class="roman"><p>Preface</p><p style="break-before: page">More</p></div>
        <div class="text"><p>Chapter</p><p style="break-before: page">On</p></div>`;
    flush();
    assert(labels() === 'i,ii,1,2', `as the pages say: ${labels()}`);
}
