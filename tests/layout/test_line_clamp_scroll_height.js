// A page finds that -webkit-line-clamp cut a text by scrollHeight > clientHeight.

document.body.innerHTML = '<div id="t" style="width:120px;font:16px/20px sans-serif;overflow:hidden;' +
    'display:-webkit-box;-webkit-box-orient:vertical;-webkit-line-clamp:2">one two three four five six seven eight nine ten eleven twelve thirteen</div>';
flush();

const t = document.getElementById('t');
const heights = () => `${t.scrollHeight} in ${t.clientHeight}`;
assert(t.clientHeight === 40, 'two lines are shown: ' + heights());
assert(t.scrollHeight >= 80, 'the lines cut off count in scrollHeight: ' + heights());
const whole = t.scrollHeight;

// Something else changing beside it leaves it so.
document.body.appendChild(document.createElement('p')).textContent = 'more';
assert(t.scrollHeight === whole, 'after another change: ' + heights());

// Shown whole, or short enough, there is nothing more to it than is seen.
t.style.webkitLineClamp = 'none';
assert(t.clientHeight === whole && t.scrollHeight === whole, 'without the clamp: ' + heights());
t.style.webkitLineClamp = '2';
assert(t.clientHeight === 40 && t.scrollHeight === whole, 'clamped again: ' + heights());
t.textContent = 'one two';
assert(t.scrollHeight === t.clientHeight, 'a short text is not cut: ' + heights());
