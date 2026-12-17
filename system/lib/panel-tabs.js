// A settings panel of tabs (system/settings/video.html, input.html): the tab
// strip, the pages, the footer's resets, the tick of the shown tab, sizing,
// and groups an app can turn off. PanelTabs.create(opts) makes one:
//   opts.policy()   what the app allows ({part: false} turns a group off)
//   opts.offNote    what an off group says
//   opts.resetAll   {label, what, prefixes} for the footer's second reset
// The page has #panel, #tabs, #pages and #footer.
(function() {
    var UI = PanelUI, el = UI.el;

    window.PanelTabs = {
        create: function(opts) {
            opts = opts || {};
            var panel = document.getElementById('panel');
            var tabsEl = document.getElementById('tabs');
            var pagesEl = document.getElementById('pages');
            var footer = document.getElementById('footer');
            var tabs = [], current = null, groups = [];

            function policy() {
                try { return opts.policy ? opts.policy() : null; } catch (e) { return null; }
            }

            var P = {
                UI: UI, el: el,

                // A tab. o: what (the name a reset asks about), resets() (the
                // prefixes it resets). The tab may set show, hide, tick() and
                // resize(width, height).
                addTab: function(id, label, o) {
                    var t = { id: id, label: label, what: (o && o.what) || label.toLowerCase(),
                              resets: (o && o.resets) || function() { return []; } };
                    t.tab = el('span', 'tab', tabsEl, label);
                    t.tab.id = 'tab-' + id;
                    t.page = el('div', 'page', pagesEl);
                    t.tab.addEventListener('click', function() { P.showTab(t); });
                    tabs.push(t);
                    return t;
                },

                // A group (PanelUI.group); `part` is the policy part that
                // turns it off in this app.
                group: function(parent, o) {
                    if (o.part) o.offNote = opts.offNote;
                    var g = UI.group(parent, o);
                    if (o.part) groups.push({ g: g, part: o.part });
                    return g;
                },

                // A labelled row: the label, then whatever the caller puts in it.
                row: function(parent, label, hint) {
                    var r = el('div', 'row', parent);
                    var l = el('span', 'label', r, label);
                    if (hint) l.title = hint;
                    return r;
                },

                refreshPolicy: function() {
                    var p = policy();
                    for (var i = 0; i < groups.length; i++) {
                        var off = !!(p && p[groups[i].part] === false);
                        groups[i].g.note.style.setProperty('display', off ? 'block' : 'none');
                        groups[i].g.refresh();
                    }
                },

                showTab: function(t) {
                    if (typeof t === 'string') t = tabs.filter(function(x) { return x.id === t; })[0];
                    if (!t) return;
                    if (current && current !== t && current.hide) current.hide();
                    current = t;
                    // One tab needs no strip (the space stays, as the pages' height assumes it).
                    tabsEl.style.setProperty('visibility', tabs.length > 1 ? 'visible' : 'hidden');
                    for (var i = 0; i < tabs.length; i++) {
                        tabs[i].tab.className = 'tab' + (tabs[i] === t ? ' on' : '');
                        tabs[i].page.className = 'page' + (tabs[i] === t ? ' on' : '');
                    }
                    if (t.show) t.show();
                    P.refreshPolicy();
                    layout();
                },

                // Take every tab away, for a panel that builds them again.
                clear: function() {
                    for (var i = 0; i < tabs.length; i++) {
                        tabsEl.removeChild(tabs[i].tab);
                        pagesEl.removeChild(tabs[i].page);
                    }
                    tabs.length = 0;
                    groups.length = 0;
                    current = null;
                },

                current: function() { return current; },
                width: function() { return PanelLayout.content().inner - 10; },

                start: function() {
                    footerBar();
                    PanelLayout.onResize(layout);
                    P.showTab(tabs[0]);
                }
            };

            function layout() {
                PanelLayout.positionContent(panel);
                var c = PanelLayout.content();
                var h = c.height - 14 - 44 - 50 - 8;
                for (var i = 0; i < tabs.length; i++) tabs[i].page.style.setProperty('height', h + 'px');
                if (current && current.resize) current.resize(P.width(), h);
            }

            function footerBar() {
                var right = el('span', 'right', footer);
                UI.resetButton(right, footer, {
                    label: 'Reset tab…',
                    what: function() { return current ? 'the ' + current.what : 'this tab'; },
                    prefixes: function() { return current ? current.resets() : []; },
                    after: function() { P.refreshPolicy(); if (current && current.show) current.show(); }
                }).id = 'reset-tab';
                if (opts.resetAll) {
                    UI.resetButton(right, footer, {
                        label: opts.resetAll.label, what: function() { return opts.resetAll.what; },
                        prefixes: function() { return opts.resetAll.prefixes; },
                        after: function() { if (current && current.show) current.show(); }
                    }).id = opts.resetAll.id;
                }
                setInterval(function() {
                    if (!__bro.settingsUI.isVisible() || !current) return;
                    if (current.tick) current.tick();
                }, 100);
            }

            // A panel shown again finds the settings as they are now.
            var wasVisible = false;
            setInterval(function() {
                var v = __bro.settingsUI.isVisible();
                if (v && !wasVisible) { UI.refreshAll(); P.refreshPolicy(); if (current && current.show) current.show(); layout(); }
                if (!v && wasVisible) { UI.flush(); if (current && current.hide) current.hide(); }
                wasVisible = v;
            }, 250);

            return P;
        }
    };
})();
