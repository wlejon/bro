// There is no such model, so a load ends at once, on a thread of its own that
// wakes nobody. The second is begun while the first is being told of: only
// another turn of the server can tell of it. Not before two seconds of
// nothing: what a start still has under way wakes the server too.
const load = (onError) => bro.tts.loadQwen('no-such-model', { onReady() { console.log('LOADED'); }, onError });
setTimeout(() => {
    const begun = Date.now();
    load(() => load(() => {
        console.log('TOLD, after ' + (Date.now() - begun) + ' ms');
        bro.server.stop();
    }));
}, 2000);
