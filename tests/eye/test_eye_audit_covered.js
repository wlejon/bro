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

// What the pointer passes by is seen all the same, the text and the box.
const still = (why, set, undo, near) => {
    set();
    found = covered();
    assert(found.length === 1 && found[0].otherSelector.includes('box'), `${why}: ${JSON.stringify(found)}`);
    if (near) assert(Math.abs(found[0].rect.x - near[0]) < 12 && Math.abs(found[0].rect.y - near[1]) < 12, `${why}: ${JSON.stringify(found[0].rect)}`);
    undo();
    assert(covered().length === 1, `${why}, put back`);
};
still('text the pointer passes by', () => { label.style.pointerEvents = 'none'; }, () => { label.style.pointerEvents = ''; });
still('a box the pointer passes by', () => { box.style.pointerEvents = 'none'; }, () => { box.style.pointerEvents = ''; });
const veil = document.createElement('div');
veil.style.cssText = 'inset: 0; pointer-events: none; background: linear-gradient(#0000, #0003)';
still('under a veil over the page', () => { document.body.append(veil); }, () => { veil.remove(); });

// Moved, turned and scaled text is looked for where it is seen.
still('moved under the box', () => { label.style.cssText = 'left: 420px; top: 220px; width: 300px; transform: translate(-400px, -200px)'; },
      () => { label.style.cssText = 'left: 20px; top: 20px; width: 300px'; }, [60, 20]);
quiet('moved from under it', () => { label.style.transform = 'translateY(100px)'; }, () => { label.style.transform = ''; });
still('turned', () => { label.style.transform = 'rotate(4deg)'; }, () => { label.style.transform = ''; });
quiet('turned out from under it', () => { label.style.cssText += '; transform-origin: 0 0; rotate: 90deg'; },
      () => { label.style.cssText = 'left: 20px; top: 20px; width: 300px'; });
quiet('its back turned', () => { label.style.cssText += '; transform: rotateY(180deg); backface-visibility: hidden'; },
      () => { label.style.cssText = 'left: 20px; top: 20px; width: 300px'; });

// Fixed text stays where it is as the page scrolls, and the box leaves it.
const tall = document.createElement('div');
tall.style.cssText = 'top: 0; width: 1px; height: 4000px';
document.body.append(tall);
label.style.position = 'fixed';
flush();
assert(covered().length === 1, 'fixed text under the box');
window.scrollTo(0, 300);
assert(window.scrollY === 300 && covered().length === 0, 'the box scrolled away: ' + JSON.stringify(covered()));
box.style.top = '310px';
assert(covered().length === 1, 'and one where it is seen now');
box.style.top = '10px';
label.style.position = '';
window.scrollTo(0, 0);
tall.remove();

// A box's own words over its background, and a child's, are where they should be.
label.remove();
box.innerHTML = 'Its own <b style="background: #135">words</b>';
box.style.color = '#fff';
assert(covered().length === 0, JSON.stringify(covered()));
