// Says what a Blob or a File it is sent holds, and sends it back.
onmessage = async (e) => {
    const { blob } = e.data;
    postMessage({
        isBlob: blob instanceof Blob, isFile: blob instanceof File, size: blob.size, type: blob.type,
        name: blob.name, lastModified: blob.lastModified, text: await blob.text(),
        same: e.data.again === blob, back: blob,
    });
};
