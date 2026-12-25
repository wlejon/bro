// Worker of test_worker_intl.js: what Intl is here, by the same expressions
// the page is asked.
const answers = {};
for (const [name, source] of Object.entries(self.name ? JSON.parse(self.name) : {})) {
    try { answers[name] = String((0, eval)(source)); } catch (e) { answers[name] = 'threw ' + e; }
}
postMessage(answers);
