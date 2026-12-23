// Whether a verify-formal.sh --json report (`d`) is as test_verify_formal_changed.sh
// expects it: JSON, and every expression after it true.
//   bronze run check_report.js -- <file of the report> <expression> ...
const [file, ...expressions] = Bronze.args.filter((a) => a !== '--');
const text = Bronze.fs.readText(file);
const d = JSON.parse(text);
/** Whether the lists hold the same, in any order. */
const same = (a, b) => JSON.stringify([...a].sort()) === JSON.stringify([...b].sort());
for (const expression of expressions) {
    if (new Function('d', 'same', `return (${expression});`)(d, same) !== true) {
        console.error(`FAIL: ${expression}\n  of ${text}`);
        Bronze.exit(1);
    }
}
