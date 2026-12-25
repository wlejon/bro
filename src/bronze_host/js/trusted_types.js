// trustedTypes: the policies and the values they make. The sinks that take
// them are host_trusted_types.cpp's. See docs/trusted-types-api.js.
(function () {
    'use strict';

    const g = globalThis;
    const native = g.__bro_trusted_types;
    if (!native) return;

    const construction = {};

    class TrustedValue {
        #text;
        constructor(key, text) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            this.#text = text;
        }
        toString() { return this.#text; }
        toJSON() { return this.#text; }
    }
    // The three are classes of their own, sharing only what reads the string.
    class TrustedHTML extends TrustedValue {
        get [Symbol.toStringTag]() { return 'TrustedHTML'; }
    }
    class TrustedScript extends TrustedValue {
        get [Symbol.toStringTag]() { return 'TrustedScript'; }
    }
    class TrustedScriptURL extends TrustedValue {
        get [Symbol.toStringTag]() { return 'TrustedScriptURL'; }
    }
    const kinds = {
        TrustedHTML: { Class: TrustedHTML, rule: 'createHTML' },
        TrustedScript: { Class: TrustedScript, rule: 'createScript' },
        TrustedScriptURL: { Class: TrustedScriptURL, rule: 'createScriptURL' },
    };

    class TrustedTypePolicy {
        #name;
        #rules;
        constructor(key, name, rules) {
            if (key !== construction) throw new TypeError('Illegal constructor');
            this.#name = name;
            this.#rules = rules;
        }
        #make(rule, Class, input, args) {
            const make = this.#rules[rule];
            if (!make) throw new TypeError(`Policy ${this.#name} has no ${rule}`);
            const made = make(String(input), ...args);
            return new Class(construction, made === null || made === undefined ? '' : String(made));
        }
        get name() { return this.#name; }
        createHTML(input, ...args) { return this.#make('createHTML', TrustedHTML, input, args); }
        createScript(input, ...args) { return this.#make('createScript', TrustedScript, input, args); }
        createScriptURL(input, ...args) { return this.#make('createScriptURL', TrustedScriptURL, input, args); }
        get [Symbol.toStringTag]() { return 'TrustedTypePolicy'; }
    }

    let taken = new Set();
    let defaultPolicy = null;
    let defaultRules = null;

    const violationFields = {
        documentURI: '', referrer: '', blockedURI: '', violatedDirective: '', effectiveDirective: '',
        originalPolicy: '', sourceFile: '', sample: '', disposition: 'enforce', statusCode: 0, lineNumber: 0, columnNumber: 0,
    };
    class SecurityPolicyViolationEvent extends g.Event {
        constructor(type, init) {
            super(type, init);
            for (const name of Object.keys(violationFields)) {
                const given = init ? init[name] : undefined;
                Object.defineProperty(this, name, { value: given === undefined ? violationFields[name] : given, enumerable: true });
            }
        }
        get [Symbol.toStringTag]() { return 'SecurityPolicyViolationEvent'; }
    }

    // The event for what the page's policy refused, once its code has returned.
    function violation(directive, blockedURI, sample) {
        const event = new SecurityPolicyViolationEvent('securitypolicyviolation', {
            bubbles: true, composed: true, documentURI: String(g.location ? g.location.href : ''), blockedURI, sample,
            violatedDirective: directive, effectiveDirective: directive, originalPolicy: native.policy(),
        });
        g.queueMicrotask(() => g.document.dispatchEvent(event));
    }

    function checkName(name) {
        if (name === 'default' && taken.has(name)) {
            throw new TypeError('trustedTypes.createPolicy: there is a default policy already');
        }
        for (const words of native.names()) {
            if (taken.has(name) && !words.includes("'allow-duplicates'")) {
                violation('trusted-types', 'trusted-types-policy', name.slice(0, 40));
                throw new TypeError(`trustedTypes.createPolicy: there is a policy named ${name} already`);
            }
            if (!words.includes('*') && !words.includes(name)) {
                violation('trusted-types', 'trusted-types-policy', name.slice(0, 40));
                throw new TypeError(`trustedTypes.createPolicy: the page's Content-Security-Policy does not allow a policy named ${name}`);
            }
        }
    }

    const attributes = {
        iframe: { srcdoc: 'TrustedHTML' },
        script: { src: 'TrustedScriptURL' },
        embed: { src: 'TrustedScriptURL' },
        object: { data: 'TrustedScriptURL', codebase: 'TrustedScriptURL' },
    };
    const properties = {
        '*': { innerHTML: 'TrustedHTML', outerHTML: 'TrustedHTML' },
        iframe: { srcdoc: 'TrustedHTML' },
        script: { src: 'TrustedScriptURL', text: 'TrustedScript', textContent: 'TrustedScript', innerText: 'TrustedScript' },
        embed: { src: 'TrustedScriptURL' },
        object: { data: 'TrustedScriptURL', codeBase: 'TrustedScriptURL' },
    };
    const look = (table, tag, name) => (Object.hasOwn(table, tag) && Object.hasOwn(table[tag], name) ? table[tag][name] : null);

    const emptyHTML = new TrustedHTML(construction, '');
    const emptyScript = new TrustedScript(construction, '');

    class TrustedTypePolicyFactory {
        constructor(key) {
            if (key !== construction) throw new TypeError('Illegal constructor');
        }
        createPolicy(name, options) {
            if (arguments.length < 1) throw new TypeError('trustedTypes.createPolicy: a name is required');
            const policyName = String(name);
            checkName(policyName);
            const rules = {};
            for (const { rule } of Object.values(kinds)) {
                const given = options ? options[rule] : undefined;
                if (given === undefined || given === null) continue;
                if (typeof given !== 'function') throw new TypeError(`trustedTypes.createPolicy: ${rule} is not a function`);
                rules[rule] = given;
            }
            const policy = new TrustedTypePolicy(construction, policyName, rules);
            taken.add(policyName);
            if (policyName === 'default') {
                defaultPolicy = policy;
                defaultRules = rules;
            }
            return policy;
        }
        isHTML(value) { return value instanceof TrustedHTML; }
        isScript(value) { return value instanceof TrustedScript; }
        isScriptURL(value) { return value instanceof TrustedScriptURL; }
        get emptyHTML() { return emptyHTML; }
        get emptyScript() { return emptyScript; }
        get defaultPolicy() { return defaultPolicy; }
        getAttributeType(tag, attribute) {
            const name = String(attribute).toLowerCase();
            if (name.length > 2 && name.startsWith('on')) return 'TrustedScript';
            return look(attributes, String(tag).toLowerCase(), name);
        }
        getPropertyType(tag, property) {
            return look(properties, String(tag).toLowerCase(), String(property)) || look(properties, '*', String(property));
        }
        get [Symbol.toStringTag]() { return 'TrustedTypePolicyFactory'; }
    }

    // A sink of a page that requires trusted types: `answer.text` is the string
    // to use, left out when there is none.
    native.on((value, type, sink, answer) => {
        if (value === 'reset' && type === undefined) {
            taken = new Set();
            defaultPolicy = defaultRules = null;
            return;
        }
        const { Class, rule } = kinds[type];
        if (value instanceof Class) {
            answer.text = value.toString();
            return;
        }
        try {
            const text = String(value);
            const make = defaultRules && defaultRules[rule];
            const made = make ? make(text, type, sink) : undefined;
            if (made !== null && made !== undefined) answer.text = String(made);
            else violation('require-trusted-types-for', 'trusted-types-sink', sink + '|' + text.slice(0, 40));
        } catch (e) {
            answer.threw = true;
            answer.error = e;
        }
    });

    Object.defineProperty(g, 'trustedTypes', {
        value: new TrustedTypePolicyFactory(construction), enumerable: true, configurable: true,
    });
    Object.assign(g, {
        TrustedHTML, TrustedScript, TrustedScriptURL, TrustedTypePolicy, TrustedTypePolicyFactory, SecurityPolicyViolationEvent,
    });
})();
