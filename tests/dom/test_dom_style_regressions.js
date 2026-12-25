// Regression tests for DOM, Shadow DOM, CSS style invalidation, individual
// transforms, hue-rotate angle units, and <canvas> fallback suppression.

document.body.style.margin = '0';
document.body.style.background = '#ffffff';

// 1. Shadow DOM getElementById / querySelector traverse light-DOM children of
//    nested shadow hosts (same tree scope) without entering nested shadow trees.
{
    const outer = document.createElement('div');
    document.body.appendChild(outer);
    const sr1 = outer.attachShadow({ mode: 'open' });
    const innerHost = document.createElement('div');
    sr1.appendChild(innerHost);
    const sr2 = innerHost.attachShadow({ mode: 'open' });
    sr2.innerHTML = '<span id="deep-shadow" class="hit">shadow</span>';

    const slotted = document.createElement('span');
    slotted.id = 'slotted-light';
    slotted.className = 'hit';
    innerHost.appendChild(slotted);

    assert(sr1.getElementById('slotted-light') === slotted,
           'sr1.getElementById finds light child of nested shadow host');
    assert(sr1.getElementById('deep-shadow') === null,
           'sr1.getElementById does not cross into nested shadow root');
    const hits = sr1.querySelectorAll('.hit');
    assert(hits.length === 1 && hits[0] === slotted,
           'sr1.querySelectorAll finds light child of nested host only, got ' + hits.length);

    // Clearing sr1.innerHTML preserves live JS element references (no UAF).
    sr1.innerHTML = '';
    assert(innerHost.parentNode === null && innerHost.tagName === 'DIV',
           'detached element from ShadowRoot.innerHTML stays valid');
    outer.remove();
}

// 2. Root font-size changes propagate to rem descendants beneath fixed-font-size
//    containers, and clearing documentElement.style.fontSize restores 16px.
{
    const wrap = document.createElement('div');
    wrap.style.fontSize = '14px';
    const box = document.createElement('div');
    box.style.cssText = 'width: 2rem; height: 2rem; background: #000;';
    wrap.appendChild(box);
    document.body.appendChild(wrap);
    flush();
    assert(Math.abs(box.getBoundingClientRect().width - 32) < 0.5,
           'initial 2rem = 32px, got ' + box.getBoundingClientRect().width);

    document.documentElement.style.fontSize = '20px';
    flush();
    assert(Math.abs(box.getBoundingClientRect().width - 40) < 0.5,
           '2rem under fixed 14px wrapper updates to 40px, got ' + box.getBoundingClientRect().width);

    document.documentElement.style.fontSize = '';
    flush();
    assert(Math.abs(box.getBoundingClientRect().width - 32) < 0.5,
           'removing html fontSize restores 2rem to 32px, got ' + box.getBoundingClientRect().width);
    wrap.remove();
}

// 3. Inline style CSSOM lowercases standard properties while preserving --custom.
{
    const el = document.createElement('div');
    el.style.cssText = 'WIDTH: 50px; HEIGHT: 20px; --MyVar: 12px;';
    document.body.appendChild(el);
    flush();
    assert(Math.abs(el.getBoundingClientRect().width - 50) < 0.5,
           'UPPERCASE inline property WIDTH: 50px applies, got ' + el.getBoundingClientRect().width);
    assert(el.style.getPropertyValue('--MyVar') === '12px',
           'custom property case preserved: ' + el.style.getPropertyValue('--MyVar'));
    el.remove();
}

// 4. Individual CSS transforms (translate / scale / rotate) actually paint at
//    their transformed coordinates (matching getBoundingClientRect).
{
    const box = document.createElement('div');
    box.style.cssText = 'position:absolute;left:10px;top:10px;width:20px;height:20px;background:#00ff00;translate:80px 40px;scale:2;';
    document.body.appendChild(box);
    flush();
    const r = box.getBoundingClientRect();
    // Original center (20,20) + translate (80,40) = (100,60), scaled 2x -> 40x40 centered at (100,60) => [80..120, 40..80]
    assert(Math.abs(r.left - 80) < 1 && Math.abs(r.top - 40) < 1 && Math.abs(r.width - 40) < 1,
           'rect matches translate+scale: ' + JSON.stringify({ l: r.left, t: r.top, w: r.width }));
    const hit = getPixel(100, 60);
    const orig = getPixel(20, 20);
    assert(hit.g > 200 && hit.r < 40, 'green box painted at translated+scaled center: ' + JSON.stringify(hit));
    assert(orig.r > 200 && orig.g > 200 && orig.b > 200, 'original untransformed position is white: ' + JSON.stringify(orig));
    box.remove();
}

// 5. hue-rotate supports turn / rad angle units.
{
    const box = document.createElement('div');
    box.style.cssText = 'position:absolute;left:10px;top:10px;width:30px;height:30px;background:#ff0000;filter:hue-rotate(0.5turn);';
    document.body.appendChild(box);
    flush();
    const px = getPixel(25, 25);
    // 0.5turn (180deg) rotates pure red to luminance-preserving cyan (~(0, 109, 109)).
    assert(px.r < 40 && px.g > 80 && px.b > 80,
           'hue-rotate(0.5turn) rotates red to cyan: ' + JSON.stringify(px));
    box.remove();
}

// 6. <canvas> fallback DOM children are neither laid out nor painted.
{
    const cv = document.createElement('canvas');
    cv.style.cssText = 'position:absolute;left:10px;top:10px;width:40px;height:40px;';
    cv.innerHTML = '<div style="width:40px;height:40px;background:#ff0000">fallback</div>';
    document.body.appendChild(cv);
    flush();
    const px = getPixel(25, 25);
    assert(px.r > 200 && px.g > 200 && px.b > 200,
           '<canvas> fallback children must not paint: ' + JSON.stringify(px));
    cv.remove();
}

console.log('test_dom_style_regressions: OK');

// element.style and classList take what is assigned to them.
{
    const p = document.createElement('p');
    p.style = 'width: 100px; color: red';
    p.classList = 'a b';
    assert(p.style.width === '100px' && p.style.color === 'red' && p.classList.contains('b') && p.className === 'a b',
        `style and classList assigned: ${p.getAttribute('style')}, ${p.className}`);
}
