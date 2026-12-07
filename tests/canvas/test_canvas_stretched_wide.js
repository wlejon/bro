// A <canvas> shown far wider than its backing still shows. supercut backs a long
// clip's card at 8192 px and lets CSS stretch it to the card (23230 px for a
// 194 s clip at its zoom): the canvas held its pixels and the card was blank.
document.body.style.margin = '0';
const results = [];
for (const cssW of [4000, 16000, 17000, 23000]) {
    const c = document.createElement('canvas');
    c.width = 2000;
    c.height = 50;
    c.style.cssText = `display:block;width:${cssW}px;height:50px`;
    document.body.replaceChildren(c);
    const g = c.getContext('2d');
    g.fillStyle = 'rgb(0, 200, 0)';
    g.fillRect(0, 0, 2000, 50);
    flush();
    advanceTime(16);
    const p = getPixel(10, 10);
    results.push(`${cssW}:${p.g}`);
    assert(p.g === 200, `stretched to ${cssW} px it shows: ${JSON.stringify(p)}`);
}

// Scrolled, as the mix is: the part on screen is the part sampled. Green left
// half, blue right half, the halves meeting 11500 CSS px in.
{
    const c = document.createElement('canvas');
    c.width = 2000;
    c.height = 50;
    document.body.replaceChildren(c);
    const g = c.getContext('2d');
    g.fillStyle = 'rgb(0, 200, 0)';
    g.fillRect(0, 0, 1000, 50);
    g.fillStyle = 'rgb(0, 0, 200)';
    g.fillRect(1000, 0, 1000, 50);
    for (const [shift, want] of [[-11000, 'g'], [-12000, 'b']]) {
        c.style.cssText = `display:block;width:23000px;height:50px;margin-left:${shift}px`;
        flush();
        advanceTime(16);
        const p = getPixel(10, 10);
        assert(p[want] === 200, `shifted ${shift} px it shows its ${want}: ${JSON.stringify(p)}`);
    }
}
console.log('test_canvas_stretched_wide: ' + results.join(' '));
