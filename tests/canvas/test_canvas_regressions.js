// Regression tests for Canvas 2D fixes:
// - putImageData bypasses active clip() (full and dirty-rect) without disturbing the clip stack
// - ellipse() connects to an open subpath
// - CSS rgb()/rgba()/hsl() percentage channels and percentage alpha
// - ctx.font size/line-height (e.g. "12pt/1.5 sans-serif") converts units properly

const c = document.createElement('canvas');
c.width = 40;
c.height = 40;
const ctx = c.getContext('2d');

// 1. putImageData ignores active clip() AND leaves clip intact for subsequent draws.
{
    ctx.clearRect(0, 0, 40, 40);
    ctx.save();
    ctx.beginPath();
    ctx.rect(0, 0, 10, 10);
    ctx.clip();

    // Fill with blue under clip -> only (0..10, 0..10) becomes blue.
    ctx.fillStyle = '#0000ff';
    ctx.fillRect(0, 0, 40, 40);

    // putImageData red across (15..25, 15..25), OUTSIDE the clip!
    const img = ctx.createImageData(10, 10);
    for (let i = 0; i < img.data.length; i += 4) {
        img.data[i] = 255; img.data[i + 1] = 0; img.data[i + 2] = 0; img.data[i + 3] = 255;
    }
    ctx.putImageData(img, 15, 15);

    // Dirty-rect putImageData green at (30..35, 30..35), also OUTSIDE the clip!
    const img2 = ctx.createImageData(10, 10);
    for (let i = 0; i < img2.data.length; i += 4) {
        img2.data[i] = 0; img2.data[i + 1] = 255; img2.data[i + 2] = 0; img2.data[i + 3] = 255;
    }
    ctx.putImageData(img2, 28, 28, 2, 2, 5, 5);

    // Now draw yellow everywhere -> must STILL be clipped to (0..10, 0..10)!
    ctx.fillStyle = '#ffff00';
    ctx.fillRect(0, 0, 40, 40);
    ctx.restore();

    const inside = ctx.getImageData(5, 5, 1, 1).data;
    const redPx = ctx.getImageData(20, 20, 1, 1).data;
    const greenPx = ctx.getImageData(32, 32, 1, 1).data;
    const outside = ctx.getImageData(5, 35, 1, 1).data;
    assert(inside[0] === 255 && inside[1] === 255 && inside[2] === 0,
           'clip preserved after putImageData: got [' + Array.from(inside) + ']');
    assert(redPx[0] === 255 && redPx[1] === 0 && redPx[2] === 0 && redPx[3] === 255,
           'putImageData bypassed clip: got [' + Array.from(redPx) + ']');
    assert(greenPx[0] === 0 && greenPx[1] === 255 && greenPx[2] === 0 && greenPx[3] === 255,
           'dirty-rect putImageData bypassed clip: got [' + Array.from(greenPx) + ']');
    assert(outside[3] === 0,
           'subsequent fillRect stayed clipped outside (0..10, 0..10): got [' + Array.from(outside) + ']');
}

// 2. Percentage RGB and alpha parsing.
{
    ctx.clearRect(0, 0, 40, 40);
    ctx.fillStyle = 'rgb(100%, 50%, 0%)';
    ctx.fillRect(0, 0, 10, 10);
    const p1 = ctx.getImageData(5, 5, 1, 1).data;
    assert(p1[0] === 255 && Math.abs(p1[1] - 128) <= 1 && p1[2] === 0 && p1[3] === 255,
           'rgb(100%, 50%, 0%) parsed: got [' + Array.from(p1) + ']');

    ctx.clearRect(0, 0, 40, 40);
    ctx.fillStyle = 'rgba(100%, 0%, 0%, 50%)';
    ctx.fillRect(0, 0, 10, 10);
    const p2 = ctx.getImageData(5, 5, 1, 1).data;
    assert(p2[0] >= 250 && p2[1] === 0 && Math.abs(p2[3] - 128) <= 2,
           'rgba(100%, 0%, 0%, 50%) parsed: got [' + Array.from(p2) + ']');

    ctx.clearRect(0, 0, 40, 40);
    ctx.fillStyle = 'hsl(120 100% 50% / 50%)';
    ctx.fillRect(0, 0, 10, 10);
    const p3 = ctx.getImageData(5, 5, 1, 1).data;
    assert(p3[1] >= 250 && Math.abs(p3[3] - 128) <= 2,
           'hsl(... / 50%) parsed: got [' + Array.from(p3) + ']');
}

// 3. ellipse() connects to an open subpath (line from (2,20) to start of ellipse at (30,20)).
{
    ctx.clearRect(0, 0, 40, 40);
    ctx.strokeStyle = '#ff0000';
    ctx.lineWidth = 4;
    ctx.beginPath();
    ctx.moveTo(2, 20);
    ctx.ellipse(25, 20, 5, 5, 0, 0, Math.PI, false); // start point is (30, 20)
    ctx.stroke();
    // Midpoint of connecting segment (2,20)->(30,20) is (14,20) — must be red!
    const mid = ctx.getImageData(14, 20, 1, 1).data;
    assert(mid[0] > 200 && mid[3] > 200,
           'ellipse() connects from open subpath current point: got [' + Array.from(mid) + ']');
}

// 4. Font size with /line-height strips line-height before converting unit (12pt == 16px).
{
    ctx.font = '16px sans-serif';
    const w16 = ctx.measureText('Hello World 123').width;
    ctx.font = '12pt/1.5 sans-serif';
    const w12pt = ctx.measureText('Hello World 123').width;
    assert(Math.abs(w16 - w12pt) < 0.5,
           '12pt/1.5 sans-serif should match 16px sans-serif width: ' + w12pt + ' vs ' + w16);
}

console.log('test_canvas_regressions: OK');
