// Tab into a field picks its whole text, so that typing replaces it; a text
// area keeps the place one was at, and focus() leaves a selection as it is.
document.body.innerHTML = '<input id=a value=one><input id=b value="two words"><input id=n type=number value=12><textarea id=t>some\nlines</textarea><input id=e>';
flush();
const $ = (id) => document.getElementById(id), tab = (shiftKey = false) => { keyDown('Tab', { shiftKey }); keyUp('Tab', { shiftKey }); flush(); };
const type = (s) => { for (const c of s) { keyDown(c); textInput(c); keyUp(c); } flush(); };
$('a').focus();
tab();
assert(document.activeElement === $('b') && $('b').selectionStart === 0 && $('b').selectionEnd === 9, `picked: ${$('b').selectionStart} to ${$('b').selectionEnd}`);
type('three');
assert($('b').value === 'three', `replaced: ${$('b').value}`);
tab();
type('7');
assert($('n').value === '7', `a number too: ${$('n').value}`);
$('t').setSelectionRange(4, 4);
tab();
assert(document.activeElement === $('t') && $('t').selectionStart === 4 && $('t').selectionEnd === 4, 'a text area keeps its place');
$('e').focus();
tab(true);
tab(true);
tab(true);
assert(document.activeElement === $('b') && $('b').selectionEnd === 5 && $('b').selectionStart === 0, 'backwards too');
$('a').setSelectionRange(1, 2);
$('a').focus();
assert($('a').selectionStart === 1 && $('a').selectionEnd === 2, 'focus() leaves the selection');
console.log('tab selects field ok');
