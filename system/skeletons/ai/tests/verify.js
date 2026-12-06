// Default headless verification: boot, settle layout, and run bro.eye.audit().
advanceTime(64);
flush();

const report = bro.eye.audit();
assert(report && typeof report === 'object', 'bro.eye.audit() should return a report');
if (!report.ok) {
    console.error('bro.eye.audit() defects:', JSON.stringify(report.defects || report, null, 2));
}
assert(report.ok === true, 'bro.eye.audit() should pass with zero blocking defects');
console.log('verify: PASS');
