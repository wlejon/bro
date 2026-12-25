// Both processes of test_app_instance_closing.js, by $BRO_TEST_SI_ROLE. The
// first closes slowly: its page keeps something in `pagehide` for a second.
const fs = require('fs');
const out = process.env.BRO_TEST_SI_OUT;
const mark = (name, data) => fs.writeFileSync(`${out}.${name}`, JSON.stringify(data));
if (process.env.BRO_TEST_SI_ROLE === 'first') {
    assert(bro.app.singleInstance === true, 'the first launch holds the channel');
    window.addEventListener('pagehide', () => {
        mark('closing', true);
        wallSleep(1000);
        localStorage.setItem('kept', 'as it closed');
    });
} else {
    mark('second', { holds: bro.app.singleInstance, kept: localStorage.getItem('kept') });
}
