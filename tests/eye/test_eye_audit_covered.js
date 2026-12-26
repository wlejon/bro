// bro.eye.audit: text a box is painted over is `covered`, though the box has
// no text of its own to overlap it with; what is meant to lie over is not.

document.body.innerHTML = `
<style>
  html, body { margin: 0; background: #fff; color: #111; font: 16px/24px sans-serif; width: 100%; height: 100%; }
  body > div { position: absolute; }
</style>
<div id="label" style="left: 20px; top: 20px; width: 300px">Words under a plain box</div>
<div id="box" style="left: 60px; top: 10px; width: 200px; height: 40px; background: #357"></div>`;
const covered = () => { flush(); return bro.eye.audit({ frame: false }).issues.filter((i) => i.kind === 'covered'); };
const box = document.getElementById('box'), label = document.getElementById('label');

let found = covered();
assert(found.length === 1 && found[0].selector.includes('label') && found[0].otherSelector.includes('box'), JSON.stringify(found));
assert(found[0].severity === 'error' && found[0].overlapRatio > 0.4 && found[0].overlapRatio < 1, `${found[0].overlapRatio}`);
assert(found[0].rect.x >= 50 && found[0].rect.x < 80, JSON.stringify(found[0].rect));

const quiet = (why, set, undo) => {
    set();
    found = covered();
    assert(found.length === 0, `${why}: ${JSON.stringify(found)}`);
    undo();
    assert(covered().length === 1, `${why}, put back`);
};
quiet('beside the words, though over the element', () => { box.style.left = '260px'; }, () => { box.style.left = '60px'; });
quiet('under the words', () => { label.style.zIndex = '1'; }, () => { label.style.zIndex = ''; });
quiet('seen through', () => { box.style.background = 'rgba(0, 0, 80, 0.2)'; }, () => { box.style.background = '#357'; });
quiet('faded', () => { box.style.opacity = '0.3'; }, () => { box.style.opacity = ''; });
quiet('fixed, as a dialog is', () => { box.style.position = 'fixed'; }, () => { box.style.position = ''; });
quiet('text the pointer passes by', () => { label.style.pointerEvents = 'none'; }, () => { label.style.pointerEvents = ''; });

// A box's own words over its background, and a child's, are where they should be.
label.remove();
box.innerHTML = 'Its own <b style="background: #135">words</b>';
box.style.color = '#fff';
assert(covered().length === 0, JSON.stringify(covered()));
