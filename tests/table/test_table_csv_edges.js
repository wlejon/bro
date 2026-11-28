// CSV ingest at its edges: blank lines anywhere are no records, a value past
// the inferred int32 type is null rather than wrapped, and a UTF-8 BOM on an
// in-memory string is not part of the first header. Plus a Parquet round trip
// of nullable columns (one definition level).

const q = bro.table;

{
    // inferSampleRows: 2, so rows after the sample go through the typed path.
    const lines = ['id,name', '1,a', '', '2,b', '', '3,c', '', '4,d', '', ''];
    const t = q.fromCSV(lines.join('\n'), { inferSampleRows: 2 });
    assert(t.rowCount === 4, 'blank lines before and after the sample are skipped: ' + t.rowCount);
    for (let i = 0; i < 4; i++) {
        assert(t.get(i, 'id') === i + 1 && t.get(i, 'name') === 'abcd'[i], 'row ' + i + ' intact');
    }
}

{
    const t = q.fromCSV('n\n1\n2\n3000000000\n-5\n', { inferSampleRows: 2 });
    assert(t.rowCount === 4, '4 rows');
    assert(t.get(2, 'n') === null, 'a value past int32 is null, not wrapped: ' + t.get(2, 'n'));
    assert(t.get(3, 'n') === -5, 'the next row reads');
}

{
    const t = q.fromCSV('﻿key,v\nx,1\n');
    assert(t.get(0, 'key') === 'x', 'the BOM is not part of the first header');
}

{
    const tbl = q.create({ id: 'i32', d: 'f64', s: 'string' });
    const rows = [];
    for (let i = 0; i < 50; i++) rows.push({ id: i, d: i % 3 === 0 ? null : i / 4, s: i % 5 === 0 ? null : 's' + i });
    tbl.insertMany(rows);
    const rt = q.fromParquet(tbl.toParquetBytes({}));
    assert(rt.rowCount === 50, 'parquet round trip rows');
    for (let i = 0; i < 50; i++) {
        assert(rt.get(i, 'd') === (i % 3 === 0 ? null : i / 4), 'd ' + i);
        assert(rt.get(i, 's') === (i % 5 === 0 ? null : 's' + i), 's ' + i);
    }
}
