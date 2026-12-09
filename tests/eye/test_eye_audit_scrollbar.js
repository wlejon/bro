// A scroll container's bars are drawn over its content. Text they cover is
// hidden, like text past the box's edge: the audit must not measure its
// contrast against the thumb's grey, and must still measure the rest.
document.body.style.cssText = 'margin:0;background:#101216;color:#d7dde6;font:12px monospace';
const rows = (color) => Array.from({ length: 12 }, () =>
    `<div style="white-space:nowrap;line-height:21px;width:600px"><span style="color:${color}">0123456789012345678901234567890123</span><span>beneath the bar and past it</span></div>`).join('');
const show = (color) => {
    document.body.innerHTML = `<div style="position:absolute;left:20px;top:20px;width:250px;height:150px;overflow:auto">${rows(color)}</div>`;
    flush();
    return bro.eye.audit({ frame: false, hitTargets: false, offscreen: false }).issues.filter((i) => i.kind === 'text-contrast');
};
const clean = show('#d7dde6');
assert(clean.length === 0, 'text under a scrollbar is not low in contrast: ' + JSON.stringify(clean));
const faint = show('#23262c');
assert(faint.length > 0, 'faint text beside the bar is still caught');
