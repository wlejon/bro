// A box computes another display as a flex or grid item than elsewhere, also
// when it is its parent's display that changes.
const parent = document.createElement('div');
parent.style.cssText = 'display:flex;width:300px';
const child = document.createElement('div');
child.style.cssText = 'display:inline-flex;width:auto';
child.innerHTML = '<div style="width:40px;height:10px"></div>';
parent.appendChild(child);
document.body.appendChild(parent);
const now = () => getComputedStyle(child).display;
for (const [display, childDisplay] of [['flex', 'flex'], ['block', 'inline-flex'], ['grid', 'flex'], ['inline-block', 'inline-flex'], ['inline-grid', 'flex']]) {
    parent.style.display = display;
    assert(now() === childDisplay, `in ${display}: ${now()}, not ${childDisplay}`);
}
parent.style.display = 'block';
assert(child.getBoundingClientRect().width === 40, `it fits its contents again (${child.getBoundingClientRect().width})`);
// A parent's margin is its own, whatever collapses with it.
parent.innerHTML = '<div style="margin-top:20px;height:5px"></div>';
assert(getComputedStyle(parent).marginTop === '0px', getComputedStyle(parent).marginTop);
console.log('test_restyle_flex_items OK');
