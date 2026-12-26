// A list's bullet grows with the font, and so does the room between it and the
// text: at 16px about 5 px wide with 12 of room, at 32px about 10 with 16.
/** The dark box in the 60 px before the text, as [left, right, top, bottom], from the item's own corner. */
function bullet(size, type) {
    document.body.innerHTML = `<style>*{margin:0;padding:0} body{background:#fff}</style><ul style="margin-left:60px;font:${size}px/1.5 sans-serif;color:#000;list-style:${type}"><li>text</li></ul>`;
    flush();
    const box = [99, -1, 99, -1], seen = getPixels(0, 0, 59, size * 1.5);
    for (let y = 0; y < seen.height; y++) for (let x = 0; x < seen.width; x++) if (seen.data[(y * seen.width + x) * 4] < 128) { box[0] = Math.min(box[0], x); box[1] = Math.max(box[1], x); box[2] = Math.min(box[2], y); box[3] = Math.max(box[3], y); }
    return { wide: box[1] - box[0] + 1, high: box[3] - box[2] + 1, room: 59 - box[1], middle: (box[2] + box[3] + 1) / 2 };
}
for (const type of ['disc', 'circle', 'square']) {
    const small = bullet(16, type), large = bullet(32, type), told = `${type} ${JSON.stringify([small, large])}`;
    assert(small.wide >= 4 && small.wide <= 7 && small.room >= 10 && small.room <= 13, `at 16px: ${told}`);
    assert(large.wide >= 9 && large.wide <= 12 && large.room >= 15 && large.room <= 20, `at 32px: ${told}`);
    assert(Math.abs(large.wide - large.high) <= 1, `as high as wide: ${told}`);
    assert(large.middle > 20 && large.middle < 32, `beside the small letters: ${told}`);
}
console.log('list bullets ok');
