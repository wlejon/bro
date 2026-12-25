// An event handler (el.onclick, the onclick attribute) is called in the place
// among the element's listeners where it was first given a value, and compiled
// when it is about to be called.

const root = document.getElementById('root');
let calls = [];
globalThis.handlerOrderNote = (what) => calls.push(what);

function fire(el) {
    calls = [];
    el.dispatchEvent(new Event('click'));
    return calls.join();
}
const note = (what) => () => calls.push(what);

{
    const el = document.createElement('div');
    el.addEventListener('click', note('one'));
    el.setAttribute('onclick', 'handlerOrderNote("attribute")');
    el.addEventListener('click', note('two'));
    assert(fire(el) === 'one,attribute,two', calls.join());

    el.onclick = note('property');
    assert(fire(el) === 'one,property,two', 'the property takes the attribute\'s place: ' + calls.join());

    el.setAttribute('onclick', 'handlerOrderNote("again")');
    assert(fire(el) === 'one,again,two', 'and the attribute the property\'s: ' + calls.join());

    el.onclick = null;
    assert(fire(el) === 'one,two' && el.onclick === null, 'null silences both: ' + calls.join());

    el.onclick = note('late');
    assert(fire(el) === 'one,two,late', 'set anew it goes to the end: ' + calls.join());

    el.removeAttribute('onclick');
    assert(fire(el) === 'one,two', 'the attribute taken off ends the handler: ' + calls.join());
}

// Written in the markup, the handler was there before any listener.
{
    root.innerHTML = '<div id="h" onclick="handlerOrderNote(\'markup\')"></div>';
    const el = document.getElementById('h');
    el.addEventListener('click', note('listener'));
    assert(fire(el) === 'markup,listener', calls.join());
    el.onclick = note('property');
    assert(fire(el) === 'property,listener', calls.join());
    el.toggleAttribute('onclick');
    assert(fire(el) === 'listener', calls.join());
}

// Text that does not compile: reported once, at the handler's turn.
{
    const el = document.createElement('div');
    const old = window.onerror;
    window.onerror = () => { calls.push('error'); return true; };
    el.addEventListener('click', note('one'));
    el.setAttribute('onclick', '}');
    el.addEventListener('click', note('two'));
    assert(fire(el) === 'one,error,two', calls.join());
    assert(fire(el) === 'one,two' && el.onclick === null, calls.join());
    el.onclick = note('property');
    assert(fire(el) === 'one,property,two', 'the place is kept: ' + calls.join());
    window.onerror = old;
}

root.innerHTML = '';
delete globalThis.handlerOrderNote;
