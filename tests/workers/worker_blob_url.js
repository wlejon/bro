// Makes a blob: URL, reads one it is sent, and revokes one (test_blob_url_workers.js).
const made = URL.createObjectURL(new Blob(['made in the worker'], { type: 'text/plain' }));
onmessage = async (e) => {
    const { read, revoke, load } = e.data;
    try {
        if (read) postMessage({ text: await (await fetch(read)).text() });
        if (revoke) { URL.revokeObjectURL(revoke); postMessage({ revoked: true }); }
        if (load) { importScripts(load); postMessage({ loaded: self.loadedByBlob }); }
    } catch (error) {
        postMessage({ error: String(error) });
    }
};
postMessage({ made });
