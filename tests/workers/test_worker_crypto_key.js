// A CryptoKey crosses postMessage, one that is not extractable too: the worker
// uses the page's key and still cannot export it.
const worker = new Worker(URL.createObjectURL(new Blob([`
    onmessage = async (e) => {
        const { key, iv, sealed } = e.data;
        const text = new TextDecoder().decode(await crypto.subtle.decrypt({ name: 'AES-GCM', iv }, key, sealed));
        let refusal = '';
        try { await crypto.subtle.exportKey('raw', key); } catch (error) { refusal = error.name; }
        postMessage({ text, refusal, real: key instanceof CryptoKey, usages: key.usages.join(), key });
    };
`], { type: 'text/javascript' })));

let reply = null, failure = null;
worker.onmessage = (e) => { reply = e.data; };
worker.onerror = (e) => { failure = e.message; };
(async () => {
    const key = await crypto.subtle.generateKey({ name: 'AES-GCM', length: 256 }, false, ['encrypt', 'decrypt']);
    const iv = crypto.getRandomValues(new Uint8Array(12));
    const sealed = await crypto.subtle.encrypt({ name: 'AES-GCM', iv }, key, new TextEncoder().encode('across'));
    worker.postMessage({ key, iv, sealed });
})().catch((e) => { failure = String(e); });

assert(waitUntil(() => reply || failure, { timeoutMs: 20000, wallMs: 2 }), 'the worker answers');
assert(!failure, 'no failure: ' + failure);
assert(reply.text === 'across', 'the worker decrypts with it: ' + reply.text);
assert(reply.real && reply.usages === 'encrypt,decrypt', 'a CryptoKey with its usages: ' + reply.usages);
assert(reply.refusal === 'InvalidAccessError', 'and cannot export it: ' + reply.refusal);
assert(reply.key instanceof CryptoKey && reply.key.extractable === false, 'nor can the page once it is back');
worker.terminate();
console.log('worker crypto key ok');
