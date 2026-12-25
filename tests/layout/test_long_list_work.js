// A change to one row of a long list costs what changed, not the list.

const root = document.getElementById('root');
const ROWS = 3000;

const sheet = document.createElement('style');
sheet.textContent = `
  #ll-view { width: 500px; height: 400px; overflow: auto; font: 14px Arial; }
  #ll-view .ll-row { display: flex; height: 28px; }
  #ll-view .ll-row span { width: 100px; }
`;
document.head.appendChild(sheet);

let html = '';
for (let i = 0; i < ROWS; i++)
  html += '<div class="ll-row"><span>' + i + '</span><span>a</span><span>b</span><span>c</span></div>';
root.innerHTML = '<div id="ll-view"><div id="ll-list">' + html + '</div></div>';
flush();

const view = document.getElementById('ll-view');
const rows = document.getElementById('ll-list').children;
const rowTop = (i) => rows[i].getBoundingClientRect().top - rows[0].getBoundingClientRect().top;

function work(change) {
  change();
  flush();
  return perf.stats();
}

// ── one text ──
rows[5].children[1].textContent = 'warm';
flush();
perf.reset();
let p = work(() => { rows[5].children[1].textContent = 'changed'; });
assert(p.nodesLaidOut < 40, 'one text: nodes laid out: ' + p.nodesLaidOut);
assert(p.flowSteps < 20, 'one text: flow steps: ' + p.flowSteps);
assert(p.flowBounds < 20, 'one text: bounds looked at: ' + p.flowBounds);
assert(p.boxesSynced < 100, 'one text: boxes synced: ' + p.boxesSynced);
assert(p.elementsStyled < 20, 'one text: elements styled: ' + p.elementsStyled);

// ── one row hidden: those after it move, and nothing in them is visited ──
perf.reset();
p = work(() => { rows[10].style.display = 'none'; });
assert(p.nodesLaidOut < 40, 'hidden row: nodes laid out: ' + p.nodesLaidOut);
assert(p.flowSteps <= ROWS + 20, 'hidden row: flow steps: ' + p.flowSteps);
assert(p.boxesSynced <= ROWS + 100, 'hidden row: boxes synced: ' + p.boxesSynced);
assert(Math.abs(rowTop(9) - 9 * 28) < 0.5, 'the row before stays: ' + rowTop(9));
assert(Math.abs(rowTop(11) - 10 * 28) < 0.5, 'the row after moves up: ' + rowTop(11));
assert(Math.abs(rowTop(ROWS - 1) - (ROWS - 2) * 28) < 0.5, 'the last row moves up: ' + rowTop(ROWS - 1));
assert(view.scrollHeight === (ROWS - 1) * 28, 'the scroller is a row shorter: ' + view.scrollHeight);

rows[10].style.display = '';
flush();
assert(Math.abs(rowTop(ROWS - 1) - (ROWS - 1) * 28) < 0.5, 'and back: ' + rowTop(ROWS - 1));

// ── what is hit follows the scroll and the change ──
view.scrollTop = 1000 * 28;
rows[1000].style.height = '56px';
flush();
const r = view.getBoundingClientRect();
assert(rows[1000].contains(document.elementFromPoint(r.left + 20, r.top + 40)), 'the taller row is hit');
assert(rows[1001].contains(document.elementFromPoint(r.left + 20, r.top + 70)), 'and the next one below it');

root.innerHTML = '';
