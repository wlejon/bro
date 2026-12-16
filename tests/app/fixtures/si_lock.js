// Both processes of test_app_instance_lock.js, by $BRO_TEST_SI_ROLE.
//
//   first   holds the channel, lets it go, then asks for it back while the
//           second holds it (false) and after the second has gone (true).
//   second  launched while the first had let go: it must not hand off. It
//           holds the channel until the test says to leave.
//
// Each step is a file beside $BRO_TEST_SI_OUT, so the test can sequence two
// processes without a clock.
const fs = require('fs');
const out = process.env.BRO_TEST_SI_OUT;
const role = process.env.BRO_TEST_SI_ROLE;
const mark = (name, data) => fs.writeFileSync(`${out}.${name}`, JSON.stringify(data === undefined ? true : data));
const waitFor = (name) => {
    const end = Date.now() + 120000;
    while (!fs.existsSync(`${out}.${name}`) && Date.now() < end) { advanceTime(16); wallSleep(10); }
    assert(fs.existsSync(`${out}.${name}`), `${role} waited 120 s for ${name}`);
};

// macOS CI had a second whose page thread went quiet for 30 s after
// second-up: a stall of 5 s logs its backtrace, which the test prints.
if (__host.startHangWatchdog) __host.startHangWatchdog(5000, 0);

if (role === 'first') {
    assert(bro.app.singleInstance === true, 'the first launch holds the channel');
    bro.app.releaseInstance();
    mark('released', bro.app.singleInstance);
    waitFor('second-up');
    mark('claim-while-held', bro.app.claimInstance());
    waitFor('second-gone');
    mark('claim-after', bro.app.claimInstance());
    mark('holds-after', bro.app.singleInstance);
} else {
    mark('second-up', bro.app.singleInstance);
    waitFor('second-leave');
}
