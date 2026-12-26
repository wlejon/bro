// Boxes with an aspect-ratio as flex and grid items, and column items whose basis is not their
// height: where Chrome puts each (left, top, width, height in the 300 px holder).

const holder = document.createElement('div');
holder.style.cssText = 'width:300px;font:16px Arial';
document.getElementById('root').appendChild(holder);
const sheet = document.createElement('style');
sheet.textContent = '#root div { box-sizing: border-box }';
document.head.appendChild(sheet);

const cases = [
    ['<div style="display:flex;flex-direction:column"><div style="height:65px;flex:1 1 40px"><div style="height:100%"></div></div></div>',
        '0,0,300,40 | 0,0,300,40 | 0,0,300,40'],
    ['<div style="display:flex;flex-direction:column"><div style="height:65px;flex:1 1 40px"><div style="height:50px"></div></div></div>',
        '0,0,300,50 | 0,0,300,50 | 0,0,300,50'],
    ['<div style="display:flex;flex-direction:column"><div style="height:65px;flex:1 1 40px"><div style="height:50%"></div></div></div>',
        '0,0,300,40 | 0,0,300,40 | 0,0,300,20'],
    ['<div style="display:flex;flex-direction:column"><div style="flex:1 1 40px"><div style="height:100%"></div></div></div>',
        '0,0,300,40 | 0,0,300,40 | 0,0,300,40'],
    ['<div style="display:flex;flex-direction:column"><div style="height:65px;flex:1 1 40px"></div></div>',
        '0,0,300,40 | 0,0,300,40'],
    ['<div style="display:flex;flex-direction:column"><div style="height:65px"><div style="height:100%"></div></div></div>',
        '0,0,300,65 | 0,0,300,65 | 0,0,300,65'],
    ['<div style="display:flex;flex-direction:column"><div style="height:65px;flex:1 1 40px"><div style="height:100%"><div style="height:30px"></div></div></div></div>',
        '0,0,300,40 | 0,0,300,40 | 0,0,300,40 | 0,0,300,30'],
    ['<div style="display:flex;flex-direction:column"><div style="height:65px;flex:1 1 10px"><div style="height:100%"><div style="height:30px"></div></div></div></div>',
        '0,0,300,30 | 0,0,300,30 | 0,0,300,30 | 0,0,300,30'],
    ['<div style="display:flex;width:60px;height:25px"><div style="aspect-ratio:2/1;flex:1 1 40px"></div><div style="flex:1 1 40px"></div></div>',
        '0,0,60,25 | 0,0,50,25 | 50,0,10,25'],
    ['<div style="display:flex;width:60px;height:25px"><div style="aspect-ratio:2/1;flex:1 1 40px;min-width:0"></div><div style="flex:1 1 40px"></div></div>',
        '0,0,60,25 | 0,0,30,25 | 30,0,30,25'],
    ['<div style="display:flex;width:60px;height:25px"><div style="aspect-ratio:2/1;flex:1 1 40px;align-self:start"></div><div style="flex:1 1 40px"></div></div>',
        '0,0,60,25 | 0,0,30,15 | 30,0,30,25'],
    ['<div style="display:flex;width:60px;height:25px"><div style="aspect-ratio:2/1"></div><div style="flex:1 1 40px"></div></div>',
        '0,0,60,25 | 0,0,50,25 | 50,0,10,25'],
    ['<div style="display:flex;width:60px"><div style="aspect-ratio:2/1;height:25px;flex:1 1 40px"></div><div style="flex:1 1 40px"></div></div>',
        '0,0,60,25 | 0,0,50,25 | 50,0,10,25'],
    ['<div style="display:flex;width:60px;height:25px"><div style="aspect-ratio:2/1;flex:1 1 40px;width:30px"></div><div style="flex:1 1 40px"></div></div>',
        '0,0,60,25 | 0,0,30,25 | 30,0,30,25'],
    ['<div style="display:flex;width:60px;height:25px;flex-wrap:wrap"><div style="aspect-ratio:2/1;flex:1 1 40px"></div><div style="flex:1 1 40px"></div></div>',
        '0,0,60,25 | 0,0,60,30 | 0,30,60,0'],
    ['<div style="display:flex;width:60px;height:25px"><div style="aspect-ratio:2/1;flex:1 1 40px;max-width:35px"></div><div style="flex:1 1 40px"></div></div>',
        '0,0,60,25 | 0,0,35,25 | 35,0,25,25'],
    ['<div style="display:flex;width:60px;height:25px"><div style="aspect-ratio:2/1;flex:1 1 40px;max-height:20px"></div><div style="flex:1 1 40px"></div></div>',
        '0,0,60,25 | 0,0,40,20 | 40,0,20,25'],
    ['<div style="display:flex;width:60px;height:25px"><div style="aspect-ratio:2/1;flex:1 1 40px;margin-top:5px"></div><div style="flex:1 1 40px"></div></div>',
        '0,0,60,25 | 0,5,40,20 | 40,0,20,25'],
    ['<div style="display:grid;height:70px"><div style="aspect-ratio:1;justify-self:center;"></div></div>',
        '0,0,300,70 | 115,0,70,70'],
    ['<div style="display:grid;height:70px"><div style="aspect-ratio:1;justify-self:center;align-self:start;"></div></div>',
        '0,0,300,70 | 150,0,0,0'],
    ['<div style="display:grid;height:70px"><div style="aspect-ratio:1;justify-self:center;align-self:stretch;"></div></div>',
        '0,0,300,70 | 115,0,70,70'],
    ['<div style="display:grid;height:70px"><div style="aspect-ratio:1;justify-self:end;"></div></div>',
        '0,0,300,70 | 230,0,70,70'],
    ['<div style="display:grid;height:70px"><div style="aspect-ratio:1;justify-self:end;align-self:start;"></div></div>',
        '0,0,300,70 | 300,0,0,0'],
    ['<div style="display:grid;height:70px"><div style="aspect-ratio:1;justify-self:end;align-self:stretch;"></div></div>',
        '0,0,300,70 | 230,0,70,70'],
    ['<div style="display:grid;height:70px"><div style="aspect-ratio:1;justify-self:start;"></div></div>',
        '0,0,300,70 | 0,0,70,70'],
    ['<div style="display:grid;height:70px"><div style="aspect-ratio:1;justify-self:start;align-self:start;"></div></div>',
        '0,0,300,70 | 0,0,0,0'],
    ['<div style="display:grid;height:70px"><div style="aspect-ratio:1;justify-self:start;align-self:stretch;"></div></div>',
        '0,0,300,70 | 0,0,70,70'],
    ['<div style="display:grid;height:70px"><div style="aspect-ratio:1;justify-self:stretch;"></div></div>',
        '0,0,300,70 | 0,0,300,300'],
    ['<div style="display:grid;height:70px"><div style="aspect-ratio:1;justify-self:stretch;align-self:start;"></div></div>',
        '0,0,300,70 | 0,0,300,300'],
    ['<div style="display:grid;height:70px"><div style="aspect-ratio:1;justify-self:stretch;align-self:stretch;"></div></div>',
        '0,0,300,70 | 0,0,300,300'],
    ['<div style="display:grid;"><div style="aspect-ratio:1;justify-self:center"><div style="height:40px"></div></div></div>',
        '0,0,300,40 | 130,0,40,40 | 130,0,40,40'],
    ['<div style="display:grid;grid-template-rows:50px"><div style="aspect-ratio:2/1;justify-self:center"><div style="height:10px"></div></div></div>',
        '0,0,300,50 | 100,0,100,50 | 100,0,100,10'],
    ['<div style="display:grid;grid-template-rows:50px"><div style="aspect-ratio:2/1;justify-self:center"><div style="width:130px;height:10px"></div></div></div>',
        '0,0,300,50 | 100,0,100,50 | 100,0,130,10'],
    ['<div style="display:grid;grid-template-rows:50px"><div style="aspect-ratio:2/1;justify-self:center;padding:5px;margin:4px"></div></div>',
        '0,0,300,50 | 108,4,84,42'],
    ['<div style="display:grid;grid-template-rows:50px"><div style="aspect-ratio:2/1;justify-self:center;max-width:60px"></div></div>',
        '0,0,300,50 | 120,0,60,30'],
    ['<div style="display:grid;grid-template-rows:50px"><div style="aspect-ratio:2/1;justify-self:center;max-height:20px"></div></div>',
        '0,0,300,50 | 130,0,40,20'],
    ['<div style="display:grid;height:70px;justify-items:center"><div style="aspect-ratio:1"></div></div>',
        '0,0,300,70 | 115,0,70,70'],
    ['<div style="display:grid;height:70px;place-items:center"><div style="aspect-ratio:1"></div></div>',
        '0,0,300,70 | 150,35,0,0'],
    ['<div style="display:grid;grid-template-columns:auto 1fr;height:70px;justify-items:start"><div style="aspect-ratio:1"></div><div style="height:9px;width:9px"></div></div>',
        '0,0,300,70 | 0,0,70,70 | 70,0,9,9'],
    ['<div style="display:grid;height:70px"><div style="aspect-ratio:1;margin:0 auto"></div></div>',
        '0,0,300,70 | 115,0,70,70'],
    ['<div style="display:grid;height:70px"><div style="aspect-ratio:1;margin:auto"></div></div>',
        '0,0,300,70 | 150,35,0,0'],
    ['<div style="display:grid;height:70px"><div style="aspect-ratio:1;width:30px;justify-self:center"></div></div>',
        '0,0,300,70 | 135,0,30,30'],
    ['<div style="display:grid;grid-template-columns:1fr 2fr;grid-template-rows:40px 60px;justify-items:center"><div style="aspect-ratio:3/2"></div></div>',
        '0,0,300,100 | 20,0,60,40'],
    ['<div style="display:flex;width:60px;height:25px"><div style="aspect-ratio:2/1;flex:1 1 40px;height:10px"></div><div style="flex:1 1 40px"></div></div>',
        '0,0,60,25 | 0,0,30,10 | 30,0,30,25'],
    ['<div style="display:grid;height:70px"><div style="aspect-ratio:1;justify-self:center;min-width:90px"></div></div>',
        '0,0,300,70 | 105,0,90,90'],
    ['<div style="display:grid;height:70px"><div style="aspect-ratio:1;justify-self:center">Hello there you</div></div>',
        '0,0,300,70 | 96.2,0,107.6,107.6'],
    ['<div style="display:grid;"><div style="aspect-ratio:1;justify-self:center">Hello there you</div></div>',
        '0,0,300,107.6 | 96.2,0,107.6,107.6'],
    ['<div style="height:100px"><div style="display:flex;flex-direction:column;height:20px"><div style="height:65px;flex:0 9 10px"><div style="height:100%"><div style="height:30px"></div></div></div></div></div>',
        '0,0,300,100 | 0,0,300,20 | 0,0,300,30 | 0,0,300,30 | 0,0,300,30'],
    ['<div style="height:200px"><div style="display:inline-flex;height:100px"><div style="aspect-ratio:2/1"></div></div></div>',
        '0,0,300,200 | 0,0,200,100 | 0,0,200,100'],
    ['<div><div style="display:inline-flex;height:50%"><div style="aspect-ratio:2/1"></div></div></div>',
        '0,0,300,18 | 0,14,0,0 | 0,14,0,0'],
];
for (const [html, want] of cases) {
    holder.innerHTML = html;
    const o = holder.getBoundingClientRect();
    const got = [...holder.querySelectorAll('div')].map((e) => {
        const r = e.getBoundingClientRect();
        return [r.left - o.left, r.top - o.top, r.width, r.height];
    });
    const near = want.split(' | ').every((box, i) => box.split(',').every((v, k) => Math.abs(got[i][k] - v) < 0.6));
    assert(near, `${html}: ${got.map((b) => b.join(',')).join(' | ')}, not ${want}`);
}

holder.remove();
sheet.remove();
console.log(`test_ratio_items OK (${cases.length} layouts)`);
