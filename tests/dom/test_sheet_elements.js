// <style> and <link rel=stylesheet>: load and error events, `disabled`, and a
// type that is not CSS's.

const box = document.createElement('div');
box.id = 'sheeted';
document.body.appendChild(box);
const width = () => getComputedStyle(box).width;
const css = (w) => 'data:text/css,' + encodeURIComponent(`#sheeted{width:${w}px}`);

// ---- <style> ------------------------------------------------------------------
const style = document.createElement('style');
let loads = 0;
style.onload = () => loads++;
style.textContent = '#sheeted{width:11px}';
assert(style.disabled === false && style.sheet === null, 'no sheet outside a document');
style.disabled = true;
assert(style.disabled === false, 'and nothing to disable');
document.head.appendChild(style);
assert(width() === '11px' && loads === 0, 'applies at once: ' + width());
assert(waitUntil(() => loads === 1), 'load, in a task');
style.disabled = true;
assert(style.sheet.disabled && width() !== '11px', 'disabled: ' + width());
style.disabled = false;
assert(!style.sheet.disabled && width() === '11px', 'and back');
style.textContent = '#sheeted{width:12px}';
assert(width() === '12px' && waitUntil(() => loads === 2), 'other text loads again');
style.type = 'text/plain';
assert(style.sheet === null && width() !== '12px', 'another type has no sheet');
style.remove();

// ---- <link> -------------------------------------------------------------------
const link = document.createElement('link');
const heard = [];
link.onload = () => heard.push('load');
link.onerror = () => heard.push('error');
link.rel = 'stylesheet';
link.href = css(21);
document.head.appendChild(link);
flush();
assert(waitUntil(() => heard.length === 1) && heard[0] === 'load' && width() === '21px', heard + ' ' + width());
link.disabled = true;
assert(link.hasAttribute('disabled') && link.sheet === null && width() !== '21px', 'disabled has no sheet');
link.disabled = false;
flush();
assert(waitUntil(() => heard.length === 2) && width() === '21px', 'enabled, it is read again: ' + width());
link.type = 'text/plain';
assert(link.sheet === null && width() !== '21px', 'nor has one of another type');
link.type = 'text/css';
link.href = 'data:text/plain,' + encodeURIComponent('#sheeted{width:22px}');
flush();
assert(waitUntil(() => heard.length === 3) && heard[2] === 'error' && width() !== '22px', 'what is not CSS: ' + heard);

link.remove();
box.remove();
console.log('sheet elements: OK');
