// scrollWidth and scrollHeight count all that sticks out of a box, however deep
// it is and wherever it is placed; a box that scrolls can be scrolled to it.
// Chromium's numbers.
const size = (style, inner, want, what) => {
    document.body.innerHTML = `<style>*{box-sizing:content-box}</style><div id=a style="width:50px;height:50px;${style}">${inner}</div>`;
    const el = document.querySelector('#a'), got = [el.scrollWidth, el.scrollHeight].join();
    assert(got === want, `${what}: ${got}, not ${want}`);
    return el;
};
const big = '<div style="width:80px;height:90px"></div>', hides = 'overflow:hidden;padding:5px';
size('', big, '80,90', 'a child');
size('', `<div style="width:20px;height:20px">${big}</div>`, '80,90', 'a grandchild');
size('', `<div style="width:20px;height:20px;overflow:hidden">${big}</div>`, '50,50', 'one that is clipped');
size('padding:10px', big, '90,100', 'no padding after it');
size('padding:10px;overflow:hidden', big, '100,110', 'padding after it, where it scrolls');
size('', '<div style="height:20px;margin-bottom:70px"></div>', '50,50', 'no margin');
size('overflow:hidden', '<div style="height:20px;margin-bottom:70px"></div>', '50,90', 'its margin, where it scrolls');
size('position:relative', '<div style="position:absolute;left:30px;top:40px;width:80px;height:90px"></div>', '110,130', 'an absolute box');
size('overflow:hidden', '<div style="position:absolute;left:30px;top:40px;width:80px;height:90px"></div>', '50,50', 'one placed by a box further up');
size('', '<div style="transform:translate(30px,40px);width:40px;height:40px"></div>', '70,80', 'a moved box');
size(hides, '<div style="float:left;width:40px;height:90px;margin:0 20px 7px 0"></div>', '70,107', 'a float');
size(`display:flex;${hides}`, '<div style="flex:none;width:80px;height:80px;margin:0 9px 7px 0"></div>', '99,97', 'a flex item');
size(`display:grid;${hides}`, '<div style="height:80px;margin-bottom:7px"></div>', '60,97', 'a grid item');

const scroller = size('overflow:auto;position:relative', '<div style="position:absolute;top:200px;height:100px;width:10px"></div>', '50,300', 'far down');
scroller.scrollTop = 1000;
assert(scroller.scrollTop === 250, `scrolled to its end: ${scroller.scrollTop}`);
const plain = size('', big, '80,90', 'a child again');
plain.scrollTop = 20;
assert(plain.scrollTop === 0, 'a box that does not scroll stays');

document.body.innerHTML = '<div style="height:100px"><div style="height:3000px"></div></div>';
document.body.style.height = '1000px';
assert(document.documentElement.scrollHeight === 3000, `the page: ${document.documentElement.scrollHeight}`);
document.body.innerHTML = '';
document.body.style.height = '10px';
assert(document.documentElement.scrollHeight === innerHeight, 'no less than the viewport');
console.log('scroll overflow ok');
