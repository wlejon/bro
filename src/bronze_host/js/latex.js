// bro.math.fromLatex: LaTeX mathematics to MathML markup (docs/math-api.js).
//
// A recursive parser over tokens. Each piece of a formula becomes an atom,
// { m, c }: its markup and what TeX calls its class ('ord', 'bin', 'rel',
// 'open', 'close', 'punct', 'op', 'fn', 'space'), which decides whether a minus
// is a sign and where a function's name wants a thin space. Spacing around
// operators is otherwise left to MathML's operator dictionary. A command that
// is not known is shown as an <merror> in its place; nothing throws.
//
// Compiled by bronze at build time and run at the first touch of
// bro.math.fromLatex (host_js_modules.cpp), which reads
// globalThis.__bro_math_from_latex.

(function () {
    'use strict';
    const g = globalThis;

    // "name character name character ..."
    const table = (words) => {
        const map = new Map();
        const list = words.trim().split(/\s+/);
        for (let i = 0; i + 1 < list.length; i += 2) map.set(list[i], list[i + 1]);
        return map;
    };

    const LETTERS = table(`
        alpha α beta β gamma γ delta δ epsilon ϵ varepsilon ε zeta ζ eta η theta θ vartheta ϑ iota ι kappa κ
        varkappa ϰ lambda λ mu μ nu ν xi ξ omicron ο pi π varpi ϖ rho ρ varrho ϱ sigma σ varsigma ς tau τ
        upsilon υ phi ϕ varphi φ chi χ psi ψ omega ω digamma ϝ partial ∂ ell ℓ imath ı jmath ȷ`);
    const UPRIGHT = table(`
        Gamma Γ Delta Δ Theta Θ Lambda Λ Xi Ξ Pi Π Sigma Σ Upsilon Υ Phi Φ Psi Ψ Omega Ω infty ∞ nabla ∇ hbar ℏ
        hslash ℏ Re ℜ Im ℑ wp ℘ aleph ℵ beth ℶ gimel ℷ daleth ℸ emptyset ∅ varnothing ∅ angle ∠ measuredangle ∡
        sphericalangle ∢ top ⊤ bot ⊥ triangle △ square □ Box □ blacksquare ■ lozenge ◊ Diamond ◊ bigstar ★ diamondsuit ♢
        heartsuit ♡ clubsuit ♣ spadesuit ♠ flat ♭ natural ♮ sharp ♯ degree ° prime ′ backprime ‵ mho ℧ eth ð
        checkmark ✓ dagger † ddagger ‡ S § P ¶ copyright © pounds £ yen ¥ ldots … dots … cdots ⋯ dotsc … dotsb ⋯
        dotsm ⋯ dotsi ⋯ dotso … vdots ⋮ ddots ⋱ surd √ complement ∁ % % $ $ # # _ _ & &`);
    const BINARY = table(`
        pm ± mp ∓ times × div ÷ cdot ⋅ ast ∗ star ⋆ circ ∘ bullet ∙ oplus ⊕ ominus ⊖ otimes ⊗ oslash ⊘ odot ⊙
        cup ∪ cap ∩ uplus ⊎ sqcup ⊔ sqcap ⊓ vee ∨ lor ∨ wedge ∧ land ∧ setminus ∖ smallsetminus ∖ wr ≀ amalg ⨿
        diamond ⋄ bigcirc ◯ triangleleft ◃ triangleright ▹ ltimes ⋉ rtimes ⋊ boxplus ⊞ boxminus ⊟ boxtimes ⊠
        boxdot ⊡ barwedge ⊼ veebar ⊻ curlyvee ⋎ curlywedge ⋏ dotplus ∔ intercal ⊺ divideontimes ⋇`);
    const RELATIONS = table(`
        leq ≤ le ≤ geq ≥ ge ≥ neq ≠ ne ≠ equiv ≡ approx ≈ cong ≅ sim ∼ simeq ≃ propto ∝ ll ≪ gg ≫ lll ⋘ ggg ⋙
        prec ≺ succ ≻ preceq ⪯ succeq ⪰ subset ⊂ supset ⊃ subseteq ⊆ supseteq ⊇ subsetneq ⊊ supsetneq ⊋
        nsubseteq ⊈ nsupseteq ⊉ sqsubseteq ⊑ sqsupseteq ⊒ sqsubset ⊏ sqsupset ⊐ in ∈ notin ∉ ni ∋ owns ∋ mid ∣
        nmid ∤ parallel ∥ nparallel ∦ perp ⊥ vdash ⊢ dashv ⊣ models ⊨ vDash ⊨ Vdash ⊩ nvdash ⊬ nvDash ⊭ asymp ≍
        doteq ≐ bowtie ⋈ frown ⌢ smile ⌣ leqslant ⩽ geqslant ⩾ lesssim ≲ gtrsim ≳ lessgtr ≶ gtrless ≷ lessapprox ⪅
        gtrapprox ⪆ nleq ≰ ngeq ≱ nless ≮ ngtr ≯ triangleq ≜ coloneqq ≔ eqqcolon ≕ colon : therefore ∴ because ∵
        trianglelefteq ⊴ trianglerighteq ⊵ vartriangleleft ⊲ vartriangleright ⊳ approxeq ≊ thickapprox ≈ backsim ∽
        to → rightarrow → leftarrow ← gets ← leftrightarrow ↔ Rightarrow ⇒ Leftarrow ⇐ Leftrightarrow ⇔
        implies ⟹ impliedby ⟸ iff ⟺ longrightarrow ⟶ longleftarrow ⟵ longleftrightarrow ⟷ Longrightarrow ⟹
        Longleftarrow ⟸ Longleftrightarrow ⟺ mapsto ↦ longmapsto ⟼ hookrightarrow ↪ hookleftarrow ↩ uparrow ↑
        downarrow ↓ updownarrow ↕ Uparrow ⇑ Downarrow ⇓ Updownarrow ⇕ nearrow ↗ searrow ↘ swarrow ↙ nwarrow ↖
        rightharpoonup ⇀ rightharpoondown ⇁ leftharpoonup ↼ leftharpoondown ↽ rightleftharpoons ⇌ leftrightharpoons ⇋
        leadsto ⇝ rightsquigarrow ⇝ nrightarrow ↛ nleftarrow ↚ nRightarrow ⇏ nLeftarrow ⇍ nleftrightarrow ↮
        twoheadrightarrow ↠ twoheadleftarrow ↞ rightarrowtail ↣ leftarrowtail ↢ circlearrowleft ↺ circlearrowright ↻
        curvearrowleft ↶ curvearrowright ↷ rightrightarrows ⇉ leftleftarrows ⇇ rightleftarrows ⇄ leftrightarrows ⇆`);
    const PREFIXES = table(`forall ∀ exists ∃ nexists ∄ neg ¬ lnot ¬`);
    const SUMS = table(`
        sum ∑ prod ∏ coprod ∐ bigcup ⋃ bigcap ⋂ bigvee ⋁ bigwedge ⋀ bigoplus ⨁ bigotimes ⨂ bigodot ⨀ biguplus ⨄
        bigsqcup ⨆`);
    const INTEGRALS = table(`int ∫ iint ∬ iiint ∭ iiiint ⨌ oint ∮ oiint ∯ oiiint ∰ intop ∫ smallint ∫`);
    const FUNCTIONS = new Set(`arccos arcsin arctan arg cos cosh cot coth csc deg dim exp hom ker lg ln log sec sin
        sinh tan tanh sech csch arcsec arccsc arccot arsinh arcosh artanh tr rank sgn`.split(/\s+/));
    // Named operators whose subscript goes beneath them in display style.
    const LIMITS = new Map([['lim', 'lim'], ['limsup', 'lim sup'], ['liminf', 'lim inf'], ['max', 'max'], ['min', 'min'],
        ['sup', 'sup'], ['inf', 'inf'], ['det', 'det'], ['gcd', 'gcd'], ['Pr', 'Pr'], ['argmax', 'arg max'],
        ['argmin', 'arg min'], ['injlim', 'inj lim'], ['projlim', 'proj lim']]);

    const DELIMITERS = table(`
        ( ( ) ) [ [ ] ] { { } } | | \\| ‖ / / < ⟨ > ⟩ langle ⟨ rangle ⟩ lfloor ⌊ rfloor ⌋ lceil ⌈ rceil ⌉ lbrace {
        rbrace } lbrack [ rbrack ] vert | Vert ‖ lvert | rvert | lVert ‖ rVert ‖ backslash \\ uparrow ↑ downarrow ↓
        updownarrow ↕ Uparrow ⇑ Downarrow ⇓ Updownarrow ⇕ lgroup ⟮ rgroup ⟯ llbracket ⟦ rrbracket ⟧ ulcorner ⌜ urcorner ⌝
        llcorner ⌞ lrcorner ⌟`);
    const OPENING = new Set(['langle', 'lfloor', 'lceil', 'lbrace', 'lbrack', 'lvert', 'lVert', 'lgroup', 'llbracket',
        'ulcorner', 'llcorner']);
    const CLOSING = new Set(['rangle', 'rfloor', 'rceil', 'rbrace', 'rbrack', 'rvert', 'rVert', 'rgroup', 'rrbracket',
        'urcorner', 'lrcorner']);
    const BIG = new Map([['big', 1.2], ['Big', 1.8], ['bigg', 2.4], ['Bigg', 3]]);

    const VARIANTS = new Map([['mathbb', 'double-struck'], ['Bbb', 'double-struck'], ['mathcal', 'script'],
        ['mathscr', 'script'], ['mathfrak', 'fraktur'], ['mathbf', 'bold'], ['mathrm', 'normal'], ['rm', 'normal'],
        ['mathup', 'normal'], ['mathit', 'italic'], ['mathsf', 'sans-serif'], ['mathtt', 'monospace'],
        ['boldsymbol', 'bold-italic'], ['bm', 'bold-italic'], ['mathbfit', 'bold-italic'], ['mathbfcal', 'bold-script'],
        ['mathnormal', ''], ['symbf', 'bold'], ['symrm', 'normal']]);
    const TEXTS = new Map([['text', ''], ['textrm', ''], ['textnormal', ''], ['mbox', ''], ['hbox', ''], ['textup', ''],
        ['textbf', 'bold'], ['textit', 'italic'], ['emph', 'italic'], ['textsf', 'sans-serif'], ['texttt', 'monospace']]);

    // The mark, and whether it stretches over its base.
    const ACCENTS = new Map([['hat', ['^', false]], ['widehat', ['^', true]], ['tilde', ['~', false]],
        ['widetilde', ['~', true]], ['bar', ['¯', false]], ['overline', ['‾', true]], ['dot', ['˙', false]],
        ['ddot', ['¨', false]], ['check', ['ˇ', false]], ['widecheck', ['ˇ', true]], ['breve', ['˘', false]],
        ['acute', ['´', false]], ['grave', ['`', false]], ['mathring', ['˚', false]], ['vec', ['→', false]],
        ['overrightarrow', ['→', true]], ['overleftarrow', ['←', true]], ['overleftrightarrow', ['↔', true]],
        ['overbrace', ['⏞', true]], ['overbracket', ['⎴', true]], ['overparen', ['⏜', true]]]);
    const UNDERS = new Map([['underline', '_'], ['underbrace', '⏟'], ['underbracket', '⎵'], ['underparen', '⏝'],
        ['underrightarrow', '→'], ['underleftarrow', '←']]);
    const ARROWS = new Map([['xrightarrow', '→'], ['xleftarrow', '←'], ['xleftrightarrow', '↔'], ['xRightarrow', '⇒'],
        ['xLeftarrow', '⇐'], ['xLeftrightarrow', '⇔'], ['xmapsto', '↦'], ['xhookrightarrow', '↪'], ['xhookleftarrow', '↩']]);

    const SPACES = new Map([[',', 3 / 18], ['thinspace', 3 / 18], [':', 4 / 18], ['>', 4 / 18], ['medspace', 4 / 18],
        [';', 5 / 18], ['thickspace', 5 / 18], ['!', -3 / 18], ['negthinspace', -3 / 18], [' ', 0.25], ['quad', 1],
        ['qquad', 2], ['enspace', 0.5], ['enskip', 0.5]]);
    const STYLES = new Map([['displaystyle', ['true', 0]], ['textstyle', ['false', 0]], ['scriptstyle', ['false', 1]],
        ['scriptscriptstyle', ['false', 2]]]);
    const NEGATED = new Map([['=', '≠'], ['<', '≮'], ['>', '≯'], ['≤', '≰'], ['≥', '≱'], ['∈', '∉'], ['∋', '∌'], ['⊂', '⊄'],
        ['⊃', '⊅'], ['⊆', '⊈'], ['⊇', '⊉'], ['≡', '≢'], ['∼', '≁'], ['≈', '≉'], ['≅', '≇'], ['∣', '∤'], ['∥', '∦'],
        ['∃', '∄'], ['⊢', '⊬'], ['⊨', '⊭'], ['→', '↛'], ['←', '↚'], ['⇒', '⇏'], ['⇐', '⇍'], ['⇔', '⇎']]);
    const FENCED = new Map([['matrix', ['', '']], ['pmatrix', ['(', ')']], ['bmatrix', ['[', ']']],
        ['Bmatrix', ['{', '}']], ['vmatrix', ['|', '|']], ['Vmatrix', ['‖', '‖']], ['smallmatrix', ['', '']],
        ['cases', ['{', '']], ['dcases', ['{', '']], ['rcases', ['', '}']], ['array', ['', '']], ['subarray', ['', '']]]);
    const ALIGNED = new Set(['aligned', 'align', 'align*', 'alignat', 'alignat*', 'alignedat', 'split', 'eqnarray',
        'eqnarray*', 'flalign', 'flalign*']);
    const PLAIN = new Set(['equation', 'equation*', 'displaymath', 'math', 'gather', 'gather*', 'gathered', 'multline',
        'multline*']);

    const escape = (s) => s.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');
    const em = (n) => `${+n.toFixed(4)}em`;
    const space = (n) => `<mspace width="${em(n)}"></mspace>`;
    const mo = (c, attributes = '') => `<mo${attributes}>${escape(c)}</mo>`;
    const mi = (c, variant = '') => `<mi${variant ? ` mathvariant="${variant}"` : ''}>${escape(c)}</mi>`;
    const fence = (c, form) => c ? mo(c, ` form="${form}" fence="true" stretchy="true" symmetric="true"`) : '';
    const error = (s) => ({ m: `<merror><mtext>${escape(s)}</mtext></merror>`, c: 'ord' });
    const ord = (m) => ({ m, c: 'ord' });
    const EMPTY = '<mrow></mrow>';
    const isLetter = (c) => c.toLowerCase() !== c.toUpperCase();

    // The command each symbol goes by, for one that is typed as itself.
    const NAMES = new Map();
    for (const symbols of [SUMS, INTEGRALS, PREFIXES, BINARY, RELATIONS, UPRIGHT, LETTERS])
        for (const [name, c] of symbols) if (!NAMES.has(c)) NAMES.set(c, name);
    for (const [name, c] of DELIMITERS)
        if ((OPENING.has(name) || CLOSING.has(name) || name === 'Vert') && !NAMES.has(c)) NAMES.set(c, name);

    // What is outside the dollar signs of a text, and inside, by turns.
    function splitAtDollars(source) {
        const parts = [''];
        for (let i = 0; i < source.length; i++) {
            if (source[i] === '\\' && i + 1 < source.length) parts[parts.length - 1] += source[i] + source[++i];
            else if (source[i] === '$') parts.push('');
            else parts[parts.length - 1] += source[i];
        }
        return parts;
    }

    // A TeX or CSS length as a MathML one; '' for what is neither.
    function dimension(text) {
        const found = /^\s*([+-]?\d*\.?\d+)\s*(em|ex|mu|pt|px|pc|cm|mm|in|bp)\s*$/.exec(text);
        if (!found) return '';
        const n = Number(found[1]);
        if (found[2] === 'mu') return em(n / 18);
        if (found[2] === 'bp') return `${n}pt`;
        return `${n}${found[2]}`;
    }

    // k: 'cmd' (v without its backslash), 'ch', or 'sp'; a and b are its place
    // in the source.
    function tokenize(source) {
        const out = [];
        let i = 0;
        while (i < source.length) {
            const a = i;
            const c = source[i];
            if (c === '%') {
                while (i < source.length && source[i] !== '\n') i++;
                continue;
            }
            if (c === '\\') {
                let end = i + 1;
                while (end < source.length && /[A-Za-z]/.test(source[end])) end++;
                if (end === i + 1) end = Math.min(source.length, end + 1);
                const name = source.slice(i + 1, end);
                i = end;
                out.push({ k: 'cmd', v: /\s/.test(name) || name === '' ? ' ' : name, a, b: i });
            } else if (/\s/.test(c)) {
                while (i < source.length && /\s/.test(source[i])) i++;
                out.push({ k: 'sp', v: ' ', a, b: i });
            } else {
                const v = String.fromCodePoint(source.codePointAt(i));
                i += v.length;
                out.push({ k: 'ch', v, a, b: i });
            }
        }
        return out;
    }

    class Parser {
        constructor(source) {
            this.source = source;
            this.tokens = tokenize(source);
            this.at = 0;
            this.variant = null;   // of letters and digits: null outside \mathrm and its like
            this.depth = 0;
        }

        peek() {
            while (this.at < this.tokens.length && this.tokens[this.at].k === 'sp') this.at++;
            return this.at < this.tokens.length ? this.tokens[this.at] : null;
        }
        next() {
            const t = this.peek();
            if (t) this.at++;
            return t;
        }
        isCh(v) {
            const t = this.peek();
            return t !== null && t.k === 'ch' && t.v === v;
        }
        isCmd(v) {
            const t = this.peek();
            return t !== null && t.k === 'cmd' && t.v === v;
        }

        // The source of a braced argument, or of one token.
        raw() {
            const t = this.next();
            if (!t) return '';
            if (t.k !== 'ch' || t.v !== '{') return this.source.slice(t.a, t.b);
            const from = t.b;
            let open = 1;
            while (this.at < this.tokens.length) {
                const u = this.tokens[this.at++];
                if (u.k !== 'ch') continue;
                if (u.v === '{') open++;
                else if (u.v === '}' && --open === 0) return this.source.slice(from, u.a);
            }
            return this.source.slice(from);
        }
        // The source of a bracketed argument, or null.
        bracket() {
            if (!this.isCh('[')) return null;
            const from = this.next().b;
            let open = 0;
            while (this.at < this.tokens.length) {
                const u = this.tokens[this.at++];
                if (u.k !== 'ch') continue;
                if (u.v === '{') open++;
                else if (u.v === '}') open--;
                else if (u.v === ']' && open <= 0) return this.source.slice(from, u.a);
            }
            return this.source.slice(from);
        }
        nested(source) {
            const p = new Parser(source);
            p.depth = this.depth + 1;
            return p.depth > 200 ? EMPTY : p.whole();
        }
        whole() {
            const parts = [];
            while (this.peek()) {
                const before = this.at;
                parts.push(this.list(null, false));
                // What closes nothing is passed over.
                if (this.peek()) this.at++;
                if (this.at === before) break;
            }
            return parts.length === 1 ? parts[0] : `<mrow>${parts.join('')}</mrow>`;
        }

        // An argument: a group, or one atom.
        argument() {
            if (this.isCh('{')) return this.group();
            const t = this.peek();
            if (!t || this.ends(t)) return EMPTY;
            if (t.k === 'ch' && /\d/.test(t.v)) {
                this.at++;
                return `<mn${this.variantAttribute()}>${t.v}</mn>`;
            }
            if (t.k === 'ch' && isLetter(t.v)) {
                this.at++;
                return mi(t.v, this.variant || '');
            }
            const atom = this.atom(null);
            return atom ? atom.m : EMPTY;
        }
        group() {
            this.next();
            this.depth++;
            const m = this.depth > 200 ? (this.at = this.tokens.length, EMPTY) : this.list(null, false);
            this.depth--;
            if (this.isCh('}')) this.next();
            return m;
        }
        variantAttribute() {
            return this.variant && this.variant !== 'normal' ? ` mathvariant="${this.variant}"` : '';
        }
        withVariant(variant, read) {
            const before = this.variant;
            this.variant = variant;
            const m = read();
            this.variant = before;
            return m;
        }

        // Whether a list ends here: at what closes the group, cell or \left it is in.
        ends(t) {
            if (t.k === 'ch') return t.v === '}' || t.v === '&';
            return t.v === '\\' || t.v === 'cr' || t.v === 'end' || t.v === 'right' || t.v === 'middle';
        }

        // Atoms up to the end of the group or cell, as one element. `afterOrd`
        // says a leading sign has something to its left (an aligned cell).
        list(previous, afterOrd) {
            const atoms = [];
            let last = afterOrd ? 'ord' : previous;
            const close = () => this.row(atoms);
            for (;;) {
                const t = this.peek();
                if (!t || this.ends(t)) break;
                if (t.k === 'cmd') {
                    const style = STYLES.get(t.v);
                    if (style) {
                        this.at++;
                        const rest = this.list(last, false);
                        atoms.push(ord(`<mstyle displaystyle="${style[0]}" scriptlevel="${style[1]}">${rest}</mstyle>`));
                        break;
                    }
                    if (t.v === 'color') {
                        this.at++;
                        const colour = this.raw();
                        atoms.push(ord(`<mstyle mathcolor="${escape(colour.trim())}">${this.list(last, false)}</mstyle>`));
                        break;
                    }
                    if (t.v === 'over' || t.v === 'atop' || t.v === 'choose') {
                        this.at++;
                        const top = close(), bottom = this.list(null, false);
                        const m = `<mfrac${t.v === 'over' ? '' : ' linethickness="0"'}>${top}${bottom}</mfrac>`;
                        return t.v === 'choose' ? `<mrow>${fence('(', 'prefix')}${m}${fence(')', 'postfix')}</mrow>` : m;
                    }
                }
                const atom = this.scripted(last);
                if (!atom) continue;
                atoms.push(atom);
                if (atom.c !== 'space') last = atom.c;
            }
            return close();
        }

        // A thin space goes between a function's name and what is beside it.
        row(atoms) {
            const parts = [];
            let left = null;
            for (const a of atoms) {
                if (left && ((left.c === 'fn' && (a.c === 'ord' || a.c === 'fn')) || (a.c === 'fn' && (left.c === 'ord' || left.c === 'close'))))
                    parts.push(space(3 / 18));
                parts.push(a.m);
                left = a;
            }
            if (parts.length === 1) return parts[0];
            return `<mrow>${parts.join('')}</mrow>`;
        }

        // An atom with its primes, subscript and superscript.
        scripted(last) {
            const t = this.peek();
            let base = t.k === 'ch' && (t.v === '^' || t.v === '_' || t.v === "'") ? ord(EMPTY) : this.atom(last);
            if (!base) return null;
            let sub = null, sup = null, primes = 0;
            let limits = base.limits === true, moves = base.moves === true;
            for (;;) {
                if (this.isCmd('limits')) { this.at++; limits = true; moves = false; continue; }
                if (this.isCmd('nolimits')) { this.at++; limits = false; continue; }
                if (this.isCmd('displaylimits')) { this.at++; limits = true; continue; }
                if (this.isCh("'")) { this.at++; primes++; continue; }
                if (this.isCh('^') && sup === null) { this.at++; sup = this.argument(); continue; }
                if (this.isCh('_') && sub === null) { this.at++; sub = this.argument(); continue; }
                break;
            }
            if (primes) {
                const mark = mo(['', '′', '″', '‴'][primes] || '′'.repeat(primes), ' lspace="0" rspace="0"');
                sup = sup === null ? mark : `<mrow>${mark}${sup}</mrow>`;
            }
            if (sub === null && sup === null) return base;
            // Without movablelimits the limits stay where \limits puts them.
            const m = limits && !moves ? base.m.replace(/^<mo(?=[ >])/, '<mo movablelimits="false"') : base.m;
            const names = limits ? ['munder', 'mover', 'munderover'] : ['msub', 'msup', 'msubsup'];
            const name = names[sub === null ? 1 : sup === null ? 0 : 2];
            return { m: `<${name}>${m}${sub === null ? '' : sub}${sup === null ? '' : sup}</${name}>`, c: base.c };
        }

        // A sign is one of two operands' unless nothing it could join is before it.
        sign(c, last) {
            const unary = last === null || last === 'bin' || last === 'rel' || last === 'open' || last === 'punct' ||
                last === 'op' || last === 'fn';
            return { m: mo(c, unary ? ' form="prefix"' : ' form="infix"'), c: unary ? 'ord' : 'bin' };
        }

        delimiter() {
            const t = this.next();
            if (!t) return '';
            if (t.k === 'ch' && t.v === '.') return '';
            const key = t.k === 'cmd' && t.v === '|' ? '\\|' : t.v;
            return DELIMITERS.get(key) || t.v;
        }

        character(t, last) {
            const c = t.v;
            if (c === '{') {
                this.at--;
                return ord(this.group());
            }
            if (/\d/.test(c) || (c === '.' && this.at < this.tokens.length && /^\d$/.test(this.tokens[this.at].v))) {
                let number = c;
                while (this.at < this.tokens.length) {
                    const u = this.tokens[this.at];
                    if (u.k !== 'ch' || !/^\d$/.test(u.v)) {
                        const after = this.tokens[this.at + 1];
                        if (u.k !== 'ch' || u.v !== '.' || number.includes('.') || !after || !/^\d$/.test(after.v)) break;
                    }
                    number += u.v;
                    this.at++;
                }
                return ord(`<mn${this.variantAttribute()}>${number}</mn>`);
            }
            if (isLetter(c)) {
                if (this.variant === null) return ord(mi(c));
                // Letters set in a font of their own are a word.
                let word = c;
                while (this.at < this.tokens.length && this.tokens[this.at].k === 'ch' && isLetter(this.tokens[this.at].v))
                    word += this.tokens[this.at++].v;
                return ord(mi(word, this.variant));
            }
            switch (c) {
            case '+': return this.sign('+', last);
            case '-': case '−': return this.sign('−', last);
            case '*': return { m: mo('∗'), c: 'bin' };
            case '/': return ord(mo('/', ' lspace="0" rspace="0"'));
            case ',': return { m: mo(','), c: 'punct' };
            case ';': return { m: mo(';'), c: 'punct' };
            case ':': return { m: mo(':', ' lspace="0.2778em" rspace="0.2778em"'), c: 'rel' };
            case '=': case '<': case '>': return { m: mo(c), c: 'rel' };
            case '(': case '[': return { m: mo(c, ' form="prefix" stretchy="false"'), c: 'open' };
            case ')': case ']': return { m: mo(c, ' form="postfix" stretchy="false"'), c: 'close' };
            case '|': return ord(mo('|', ' lspace="0" rspace="0" stretchy="false"'));
            case '!': return { m: mo('!', ' form="postfix"'), c: 'close' };
            case '~': return { m: space(0.25), c: 'space' };
            case '.': case '?': case '"': case '@': case '`': return ord(mo(c, ' lspace="0" rspace="0"'));
            default:
                if (NAMES.has(c)) return this.control(NAMES.get(c), t, last);
                return /^[\u2190-\u21ff\u2200-\u22ff\u27f0-\u27ff\u2a00-\u2aff]$/.test(c)
                    ? { m: mo(c), c: 'rel' } : ord(mi(c));
            }
        }

        // The next atom, without its scripts; null for a command that draws nothing.
        atom(last) {
            const t = this.next();
            if (!t) return null;
            return t.k === 'ch' ? this.character(t, last) : this.control(t.v, t, last);
        }
        control(name, t, last) {
            const variant = this.variant;
            if (name === '/') return null;   // an italic correction, which layout makes itself

            if (LETTERS.has(name)) return ord(mi(LETTERS.get(name), variant || ''));
            if (UPRIGHT.has(name)) return ord(mi(UPRIGHT.get(name), variant && variant !== 'italic' ? variant : 'normal'));
            if (name === 'pm' || name === 'mp') return this.sign(BINARY.get(name), last);
            if (name === 'colon') return { m: mo(':'), c: 'punct' };
            if (BINARY.has(name)) return { m: mo(BINARY.get(name)), c: 'bin' };
            if (RELATIONS.has(name)) return { m: mo(RELATIONS.get(name), ' form="infix" stretchy="false"'), c: 'rel' };
            if (PREFIXES.has(name)) return ord(mo(PREFIXES.get(name), ' form="prefix"'));
            if (SUMS.has(name)) return { m: mo(SUMS.get(name)), c: 'op', limits: true, moves: true };
            if (INTEGRALS.has(name))
                return { m: mo(INTEGRALS.get(name), name === 'smallint' ? ' largeop="false"' : ''), c: 'op' };
            if (FUNCTIONS.has(name)) return { m: mi(name), c: 'fn' };
            if (LIMITS.has(name)) return this.named(LIMITS.get(name), true);
            if (SPACES.has(name)) return { m: space(SPACES.get(name)), c: 'space' };
            if (DELIMITERS.has(name) || name === '|') {
                const c = DELIMITERS.get(name === '|' ? '\\|' : name);
                const opens = OPENING.has(name) || name === '{', closes = CLOSING.has(name) || name === '}';
                const form = opens ? ' form="prefix"' : closes ? ' form="postfix"' : ' lspace="0" rspace="0"';
                return { m: mo(c, `${form} stretchy="false"`), c: opens ? 'open' : closes ? 'close' : 'ord' };
            }
            if (VARIANTS.has(name)) return ord(this.withVariant(VARIANTS.get(name) || null, () => this.argument()));
            if (TEXTS.has(name)) return ord(this.text(this.raw(), TEXTS.get(name)));
            if (ACCENTS.has(name)) return this.accent(name);
            if (UNDERS.has(name)) {
                const mark = mo(UNDERS.get(name), ' stretchy="true"');
                return { m: `<munder accentunder="true">${this.argument()}${mark}</munder>`, c: 'ord', limits: name !== 'underline' };
            }
            if (ARROWS.has(name)) {
                const below = this.bracket(), above = this.argument();
                const pad = (m) => `<mrow>${space(0.5)}${m}${space(0.5)}</mrow>`;
                const arrow = mo(ARROWS.get(name), ' form="infix" stretchy="true"');
                return below === null
                    ? { m: `<mover>${arrow}${pad(above)}</mover>`, c: 'rel' }
                    : { m: `<munderover>${arrow}${pad(this.nested(below))}${pad(above)}</munderover>`, c: 'rel' };
            }
            const big = /^(big|Big|bigg|Bigg)([lrm]?)$/.exec(name);
            if (big) {
                const size = em(BIG.get(big[1]));
                const c = this.delimiter();
                const at = big[2] === 'l' ? ' form="prefix"' : big[2] === 'r' ? ' form="postfix"' : big[2] === 'm' ? ' form="infix"' : ' lspace="0" rspace="0"';
                return {
                    m: c ? mo(c, `${at} stretchy="true" symmetric="true" minsize="${size}" maxsize="${size}"`) : EMPTY,
                    c: big[2] === 'l' ? 'open' : big[2] === 'r' ? 'close' : big[2] === 'm' ? 'rel' : 'ord',
                };
            }
            return this.command(name, t);
        }

        named(text, limits) {
            const m = limits ? mo(text, ' form="prefix" lspace="0" rspace="0" movablelimits="true"') : mi(text, text.length === 1 ? 'normal' : '');
            return { m, c: 'fn', limits, moves: limits };
        }

        accent(name) {
            const [mark, wide] = ACCENTS.get(name);
            // An arrow over one letter is smaller than an arrow between two things.
            const attributes = wide ? ' stretchy="true"' : name === 'vec' ? ' stretchy="false" mathsize="65%"' : ' stretchy="false"';
            const m = `<mover accent="true">${this.argument()}${mo(mark, attributes)}</mover>`;
            return { m, c: 'ord', limits: name === 'overbrace' || name === 'overbracket' };
        }

        // Text, with the formulas between dollar signs in it.
        text(source, variant) {
            const attribute = variant ? ` mathvariant="${variant}"` : '';
            const parts = splitAtDollars(source);
            const out = parts.map((part, i) => {
                if (i % 2 === 1) return this.nested(part);
                if (part === '') return '';
                const plain = part.replace(/\\([%$#&_{} ])/g, '$1').replace(/\\textbackslash\b/g, '\\').replace(/[{}]/g, '')
                    .replace(/~/g, '\u00a0').replace(/\s+/g, ' ').replace(/^ | $/g, '\u00a0');
                return `<mtext${attribute}>${escape(plain)}</mtext>`;
            }).join('');
            return parts.length === 1 && out ? out : `<mrow>${out}</mrow>`;
        }

        command(name, t) {
            switch (name) {
            case 'frac': case 'dfrac': case 'tfrac': case 'cfrac': {
                const m = `<mfrac>${this.argument()}${this.argument()}</mfrac>`;
                if (name === 'frac') return ord(m);
                return ord(`<mstyle displaystyle="${name !== 'tfrac'}"${name === 'tfrac' ? ' scriptlevel="0"' : ''}>${m}</mstyle>`);
            }
            case 'binom': case 'dbinom': case 'tbinom': {
                const m = `<mrow>${fence('(', 'prefix')}<mfrac linethickness="0">${this.argument()}${this.argument()}</mfrac>${fence(')', 'postfix')}</mrow>`;
                return ord(name === 'binom' ? m : `<mstyle displaystyle="${name === 'dbinom'}">${m}</mstyle>`);
            }
            case 'sqrt': {
                const index = this.bracket();
                const inside = this.argument();
                return ord(index === null ? `<msqrt>${inside}</msqrt>` : `<mroot>${inside}${this.nested(index)}</mroot>`);
            }
            case 'left': return this.leftRight();
            case 'begin': return this.environment(this.raw().trim());
            case 'stackrel': case 'overset': {
                const above = this.argument(), base = this.argument();
                return { m: `<mover>${base}${above}</mover>`, c: name === 'stackrel' ? 'rel' : 'ord' };
            }
            case 'underset': {
                const below = this.argument(), base = this.argument();
                return ord(`<munder>${base}${below}</munder>`);
            }
            case 'operatorname': {
                const star = this.isCh('*');
                if (star) this.at++;
                const word = this.raw().replace(/\\[,;: ]/g, ' ').replace(/[\\{}]/g, '').trim();
                return this.named(word, star);
            }
            case 'mathop': return { m: this.argument(), c: 'op', limits: true };
            case 'mathbin': return { m: this.argument(), c: 'bin' };
            case 'mathrel': return { m: `<mrow>${space(5 / 18)}${this.argument()}${space(5 / 18)}</mrow>`, c: 'rel' };
            case 'mathopen': return { m: this.argument(), c: 'open' };
            case 'mathclose': return { m: this.argument(), c: 'close' };
            case 'mathord': case 'mathinner': case 'mathstrut': case 'ensuremath':
                return name === 'mathstrut' ? ord('<mspace height="0.75em" depth="0.25em"></mspace>') : ord(this.argument());
            case 'bmod': return { m: mo('mod', ' lspace="0.2222em" rspace="0.2222em"'), c: 'bin' };
            case 'pmod': case 'pod': {
                const word = name === 'pmod' ? `${mi('mod')}${space(1 / 3)}` : '';
                return ord(`<mrow>${space(0.4444)}${mo('(', ' form="prefix" stretchy="false"')}${word}${this.argument()}${mo(')', ' form="postfix" stretchy="false"')}</mrow>`);
            }
            case 'mod': return ord(`<mrow>${space(0.6667)}${mi('mod')}${space(1 / 3)}${this.argument()}</mrow>`);
            case 'not': {
                const u = this.peek();
                const c = !u ? '' : u.k === 'ch' ? u.v : RELATIONS.get(u.v) || PREFIXES.get(u.v) || '';
                if (!c || c === '{') return null;
                this.at++;
                return { m: mo(NEGATED.get(c) || `${c}\u0338`), c: 'rel' };
            }
            case 'phantom': return ord(`<mphantom>${this.argument()}</mphantom>`);
            case 'hphantom': return ord(`<mpadded height="0" depth="0"><mphantom>${this.argument()}</mphantom></mpadded>`);
            case 'vphantom': return ord(`<mpadded width="0"><mphantom>${this.argument()}</mphantom></mpadded>`);
            case 'smash': return ord(`<mpadded height="0" depth="0">${this.argument()}</mpadded>`);
            case 'boxed': case 'fbox': return ord(`<menclose notation="box">${this.argument()}</menclose>`);
            case 'cancel': return ord(`<menclose notation="updiagonalstrike">${this.argument()}</menclose>`);
            case 'bcancel': return ord(`<menclose notation="downdiagonalstrike">${this.argument()}</menclose>`);
            case 'xcancel': return ord(`<menclose notation="updiagonalstrike downdiagonalstrike">${this.argument()}</menclose>`);
            case 'textcolor': {
                const colour = this.raw().trim();
                return ord(`<mstyle mathcolor="${escape(colour)}">${this.argument()}</mstyle>`);
            }
            case 'substack': {
                const inner = new Parser(this.raw());
                inner.depth = this.depth + 1;
                return ord(inner.depth > 200 ? EMPTY : inner.grid('', { spacing: '0.1em' }));
            }
            case 'hspace': case 'mspace': case 'kern': case 'mkern': case 'hskip': case 'mskip': {
                if (this.isCh('*')) this.at++;
                const width = this.isCh('{') ? dimension(this.raw()) : this.bareDimension();
                return width ? { m: `<mspace width="${width}"></mspace>`, c: 'space' } : null;
            }
            case 'tag': {
                const star = this.isCh('*');
                if (star) this.at++;
                const label = this.text(this.raw(), '');
                return { m: `<mrow>${space(2)}${star ? label : `<mtext>(</mtext>${label}<mtext>)</mtext>`}</mrow>`, c: 'space' };
            }
            case 'label': this.raw(); return null;
            case 'nonumber': case 'notag': case 'hline': case 'allowbreak': case 'nobreak': case 'relax': case 'null':
            case 'limits': case 'nolimits': case 'displaylimits':
                return null;
            default: return error(this.source.slice(t.a, t.b));
            }
        }

        // \kern3mu: the characters of a number and its unit.
        bareDimension() {
            this.peek();
            const from = this.at < this.tokens.length ? this.tokens[this.at].a : this.source.length;
            const found = /^[+-]?\d*\.?\d+\s*(em|ex|mu|pt|px|pc|cm|mm|in|bp)/.exec(this.source.slice(from));
            if (!found) return '';
            const to = from + found[0].length;
            while (this.at < this.tokens.length && this.tokens[this.at].a < to) this.at++;
            return dimension(found[0]);
        }

        leftRight() {
            const parts = [fence(this.delimiter(), 'prefix')];
            this.depth++;
            if (this.depth > 200) this.at = this.tokens.length;
            for (;;) {
                parts.push(this.list(null, false));
                if (!this.isCmd('middle')) break;
                this.at++;
                parts.push(fence(this.delimiter(), 'infix'));
            }
            this.depth--;
            if (this.isCmd('right')) {
                this.at++;
                parts.push(fence(this.delimiter(), 'postfix'));
            }
            return ord(`<mrow>${parts.join('')}</mrow>`);
        }

        environment(name) {
            this.depth++;
            const m = this.depth > 200 ? (this.at = this.tokens.length, EMPTY) : this.environmentBody(name);
            this.depth--;
            if (this.isCmd('end')) {
                this.at++;
                this.raw();
            }
            return ord(m);
        }
        environmentBody(name) {
            if (ALIGNED.has(name)) {
                if (name.startsWith('alignat') || name === 'alignedat') this.raw();
                else this.bracket();
                return this.grid('', { aligned: true, display: true, spacing: '0.4em' });
            }
            if (PLAIN.has(name)) return this.grid('', { display: true, spacing: '0.4em' });
            const fences = FENCED.get(name);
            if (!fences) return `<mrow><merror><mtext>${escape(name)}</mtext></merror>${this.grid('', {})}</mrow>`;
            const columns = name === 'array' || name === 'subarray' ? (this.bracket(), this.raw()) : '';
            const cases = name.endsWith('cases');
            const m = this.grid(cases ? 'll' : columns, {
                display: name === 'dcases', small: name === 'smallmatrix',
                spacing: name === 'smallmatrix' || name === 'subarray' ? '0.1em' : '0.2em',
            });
            if (!fences[0] && !fences[1]) return m;
            return `<mrow>${fence(fences[0], 'prefix')}${m}${fence(fences[1], 'postfix')}</mrow>`;
        }

        // Rows of cells up to \end, or the end of the source, as an mtable. One
        // row of one cell is that cell.
        grid(columns, options) {
            const rows = [];
            const lines = [];   // the rows a \hline is above
            let row = [];
            const rule = () => {
                while (this.isCmd('hline')) {
                    this.at++;
                    lines.push(rows.length);
                }
            };
            rule();
            for (;;) {
                row.push(this.list(null, options.aligned === true && row.length % 2 === 1));
                const t = this.peek();
                if (!t || (t.k === 'cmd' && t.v === 'end')) break;
                this.at++;
                if (t.k === 'ch' && t.v === '&') continue;
                if (t.k === 'cmd' && (t.v === '\\' || t.v === 'cr')) {
                    this.bracket();
                    rows.push(row);
                    row = [];
                    rule();
                }
            }
            if (row.length > 1 || row[0] !== EMPTY || rows.length === 0) rows.push(row);
            const count = rows.reduce((n, r) => Math.max(n, r.length), 1);
            if (rows.length === 1 && count === 1 && !columns) {
                return options.display ? `<mstyle displaystyle="true">${rows[0][0]}</mstyle>` : rows[0][0];
            }

            const align = [];
            const between = [];
            let first = false, final = false;
            for (const c of columns.replace(/[@!>p]\{[^}]*\}/g, '')) {
                if (c === 'l' || c === 'c' || c === 'r') {
                    align.push(c === 'l' ? 'left' : c === 'r' ? 'right' : 'center');
                    between.push('none');
                    final = false;
                } else if (c === '|') {
                    if (align.length === 0) first = true;
                    else between[align.length - 1] = 'solid';
                    final = true;
                }
            }
            let attributes = ` rowspacing="${options.spacing || '0.2em'}"`;
            if (options.aligned) {
                const sides = [], gaps = [];
                for (let i = 0; i < count; i++) {
                    sides.push(i % 2 ? 'left' : 'right');
                    if (i) gaps.push(i % 2 ? '0em' : '2em');
                }
                attributes += ` columnalign="${sides.join(' ')}" columnspacing="${gaps.join(' ') || '0em'}"`;
            } else {
                attributes += ` columnspacing="${options.small ? '0.4em' : '1em'}"`;
                if (align.length) attributes += ` columnalign="${align.join(' ')}"`;
                if (between.slice(0, count - 1).includes('solid')) attributes += ` columnlines="${between.slice(0, count - 1).join(' ')}"`;
            }
            const inside = [];
            for (let r = 1; r < rows.length; r++) inside.push(lines.includes(r) ? 'solid' : 'none');
            if (inside.includes('solid')) attributes += ` rowlines="${inside.join(' ')}"`;
            if (options.display) attributes += ' displaystyle="true"';

            // Each row is as tall as a line of text at least, so rows are evenly apart.
            const strut = '<mspace height="0.7em" depth="0.3em"></mspace>';
            let m = `<mtable${attributes}>` + rows.map((cells) =>
                `<mtr>${cells.map((cell, i) => `<mtd>${i === 0 && !options.small ? strut : ''}${cell}</mtd>`).join('')}</mtr>`).join('') + '</mtable>';
            const sides = [];
            if (first) sides.push('left');
            if (final) sides.push('right');
            if (lines.includes(0)) sides.push('top');
            if (rows.length > 0 && lines.includes(rows.length)) sides.push('bottom');
            if (sides.length) m = `<menclose notation="${sides.join(' ')}">${m}</menclose>`;
            return options.small ? `<mstyle displaystyle="false" scriptlevel="1">${m}</mstyle>` : m;
        }
    }

    g.__bro_math_from_latex = function fromLatex(text, options) {
        let source = String(text === undefined || text === null ? '' : text).trim();
        let display = !!(options && options.display);
        // The dollar signs or brackets a formula is quoted with in LaTeX.
        const quoted = /^(\$\$|\\\[)([\s\S]*?)(\$\$|\\\])$/.exec(source);
        const inline = quoted ? null : /^(\$|\\\()([\s\S]*?)(\$|\\\))$/.exec(source);
        if (quoted) {
            source = quoted[2];
            if (!options || options.display === undefined) display = true;
        } else if (inline) {
            source = inline[2];
        }
        const body = new Parser(source).whole();
        return `<math${display ? ' display="block"' : ''} alttext="${escape(source.trim())}">${body}</math>`;
    };
})();
