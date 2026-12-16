// Shared layout helper for system settings panels (system/nav.html and
// system/settings/*.html). The Preferences fill the window below the menu
// bar: a sidebar (owned by nav.html) and a header across the top, and a
// content region (owned by each settings/*.html panel) whose column is at
// most MAX_INNER wide, centred, so a wide window does not stretch controls.
// Every panel needs the same geometry to line up with the shell, so it lives
// here once.
(function() {
    var SIDEBAR_W = 220, HEADER_H = 52, MAX_INNER = 1180, MIN_PAD = 28;

    function cardRect(vp) {
        var top = Math.max(0, vp.contentTop || 0);
        return { left: 0, top: top, width: vp.width, height: Math.max(100, vp.height - top) };
    }

    // The content region, and the column inside it: `pad` each side,
    // `inner` wide.
    function contentRect(vp) {
        var c = cardRect(vp);
        var width = Math.max(200, c.width - SIDEBAR_W);
        var inner = Math.min(MAX_INNER, width - 2 * MIN_PAD);
        return {
            left: c.left + SIDEBAR_W, top: c.top + HEADER_H,
            width: width, height: c.height - HEADER_H,
            inner: inner, pad: Math.floor((width - inner) / 2)
        };
    }

    function applyRect(el, rect) {
        el.style.setProperty('left', rect.left + 'px');
        el.style.setProperty('top', rect.top + 'px');
        el.style.setProperty('width', rect.width + 'px');
        el.style.setProperty('height', rect.height + 'px');
    }

    function viewport() { return __bro.settingsUI.getViewport(); }

    window.PanelLayout = {
        SIDEBAR_W: SIDEBAR_W, HEADER_H: HEADER_H,

        cardRect: cardRect,
        contentRect: contentRect,
        // The content region now: {left, top, width, height, inner, pad}.
        content: function() { return contentRect(viewport()); },

        // nav.html: the whole Preferences surface (and the backdrop, if one
        // is passed).
        positionCard: function(cardEl, backdropEl) {
            var vp = viewport();
            if (backdropEl) {
                backdropEl.style.setProperty('width', vp.width + 'px');
                backdropEl.style.setProperty('height', vp.height + 'px');
            }
            applyRect(cardEl, cardRect(vp));
        },

        // settings/*.html: the panel's content region, its column centred
        // (the padding, and a #footer inside, follow it).
        positionContent: function(panelEl) {
            var c = contentRect(viewport());
            applyRect(panelEl, c);
            panelEl.style.setProperty('padding-left', c.pad + 'px');
            panelEl.style.setProperty('padding-right', c.pad + 'px');
            var footer = panelEl.querySelector('#footer');
            if (footer) {
                footer.style.setProperty('left', c.pad + 'px');
                footer.style.setProperty('right', c.pad + 'px');
            }
        },

        // Call fn() immediately, then on every resize of the window.
        onResize: function(fn) {
            fn();
            window.__onResize = fn;
        }
    };
})();
