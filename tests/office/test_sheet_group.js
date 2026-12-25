// bro.sheet: GROUPBY and PIVOTBY, functions handed over by name, and bonds with an odd period.
const eq = (got, want, what) => assert(JSON.stringify(got) === JSON.stringify(want), what + ': ' + JSON.stringify(got) + ', not ' + JSON.stringify(want));
const near = (got, want, what) => assert(typeof got === 'number' && Math.abs(got - want) < 1e-5, what + ': ' + JSON.stringify(got) + ', not ' + want);

const book = bro.sheet.create(), s = book.add('Data', [['region', 'product', 'sales'], ['East', 'Tea', 4], ['West', 'Tea', 3], ['East', 'Cake', 5], ['East', 'Tea', 2]]);
eq(s.evaluate('GROUPBY(A1:A5,C1:C5,SUM,3)'), [['region', 'sales'], ['East', 11], ['West', 3], ['Total', 14]], 'by one field');
eq(s.evaluate('GROUPBY(A2:B5,C2:C5,SUM,0,2)'), [['East', 'Cake', 5], ['East', 'Tea', 6], ['East', '', 11], ['West', 'Tea', 3], ['West', '', 3], ['Grand Total', '', 14]], 'by two, with their totals');
eq(s.evaluate('GROUPBY(A2:A5,C2:C5,LAMBDA(x,MAX(x)),0,0,-1)'), [['West', 3], ['East', 5]], 'a LAMBDA, from the last');
eq(s.evaluate('GROUPBY(A2:A5,C2:C5,SUM,0,0,2)'), [['West', 3], ['East', 11]], 'in the order of the values');
eq(s.evaluate('GROUPBY(A2:A5,C2:C5,SUM,0,0,,B2:B5="Tea")'), [['East', 6], ['West', 3]], 'some of the rows');
eq(s.evaluate('GROUPBY(A2:A5,C2:C5,PERCENTOF,0,0)'), [['East', 11 / 14], ['West', 3 / 14]], 'parts of the whole');
eq(s.evaluate('PIVOTBY(A2:A5,B2:B5,C2:C5,SUM)'), [['', 'Cake', 'Tea', 'Total'], ['East', 5, 6, 11], ['West', '', 3, 3], ['Total', 5, 9, 14]], 'across too');
eq(s.evaluate('PIVOTBY(A2:A5,B2:B5,C2:C5,PERCENTOF,0,0,,0,,,1)'), [['', 'Cake', 'Tea'], ['East', 5 / 11, 6 / 11], ['West', '', 1]], 'parts of their row');

s.set('E1', '=GROUPBY(A2:A5,C2:C5,SUM)');
const bytes = book.toBytes(), xml = bro.zip.open(bytes).text('xl/worksheets/sheet1.xml');
assert(xml.includes('_xlfn.GROUPBY(A2:A5,C2:C5,_xleta.SUM)'), 'as Excel spells it');
eq(bro.sheet.open(bytes).sheet(0).cell('E1').formula, '=GROUPBY(A2:A5,C2:C5,SUM)', 'and read again');

near(s.evaluate('ODDFPRICE(DATE(2008,11,11),DATE(2021,3,1),DATE(2008,10,15),DATE(2009,3,1),0.0785,0.0625,100,2,1)'), 113.597717, 'a short first period');
near(s.evaluate('ODDFYIELD(DATE(2008,11,11),DATE(2021,3,1),DATE(2008,10,15),DATE(2009,3,1),0.0575,84.5,100,2,0)'), 0.077246, 'its yield');
near(s.evaluate('ODDLPRICE(DATE(2008,2,7),DATE(2008,6,15),DATE(2007,10,15),0.0375,0.0405,100,2,0)'), 99.878286, 'a long last period');
near(s.evaluate('ODDLYIELD(DATE(2008,4,20),DATE(2008,6,15),DATE(2007,12,24),0.0375,99.875,100,2,0)'), 0.045192, 'its yield');
console.log('bro.sheet groups and odd bonds ok');
