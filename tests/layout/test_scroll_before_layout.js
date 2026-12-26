// scrollTop written in the turn that made the content lays it out first: a
// place in the middle is that place, past the end is the end, and `scroll`
// fires only when it moved.

function list() {
    const box = document.createElement('div');
    box.style.cssText = 'width: 100px; height: 100px; overflow: auto';
    box.innerHTML = '<div style="height: 1000px; width: 500px"></div>';
    document.body.appendChild(box);
    return box;
}

const middle = list();
middle.scrollTop = 150;
assert(middle.scrollTop === 150, `in the middle (${middle.scrollTop})`);
flush();
assert(middle.scrollTop === 150, `and there after layout (${middle.scrollTop})`);

const end = list();
end.scrollTop = end.scrollHeight;
const most = end.scrollHeight - end.clientHeight;
assert(end.scrollTop === most, `the end (${end.scrollTop} of ${most})`);
end.firstChild.style.height = '2000px';
end.scrollTop = 1e9;
assert(end.scrollTop === end.scrollHeight - end.clientHeight && end.scrollTop > most, `and the new end (${end.scrollTop})`);

let fired = 0;
flush();
end.addEventListener('scroll', () => fired++);
end.scrollTop = 1e9;
advanceTime(50);
assert(fired === 0, `at the end already: no scroll event (${fired})`);
end.scrollTop = 0;
advanceTime(50);
assert(fired === 1, `back to the start: one (${fired})`);
console.log('test_scroll_before_layout: OK');
