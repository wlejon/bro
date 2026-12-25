// valueAsNumber, valueAsDate, stepUp, stepDown (host_input_numbers.cpp); a cloned <select>'s value.
const make = (type, value, attrs = {}) => { const e = document.createElement('input'); e.type = type; for (const [k, v] of Object.entries(attrs)) e.setAttribute(k, v); e.value = value; return e; };
const threw = (f) => { try { f(); return ''; } catch (e) { return e.name; } };
const same = (a, b, what) => assert(Object.is(a, b), `${what}: ${a}, not ${b}`);
same(make('number', '2.5').valueAsNumber, 2.5, 'number');
same(make('range', '18', { min: 1, max: 80 }).valueAsNumber, 18, 'range');
same(make('number', '').valueAsNumber, NaN, 'empty');
same(make('text', '5').valueAsNumber, NaN, 'text');
same(make('date', '2026-12-24').valueAsNumber, Date.UTC(2026, 11, 24), 'date');
same(make('month', '2026-12').valueAsNumber, 56 * 12 + 11, 'month');
same(make('week', '2026-W01').valueAsNumber, Date.UTC(2025, 11, 29), 'week');
same(make('time', '13:05:30').valueAsNumber, ((13 * 60 + 5) * 60 + 30) * 1000, 'time');
same(make('datetime-local', '2026-12-24T13:05').valueAsNumber, Date.UTC(2026, 11, 24, 13, 5), 'local');
same(make('date', '2026-12-24').valueAsDate.toISOString(), '2026-12-24T00:00:00.000Z', 'as a Date');
assert(make('number', '1').valueAsDate === null, 'a number is no Date');
for (const [type, v] of [['date', '2026-02-28'], ['month', '1969-03'], ['week', '2020-W53'], ['time', '07:08'], ['datetime-local', '1965-05-06T07:08'], ['number', '0.1']]) {
    const e = make(type, v), n = e.valueAsNumber; e.value = ''; e.valueAsNumber = n; same(e.value, v, type + ' there and back');
}
const d = make('date', ''); d.valueAsDate = new Date(Date.UTC(2024, 1, 29)); same(d.value, '2024-02-29', 'set by a Date'); d.valueAsDate = null; same(d.value, '', 'and cleared');
assert(threw(() => { make('text', '').valueAsNumber = 1; }) === 'InvalidStateError', 'text throws');
const s = make('number', '0.2', { step: 0.1, max: 0.45 }); s.stepUp(); same(s.value, '0.3', 'up'); s.stepUp(5); same(s.value, '0.4', 'up to max'); s.stepDown(2); same(s.value, '0.2', 'down');
const o = make('number', '7', { step: 5 }); o.stepUp(); same(o.value, '10', 'to the next step');
const st = (value, attrs, n = 1, type = 'number') => { const e = make(type, value, attrs); n > 0 ? e.stepUp(n) : e.stepDown(-n); return e.value; };
same(st('3', { min: 7 }, -1), '3', 'down from under the min'); same(st('', { min: 7 }, -1), '7', 'from nothing, to the min');
same(st('0', { min: 10, max: 5 }), '0', 'no range'); same(st('0', { step: 3, max: 7 }, 3), '6', 'the last step under the max'); same(st('20:13', { min: '21:13' }, -1, 'time'), '20:13', 'a time');
assert(threw(() => { d.valueAsDate = {}; }) === 'TypeError' && threw(() => { make('text', '').valueAsNumber = Infinity; }) === 'TypeError', 'neither a Date nor finite');
const w = make('date', '2026-12-31'); w.stepUp(); same(w.value, '2027-01-01', 'a day');

const t = document.createElement('template');
t.innerHTML = '<li><select><option>a</option><optgroup label=g><option>b</option></optgroup></select></li>';
const li = t.content.firstElementChild.cloneNode(true), sel = li.firstElementChild;
sel.value = 'b';
assert(sel.value === 'b' && sel.selectedIndex === 1, 'set on a clone: ' + sel.value + sel.selectedIndex);
document.body.append(li); flush();
assert(sel.value === 'b' && sel.selectedIndex === 1, 'and still once laid out: ' + sel.value + sel.selectedIndex);

// Enter on a radio submits; modifiers by name; a popover in a dark page.
document.body.innerHTML = '<form><input type=radio name=f id=r><button id=ok>OK</button></form>'; flush();
let by = null; document.querySelector('form').addEventListener('submit', (e) => { e.preventDefault(); by = e.submitter?.id; });
document.getElementById('r').focus(); keyDown('Enter'); keyUp('Enter');
assert(by === 'ok', 'submitted by ' + by);
document.body.innerHTML = '<dialog id=d><form method=dialog><input id=t required><input type=radio id=r2><button id=no value=no formnovalidate>No</button><button id=yes value=yes>Yes</button></form></dialog>';
const dlg = document.getElementById('d'), press = (id) => document.getElementById(id).click(); let closes = 0;
dlg.addEventListener('close', () => closes++);
dlg.showModal(); flush(); press('yes'); assert(dlg.open, 'not while it is invalid');
press('no'); assert(!dlg.open && dlg.returnValue === 'no', 'method=dialog closes it: ' + dlg.returnValue);
dlg.showModal(); document.getElementById('t').value = 'x'; press('yes'); advanceTime(16); assert(!dlg.open && dlg.returnValue === 'yes' && closes === 2, dlg.returnValue + closes);
dlg.showModal(); flush(); document.getElementById('r2').focus(); keyDown('Enter'); keyUp('Enter'); assert(!dlg.open && dlg.returnValue === 'no', 'Enter presses the first button');
let mods = ''; addEventListener('keydown', (e) => { mods = [e.ctrlKey, e.shiftKey, e.altKey].join(); });
keyDown('z', { ctrlKey: true, shiftKey: true }); keyUp('z');
assert(mods === 'true,true,false', mods);
document.documentElement.style.colorScheme = 'dark'; document.body.innerHTML = '<div id=p popover>x</div>'; document.getElementById('p').showPopover(); flush();
assert(getComputedStyle(document.getElementById('p')).color === 'rgb(255, 255, 255)', 'light text');

const nf = (v, o) => new Intl.NumberFormat('en', o).format(v);
same(nf(11.6, { style: 'unit', unit: 'kilobyte' }), '11.6 kB', 'unit');
same(nf(60, { style: 'unit', unit: 'kilometer-per-hour' }), '60 km/h', 'per');
same(nf(2, { style: 'unit', unit: 'day', unitDisplay: 'long' }), '2 days', 'long');
same(nf(1, { style: 'unit', unit: 'day' }), '1 day', 'one');
same(nf(21, { style: 'unit', unit: 'celsius' }), '21\u00b0C', 'degrees');
same(nf(1234567, { notation: 'compact' }), '1.2M', 'compact');
same(nf(999, { notation: 'compact' }), '999', 'compact small');
console.log('input numbers ok');
