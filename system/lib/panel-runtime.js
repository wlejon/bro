// Shared layout helper for system settings panels (system/nav.html and
// system/settings/*.html). The preferences modal is a card centered in the
// viewport, sized from it (larger windows get a larger card, within limits),
// split into a sidebar (owned by nav.html) and a content region (owned by
// each settings/*.html panel). Every panel needs the same card geometry to
// line up with the shell, so it lives here once.
(function() {
    var SIDEBAR_W = 200, HEADER_H = 52;
    var MIN_W = 760, MAX_W = 1120, MIN_H = 540, MAX_H = 780, MARGIN = 24;

    function cardSize(vp) {
        var w = Math.min(MAX_W, Math.max(MIN_W, Math.round(vp.width * 0.72)));
        var h = Math.min(MAX_H, Math.max(MIN_H, Math.round(vp.height * 0.82)));
        return { width: Math.max(320, Math.min(w, vp.width - MARGIN)),
                 height: Math.max(240, Math.min(h, vp.height - MARGIN)) };
    }

    function cardRect(vp) {
        var s = cardSize(vp);
        return {
            left: Math.max(0, Math.floor((vp.width - s.width) / 2)),
            top: Math.max(0, Math.floor((vp.height - s.height) / 2)),
            width: s.width, height: s.height
        };
    }

    function contentRect(vp) {
        var c = cardRect(vp);
        return {
            left: c.left + SIDEBAR_W, top: c.top + HEADER_H,
            width: c.width - SIDEBAR_W, height: c.height - HEADER_H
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

        // Raw geometry, for callers composing their own layout.
        cardRect: cardRect,
        contentRect: contentRect,
        // The content region now: {left, top, width, height}.
        content: function() { return contentRect(viewport()); },

        // nav.html: position the modal card, and size the full-viewport
        // backdrop if one is passed.
        positionCard: function(cardEl, backdropEl) {
            var vp = viewport();
            if (backdropEl) {
                backdropEl.style.setProperty('width', vp.width + 'px');
                backdropEl.style.setProperty('height', vp.height + 'px');
            }
            applyRect(cardEl, cardRect(vp));
        },

        // settings/*.html: position the panel's content region (inside the
        // card, to the right of the sidebar and below the header).
        positionContent: function(panelEl) {
            applyRect(panelEl, contentRect(viewport()));
        },

        // Call fn() immediately, then wire it as the engine's per-panel
        // resize hook.
        onResize: function(fn) {
            fn();
            window.__onResize = fn;
        }
    };
})();
