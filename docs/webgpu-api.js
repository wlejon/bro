/**
 * =============================================================================
 * WebGPU API Reference - navigator.gpu
 * =============================================================================
 *
 * The web's WebGPU and WGSL, on the Vulkan device the page is drawn with.
 * Names, defaults, limits, validation and errors are the standard's, so code
 * written for a browser (three.js's WebGPURenderer among it) needs no change.
 * This says what there is, and where bro has something to say of its own.
 *
 * Where: the app's own page. A Worker, an iframe and an <appview> have no
 * `navigator.gpu`, and in a Worker `offscreenCanvas.getContext('webgpu')` is
 * null (the log says so). Without a GPU (`bro-headless --no-gpu`) requestAdapter() answers null.
 *
 * Adapter: there is one, whatever `powerPreference` asks. `requestAdapter()`
 * answers null for `forceFallbackAdapter` unless the GPU is a software one.
 *
 * Features, as the GPU has them: 'core-features-and-limits',
 * 'depth-clip-control', 'depth32float-stencil8', 'texture-compression-bc',
 * 'texture-compression-bc-sliced-3d', 'texture-compression-etc2',
 * 'texture-compression-astc', 'timestamp-query', 'indirect-first-instance',
 * 'shader-f16', 'rg11b10ufloat-renderable', 'bgra8unorm-storage',
 * 'float32-filterable', 'float32-blendable', 'clip-distances',
 * 'dual-source-blending', 'subgroups', 'texture-formats-tier1'.
 *
 * Errors: a wrong dictionary (a member missing, of another type or out of
 * range) is a TypeError that names the member, as in
 * `createRenderPipeline: fragment.targets[0].format is "rgb8", not a
 * GPUTextureFormat`. Everything else goes to the error scope it happened in,
 * or, outside of one, to `uncapturederror` at the next turn of the event loop,
 * and to the log unless a listener calls `preventDefault()`.
 *
 * Canvas: `canvas.getContext('webgpu')` shows on the page, and is read by
 * drawImage, toDataURL, toBlob, createImageBitmap, texImage2D,
 * copyExternalImageToTexture, captureStream and screenshots. Its texture lasts
 * until the canvas has been composited, so one that is not on the page keeps
 * the same texture. `toneMapping: { mode: 'extended' }` is taken, and
 * getConfiguration() answers 'standard', which is what is shown.
 *
 * An OffscreenCanvas of the page has the context too. Its picture is read back
 * from the GPU for whatever takes it, the `<canvas>` it draws included
 * (transferControlToOffscreen), so a `<canvas>`'s own context is the faster one.
 * Its texture lasts until transferToImageBitmap(), or, of one that draws a
 * `<canvas>`, until the frame ends.
 *
 * Speed: the calls of a pass (setPipeline, setBindGroup, draw) and writeBuffer
 * allocate nothing. The create*PipelineAsync calls compile on a thread of
 * their own; use them for what is made while the page runs.
 *
 * @example
 *   // --- A triangle on a canvas ------------------------------------------------
 *   const adapter = await navigator.gpu.requestAdapter();
 *   const device = await adapter.requestDevice();
 *   const context = canvas.getContext('webgpu');
 *   const format = navigator.gpu.getPreferredCanvasFormat();
 *   context.configure({ device, format });
 *   const module = device.createShaderModule({ code: `
 *     @vertex fn vs(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
 *       let p = array(vec2f(0, 0.8), vec2f(-0.8, -0.8), vec2f(0.8, -0.8));
 *       return vec4f(p[i], 0, 1);
 *     }
 *     @fragment fn fs() -> @location(0) vec4f { return vec4f(1, 0.5, 0, 1); }` });
 *   const pipeline = device.createRenderPipeline({
 *     layout: 'auto', vertex: { module }, fragment: { module, targets: [{ format }] },
 *   });
 *   requestAnimationFrame(function frame() {
 *     const encoder = device.createCommandEncoder();
 *     const pass = encoder.beginRenderPass({ colorAttachments: [{
 *       view: context.getCurrentTexture().createView(), loadOp: 'clear', storeOp: 'store' }] });
 *     pass.setPipeline(pipeline);
 *     pass.draw(3);
 *     pass.end();
 *     device.queue.submit([encoder.finish()]);
 *     requestAnimationFrame(frame);
 *   });
 *
 * @example
 *   // --- Read a buffer back -----------------------------------------------------
 *   await readback.mapAsync(GPUMapMode.READ);
 *   const values = new Float32Array(readback.getMappedRange()).slice();
 *   readback.unmap();   // the ArrayBuffer is detached
 */

/**
 * `navigator.gpu`.
 */
class GPU {

  /**
   * @param {Object} [options]
   * @param {string} [options.powerPreference] 'low-power' or 'high-performance'; there is one GPU
   * @param {string} [options.featureLevel] 'core' or 'compatibility', the same here
   * @param {boolean} [options.forceFallbackAdapter]
   * @returns {Promise<GPUAdapter|null>}
   */
  requestAdapter(options) {}

  /**
   * @returns {string} 'rgba8unorm'
   */
  getPreferredCanvasFormat() {}

  /**
   * Set-like: 'readonly_and_readwrite_storage_textures',
   * 'packed_4x8_integer_dot_product', 'unrestricted_pointer_parameters',
   * 'pointer_composite_access', 'texture_and_sampler_let', 'subgroup_id'.
   * @readonly
   * @type {WGSLLanguageFeatures}
   */
  wgslLanguageFeatures;
}

/**
 * The GPU: `features` (set-like), `limits`, and `info` with `vendor`,
 * `architecture`, `device`, `description`, `subgroupMinSize`,
 * `subgroupMaxSize` and `isFallbackAdapter`.
 */
class GPUAdapter {

  /**
   * @param {Object} [descriptor]
   * @param {string} [descriptor.label]
   * @param {string[]} [descriptor.requiredFeatures] One the adapter has not is a TypeError
   * @param {Object<string, number>} [descriptor.requiredLimits] One better
   *   than the adapter's is an OperationError. Those not asked for are the standard's defaults.
   * @param {{label?: string}} [descriptor.defaultQueue]
   * @returns {Promise<GPUDevice>}
   */
  requestDevice(descriptor) {}
}

/**
 * What everything is made with. An EventTarget: `uncapturederror`, whose
 * `error` is a GPUValidationError, GPUOutOfMemoryError or GPUInternalError.
 * It has `features`, `limits`, `adapterInfo`, `queue` and `label`. A reload of
 * the app destroys its devices.
 */
class GPUDevice {

  /**
   * Settles when the device is of no more use: `reason` is 'destroyed' after
   * destroy(), else 'unknown', and `message` says why.
   * @readonly
   * @type {Promise<GPUDeviceLostInfo>}
   */
  lost;

  /**
   * @param {Object} descriptor
   * @param {number} descriptor.size
   * @param {number} descriptor.usage GPUBufferUsage flags
   * @param {boolean} [descriptor.mappedAtCreation]
   * @returns {GPUBuffer}
   */
  createBuffer(descriptor) {}

  /**
   * @param {Object} descriptor
   * @param {(number[]|{width: number, height?: number, depthOrArrayLayers?: number})} descriptor.size
   * @param {string} descriptor.format
   * @param {number} descriptor.usage GPUTextureUsage flags
   * @param {string} [descriptor.dimension] '1d', '2d' or '3d'
   * @param {number} [descriptor.mipLevelCount]
   * @param {number} [descriptor.sampleCount] 1 or 4
   * @param {string[]} [descriptor.viewFormats]
   * @returns {GPUTexture}
   */
  createTexture(descriptor) {}

  /** @returns {GPUSampler} */
  createSampler(descriptor) {}

  /** @returns {GPUBindGroupLayout} */
  createBindGroupLayout(descriptor) {}

  /** @returns {GPUPipelineLayout} */
  createPipelineLayout(descriptor) {}

  /**
   * @param {Object} descriptor
   * @param {GPUBindGroupLayout} descriptor.layout
   * @param {Array<{binding: number, resource: *}>} descriptor.entries A
   *   GPUSampler, GPUTexture, GPUTextureView, GPUBuffer, `{buffer, offset,
   *   size}` or GPUExternalTexture
   * @returns {GPUBindGroup}
   */
  createBindGroup(descriptor) {}

  /**
   * WGSL. A module with errors is made all the same, and reports a validation
   * error; `getCompilationInfo()` has each message with its line and column.
   * @param {{code: string, label?: string}} descriptor
   * @returns {GPUShaderModule}
   */
  createShaderModule(descriptor) {}

  /** @returns {GPUComputePipeline} */
  createComputePipeline(descriptor) {}

  /** @returns {GPURenderPipeline} */
  createRenderPipeline(descriptor) {}

  /**
   * Compiled off the page's thread. Rejects with a GPUPipelineError, whose
   * `reason` is 'validation' or 'internal'.
   * @returns {Promise<GPUComputePipeline>}
   */
  createComputePipelineAsync(descriptor) {}

  /** @returns {Promise<GPURenderPipeline>} */
  createRenderPipelineAsync(descriptor) {}

  /** @returns {GPUCommandEncoder} */
  createCommandEncoder(descriptor) {}

  /** @returns {GPURenderBundleEncoder} */
  createRenderBundleEncoder(descriptor) {}

  /**
   * @param {{type: string, count: number}} descriptor 'occlusion' or 'timestamp'
   * @returns {GPUQuerySet}
   */
  createQuerySet(descriptor) {}

  /**
   * A video's picture, for a `texture_external`. Importing the same picture
   * again answers the same object. It expires when the video shows another, or
   * the VideoFrame is closed: import it in the frame that draws it.
   * @param {Object} descriptor
   * @param {(HTMLVideoElement|VideoFrame)} descriptor.source
   * @param {string} [descriptor.colorSpace] 'srgb' or 'display-p3'
   * @returns {GPUExternalTexture}
   */
  importExternalTexture(descriptor) {}

  /**
   * @param {string} filter 'validation', 'out-of-memory' or 'internal'
   */
  pushErrorScope(filter) {}

  /** @returns {Promise<GPUError|null>} The scope's first error */
  popErrorScope() {}

  destroy() {}
}

/**
 * `device.queue`.
 */
class GPUQueue {

  /** @param {GPUCommandBuffer[]} commandBuffers Each of them once */
  submit(commandBuffers) {}

  /** @returns {Promise<void>} Once the GPU has done what was submitted */
  onSubmittedWorkDone() {}

  /**
   * `dataOffset` and `size` are in elements of a typed array, else in bytes.
   * The data is copied before it returns.
   */
  writeBuffer(buffer, bufferOffset, data, dataOffset, size) {}

  writeTexture(destination, data, dataLayout, size) {}

  /**
   * @param {Object} source
   * @param {(HTMLCanvasElement|OffscreenCanvas|ImageBitmap|HTMLImageElement|HTMLVideoElement|VideoFrame|ImageData)} source.source
   * @param {(number[]|{x?: number, y?: number})} [source.origin]
   * @param {boolean} [source.flipY]
   * @param {Object} destination `texture`, `mipLevel`, `origin`, `aspect`,
   *   `colorSpace`, `premultipliedAlpha`
   * @param {(number[]|Object)} copySize
   */
  copyExternalImageToTexture(source, destination, copySize) {}
}

/**
 * `size`, `usage`, `mapState` ('unmapped', 'pending', 'mapped') and `label`.
 */
class GPUBuffer {

  /**
   * @param {number} mode GPUMapMode.READ or GPUMapMode.WRITE
   * @param {number} [offset]
   * @param {number} [size]
   * @returns {Promise<void>}
   */
  mapAsync(mode, offset, size) {}

  /** @returns {ArrayBuffer} The buffer's own memory, detached by unmap() */
  getMappedRange(offset, size) {}

  unmap() {}

  destroy() {}
}

/**
 * `width`, `height`, `depthOrArrayLayers`, `mipLevelCount`, `sampleCount`,
 * `dimension`, `format`, `usage` and `label`.
 */
class GPUTexture {

  /** @returns {GPUTextureView} */
  createView(descriptor) {}

  destroy() {}
}

/** */
class GPUShaderModule {

  /**
   * @returns {Promise<GPUCompilationInfo>} `messages`, each with `message`,
   *   `type` ('error', 'warning', 'info'), `lineNum`, `linePos`, `offset`, `length`
   */
  getCompilationInfo() {}
}

/**
 * Also pushDebugGroup, popDebugGroup and insertDebugMarker, as the pass encoders.
 */
class GPUCommandEncoder {

  /** @returns {GPURenderPassEncoder} */
  beginRenderPass(descriptor) {}

  /** @returns {GPUComputePassEncoder} */
  beginComputePass(descriptor) {}

  /** (source, destination, size?) also, for the whole of a buffer. */
  copyBufferToBuffer(source, sourceOffset, destination, destinationOffset, size) {}

  copyBufferToTexture(source, destination, copySize) {}

  copyTextureToBuffer(source, destination, copySize) {}

  copyTextureToTexture(source, destination, copySize) {}

  clearBuffer(buffer, offset, size) {}

  resolveQuerySet(querySet, firstQuery, queryCount, destination, destinationOffset) {}

  /** @returns {GPUCommandBuffer} */
  finish(descriptor) {}
}

/**
 * The drawing calls are GPURenderBundleEncoder's too, whose `finish()` answers
 * the GPURenderBundle that `executeBundles` takes.
 */
class GPURenderPassEncoder {

  setPipeline(pipeline) {}

  /**
   * Offsets as an array, or as a Uint32Array with where they start and how many.
   */
  setBindGroup(index, bindGroup, dynamicOffsets, start, length) {}

  setVertexBuffer(slot, buffer, offset, size) {}

  setIndexBuffer(buffer, indexFormat, offset, size) {}

  draw(vertexCount, instanceCount, firstVertex, firstInstance) {}

  drawIndexed(indexCount, instanceCount, firstIndex, baseVertex, firstInstance) {}

  /** Arguments the standard does not allow draw nothing. */
  drawIndirect(indirectBuffer, indirectOffset) {}

  drawIndexedIndirect(indirectBuffer, indirectOffset) {}

  setViewport(x, y, width, height, minDepth, maxDepth) {}

  setScissorRect(x, y, width, height) {}

  setBlendConstant(color) {}

  setStencilReference(reference) {}

  beginOcclusionQuery(queryIndex) {}

  endOcclusionQuery() {}

  executeBundles(bundles) {}

  end() {}
}

/** */
class GPUComputePassEncoder {

  setPipeline(pipeline) {}

  setBindGroup(index, bindGroup, dynamicOffsets, start, length) {}

  dispatchWorkgroups(x, y, z) {}

  dispatchWorkgroupsIndirect(indirectBuffer, indirectOffset) {}

  end() {}
}

/**
 * `canvas.getContext('webgpu')`. Its `canvas` is the element or OffscreenCanvas.
 */
class GPUCanvasContext {

  /**
   * @param {Object} configuration
   * @param {GPUDevice} configuration.device
   * @param {string} configuration.format 'rgba8unorm', 'bgra8unorm' or 'rgba16float'
   * @param {number} [configuration.usage] GPUTextureUsage.RENDER_ATTACHMENT
   * @param {string[]} [configuration.viewFormats]
   * @param {string} [configuration.colorSpace] 'srgb' or 'display-p3'
   * @param {string} [configuration.alphaMode] 'opaque' or 'premultiplied'
   */
  configure(configuration) {}

  unconfigure() {}

  /** @returns {Object|null} */
  getConfiguration() {}

  /** @returns {GPUTexture} The frame's, blank at its start */
  getCurrentTexture() {}
}
