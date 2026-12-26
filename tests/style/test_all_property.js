// `all` takes back every property but direction, unicode-bidi and the custom
// ones, wherever it is said; and only an <a> with an href is styled as a link.

const style = document.createElement('style');
style.textContent = `
  #host { color: rgb(0, 128, 0); }
  .unset { all: unset; }
  .initial { all: initial; }
  .flex { color: red; all: unset; display: flex; --kept: 1; }
  .revert { padding: 40px; cursor: help; all: revert; }`;
document.head.appendChild(style);
const host = document.createElement('div');
host.id = 'host';
document.body.appendChild(host);

const add = (html) => {
    host.innerHTML = html;
    return host.firstElementChild;
};
const is = (el, want, what) => {
    const cs = getComputedStyle(el);
    for (const name in want)
        assert(cs.getPropertyValue(name) === want[name], `${what}: ${name} is '${want[name]}', got '${cs.getPropertyValue(name)}'`);
};

const bare = {
    'border-top-width': '0px', 'border-top-style': 'none', 'background-color': 'rgba(0, 0, 0, 0)',
    'padding-left': '0px', cursor: 'auto', color: 'rgb(0, 128, 0)',
};
is(add('<button style="all:unset">s</button>'), bare, 'style attribute');
is(add('<button class="unset">s</button>'), bare, 'class');
is(add('<button class="initial">s</button>'), { ...bare, color: 'rgb(0, 0, 0)' }, 'initial');
is(add('<div class="flex">s</div>'), { display: 'flex', color: 'rgb(0, 128, 0)', '--kept': '1' }, 'a later declaration');
is(add('<div style="direction: rtl; all: unset">s</div>'), { direction: 'rtl' }, 'direction');

// Reverted, a button is as one no page has styled (the test app's sheet takes its padding off).
{
    const want = {};
    const cs = getComputedStyle(add('<button>s</button>'));
    for (const name of ['cursor', 'border-top-width', 'background-color', 'color', 'font-size'])
        want[name] = cs.getPropertyValue(name);
    want['padding-left'] = '6px';
    is(add('<button class="revert">s</button>'), want, 'revert');
}

// No element's own styling outlives `all: initial`: each computes as a span does.
{
    const tags = ['button', 'input', 'textarea', 'select', 'h1', 'pre', 'a', 'td', 'li', 'hr', 'fieldset', 'dialog', 'mark', 'ruby'];
    const names = ['display', 'position', 'color', 'background-color', 'font-size', 'font-weight', 'font-family', 'white-space-collapse',
        'margin-top', 'margin-left', 'padding-top', 'padding-left', 'border-top-width', 'border-left-style', 'border-top-left-radius',
        'text-align', 'text-decoration-line', 'cursor', 'overflow-x', 'overflow-y', 'box-sizing', 'list-style-type', 'line-height',
        'letter-spacing', 'user-select', 'appearance', 'opacity', 'transform', 'resize', 'vertical-align'];
    const read = (tag) => {
        host.innerHTML = '';
        const el = document.createElement(tag);
        if (tag === 'a') el.href = '#x';
        el.className = 'initial';
        host.appendChild(el);
        const cs = getComputedStyle(el);
        return names.map((n) => cs.getPropertyValue(n));
    };
    const want = read('span');
    for (const tag of tags)
        read(tag).forEach((v, i) => assert(v === want[i], `all: initial on ${tag}: ${names[i]} is '${want[i]}', got '${v}'`));
}

// Script: one set later counts, and setting `all` takes those before it.
{
    const el = add('<button>s</button>');
    el.style.color = 'red';
    el.style.all = 'unset';
    assert(el.style.cssText === 'all: unset;', `all takes the place of what it covers: ${el.style.cssText}`);
    is(el, bare, 'style.all');
    el.style.color = 'rgb(1, 2, 3)';
    is(el, { color: 'rgb(1, 2, 3)', 'padding-left': '0px' }, 'a colour after all');
    el.style.all = 'red';
    assert(el.style.color === 'rgb(1, 2, 3)', 'all takes the CSS-wide keywords alone');
    el.removeAttribute('style');
    assert(getComputedStyle(el).borderTopWidth === '2px', 'gone with the attribute');
    assert(CSS.supports('all', 'unset') && !CSS.supports('all', 'red'), 'CSS.supports');
}

// Links.
{
    const a = add('<a>no href</a>');
    is(a, { color: 'rgb(0, 128, 0)', 'text-decoration-line': 'none', cursor: 'auto' }, 'an a without href');
    a.href = '#there';
    is(a, { color: 'rgb(0, 0, 238)', 'text-decoration-line': 'underline', cursor: 'pointer' }, 'given an href');
    a.removeAttribute('href');
    is(a, { color: 'rgb(0, 128, 0)', 'text-decoration-line': 'none', cursor: 'auto' }, 'its href taken away');
}
