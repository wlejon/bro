// What a form submits beside its values: _charset_, dirname, and where an image button was clicked.
const picture = "data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='40' height='20'/>";
document.body.innerHTML = `<style>body, input { margin: 0 }</style><form><input type=hidden name=_charset_>
    <textarea name=t dirname=way dir=rtl>x</textarea><input name=u dirname=other value=y>
    <input type=image name=at style="position: absolute; left: 100px; top: 200px; width: 40px; height: 20px"></form>`;
const form = document.querySelector('form'), image = form.lastElementChild;
image.src = picture;
flush();
let sent = '';
form.addEventListener('submit', (e) => {
    e.preventDefault();
    sent = [...new FormData(form, e.submitter)].map((entry) => entry.join('=')).join('&');
});
const rest = '_charset_=UTF-8&t=x&way=rtl&u=y&other=ltr';
click(107, 212);
assert(sent === `${rest}&at.x=7&at.y=12`, 'the point clicked: ' + sent);
image.click();
assert(sent === `${rest}&at.x=0&at.y=0`, 'click() is at none: ' + sent);
console.log('form entries ok');
