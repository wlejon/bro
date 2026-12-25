// beforeinput and input of edits other than plain typing: paste, cut and drop
// in a field and in an editing host, their target ranges, the word deleted by
// Ctrl+Backspace, textInput for Enter, and keydown coming before the edit.

const KEY_BACKSPACE = 8, KEY_RETURN = 13;
const CTRL = /Mac/.test(navigator.platform) ? 0x0100 /* LALT: by words */ : 0x0040;
const root = document.getElementById('root');

function press(key, mod) { keyDown(key, 0, mod || 0); keyUp(key, 0, mod || 0); }

function hear(el, types) {
    const heard = [];
    for (const type of types) el.addEventListener(type, (e) => heard.push(type + ':' + (e.inputType || e.data)));
    return heard;
}

function ranges(e) {
    return e.getTargetRanges().map((r) => [r.startContainer.data, r.startOffset, r.endContainer.data, r.endOffset].join('-')).join();
}

function host(html) {
    root.innerHTML = '<div id="ed" contenteditable style="width:300px;min-height:40px">' + html + '</div>';
    flush();
    const ed = document.getElementById('ed');
    ed.focus();
    return ed;
}

// --- A field ---------------------------------------------------------------
{
    root.innerHTML = '<input id="i" type="text" value="one" style="width:200px">';
    flush();
    const i = document.getElementById('i');
    i.focus();
    i.setSelectionRange(3, 3);
    const heard = hear(i, ['beforeinput', 'input']);
    let count = -1, data = '';
    i.addEventListener('beforeinput', (e) => { count = e.getTargetRanges().length; data = e.data; });
    paste(' two');
    assert(i.value === 'one two', 'pasted, got: ' + i.value);
    assert(count === 0 && data === ' two', 'a field has no target ranges, and the text: ' + count + ' ' + data);
    i.setSelectionRange(0, 4);
    cut();
    assert(i.value === 'two', 'cut, got: ' + i.value);
    assert(heard.join() === 'beforeinput:insertFromPaste,input:insertFromPaste,beforeinput:deleteByCut,input:deleteByCut',
           heard.join());

    i.addEventListener('beforeinput', (e) => e.preventDefault());
    paste('no');
    i.select();
    cut();
    assert(i.value === 'two', 'cancelled beforeinput stops both, got: ' + i.value);
}

// --- Dropped text ----------------------------------------------------------
{
    root.innerHTML = '<input id="d" type="text" style="width:200px">';
    flush();
    const d = document.getElementById('d');
    const heard = hear(d, ['beforeinput', 'input']);
    const r = d.getBoundingClientRect();
    dropText(r.left + 20, r.top + r.height / 2, 'dropped');
    assert(d.value === 'dropped', 'the text goes into the field, got: ' + d.value);
    assert(heard.join() === 'beforeinput:insertFromDrop,input:insertFromDrop', heard.join());
    d.addEventListener('drop', (e) => e.preventDefault());
    dropText(r.left + 20, r.top + r.height / 2, 'again');
    assert(d.value === 'dropped', 'a cancelled drop does not, got: ' + d.value);
}

// --- An editing host -------------------------------------------------------
{
    const ed = host('hello world');
    const t = ed.firstChild;
    getSelection().setBaseAndExtent(t, 6, t, 11);
    let seen = '', kept = null, text = '';
    ed.addEventListener('beforeinput', (e) => {
        seen = ranges(e);
        kept = e;
        text = e.dataTransfer ? e.data + '/' + e.dataTransfer.getData('text/plain') : '';
    });
    paste('there');
    assert(seen === 'hello world-6-hello world-11', 'the selection is the target, got: ' + seen);
    assert(text === 'null/there', 'the text is in dataTransfer, got: ' + text);
    assert(kept.getTargetRanges().length === 0, 'no ranges after the dispatch');
    assert(ed.textContent === 'hello there', ed.textContent);

    press(KEY_BACKSPACE);
    assert(seen === 'hello there-10-hello there-11', 'the letter Backspace takes, got: ' + seen);
    assert(ed.textContent === 'hello ther', ed.textContent);
}

// --- By words --------------------------------------------------------------
{
    const ed = host('one two');
    getSelection().collapse(ed.firstChild, 7);
    let seen = '';
    ed.addEventListener('beforeinput', (e) => { seen = e.inputType + ' ' + ranges(e); });
    press(KEY_BACKSPACE, CTRL);
    assert(seen === 'deleteWordBackward one two-4-one two-7', seen);
    assert(ed.textContent.replace(/\u00a0/g, ' ') === 'one ', JSON.stringify(ed.textContent));
}

// --- Enter, and a cancelled keydown ----------------------------------------
{
    const ed = host('<p>ab</p>');
    getSelection().collapse(ed.querySelector('p').firstChild, 1);
    const heard = hear(ed, ['beforeinput', 'textInput', 'input']);
    press(KEY_RETURN);
    assert(heard.join() === 'beforeinput:insertParagraph,textInput:\n,input:insertParagraph', JSON.stringify(heard));
    assert(ed.querySelectorAll('p').length === 2, ed.innerHTML);

    ed.addEventListener('keydown', (e) => e.preventDefault());
    const before = ed.innerHTML;
    heard.length = 0;
    press(KEY_RETURN);
    press(KEY_BACKSPACE);
    assert(ed.innerHTML === before && heard.length === 0, 'a cancelled keydown stops the edit, got: ' + ed.innerHTML);
}

root.innerHTML = '';
