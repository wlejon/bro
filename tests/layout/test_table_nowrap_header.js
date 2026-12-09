// A nowrap header of several inline boxes (a name, then its kind) keeps its
// column as wide as the whole line, even when another column's text wraps and
// would take any room it is given. The column came out as wide as the name
// alone and the kind was cut off.
document.body.innerHTML = `
<style>th, td { padding: 3px 10px; text-align: left; } th { white-space: nowrap; } .k { margin-left: 6px; font-size: 10px; }</style>
<div style="width:900px;font:12px sans-serif"><table style="width:100%;border-collapse:collapse">
  <tr><th><span>divergenceClass</span><span class="k">category</span></th><th><span>reasons</span></th><th><span>durationMs</span><span class="k">number</span></th></tr>
  <tr><td>A</td><td>${'a long reason that wraps over several lines '.repeat(8)}</td><td>703</td></tr>
</table></div>`;
for (const th of document.querySelectorAll('th')) {
    const cell = th.getBoundingClientRect(), last = th.lastElementChild.getBoundingClientRect();
    assert(last.right <= cell.right - 10 + 0.5, `"${th.textContent}" fits its column: ends at ${last.right}, column at ${cell.right}`);
}
assert(document.querySelectorAll('td')[1].getBoundingClientRect().height > 30, 'the long text still wraps');
