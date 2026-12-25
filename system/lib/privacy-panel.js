// The Privacy settings panel (system/settings/privacy.html): what this app
// may reach outside itself (docs/apps.md, Permissions): each capability it
// declares with the viewer's decision and when it was last used, and the
// files and folders picked for it. Changes go through __bro.privacy, which
// takes them only from the viewer's own clicks here, and reach the running
// app at once (a capability taken back is revoked as it runs).
(function() {
    var UI = PanelUI, el = UI.el;
    var PP = PanelTabs.create({});
    window.PrivacyPanel = PP;

    function ago(ms) {
        if (!ms) return 'never used';
        var s = Math.max(0, (Date.now() - ms) / 1000);
        if (s < 90) return 'used just now';
        if (s < 5400) return 'used ' + Math.round(s / 60) + ' min ago';
        if (s < 129600) return 'used ' + Math.round(s / 3600) + ' h ago';
        return 'used ' + new Date(ms).toLocaleDateString();
    }

    var tab = PP.addTab('app', 'This app', { what: 'permissions' });
    var head, capsBody, pathsBody, reset;
    (function() {
        var g = PP.group(tab.page, { title: 'What ' + __bro.privacy.state().app + ' may do' });
        head = el('div', 'none', g.body);
        head.id = 'privacy-app';
        capsBody = el('div', null, g.body);
        capsBody.id = 'privacy-caps';
        reset = UI.button(el('div', 'cap', g.body), 'Ask me again about all of them', function() { __bro.privacy.reset(); draw(); }, 'small');
        reset.id = 'privacy-reset';

        var p = PP.group(tab.page, { title: 'Files and folders you opened in it' });
        pathsBody = el('div', null, p.body);
        pathsBody.id = 'privacy-paths';
    })();

    var last = '';
    function draw() {
        var st = __bro.privacy.state();
        var key = JSON.stringify(st);
        if (key === last) return;
        last = key;
        head.textContent = st.devMode ? 'Developer mode: all of this is allowed' : '';
        capsBody.innerHTML = '';
        if (!st.capabilities.length) el('div', 'none', capsBody, 'It needs nothing outside itself.');
        reset.style.setProperty('display', st.capabilities.some(function(c) { return c.decision !== 'ask'; }) ? 'inline-block' : 'none');
        st.capabilities.forEach(function(c) {
            var r = el('div', 'cap', capsBody);
            r.setAttribute('data-cap', c.name);
            el('span', 'name', r, c.summary.charAt(0).toUpperCase() + c.summary.slice(1));
            el('span', 'used', r, ago(c.lastUsed));
            UI.seg(r, { options: [['allow', 'Allow'], ['ask', 'Ask'], ['deny', 'Deny']],
                        get: function() { return c.decision; },
                        set: function(v) { __bro.privacy.set(c.name, v); c.decision = v; } }).refresh();
        });
        pathsBody.innerHTML = '';
        if (!st.picked.length) el('div', 'none', pathsBody, 'None');
        st.picked.forEach(function(path) {
            var r = el('div', 'path', pathsBody);
            el('span', 'p', r, path);
            UI.button(r, 'Forget', function() { __bro.privacy.forget(path); draw(); }, 'small ghost');
        });
    }
    tab.show = draw;
    // Answers given to the app's prompts, or elsewhere, show within a second
    // (the state reads the grant store from disk, so not every frame).
    var lastTick = 0;
    tab.tick = function() {
        var now = Date.now();
        if (now - lastTick < 1000) return;
        lastTick = now;
        draw();
    };
})();
