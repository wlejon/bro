// A <canvas> wider than the GPU's largest image draws, and the page goes on.
// On MoltenVK an image past maxImageDimension2D (16384 on Apple GPUs) aborted
// the process: a long clip's card in supercut's mix was 23232 px wide. The
// image is refused (VulkanContext::createImage) and the canvas draws in memory
// (CanvasScene::ensureSurface).
const canvas = document.createElement('canvas');
canvas.width = 24000;
canvas.height = 64;
document.body.appendChild(canvas);
flush();

const ctx = canvas.getContext('2d');
ctx.fillStyle = 'rgb(0, 200, 0)';
ctx.fillRect(23000, 0, 1000, 64);
flush();
advanceTime(16);
flush();

const px = ctx.getImageData(23500, 32, 1, 1).data;
assert(px[1] === 200 && px[3] === 255, `drawn past the limit: ${Array.from(px).join(',')}`);
const left = ctx.getImageData(100, 32, 1, 1).data;
assert(left[3] === 0, `and only there: ${Array.from(left).join(',')}`);

// The frame that shows it is drawn too: the process is still here to say so.
advanceTime(16);
flush();
console.log('test_canvas_past_gpu_limit: OK');
