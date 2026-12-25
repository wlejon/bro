// Dates and times typed into their fields: a press on one takes the whole of
// it, what is typed is read as people write it, and what is no date goes back
// to the last one when the field is left.

document.body.innerHTML = '<style>input { display: block; width: 220px; height: 26px; margin: 4px; }</style>' +
    '<input id=d type=date><input id=t type=time><input id=l type=datetime-local><input id=m type=month><input id=w type=week><input id=other>';
flush();
const by = (id) => document.getElementById(id), heard = [];
for (const type of ['input', 'change']) document.body.addEventListener(type, (e) => heard.push(`${type}:${e.target.value}`));
const press = (id, dx = 14) => { const r = by(id).getBoundingClientRect(); mouseMove(r.left + dx, r.top + 13); mouseDown(r.left + dx, r.top + 13); mouseMove(r.left + dx + 1, r.top + 13); mouseUp(r.left + dx + 1, r.top + 13); advanceTime(700); };
const leave = () => press('other');
const type = (id, text) => { press(id); for (const c of text) textInput(c); const now = by(id).value; leave(); return [now, by(id).value]; };

const written = {
    d: [['2026-07-02', '2026-07-02'], ['20260703', '2026-07-03'], ['2026-7-4', '2026-07-04'], ['2026/07/05', '2026-07-05'], ['25/12/2026', '2026-12-25'],
        ['12.25.2026', '2026-12-25'], ['6 July 2026', '2026-07-06'], ['Jul 7, 2026', '2026-07-07'], ['8 aug 26', '2026-08-08'], ['25122026', '2026-12-25']],
    t: [['14:30', '14:30'], ['1430', '14:30'], ['9:05', '09:05'], ['930', '09:30'], ['2:30 pm', '14:30'], ['12 am', '00:00'], ['2:30 p.m.', '14:30'], ['14h30', '14:30']],
    l: [['2026-07-02 14:30', '2026-07-02T14:30'], ['2 July 2026 2:30 pm', '2026-07-02T14:30'], ['20260702T0915', '2026-07-02T09:15']],
    m: [['2026-07', '2026-07'], ['July 2026', '2026-07'], ['8/2026', '2026-08']],
    w: [['2026-W27', '2026-W27'], ['2026 w9', '2026-W09'], ['week 10 2026', '2026-W10']],
};
for (const [id, all] of Object.entries(written)) {
    for (const [text, want] of all) {
        const [now, then] = type(id, text);
        assert(now === want && then === want, `${id} "${text}" is ${want}: ${now}, ${then}`);
    }
}

// Which of 2/7 is the month goes by the viewer's language.
const first = /^2/.test(new Date(2026, 1, 7, 12).toLocaleDateString()) ? '2026-02-07' : '2026-07-02';
assert(type('d', '2/7/2026')[1] === first, `2/7/2026 here is ${first}: ${by('d').value}`);

// What is no date, or half of one.
by('d').value = '2026-12-25'; flush();
for (const text of ['31/31/2026', 'soon', '2026-02-30', '2026-1']) {
    heard.length = 0;
    const [now, then] = type('d', text);
    assert(now === '' && then === '2026-12-25', `"${text}" is no date, and the last one is back: ${now}, ${then}`);
    assert(heard.at(-1) === 'change:2026-12-25', `and the page is told: ${heard.join()}`);
}
heard.length = 0;
press('d'); leave();
assert(by('d').value === '2026-12-25' && !heard.length, 'a look at it changes nothing');

// Emptied is empty.
press('d'); keyDown('Delete'); keyUp('Delete'); leave();
assert(by('d').value === '' && heard.at(-1) === 'change:', `deleted: ${by('d').value} ${heard.join()}`);

// A second press puts the caret where it falls, so that one figure can be changed.
by('d').value = '2026-12-25'; flush();
press('d'); press('d', 150); keyDown('Backspace'); keyUp('Backspace'); textInput('6');
assert(by('d').value === '2026-12-26', `one figure: ${by('d').value}`);
leave();

// By script or by Tab it is all taken too.
by('d').focus(); flush();
for (const c of '2027-01-02') textInput(c);
assert(by('d').value === '2027-01-02', `focus(): ${by('d').value}`);
keyDown('Enter'); keyUp('Enter');
assert(heard.at(-1) === 'change:2027-01-02', `Enter says so: ${heard.at(-1)}`);

console.log('date typing: ok');
