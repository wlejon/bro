// ── bro.scene: node types ────────────────────────────────────────────────────
//
// The per-type half of the scene graph: the option dictionaries the
// `SceneGraph.create*` factories read (meshes, skinned and instanced meshes,
// Gaussian splats, HTML / shape / sprite billboards, lights, 2D and 3D
// particles, decals, reflection probes), and the `SceneNode` members that
// apply only to some node types: custom shaders, LOD and distance gating,
// instances, textures from pixels, splat clouds, spatial-audio emitters and
// skeletal playback.
//
// The graph itself - `SceneGraph`, the node hierarchy, transforms, cameras,
// render settings, raycasts and capture - is docs/scene-api.js; the
// `SceneNode` below continues the class declared there. Vegetation records
// (what sways in the wind field) are docs/vegetation-api.js.
// Lighting configs are docs/lighting-api.js, clips / blend spaces / state
// machines docs/animation-api.js, skeletons and skins docs/rigging-api.js.
//
// Files named by path (a sprite's or decal's `texture`, a tile world's atlas,
// savePly / loadSplatPly, and the SceneGraph's setEnvironment panorama and
// setColorLUT) are read and written as `fs` would (docs/apps.md,
// Permissions): outside the app's own folders that needs `files`, and a
// refusal throws an Error with `code: 'EACCES'` and the absolute `path`.

// ── Dictionaries ─────────────────────────────────────────────────────────────

/**
 * Geometry comes from, in order: raw `positions` + `indices` (with optional
 * `normals`, `colors`, `uvs`, `tangents`; see MeshGeometry), a Mesh object in
 * `mesh` or `data`, or a primitive named by `mesh`:
 *
 *   'box'      halfW, halfH, halfD (0.5 each; or `width`, `height`, `depth`, the full extents)
 *   'sphere'   radius (0.5), segments (16), rings (12)
 *   'cylinder' radius (0.5), halfHeight (0.5; or `height`, the full extent), segments (16)
 *   'capsule'  radius (0.5), halfHeight (0.5; or `height`), segments (16), rings (8)
 *   'plane'    halfW (5), halfD (5; or `width`, `depth`), subdivX (1), subdivZ (1)
 *   'torus'    majorRadius (1), minorRadius (0.3), majorSegments (24; or `segments`,
 *              the count around as for a sphere), minorSegments (12)
 *
 * Each count is capped at 4096 (the bound bromesh's Mesh.sphere etc. enforce);
 * one below the primitive's minimum (3 segments, 2 sphere rings) gives an
 * empty mesh. No mesh at all is a unit box; a `mesh` that is none of what it can be, a name
 * not above among them, throws.
 *
 * @typedef {Object} MeshNodeOptions
 * @property {Mesh|MeshGeometry|string} [mesh] - A Mesh object, raw streams as `{ positions, indices, ... }`,
 *   or a primitive name (above).
 * @property {Mesh} [data] - Alias of `mesh` for a Mesh object.
 * @property {SceneGeometry} [geometry] - Shared geometry (`scene.createGeometry`): drawn with no copy of
 *   its own and uploaded once for every node drawing it; wins over `mesh` / `data`.
 * @property {string|Array<number>} [color] - CSS colour or [r, g, b(, a)] in 0..1. The scene
 *   shades in linear light: an array is linear, a CSS colour ('#rrggbb', 'rgb()', a name) is
 *   sRGB as on a page and is decoded, so '#808080' is a middle grey to the eye (linear 0.216)
 *   and [0.5, 0.5, 0.5] a lighter one. This holds for every scene colour that takes a string
 *   (emissive, shapes' fill and stroke, lights, fog, ambient, gizmo); a shape's fill read back
 *   as a string is sRGB again. An alpha
 *   below 1 draws the mesh blended after the opaque pass: each of its pixels in front of
 *   the opaque surfaces is kept as a layer of that pixel, lit as every surface is, and the
 *   nearest 8 layers of a pixel blend far to near, whatever order the meshes and their
 *   triangles are drawn in; what lies behind those (the depth of a cloud of puffs) is
 *   blended as one, each by how much it covers. Its lit body covers `a` of what is behind, and its specular
 *   reflection (a dielectric's Fresnel of the sky, probes and lights) is added whole, as a
 *   glass pane's is. Screen-space reflections are not traced for it.
 * @property {{metallic?: number, roughness?: number}} [material] - PBR params; the flat keys below win.
 * @property {number} [metallic]
 * @property {number} [roughness]
 * @property {number} [emissive] - Emissive intensity; tinted by `emissiveColor`, else the base colour.
 * @property {string|Array<number>} [emissiveColor]
 * @property {boolean} [unlit] - Its colour as it is. A mesh node's is drawn over the tonemapped picture, so it comes out exactly, does
 *   not bloom, and covers a lit blended surface (water, glass, smoke) in front of it. For a painted sky, or anything
 *   to be seen through one, use an instanced mesh of one: its unlit colour is drawn with the scene, tonemapped.
 * @property {boolean} [twoSided] - `doubleSided` is accepted as the glTF spelling.
 * @property {boolean} [frontCull] - Cull front faces (`VK_CULL_MODE_FRONT_BIT`) for inverted-hull outlines.
 * @property {string} [cullMode] - `'back' | 'front' | 'none'`.
 * @property {number} [subsurface]
 * @property {boolean} [brushed=true] - `false`: a drawn scene's brush (`scene.setDrawn({ brush })`) leaves this
 *   surface as it is, with all its detail (a face near the eye). Not for a blended one.
 * @property {boolean} [flesh] - Lit as flesh by its `subsurface` (a hook's, per pixel, or the node's): light
 *   carried on past the terminator, reddened as through skin, and, lit from behind, through what is thin (an ear
 *   against the sun) by its subsurface squared, so a body is not lit through. Its shadow there is looked for a
 *   little toward the light, out of its own shade. Sun and the scene's lights other than the tiled local ones.
 * @property {number} [alphaCutoff]
 * @property {boolean} [vertexColorTint] - Unset: a mesh's `colors` replace the albedo. `true`: the albedo is
 *   `color` × the vertex colour, so baked shading survives a runtime `node.color` change. `false`: ignore them.
 * @property {'triangles'|'lines'} [drawMode]
 * @property {number} [lineWidth]
 * @property {boolean|number} [wind] - Wind sway: true is 1, or a [0, 1] multiplier.
 * @property {boolean} [castsShadow]
 * @property {boolean} [shadowOnly] - Casts its shadow and draws nothing else (`shadowOnly`).
 * @property {'all'|'near'|'far'} [shadowRange] - Which part of its sun shadow it casts (`shadowRange`).
 * @property {'all'|'none'|'only'} [rays] - Whether rays meet it, or rays alone (`rays`).
 * @property {boolean} [alphaToCoverage] - Alpha as the share of samples covered under MSAA (`alphaToCoverage`).
 * @property {boolean} [receivesShadow]
 * @property {boolean} [probed] - In reflection probes' captures; default true (`probed`).
 * @property {boolean} [fleeting] - Blended and never twice in a place, such as rain (`fleeting`).
 * @property {boolean} [restless] - Blended, its look changing faster than it moves, such as running water (`restless`).
 * @property {number|Array<number>} [depthBias] - Units, or [factor, units].
 * @property {{width: number, height: number, data: Uint8Array}} [texture] - RGBA8 base colour map, painted for a screen (sRGB; sampled as linear light);
 *   also normalTexture, metallicRoughnessTexture, occlusionTexture, emissiveTexture. A map whose
 *   data is shorter than width*height*4 bytes is ignored.
 * @property {Array<number>} [position]
 * @property {Array<number>} [rotation]
 * @property {Array<number>} [scale]
 * @property {boolean} [visible]
 */

/**
 * @typedef {Object} MeshGeometry
 * @property {Float32Array} [positions] - x y z a vertex; `indices` with it.
 * @property {Uint32Array} [indices]
 * @property {Float32Array} [normals] - x y z a vertex.
 * @property {Float32Array} [uvs] - u v a vertex.
 * @property {Float32Array} [colors] - r g b a a vertex. A stream of another length throws.
 * @property {Float32Array} [tangents] - x y z and a sign a vertex.
 */

/**
 * @typedef {Object} MeshUpdateOptions
 * @property {boolean} [recomputeNormals]
 */

/**
 * @typedef {Object} SkinnedMeshNodeOptions
 * @property {Mesh|string} [mesh] - A Mesh object (or raw `positions`/`indices`/... streams as in
 *   MeshGeometry), or a primitive name read exactly as MeshNodeOptions reads it.
 * @property {Mesh} [data] - Alias of `mesh` for a Mesh object.
 * @property {SkinData} [skin] - Required with `mesh`; with `geometry` or `lods` the geometry brings its own.
 * @property {SceneGeometry} [geometry] - Skinned geometry (`createGeometry(mesh, { skin })`) drawn
 *   instead of a mesh of the node's own: one GPU copy of its vertices and skin for every node drawing it,
 *   so a herd made from one body uploads it once. Also what `scene.raycast` hits (in its bind pose).
 * @property {Array<{geometry: SceneGeometry, maxDist?: number}>} [lods] - Levels of detail, each skinned
 *   geometry over the same bones: the first whose `maxDist` (m, from the camera to the node; default
 *   Infinity) passes the node's distance draws, in every pass (colour, shadow, ray tracing), the last
 *   beyond them all. Without `geometry`, the first level's is the node's own.
 * @property {{length?: number, shells?: number, density?: number, maxDist?: number, clump?: number}} [coat] - A coat of
 *   hair: within `maxDist` m of the camera (default 12), at its finest level, the mesh is drawn again
 *   `shells` times (default 12, at most 63) in one instanced draw, each a little farther out along its
 *   normals, out to `length` m (default 0.01), swept back along its tangent (its uv's first axis) and let
 *   down, and cut to the hairs that reach it: `density` a metre each way over its uv (default 300; the
 *   uv in metres), each its own length and tapering to its tip, darker toward its
 *   root. Where the mesh has vertex colours their w is how hairy it is there (0 bare). Its hairs shorten
 *   over the last third of the way to `maxDist`. With `clump` (m, to 0.255; default 0, none) long hair
 *   gathers into locks that wide, apart and tapering toward their tips, each lit as a round strand; hair
 *   no longer than a lock is wide hardly gathers. The shells cast no shadow, are in no probe face and not
 *   in the ray world; a custom shader hook shades them as it shades the mesh.
 * @property {Skeleton} [skeleton]
 * @property {{metallic?: number, roughness?: number}} [material] - and the flat keys of MeshNodeOptions, which win
 * @property {Array<number>} [position]
 * @property {Array<number>} [rotation]
 * @property {Array<number>} [scale]
 * @property {boolean} [visible]
 */

/**
 * @typedef {Object} InstancedMeshNodeOptions
 * @property {Mesh} [mesh]
 * @property {number} [capacity] - instances to make room for at once, for a node whose count will grow
 * @property {Float32Array} [instances] - 16 floats per instance, stored as
 *   given: a row-major 3x4 affine in floats 0-11 (basis rows at 0-2 / 4-6 /
 *   8-10, translation at 3 / 7 / 11) and an RGBA tint in floats 12-15 (write
 *   1, 1, 1, 1 for none). Not a column-major 4x4; `setInstanceTransform`
 *   is the call that takes one of those.
 * @property {Float32Array} [instancesFromTransforms] - 9 floats per instance
 * @property {string|Array<number>} [color]
 * @property {number} [metallic]
 * @property {number} [roughness]
 * @property {number} [emissive]
 * @property {string|Array<number>} [emissiveColor]
 * @property {boolean} [unlit]
 * @property {number} [alphaCutoff]
 * @property {boolean} [vertexColorTint]
 * @property {boolean} [doubleSided] - `twoSided`, as a mesh's is called, is accepted too.
 * @property {number} [subsurface] - 0..1, light through a `doubleSided` surface from behind, as a leaf's
 * @property {boolean} [castsShadow]
 * @property {boolean} [shadowOnly] - Casts its shadow and draws nothing else (`shadowOnly`).
 * @property {'all'|'near'|'far'} [shadowRange] - Which part of its sun shadow it casts (`shadowRange`).
 * @property {boolean} [alphaToCoverage] - Alpha as the share of samples covered under MSAA (`alphaToCoverage`).
 * @property {boolean} [receivesShadow]
 * @property {boolean} [probed] - In reflection probes' captures; default true (`probed`).
 * @property {boolean} [fleeting] - Blended and never twice in a place, such as rain (`fleeting`).
 * @property {boolean} [restless] - Blended, its look changing faster than it moves, such as running water (`restless`).
 * @property {boolean} [followInstances] - Instance i is the same thing from one `setInstances` to the next (`followInstances`).
 * @property {{width: number, height: number, data: Uint8Array}} [texture] - also normalTexture, metallicRoughnessTexture, occlusionTexture, emissiveTexture
 * @property {number} [atlasCols] - atlas grid columns (the other defaults to 1)
 * @property {number} [atlasRows] - atlas grid rows
 * @property {boolean} [staticBatch] - merge all instances into one draw
 * @property {Array<{mesh: Mesh|string|{positions: ArrayLike<number>, indices: ArrayLike<number>, normals?: ArrayLike<number>, uvs?: ArrayLike<number>, colors?: ArrayLike<number>}, minDistance?: number, maxDistance?: number, fade?: number, castsShadow?: boolean, shadowOnly?: boolean, shader?: string|{module: string, file?: string, modules?: Object<string, string>, knobs?: Object<string, number|boolean>, uniforms?: Object<string, number|number[]>}, knobs?: Object<string, number|boolean>}>} [lods] - per-LOD meshes, GPU distance bands, and specialized `.bk` shaders / `@knob` overrides (see `SceneNode.setLodMeshes`)
 * @property {Float32Array} [vegetation] - wind-sway records, 16 floats per instance (see "Vegetation")
 * @property {Array<number>} [position]
 * @property {Array<number>} [rotation]
 * @property {Array<number>} [scale]
 * @property {boolean} [visible]
 */

/**
 * @typedef {Object} GaussianSplatNodeOptions
 * @property {string} [path]
 * @property {Object} [cloud]
 * @property {boolean|{roughness?: number, metallic?: number, oriented?: boolean}} [opaque=false] - drawn as a lit surface (docs/scene-splat-api.js)
 * @property {Array<number>} [position]
 * @property {Array<number>} [rotation]
 * @property {Array<number>} [scale]
 * @property {boolean} [visible]
 */

/**
 * An HtmlNode shows a small document of its own (`node.root`, a live element:
 * innerHTML, listeners, styles) at a point of the world, one of two ways.
 *
 * World (the default): a camera-facing quad in the scene, `width / pxPerUnit`
 * world units wide, rastered on the CPU, lit and post-processed with the
 * scene.
 *
 * Screen (`screen: true`): a HUD element. It is rastered on the GPU
 * at the display's device scale, and the compositor places it over the
 * scene's image, after its post-process, at the screen point its anchor
 * projects to: the box's (`anchorX`, `anchorY`) fraction stands there, moved
 * by `offset` CSS px. Its size is in CSS px whatever the distance, and on a
 * whole device pixel. Where it lands is decided as the scene renders, from
 * the camera of that frame, so it never trails the view. Moving it or its
 * anchor costs no raster and no layout of the page; a change to its DOM
 * rasters it again. Screen nodes draw over every world node, the nearer
 * anchor over the farther, and are clipped to the canvas. Given no
 * `width`/`height`, a screen node fits its content.
 *
 * The anchor is `worldAnchor` when set, else the node's own world position:
 * an HtmlNode added as a child of a mesh node rides with it. A node hidden,
 * or under a hidden parent, is not drawn and takes no pointer.
 *
 * Either kind takes the pointer where it shows content (the transparent rest
 * passes it on: to a node behind, else the canvas): mouse and pointer events
 * reach the element under it in `node.root`'s document, `:hover` matches
 * there, and the canvas does not see the press. Relative URLs in it (an
 * <img>'s src) resolve as the page's do. The CSS a scene gives
 * `setHtmlStyle` applies in every HtmlNode of it.
 *
 * @typedef {Object} HtmlNodeOptions
 * @property {string} [html]
 * @property {string} [name]
 * @property {boolean} [screen=false] - a HUD element over the scene (above)
 * @property {number} [width=200] - layout width in DOM pixels (a screen node without width or height fits its content)
 * @property {number} [height=50]
 * @property {number} [anchorX=0.5] - screen: the fraction of the box's width that stands on the anchor
 * @property {number} [anchorY=0.5] - screen: the fraction of its height
 * @property {Array<number>} [offset] - screen: [dx, dy] CSS px from there
 * @property {number} [opacity=1] - screen: 0..1
 * @property {number} [pxPerUnit=100] - world: DOM pixels per world unit
 * @property {Array<number>} [worldAnchor] - [x, y, z] world point it follows (else its own world position)
 * @property {string} [billboard] - world: 'full' | 'ylock'
 * @property {Array<number>} [position]
 * @property {Array<number>|number} [rotation] - quaternion [x, y, z, w], or a number = Z rotation
 * @property {Array<number>|number} [scale] - [x, y, z], or a number = uniform
 * @property {boolean} [visible]
 */

/**
 * @typedef {Object} ShapeNodeOptions
 * @property {string} [shape='rect'] - 'rect' | 'roundrect' | 'circle' | 'ellipse' | 'polygon' | 'line'
 * @property {string} [name]
 * @property {number} [width]
 * @property {number} [height]
 * @property {number} [radius] - circle
 * @property {number} [cornerRadius] - roundrect
 * @property {number} [radiusX] - ellipse
 * @property {number} [radiusY]
 * @property {Array<number>} [points] - polygon, flat [x0, y0, x1, y1, ...]
 * @property {string} [fill] - CSS colour
 * @property {string} [stroke] - CSS colour
 * @property {number} [strokeWidth]
 * @property {number} [anchorX=0.5]
 * @property {number} [anchorY=0.5]
 * @property {number} [x]
 * @property {number} [y]
 * @property {Array<number>} [worldAnchor]
 * @property {string} [billboard] - 'full' | 'ylock'
 */

/**
 * @typedef {Object} SpriteNodeOptions
 * @property {string} [name]
 * @property {string} [src] - image path (app-relative or a mount path)
 * @property {number} [width]
 * @property {number} [height]
 * @property {number} [opacity]
 * @property {number} [anchorX=0.5]
 * @property {number} [anchorY=0.5]
 * @property {{frameWidth?: number, frameHeight?: number, columns?: number, rows?: number, frames?: Array<{x: number, y: number, w: number, h: number}>}} [sheet]
 * @property {Object<string, {frames: Array<number>, fps?: number, loop?: boolean, next?: string}>} [animations]
 * @property {string} [play] - animation to start
 * @property {number} [frameIndex]
 * @property {number} [x]
 * @property {number} [y]
 * @property {Array<number>} [worldAnchor]
 * @property {string} [billboard] - 'full' | 'ylock'
 */

/**
 * @typedef {Object} LightNodeOptions
 * @property {string} [type]
 * @property {Array<number>} [color]
 * @property {number} [intensity] - a light at intensity 0 (or black) costs a
 *   surface nothing: it is not shaded (with the atmosphere on, a dark
 *   directional light can still be its sun, as the brightest there is), so
 *   a moon by day or a lamp switched off can stay in the scene.
 * @property {number} [range]
 * @property {number} [innerAngle] - a spot's inner cone (radians)
 * @property {number} [outerAngle] - a spot's outer cone (radians)
 * @property {Array<number>} [direction]
 * @property {boolean} [castsShadow]
 * @property {number} [radius=0] - a spot or point light's size (m): its
 *   shadows' penumbra is radius x (receiver - caster) / caster wide either
 *   side of the edge, so a shadow sharpens toward its caster and softens away
 *   from it. Its highlight is a sphere's as large: taken from the point of
 *   the sphere nearest each reflected ray, the lobe widened by the angle the
 *   sphere spans and its peak lowered to keep its light, so a big lamp shows
 *   a broad soft highlight in a glossy floor, with or without a shadow.
 *   0: a point, the edge the filter's alone. (The sun's is setAtmosphere's
 *   `sunAngularRadius`.)
 * @property {number} [shadowBias=0] - extra depth taken from what a shadow is
 *   compared with (0..1 of the light's range), over the renderer's own, which
 *   follows the shadow's resolution. Seldom needed.
 * @property {number} [shadowNormalBias=0] - extra distance (m) a surface is
 *   lifted along its normal before it looks up its shadow, over the
 *   renderer's own. More takes the shadow from under things that small.
 * @property {number} [shadowDistance=0] - how far from the camera a
 *   directional light's shadow reaches (m): it fades out over the last
 *   tenth, and nothing past it asks for shadow pages. 0: as far as the
 *   sun's clipmap reaches. All of these are also properties of the node.
 * @property {Array<number>} [position]
 * @property {Array<number>} [rotation]
 */

/**
 * A 2D particle emitter (drawn with the 2D scene layer, like shapes and
 * sprites). Units are canvas pixels and seconds; angles are degrees, 0 = +x,
 * -90 = up. The node reads back `liveCount` (alias `particleCount`),
 * `isPlaying` and `rate` (settable), and takes `burst(n)`, `clear()`,
 * `play()`, `stop()`.
 *
 * @typedef {Object} ParticleNodeOptions
 * @property {number} [maxParticles=256] - hard cap on live particles; extra emits drop
 * @property {string} [texture] - app-relative image; absent draws filled circles
 * @property {'normal'|'additive'} [blend='normal']
 * @property {number} [rate=0] - particles emitted per second while playing
 * @property {number} [burst] - particles emitted once, at creation
 * @property {number|{min:number,max:number}} [lifetime={min:0.5,max:1}] - seconds
 * @property {{angle?:number, angleSpread?:number, speed?:number, speedSpread?:number}} [velocity]
 *   - defaults -90 / 360 / 100 / 0 (px per second)
 * @property {Array<number>|{x:number,y:number}} [gravity] - px/s² ([x, y] or {x, y})
 * @property {number|{start:number,end:number}} [size] - diameter in px over the lifetime
 * @property {string|Array<number>|{start:(string|Array<number>), end:(string|Array<number>)}} [color]
 *   - CSS colour or [r,g,b,a] 0..1; `end` defaults to `start` at alpha 0
 * @property {{start?:number, spinSpeed?:number, spinSpread?:number}} [rotation] - degrees, degrees/s
 * @property {number} [drag] - per-second velocity multiplier (1 = none)
 * @property {boolean} [autoplay=true] - false: emit only on burst() until play()
 * @property {Array<number>} [position] - [x, y(, z)]; or `x` / `y`
 * @property {string} [name]
 * @property {boolean} [visible]
 */

/**
 * A world-space 3D particle system: camera-facing quads, soft round points
 * unless `texture` is set, drawn into the HDR pass so additive systems bloom.
 * Beyond `burst(n)`, `clear()`, `play()`, `stop()`, `rate` and `liveCount`,
 * the node takes:
 *
 *   emit({ count, position, direction, spread, speed, speedSpread,
 *          sizeScale, lifeScale, tint })
 *     spawns `count` particles with per-call overrides, so one pooled system
 *     serves every one-shot effect of its kind. `position` is world space and
 *     replaces the node transform; `direction`/`spread` (degrees, full width)
 *     replace the launch cone; `sizeScale` and `lifeScale` multiply the size
 *     curve and lifetime of these particles only; `tint` [r, g, b, a]
 *     multiplies their colour over life, and rgb above 1 pushes additive
 *     systems past the bloom threshold. A packed Float64Array of 16 numbers
 *     (count, position xyz, direction xyz, spread, speed, speedSpread,
 *     sizeScale, lifeScale, tint rgba) is accepted to skip the object.
 *   paused (boolean): freezes the simulation, ages included; emit() and
 *     burst() still add. `pause()` / `resume()` set it.
 *
 * @typedef {Object} Particles3DNodeOptions
 * @property {number} [maxParticles]
 * @property {number} [seed]
 * @property {number} [rate] - particles per second while playing
 * @property {number} [burst] - emitted once at creation
 * @property {number|{min:number,max:number}} [lifetime]
 * @property {number|{start:number,end:number}} [size] - world-space diameter over life
 * @property {{start:(string|Array<number>), end:(string|Array<number>)}} [color]
 * @property {'normal'|'additive'} [blend]
 * @property {'world'|'local'} [space]
 * @property {{direction?:Array<number>, spread?:number, speed?:number, speedSpread?:number}} [velocity]
 *   - `spread` is the whole angle of the cone about `direction`, in degrees (360: every way)
 *   - `spread`: the whole angle (degrees) of the cone about `direction` it goes out in: 360 every way
 * @property {Array<number>} [gravity]
 * @property {number} [drag] - per-second velocity multiplier (1 = none)
 * @property {{start?:number, spinSpeed?:number, spinSpread?:number}} [rotation]
 * @property {{type?:'point'|'sphere'|'hemisphere'|'box'|'cone', radius?:number, halfExtents?:Array<number>}} [shape]
 *   - where particles spawn, round the node's position: a box spans `halfExtents`
 *   [x, y, z] each way (`radius` alone makes it a cube that size; default 0.5)
 * @property {number} [softness] - soft-particle depth fade in world units
 * @property {number} [duration]
 * @property {boolean} [loop]
 * @property {boolean} [autoplay]
 * @property {Array<number>} [position]
 * @property {boolean} [visible]
 */

/**
 * A box projected onto the opaque geometry inside it along its local -Y,
 * painted over the surface's colour (and over its emission, by the decal's
 * opacity) before it is lit, so the decal takes the surface's light, shadows
 * and reflections: `texture` (a path, or an RGBA8
 * `{width, height, data}` as `setBaseColorTexture` takes) times `modulate`,
 * plus `emissionTexture` times `emissionStrength` (HDR, above 1 blooms). With
 * no texture it projects plain `modulate`.
 * @typedef {Object} DecalNodeOptions
 * @property {string|Object} [texture]
 * @property {Object} [emissionTexture]  RGBA8 `{width, height, data}`
 * @property {number} [emissionStrength=1]
 * @property {string|Array<number>} [modulate]  tint x opacity: a CSS colour or
 *   [r, g, b, a] in 0..1 (default white, opaque)
 * @property {number} [upperFade=0]  falloff exponent from the centre plane to
 *   the +Y end: alpha x pow(1 - t, upperFade); 0 is none
 * @property {number} [lowerFade=0]  the same toward the -Y end
 * @property {number} [normalFade=0]  0..0.99: skip surfaces facing away from
 *   the projection (smoothstep on a depth-reconstructed normal, so a 1 px
 *   fringe at silhouettes); 0 is off
 * @property {number} [renderPriority=0]  overlapping decals draw in ascending
 *   priority (higher on top); equal ones keep tree order
 * @property {Array<number>} [size]
 * @property {Array<number>} [position]
 * @property {Array<number>} [rotation]
 */

/**
 * A local reflection probe: captures the sky and opaque meshes around its
 * position, lit and shadowed, into a GGX-prefiltered cube that replaces the
 * global environment's specular for meshes inside its box (`size`).
 * `updateMode` 'once' (default) captures on the first visible frame,
 * 'manual' on `capture()`; `boxProjection` (default true) parallax-corrects
 * against the box. A capture's
 * cost is the opaque meshes drawn six times, instances out of sight among
 * them: what is too small to be told in it (grass, gravel) is worth leaving
 * out (`probed`).
 * @typedef {Object} ReflectionProbeNodeOptions
 * @property {Array<number>} [size]
 * @property {number} [resolution]
 * @property {Array<number>} [position]
 */

/**
 * Interior enclosure volume (box centered on its node, `size` / `scale` gives
 * world dimensions before rotation). Attenuates outdoor sky SH irradiance and
 * optionally outdoor sun, adds warm interior bounce fill, and couples to
 * `meter: 'incident'` exposure. The fill comes more from above, as a room's
 * does (its lamps and windows light the floor, the ceiling sees the bounce):
 * a floor gets 1.35 of it, a wall 1, a ceiling 0.65. A surface is taken
 * 5 cm along its normal, so it belongs to the side it faces: a roof facing up
 * out of a volume whose top it lies just under is outdoors, the ceiling under
 * it, facing down, in.
 * @typedef {Object} InteriorVolumeNodeOptions
 * @property {Array<number>|number} [size]
 * @property {Array<number>} [position]
 * @property {number} [skyVisibility] - 0..1 outdoor sky multiplier (default 0.05)
 * @property {number} [sunVisibility] - 0..1 outdoor sun multiplier (default 1.0)
 * @property {Array<number>|string} [ambientColor] - linear RGB or CSS string
 * @property {number} [ambientIntensity] - interior ambient fill luminance
 * @property {number} [blendDistance] - inward edge fade in world units (default 1.0)
 * @property {number} [windowDepth] - daylight through windows in the box's
 *   sides: the share `windowShare` of the fill enters at the sides and falls
 *   off inward, e-folding over this many metres, so the fill is
 *   (1 + windowShare) at a side and (1 - windowShare) deep inside (default 0:
 *   uniform). Also properties of the node, as are the others.
 * @property {number} [windowShare] - 0..1 (default 0)
 * @property {number} [priority] - higher overrides lower (default 0)
 * @property {boolean} [affectExposure] - couple to incident exposure meter (default true)
 * @property {'box'|'cylinder'|'ellipsoid'} [shape='box'] - volume primitive shape (up to 256 active volumes per frame, frustum-culled)
 * @property {Array<number>} [localUp] - deck-up unit vector in volume-local space (default `[0, 1, 0]`); rotated by the volume's 6-DOF world transform for floor/ceiling hemisphere fill and incident exposure metering
 */

// ── SceneNode: per-type members ──────────────────────────────────────────────
//
// Continues `class SceneNode` from docs/scene-api.js (identity, hierarchy,
// transforms and camera projection live there). Each member below applies to
// the node types its comment names.

class SceneNode {

  /** @type {number} */ rx;
  /** @type {number} */ ry;
  /** @type {number} */ rz;
  /**
   * Optional double-precision (`f64`) floating-origin world anchor `[x, y, z]`
   * (or `null` to clear). Automatically rebased against `scene.cameraOrigin`
   * each frame without invalidating cached shadow pages.
   * @type {Float64Array|Array<number>|null}
   */
  origin;
  /**
   * InteriorVolume: volume shape (`'box' | 'cylinder' | 'ellipsoid'`).
   * @type {'box'|'cylinder'|'ellipsoid'}
   */
  shape;
  /**
   * InteriorVolume: local deck-up unit vector `[x, y, z]` for 6-DOF interior
   * hemisphere fill and exposure metering.
   * @type {Array<number>}
   */
  localUp;
  /** @readonly @type {string} */ type;
  /** @readonly @type {string} */ kind;
  /** @readonly @type {number} */ childCount;
  /** @readonly @type {number} */ splatCount;
  /** @type {Array<number>|null} */ worldAnchor;
  /** @type {number} */ cullMargin;
  /**
   * Where the opaque pass draws this node's meshes, low first (0-255, 10 by
   * default; within an order, nearest first by the centre of their bounds
   * along the view). Draw what covers others
   * first, foliage before the ground it stands on, and the depth test
   * rejects the hidden pixels before they shade instead of shading them and
   * drawing over them.
   * @type {number}
   */
  drawOrder;
  /** @type {number|Array<number>} */ size;
  /** @type {Function|null} */ onFinished;
  /** @type {Function|null} */ onAnimationEnd;
  /** @type {Function|null} */ onAnimationFinished;
  /** @type {Function|null} */ onStateChanged;
  /** @type {number} */ alphaCutoff;
  /** Mesh / InstancedMesh. @type {boolean} */ doubleSided;
  /** @type {number} */ nearClipDist;
  /**
   * Mesh, InstancedMesh: whether it is seen through where it stands in the
   * view kept clear (`scene.setClearView`). Default true; a skinned mesh's
   * false.
   * @type {boolean}
   */
  clears;
  /**
   * Mesh, InstancedMesh: drawn out to this distance from the eye and
   * dithered out by 1.35x it, each pixel by the value a voxeldag region's
   * minDist dithers in with (voxeldag-api.js), so a mesh with fadeOutDist d
   * and a region with minDist d (and its default minFadeEnd) share every
   * pixel of the band between them, neither a gap nor an overlap: a mesh
   * tree hands over to the same tree in voxels. Per pixel, by its own
   * distance. 0 (default): no fade. A nearClipDist takes precedence.
   * @type {number}
   */
  fadeOutDist;

  /**
   * Mesh, InstancedMesh: dithered in over [fadeInDist, 1.35x it] from the
   * eye, by the same per-pixel value fadeOutDist dithers out with, so a
   * coarse level with fadeInDist d and a fine one with fadeOutDist d share
   * every pixel of the band: a level of detail hands over with neither a
   * gap, an overlap nor a pop. With both set, each is kept to whole metres
   * (under 4096). A nearClipDist takes precedence. 0 (default): none.
   * @type {number}
   * @example
   *   near.fadeOutDist = 60; far.fadeInDist = 60; far.fadeOutDist = 400;
   */
  fadeInDist;

  /**
   * Mesh, InstancedMesh: casts its shadow (with `castsShadow`) and draws
   * nothing else: in no colour pass and no reflection probe. A shadow proxy
   * for what draws itself another way, such as impostor quads, whose
   * fragment cut the shadow pass does not run, or a raymarched volume.
   * @type {boolean}
   */
  shadowOnly;

  /**
   * Mesh, InstancedMesh: which part of its sun shadow it casts. The sun's
   * shadow is a clipmap of levels, finest at the eye; to the sway level
   * (about 16 mm a texel) the levels read the swaying map, drawn each frame
   * about the eye (some 32 m across), where swaying plants draw; past it
   * they hold still in the cached pages.
   *  - 'all' (default): every level, as its motion decides.
   *  - 'near': the swaying map alone, drawn each frame as swaying vegetation
   *    is in any wind: no cached page of the sun's holds it, so its coming,
   *    going and changing redraw none. A surface whose pixels read a
   *    coarser level (farther off, or under a wide penumbra) does not see it.
   *  - 'far': the cached pages past the sway level alone.
   * A plant drawn in levels of detail near the eye casts 'near' and a still
   * stand-in for it (one instanced shadowOnly mesh over a stand) casts
   * 'far': the shadow sways where it shows, is cached where it does not,
   * and the levels of detail swap without redrawing the cache. A spot or
   * point light's pages take 'near', not 'far'.
   *
   * @example
   *   const tree = scene.createMesh({ data: leaves, shadowRange: 'near' });
   *   scene.createInstancedMesh({ mesh: proxy, instances, shadowOnly: true, shadowRange: 'far' });
   * @type {'all'|'near'|'far'}
   */
  shadowRange;

  /**
   * Mesh: whether rays (bounce light, ray-traced shadows and reflections) meet it.
   *  - 'all' (default): the camera and rays both.
   *  - 'none': the camera alone: a fine skinned mesh another stands in for,
   *    whose tree would be built anew for each pose.
   *  - 'only': rays alone: that stand-in, coarse, in no colour pass and no
   *    reflection probe. It still casts a raster shadow unless `castsShadow` is false.
   * @type {'all'|'none'|'only'}
   */
  rays;
  /**
   * Alpha to coverage (a mesh or instanced mesh): under MSAA
   * (`scene.setMSAA`) the surface's alpha, its texture's or a fragment
   * hook's `out.alpha`, is the share of each pixel's samples it covers, in
   * place of `alphaCutoff`'s all-or-nothing test, so what is partly there
   * resolves as a blend with what is behind it, as a sub-pixel leaf does,
   * and stays opaque where alpha is 1 (depth written, no sorting): an
   * impostor's coverage, a far card's thinning crown. Single-sampled under
   * temporal antialiasing (`scene.setTemporalAA`) the share is of the renders
   * gathered, so it resolves the same. Single-sampled without, or drawn
   * blended, it cuts at `alphaCutoff` instead; its shadow always does. Its
   * alpha is not the SSR mask.
   *
   * @example
   *   const imps = scene.createInstancedMesh({ mesh, instances, alphaCutoff: 0.5, alphaToCoverage: true });
   * @type {boolean}
   */
  alphaToCoverage;
  /** @type {Array<number>|string} */ emissiveColor;
  /** @type {boolean|string} */ billboard;
  /** @type {number} */ radius;
  /** @type {string} */ fillColor;
  /** @type {string} */ strokeColor;
  /** @type {number} */ strokeWidth;
  /** @type {number} */ frameIndex;

  /**
   *  Shape / Sprite / HtmlNode: the anchor point in [0,1] (0.5, 0.5 = centred). Undefined on other nodes.
   * @type {number}
   */
  anchorX;

  /** @type {number} */
  anchorY;

  /**
   *  Shape: rounded-rect corner radius. Undefined on other nodes.
   * @type {number}
   */
  cornerRadius;

  /**
   *  HtmlNode: DOM pixels per world unit (default 100). Undefined on other nodes.
   * @type {number}
   */
  pxPerUnit;

  /**
   *  HtmlNode: its subtree's root element, in a document of its own; edits
   *  and listeners on it work as on the page's (HtmlNodeOptions). Undefined
   *  on other nodes.
   * @type {Element}
   */
  root;

  /**
   *  HtmlNode: a HUD element over the scene, not a quad in it
   *  (HtmlNodeOptions). Undefined on other nodes.
   * @type {boolean}
   */
  screen;

  /**
   *  HtmlNode (screen): [dx, dy] CSS px from where its anchor projects.
   *  Undefined on other nodes.
   * @type {Array<number>}
   */
  offset;

  /**
   *  HtmlNode (screen): 0..1. Undefined on other nodes.
   * @type {number}
   */
  opacity;

  /**
   *  Mesh / InstancedMesh: whether reflection probes take it in (default
   *  true). A probe keeps what it was shown, so what moves, a vehicle, a
   *  beast, is best left out: its reflection would stay when it has gone.
   *  Undefined on other nodes.
   * @type {boolean}
   */
  probed;

  /**
   *  Mesh / InstancedMesh: a blended one (alpha below 1) that is somewhere else
   *  each frame: rain, snow, spray, a tracer. Under temporal antialiasing
   *  (`scene.setTemporalAA`), which gathers a pixel over about a dozen frames
   *  and so would leave a twelfth of it, it is drawn over the gathered frame
   *  instead, at its full strength, and leaves no trace in the next. Without
   *  temporal antialiasing it changes nothing. Undefined on other nodes.
   * @type {boolean}
   */
  fleeting;

  /**
   *  Mesh / InstancedMesh: a blended one (alpha below 1) whose look changes
   *  faster than it moves: running water, rain on a pool, a flame. Temporal
   *  antialiasing (`scene.setTemporalAA`) gathers what is seen through it over
   *  two or three frames, where about a dozen would smear its ripples away; its
   *  edges and glints are that much less smooth. Without temporal antialiasing
   *  it changes nothing. Undefined on other nodes.
   * @type {boolean}
   */
  restless;

  /**
   *  InstancedMesh: instance i is the same thing from one `setInstances` to the
   *  next: a bird of a flock, not the i-th nearest tile. Temporal antialiasing
   *  (`scene.setTemporalAA`) then follows each from where the last render had
   *  it, by its matrix and, through a hook's `vertex`, by its colour record (a
   *  wing's beat kept there), so it stays sharp as it goes. Keep each at its
   *  own index: one not to be seen has a scale of 0, and as many rows as last
   *  time. Rows a kernel writes (`setInstanceRows`) are followed from the
   *  buffer last drawn to the one drawn now, so the kernel writes two by turns
   *  and each is set as it is written; one buffer written over is not followed.
   *  Off by default.
   * @type {boolean}
   */
  followInstances;

  /**
   *  InstancedMesh: collapse every instance into one merged draw (kills the
   *  per-instance GPU cost of many tiny meshes; base-colour-only materials).
   *  Undefined on other nodes.
   * @type {boolean}
   */
  staticBatch;

  /**
   *  InstancedMesh: the atlas grid set by `setAtlasGrid` / the `atlasCols`,
   *  `atlasRows` or `atlas` options (1x1 by default); 0 on other nodes.
   * @readonly
   * @type {number}
   */
  atlasCols;

  /** @readonly @type {number} */
  atlasRows;

  /**
   * @readonly
   * @type {number}
   */
  boneCount;

  /**
   * @readonly
   * @type {boolean}
   */
  skinReady;

  /**
   * @readonly
   * @type {boolean}
   */
  isPlaying;

  /**
   * @readonly
   * @type {string}
   */
  currentAnimation;

  /**
   * @readonly
   * @type {number}
   */
  animationDuration;

  /**
   * @type {number}
   */
  animationTime;

  /**
   * @type {number}
   */
  animationSpeed;

  /**
   * @readonly
   * @type {string}
   */
  state;

  /**
   * Bind a GPU `KernelBuffer` (`bro.kernel.createBuffer`) of 64-byte packed
   * vertices (`16` `f32` floats per vertex: `[pos.xyz, normal.xyz, uv.xy,
   * color.rgba, tangent.xyzw]`) directly as this `MeshNode`'s live vertex
   * buffer with zero CPU readback or staging upload. The node's existing mesh
   * supplies the static index topology and vertex count. Hardware ray queries
   * (`SceneRayWorld`) automatically refit an in-place dynamic BLAS and
   * triangle attribute table from the GPU buffer every frame, so ray-traced
   * GI, reflections, and shadows follow GPU cloth, shallow-water, and
   * procedural deformations directly on the GPU. Pass `null` to revert to the
   * static `Mesh` vertex buffer.
   *
   * Temporal antialiasing finds a vertex where the buffer had it last frame,
   * by its index. Where a kernel makes the surface over again each frame (a
   * liquid's skin polygonised from a field), vertex `i` is another place each
   * time: pass `anew: true`, or its edges flicker. Its motion is then the
   * node's, and what its `vertex` hook says: in the hook's second run
   * (`v.before`, see `setShader`) give the place it was at, such as `v.pos`
   * less a step the kernel wrote into the vertex's `uv` or `color`.
   *
   * @param {KernelBuffer|null} buffer
   * @param {{min?: Array<number>, max?: Array<number>, bounds?: {min: Array<number>, max: Array<number>}, anew?: boolean}} [bounds]
   * @returns {SceneNode}
   */
  setVertexBuffer(buffer, bounds) {}

  /**
   * Set face culling mode on a mesh node (`'back' | 'front' | 'none'`).
   * @param {string} mode
   * @returns {SceneNode}
   */
  setCullMode(mode) {}

  /**
   * Replace a MeshNode's geometry in place: positions and indices (both
   * required), with normals, uvs, colors and tangents when given. A Mesh
   * object works too. The node, its material, transform and children are
   * untouched, so this is the per-frame path for geometry that deforms -
   * a cloth's vertices, a procedural surface, a streamed chunk.
   * Normals are recomputed when the geometry carries none or when
   * `opts.recomputeNormals` is true. Throws on a node that is not a
   * MeshNode. Returns the node.
   *
   * @param {(MeshGeometry|Mesh)} mesh
   * @param {MeshUpdateOptions} [opts]
   * @returns {SceneNode}
   * @example
   * const node = scene.createMesh({ positions, indices });
   * // each frame, after moving the vertices in `positions`:
   * node.updateMesh({ positions, indices }, { recomputeNormals: true });
   */
  updateMesh(mesh, opts) {}

  // ── Custom shaders (MeshNode, SkinnedMeshNode, InstancedMeshNode, VolumeNode) ──

  /**
   *  True while a custom shader module from setShader() or setShaderModule() is installed.
   * @readonly
   * @type {boolean}
   */
  hasShader;

  /**
   * MeshNode and InstancedMeshNode: says that a `vertex` hook which moves
   * `.pos` places its vertices from its bound state alone (uniforms, buffers,
   * textures, the vertex and instance index; no clock, camera or wind, and no
   * buffer a kernel rewrites without binding it again). Its cached shadow pages
   * are then redrawn when a binding changes, not every frame. Default false:
   * whatever moves its vertices counts as moving.
   * @type {boolean}
   */
  hookStill;

  /**
   * Install a brokernel (`.bk`) shader hook on the node (`module`, its source;
   * `file` names it in errors; `modules` gives `{ name: source }` helper modules
   * to import; `uniforms` gives initial uniform values by field name). Registered
   * as `hook` beside the engine's modules (`src/scene/vulkan/shaders/common/*.bk`,
   * `draw/mesh.bk`) and compiled in process by brass (`scene`, `atmosphere`,
   * `lighting`, `gbuffer`, `layers`, `custom`, `vegetation`, `procedural`, `bark`,
   * `impostor`, `mesh` and `hook` are the engine's module names and refused in
   * `modules`;
   * `impostor` draws what `SceneGraph.bakeImpostor` bakes, scene-api.js).
   *
   * A mesh hook (`createMesh`, `createSkinnedMesh`, `createInstancedMesh`) may
   * export any combination of:
   *
   *   pub fn vertex(v: mesh::Vertex) -> mesh::Vertex
   *   pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface
   *   pub fn light(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface
   *   pub fn opacity(v: mesh::Vertex) -> f32
   *
   * `vertex` runs on the object-space vertex (`v.pos`, `v.normal`, `v.uv`,
   * `v.tangent`, `v.color`, `v.world_pos` camera-relative, `v.vertex_index`,
   * `v.instance_index`, and `v.instance_color`: an InstancedMesh instance's
   * colour record, its tint and w, the same bits at every vertex and pixel of
   * the instance, so a hook may key on it - `fragment` sees it too; (1,1,1,1)
   * on a plain mesh) after skinning and wind (for an InstancedMesh, in
   * mesh-local space before the per-instance transform) so lighting, fog and
   * shadows follow the displacement; the shadow pass runs `vertex` too.
   * On a skinned mesh with a `coat`, a hook that shortens `v.tangent` (to 0..1
   * of its length, not quite 0) has its coat swept back that much less: long
   * hair on a limb that bends toward its sweep would go in under the skin.
   * `v.rest` is where the vertex is on its mesh as made, before its skin and
   * the wind move it: passed on in `v.v0`..`v.v5`, a fragment hook paints by it
   * finer than the mesh's vertices (a beast's eye ring, a blaze, socks), the
   * same however it is posed (in `fragment`, `v.rest` is its world position). `fragment` is
   * given `v.color` and `v.uv` as `vertex` left them (a mesh with no colours
   * starts white); whether the colour tints the node is still its own
   * `vertexColors`. A hook
   * may pass its own varyings to `fragment`: six interpolated `vec4<f32>` in
   * `v.v0` to `v.v5` and one `vec4<i32>` in `v.vi`.
   *
   * `v.time` is the wind's clock (s). A `vertex` that moves its vertex by it
   * (and by `scene::wind_gust_at_time(xz, v.time, true)`, not by
   * `scene::camera.wind_params.x`) is followed by temporal antialiasing: the
   * engine runs it at the last render's time too, and finds each pixel where
   * the surface was then, so leaves and grass stay sharp in the wind.
   * A `vertex` that places its vertex from a buffer a kernel rewrites (a body
   * skinned on the GPU, a cloth) is followed the same way: in that second run
   * `v.before` is true, and a `read_buffer` declared `x_then` and left unbound
   * holds what the hook's buffer `x` held at the last render (its `.len()` is
   * 0 where there was none, or with temporal antialiasing off). Without it
   * such a surface goes soft as it moves.
   *
   *     var at = drawn[i].xyz;
   *     if (v.before && drawn_then.len() > 0) { at = drawn_then[i].xyz; }
   *
   * `fragment` runs after every material input is gathered and before lighting:
   * `s.base_color`, `s.normal` (world space, renormalised after), `s.metallic`,
   * `s.roughness`, `s.emissive`, `s.alpha` (the material's, and what the
   * node's `alphaCutoff` is tested against once `fragment` has run; how
   * clear a mesh drawn blended is, while any other covers its pixel whatever
   * its `alpha`), and
   * `s.leaf` (0): set over 0.5,
   * the surface is lit as a vegetation leaf is (light through it from
   * behind, diffuse wrapped past the terminator, its shadow never darker
   * than 0.1, its ambient taken at no less than a 0.6 view angle): foliage a
   * hook draws itself, such as a tree impostor. `s.subsurface` starts as the
   * node's `subsurface` and may be set a pixel at a time, for one draw of
   * leaves and bark. `s.specular` (1) is the share of a dielectric's 4 %
   * reflection the surface has, at grazing too: toward 0 for one whose gloss
   * is lost in its own shade, such as turf, soil or a wood seen whole, which
   * otherwise goes pale against a low sun. A metal ignores it. `s.glint` (0):
   * set over 0.5 when `s.emissive` is light the surface sends on and not its
   * own, such as the sun and sky a hook draws in a dewdrop. The bounce light
   * (setBounce) keeps what it has seen a surface emit, out of view too, so
   * without it a lawn that glinted in the morning lights what is about it at
   * night. `s.snow` (1) is how much of the scene's snow (setSnow) lies on the
   * surface: 0 for what is warm, or moves, or holds none.
   *
   * `opacity` is what the shadow of a mesh or instanced mesh with an
   * `alphaCutoff` is cut by: run over the shadow map's texels, cast where it
   * is no less than the cutoff. `fragment` is not run there, so a hook that
   * sets `out.alpha` without it casts its whole triangles. It needs `vertex`,
   * and is given that one's `v.uv`, `v.color` and varyings (by `v.v0` to
   * `v.v5` and `v.vi`), `v.instance_color`, `v.world_pos` and `v.cam_dist`;
   * its derivatives are the shadow map's, so a texture it samples is read at
   * the texels' own grain.
   *
   * `light` runs after `fragment` with `s.to_sun` (unit direction to the sun:
   * the atmosphere's, else the first directional light) and initial values
   * `sun_visibility = 1`, `sky_visibility = 1`, `sky_normal = s.normal`,
   * `occluder_sun = 0.5`, `sun_diffuse = 0`: the occlusion the surface knows
   * beyond the shadow maps (a terrain's horizons). `sun_visibility` scales the
   * sun's light (the share of its disc in sight); `sky_visibility` is the
   * cosine-weighted share of the sky the surface sees, scaling its sky (and
   * environment, and ambient) light with the light its occluders bounce back
   * added (Jimenez et al. 2016's fit over the base colour) and dimming the
   * sky's reflection (Lagarde's specular occlusion); `sky_normal` is the
   * direction the sky's light is taken along; `occluder_sun` is the share of
   * the sun falling on what hides the rest of the sky (0.5: about half a
   * terrain's slopes face the sun), whose light comes back to the surface as
   * rho E mu / pi over the hidden share (rho the surface's base colour, as the
   * fit takes the occluders', E mu the sun on level ground through the air),
   * so a slope in shade is lit by the sunlit slopes across from it and not by
   * the blue sky alone. `sun_diffuse` is the share of the sun on level ground
   * that comes down scattered evenly from the sky above instead (what a cloud
   * deck over the surface scatters forward, which `sun_visibility` leaves out
   * of the sun): a radiance of E mu sun_diffuse / pi over the upper hemisphere,
   * received as the sky's light is (along `sky_normal`, through
   * `sky_visibility`) and casting no shadow.
   *
   * A fragment hook answers a debug view (`SceneGraph.setDebugView`) with
   * `if (SCENE_DEBUG(name)) { out.debug = vec4<f32>(rgb, 1.0); }`:
   * `SCENE_DEBUG(name)` is true while the view `name` shows (any identifier
   * names one), and the pixel is then `rgb` as is, unlit and with no air.
   * It works the same in the `modules` a hook is given (a module using it
   * imports `scene`).
   *
   * The module declares the node's resources in set 4 (`common/custom.bk`):
   * a `uniform<Params>` at `@binding(4, 0)`, whose fields `setShaderUniform`
   * sets by name (32-bit scalars and vectors); textures at `@binding(4, 1)` to
   * `@binding(4, 8)` (`texture2d<vec4<f32>>`, `texture2d_array<vec4<f32>>`,
   * `texture3d<vec4<f32>>`; `setShaderTexture`) sampled through
   * `custom::linear`, `custom::repeat`, `custom::repeat_s` or
   * `custom::nearest`, or, for a scan or a card seen at a slant,
   * `custom::surface` (clamped) or `custom::surface_repeat`, which filter
   * with anisotropy and keep its grain; and `buffer` / `read_buffer` bindings at
   * `@binding(4, 14)` to `@binding(4, 23)` (`setShaderBuffer`), an unbound one
   * of `.len() == 0`. Throws TypeError on bad options and Error with
   * brokernel's diagnostics when compilation or set-4 reflection fails.
   * Needs GPU rendering.
   *
   * @param {{module: string, file?: string, modules?: Object<string, string>, uniforms?: Object<string, number|number[]>}} opts
   * @returns {SceneNode}
   * @example
   * box.setShader({
   *   module: `
   *     module hook;
   *     import mesh;
   *     struct Params { tint: vec3<f32> }
   *     @binding(4, 0) var params: uniform<Params>;
   *     pub fn fragment(v: mesh::Vertex, s: mesh::Surface) -> mesh::Surface {
   *       var out = s;
   *       out.emissive = params.tint;
   *       return out;
   *     }`,
   *   uniforms: { tint: [1, 0, 0] },
   * });
   */
  setShader(opts) {}

  /**
   * Install a brokernel module hook on a mesh or volume node directly from its
   * `source` string (`setShader({ module: source, file, modules })`), compiled
   * with the engine's modules now, replacing the node's shader. Throws with
   * brokernel's diagnostics, `file` naming the module. `modules` are the app's
   * modules it imports, `{ name: source }`.
   *
   * @param {string} source
   * @param {string} [file]
   * @param {Object<string, string>} [modules]
   * @returns {SceneNode}
   */
  setShaderModule(source, file, modules) {}

  /**
   * `setShader` without the wait. This takes the same arguments (`opts`, or
   * `source, file, modules`). Every stage the hook may draw with compiles on
   * a thread of its own while the page runs: the vertex stage, the fragment
   * stage's variants and the shadow casters, or for a volume, its main and
   * near passes. Several calls compile in parallel. The promise settles in a
   * frame once all of its stages are in. The module is set then, exactly as
   * `setShader` sets it, and the promise resolves to the node. It rejects
   * with the TypeError or Error `setShader` would have thrown. Headless
   * waits for every pending one in the frame after it was asked for (the
   * next `flush()` / `advanceTime()`).
   *
   * A world that sets many hooks at boot starts them all and awaits them
   * together, so the compiles overlap and the window keeps answering.
   *
   * @param {{module: string, file?: string, modules?: Object<string, string>, uniforms?: Object<string, number|number[]>, knobs?: Object<string, number|boolean>}} opts
   * @returns {Promise<SceneNode>}
   * @example
   * await Promise.all([
   *   ground.setShaderAsync({ module: read('ground.bk'), file: 'ground.bk', modules }),
   *   water.setShaderAsync({ module: read('water.bk'), file: 'water.bk', modules }),
   * ]);
   */
  setShaderAsync(opts) {}

  /**
   * Override `@knob const` values in the node's custom shader module (`{ NAME: value }`),
   * recompiling the shader stage variants with the new specialization constants.
   *
   * @param {Object<string, number>} knobs
   * @returns {SceneNode}
   */
  setShaderKnobs(knobs) {}

  /**
   * Static SPIR-V instruction breakdown (`spirvBytes`, `instructions`, `arithmetic`,
   * `samples`, `loads`, `stores`, `branches`, `loops`), the stage by source
   * function (`functions: [{ name, self, total, share }]`, as kernel.stats():
   * what each function's body built, with its callees', and that share of the
   * stage; the entry first) and hardware
   * pipeline executable statistics (`sgprs`, `vgprs`, `scratchBytes`, `executables`)
   * for the node's custom shader stages (`fragment`, `vertex`, `near`). A
   * mesh's `fragment` is the stage its opaque draws use, which writes the
   * G-buffer the scene's deferred light then lights (lighting/deferred.bk).
   *
   * @returns {{fragment?: Object, vertex?: Object, near?: Object, lods?: Array<{fragment?: Object, vertex?: Object, near?: Object}>}|null}
   */
  shaderStats() {}

  /**
   * Set one uniform field of the custom shader module's `@binding(4, 0)`
   * uniform struct: a number, or 1 to 4 numbers (f32, vec2, vec3, vec4).
   * Components past the field's own are ignored (they never reach the fields
   * after it); missing ones are 0. A name the block has no field for changes
   * nothing, and the log says so once for the node unless the hook's sources
   * mention the name.
   *
   * @param {string} name
   * @param {number|number[]|Float32Array} value
   * @returns {SceneNode}
   */
  setShaderUniform(name, value) {}

  /**
   * Upload a float texture for a `@binding(4, 1..8)` texture variable in the
   * custom shader module (`texture2d<vec4<f32>>`, `texture2d_array<vec4<f32>>`,
   * or `texture3d<vec4<f32>>`). `data` holds width * height texels of
   * `channels` floats (1, 2 or 4: a `.x`, `.xy` or `.xyzw` read; 1 by
   * default), row-major. With `x`/`y` given it writes a sub-rectangle of an
   * existing slot instead (width * height texels of the slot's own channels
   * for the rect alone; a rect outside the texture is ignored). A zero width
   * or height releases the slot. `mipmap` builds a mip chain for
   * `.sample_lod()`. With `layers` the slot is a 2D array for a
   * `texture2d_array<vec4<f32>>`: `data` holds that many width * height
   * slices one after another (whole slots only, no sub-rectangles). With `depth` in
   * its place the slices are the z of a 3D texture for a
   * `texture3d<vec4<f32>>`, filtered across them by the hardware (one fetch
   * for a tiling 3D field), its mips halved in z too, written whole. A data array
   * shorter than the extent is a RangeError; `layers` and `depth` together a
   * TypeError. `format` ('float32' by default, 'unorm8', 'unorm16' or
   * 'float16') is how the slot keeps the floats given, converted at upload
   * (the unorm ones clamped to 0 to 1): an RGBA atlas at 'unorm8' is a
   * quarter of the bytes each fetch reads, which shows where many layers of
   * a node sample it (a forest of impostors). Sub-rectangle and slice writes
   * keep the slot's format. `data` as a Uint8Array (a decoded image's
   * bytes, 0-255 read as 0 to 1) writes a whole slot kept as 'unorm8',
   * with no float array made for it; slots given the same bytes, on however
   * many nodes, share one copy of them and one image on the GPU.
   *
   * With `buffer` (a KernelBuffer) in place of `data`, the slot's texels are
   * the buffer's: width * height (* layers or depth) texels of `channels` floats (1,
   * 2 or 4: a `.x`, `.xy` or `.xyzw` read), row-major, slice after slice,
   * from its start. The buffer is copied into the slot's image every render
   * that draws the node, after the kernel dispatches before it, so a kernel
   * writing a field each frame is sampled with hardware bilinear filtering
   * (`custom::linear`, `custom::repeat`, `custom::repeat_s`, `custom::nearest`)
   * instead of four buffer loads and their mixes. The copy is made once a
   * render however many nodes are given the same buffer the same way. With
   * `mipmap` each copy is followed by its mip
   * chain, so a field seen far off or at a slant is averaged rather than
   * shimmering; keep squares beside the values and the chain holds their
   * variance too. `format` is how a channel is
   * stored in the buffer: 'float32' (the default), 'unorm8' or 'unorm16' (an
   * unsigned integer read as 0 to 1) or 'float16'; the shader reads floats
   * whichever it is, and a format the GPU cannot filter fails the draw's
   * binding (logged), as does an image past its limits (2048 array layers is
   * common). `atlas` (an integer, 1 by default) packs atlas x atlas of the
   * buffer's `layers` into each layer of the image, part i at cell i % atlas²
   * (row-major) of layer floor(i / atlas²), the image width * atlas by
   * height * atlas: more parts than the GPU has layers. A buffer whose writer
   * logs the parts it rewrites, as a tile cache's layer pools do (one part a
   * slot, bro.tiles), has only those parts copied after the first. A buffer
   * smaller than the texels is a RangeError, as is an atlas below 1 or one
   * above 1 without `layers`, and `mipmap` with an atlas. Returns
   * the node.
   *
   * @param {string} name
   * @param {{data?: Float32Array|Uint8Array|number[], buffer?: KernelBuffer, width: number, height: number, x?: number, y?: number, mipmap?: boolean, repeat?: boolean, layers?: number, depth?: number, channels?: number, format?: 'float32'|'unorm8'|'unorm16'|'float16', atlas?: number}} opts
   * @returns {SceneNode}
   * @example
   * // A kernel's 256 x 256 x 4 field of (amount, variance), read as .xy:
   * volume.setShaderTexture('field', { buffer: field, width: 256, height: 256, layers: 4, channels: 2, repeat: true });
   */
  setShaderTexture(name, opts) {}

  /**
   * LightNode, directional: what lies over the scene between the light and
   * the ground, clouds above all, as a map of the share of the light passed
   * (0 to 1). `buffer` (a KernelBuffer, as a kernel leaves it) holds
   * width * height floats, rows along +z, lying level at the world height
   * `altitude` (m) with `origin` ([x, z], world) its least corner and `cell`
   * metres a cell. Each surface, each step of a volume (`volume::sun_light`)
   * and the bounce light look it up along the light, bilinearly, so its
   * shadows lean as the light does; what stands over `altitude`, and what
   * the light reaches past the map's edge, has the whole light. The
   * exposure's meter does not count it: a passing shadow darkens the picture.
   * Clouds on the wind need only their `origin` moved on: call again with
   * the same buffer. One light of a scene has a cover, the first directional
   * one with a map. `null` takes it off. Returns the node.
   *
   * @param {{buffer: KernelBuffer, width: number, height: number, cell: number, origin: Array<number>, altitude: number}|null} cover
   * @returns {SceneNode}
   * @example
   * sun.setLightCover({ buffer: shade, width: 512, height: 512, cell: 16, origin: [eye[0] - 4096, eye[2] - 4096], altitude: 1200 });
   */
  setLightCover(cover) {}

  /**
   * Bind a KernelBuffer (bro.kernel.createBuffer, or one a kernel's dispatch
   * returned) to a `@binding(4, 14..23) var name: read_buffer<T>;` declaration
   * of the custom shader module; null unbinds. The shaders read it in place on
   * the GPU, with no copy: what kernels dispatch before a frame is what that
   * frame draws, so a kernel can write heights, positions or colours every
   * frame into a buffer bound once. `.len()` is the buffer's element count (0
   * while unbound); an element outside it reads zero. The binding outlives
   * setShader(). A vertex hook's
   * displacement also moves the node's shadow; bind the buffer again after
   * rewriting it so cached shadows refresh. Throws TypeError for a value that
   * is not a KernelBuffer.
   *
   * @param {string} name
   * @param {KernelBuffer|null} buffer
   * @returns {SceneNode}
   * @example
   * const heights = bro.kernel.createBuffer(N * N * 4);
   * terrainKernel.dispatch([N, N], heights, origin);
   * tile.setShader({
   *   module: `
   *     module hook;
   *     import mesh;
   *     @binding(4, 14) var heights: read_buffer<f32>;
   *     pub fn vertex(v: mesh::Vertex) -> mesh::Vertex {
   *       var out = v;
   *       let idx: u32 = u32(v.vertex_index);
   *       if (idx < heights.len()) { out.pos.y += heights[idx]; }
   *       return out;
   *     }`,
   * });
   * tile.setShaderBuffer('heights', heights);
   */
  setShaderBuffer(name, buffer) {}

  /**
   * Mesh / InstancedMesh with a vertex hook: whether the hook places its
   * vertices from its bound state alone (uniforms, buffers, textures, the
   * vertex and instance index: no clock, camera or wind, and no buffer a
   * kernel rewrites without binding it again). A hook that moves vertices
   * casts a shadow redrawn every frame; a still one's is cached like a still
   * mesh's and redrawn when a uniform or buffer is bound. The ray world bakes
   * a still hook that reads neither the camera nor `world_pos` once, in the
   * node's own frame, and moves the bake with the node: it is baked again
   * when what it is changes, not when it moves. Default false.
   * @type {boolean}
   * @example
   *   // a city's buildings placed from one buffer of records
   *   walls.setShaderBuffer('masses', records);
   *   walls.hookStill = true;
   */
  hookStill;

  /**
   * Remove the custom shader; the node draws with the stock program again.
   * @returns {SceneNode}
   */
  clearShader() {}

  // ── Level of detail and distance gating ─────────────────────────────────

  /**
   * Install a discrete LOD chain on a `MeshNode` (not skinned) or an
   * `InstancedMeshNode`:
   * - On a `MeshNode`, each frame the level whose `maxDist` first exceeds the
   *   camera distance to the node's origin draws; the base mesh stays the
   *   raycast source. A level is a `mesh`, or shared `geometry`
   *   (`createGeometry`), of which there is one copy for all nodes drawing it.
   * - On an `InstancedMeshNode`, each entry specifies a `mesh` (a `Mesh`,
   *   primitive name, or `{ positions, indices, ... }`), distance band
   *   `[minDistance, maxDistance]` (`maxDistance = 0` unbounded), optional
   *   `fade`, `castsShadow`, `shadowOnly`, and optional per-LOD `shader`
   *   (source or `{ module, file?, modules?, knobs?, uniforms? }`) or `knobs`
   *   (inheriting the node's `.bk` shader with specialized `@knob` values).
   *   Instances share one uploaded buffer and GPU cull spheres (auto-computed
   *   when `setInstanceCullSpheres` is not bound), crossfade pixel-for-pixel via
   *   `band_dither`, cast shadows from one view-independent LOD so cached shadow
   *   pages stay warm, and raycast against LOD 0 when the base mesh is empty.
   *
   * An empty array (or `null`) clears the chain.
   *
   * @param {Array<{maxDist?: number, minDistance?: number, maxDistance?: number, fade?: number, castsShadow?: boolean, shadowOnly?: boolean, geometry?: SceneGeometry, mesh?: Mesh|string|{positions: ArrayLike<number>, normals?: ArrayLike<number>, indices: ArrayLike<number>}, shader?: string|Object, knobs?: Object<string, number|boolean>}>|null} lods
   * @returns {SceneNode}
   */
  setLodMeshes(lods) {}

  /**
   *  Levels in the LOD chain (0 without one).
   * @readonly
   * @type {number}
   */
  lodCount;

  /**
   *  The level selected this frame.
   * @readonly
   * @type {number}
   */
  lodLevel;

  /**
   * Render the node (and its subtree) only while begin <= d < end, d being
   * the camera's distance to the node's world origin. `margin` adds
   * hysteresis on both edges so a camera on a boundary does not flicker.
   * Independent of `visible`; raycasts are not gated.
   *
   * @param {number} begin
   * @param {number} end
   * @param {number} [margin]
   * @returns {SceneNode}
   */
  setVisibilityRange(begin, end, margin) {}

  /**
   * Remove the distance gate.
   * @returns {SceneNode}
   */
  clearVisibilityRange() {}

  /**
   *  The distance gate, or null without one. Assigning an object sets it,
   *  assigning null clears it.
   * @type {{begin: number, end: number, margin: number}|null}
   */
  visibilityRange;

  // ── Instances (InstancedMeshNode) ───────────────────────────────────────

  /**
   * Replace every instance. With a length that is a multiple of 16, each
   * instance is 16 floats: a row-major 4x3 affine [m00 m01 m02 tx, m10 m11
   * m12 ty, m20 m21 m22 tz] then an RGBA tint that multiplies the material
   * color. Otherwise, with a multiple of 9, it is the setInstancesFromTransforms
   * layout. (A length divisible by both is read as 16-float records, and one
   * divisible by neither throws.)
   *
   * @param {Float32Array|number[]} data
   * @returns {SceneNode}
   */
  setInstances(data) {}

  /**
   * Replace every instance from 9 floats each: px py pz, qx qy qz qw,
   * uniform scale, variant index (packed into the tint's alpha, picking the
   * atlas cell when an atlas grid is set; RGB is white).
   *
   * @param {Float32Array|number[]} data
   * @returns {SceneNode}
   */
  setInstancesFromTransforms(data) {}

  /**
   *  Number of instances.
   * @readonly
   * @type {number}
   */
  instanceCount;

  // Vegetation records (setVegetation) are docs/vegetation-api.js.

  // ── Textures from pixels ────────────────────────────────────────────────

  /**
   * Base-color texture for a MeshNode or DecalNode. `src` is an RGBA8
   * image ({data, width, height}, e.g. an ImageData; data holds width *
   * height * 4 bytes, shorter is a RangeError), another SceneGraph (or its
   * asTexture()) whose live output is sampled each frame, or null to clear.
   *
   * @param {{data: Uint8Array|Uint8ClampedArray, width: number, height: number}|SceneGraph|Object|null} src
   * @returns {SceneNode}
   */
  setBaseColorTexture(src) {}

  /**
   * Emission texture for a MeshNode or DecalNode from an RGBA8 image
   * ({data, width, height}; shorter data is a RangeError), or null to clear.
   *
   * @param {{data: Uint8Array|Uint8ClampedArray, width: number, height: number}|null} src
   * @returns {SceneNode}
   */
  setEmissionTexture(src) {}

  /**
   * Replace a Gaussian-splat node's cloud from structure-of-arrays data
   * (the shape bro.triposplat returns): for N splats, positions N*3, scales
   * N*3, rotations N*4 (quaternions), opacities N, and sh N*(shDegree+1)^2*3
   * spherical-harmonic coefficients; shDegree is clamped to [0, 3]. Streams
   * that do not all describe the same N are a TypeError.
   *
   * @param {{positions: Float32Array, scales: Float32Array, rotations: Float32Array, opacities: Float32Array, sh: Float32Array, shDegree?: number}} cloud
   * @returns {SceneNode}
   */
  setCloud(cloud) {}

  // ── Spatial audio ───────────────────────────────────────────────────────

  /**
   * Make an engine voice follow this node: spatialization is turned on for
   * it, and every frame its position and velocity are set from the node's
   * world origin. While a scene's listener is bound to its camera
   * (SceneGraph.bindAudioListenerToCamera) the voice is also muffled when
   * scene geometry lies between camera and node. `handle` is a voice id
   * (`ctx.createVoice()`) with isVoice true; with isVoice false it is an
   * engine playback handle. One emitter per node (attaching again replaces
   * it); the link ends when the node is destroyed. A negative handle is
   * ignored.
   *
   * @param {number} handle
   * @param {boolean} [isVoice]
   */
  attachAudioEmitter(handle, isVoice) {}

  /** Stop driving the attached voice from this node. */
  detachAudioEmitter() {}

  /**
   * Change a mesh's (or instanced mesh's) material after creation. Only the
   * keys given change: `metallic`, `roughness`, `emissive` (numbers), `color`
   * and `emissiveColor` (a CSS colour or [r, g, b(, a)] in 0..1, as createMesh
   * takes them). Other node types ignore it.
   *
   * @example
   * sphere.setMaterial({ color: '#a0c8ff', roughness: 0.3 });
   *
   * @param {{metallic?: number, roughness?: number, emissive?: number,
   *          color?: (string|number[]), emissiveColor?: (string|number[])}} mat
   * @returns {SceneNode}
   */
  setMaterial(mat) {}

  /**
   * @param {Skeleton} skeleton
   * @returns {SceneNode}
   */
  setSkeleton(skeleton) {}

  /**
   * @param {string} name
   * @param {*} anim
   * @returns {SceneNode}
   */
  addClip(name, anim) {}

  /**
   * @param {*} nameOrIndex
   * @returns {Float32Array|null}
   */
  getBoneWorldMatrix(nameOrIndex) {}

  /**
   * @param {string} name
   * @param {Array<BlendSpace1DClip>} clips
   * @returns {SceneNode}
   */
  addBlendSpace1D(name, clips) {}

  /**
   * @param {string} name
   * @param {Array<BlendSpace2DClip>} clips
   * @returns {SceneNode}
   */
  addBlendSpace2D(name, clips) {}

  /**
   * @param {string} name
   * @param {number} x
   * @param {number} [y]
   * @returns {SceneNode}
   */
  setBlendPos(name, x, y) {}

  /**
   *  The live mix: `{ state, clips: [{ name, weight }], phase, pos?,
   *  layers: [{ slot, name, weight, phase }] }`. `pos` ([x] or [x, y]) is
   *  present only while a blend space is the base source; a plain clip has
   *  no `pos` at all.
   * @returns {Object|null}
   */
  blendState() {}

  /**
   * @param {number} layer
   * @param {string} clipName
   * @param {Object} [opts]
   * @returns {SceneNode}
   */
  playLayer(layer, clipName, opts) {}

  /**
   * @param {number} layer
   * @param {number} [fadeTime]
   * @returns {SceneNode}
   */
  stopLayer(layer, fadeTime) {}

  /**
   * @param {number} layer
   * @param {number} weight
   * @returns {SceneNode}
   */
  setLayerWeight(layer, weight) {}

  /**
   * @param {AnimStateMachineDef} def
   * @returns {SceneNode}
   */
  addStateMachine(def) {}

  /**
   * @param {string} targetState
   * @returns {SceneNode}
   */
  travel(targetState) {}

  /**
   * @param {*} enabledOrOpts
   * @returns {SceneNode}
   */
  setRootMotion(enabledOrOpts) {}

  /**
   * @returns {Object}
   */
  consumeRootMotion() {}

  /**
   * @param {string} [clipName]
   * @param {Object} [opts]
   * @returns {SceneNode}
   */
  play(clipName, opts) {}

  /**
   * @param {Object} [opts]
   * @returns {SceneNode}
   */
  stop(opts) {}

  /**
   * @returns {SceneNode}
   */
  pause() {}

  /**
   * @returns {SceneNode}
   */
  resume() {}

  /**
   * The pose of a skinned mesh: one column-major 4x4 per bone, world(bone) * inverseBind(bone).
   *
   * With `glide` the node goes there from the pose it shows now, over so many seconds of the
   * scene's time. So a crowd can be posed a few times a second each and still move every frame:
   * pass the time until its next pose. The first pose a node is given is taken at once, and one
   * given without `glide` too.
   * @param {Float32Array} matrices
   * @param {number} [glide=0] seconds
   * @returns {number} how many matrices were taken
   */
  setSkinningMatrices(matrices, glide) {}

  /**
   * Replace one instance's transform, keeping the node's row-major storage
   * (see `InstancedMeshNodeOptions.instances`). The instance's tint (floats
   * 12-15, as `setInstanceColor` or `instances` set it) is kept.
   * @param {number} index
   * @param {Array<number>} matrix - a column-major 4x4 (16 numbers).
   */
  setInstanceTransform(index, matrix) {}

  /**
   * @param {number} index
   * @param {Array<number>} color
   */
  setInstanceColor(index, color) {}

  /**
   * InstancedMesh: draw the first `count` rows. Rows past the count keep
   * what they held, so a count grown back within them shows them again
   * with nothing sent to the GPU (a count that changes every few frames
   * over a node built to its capacity costs nothing); rows never held are
   * identity, white.
   *
   * @param {number} count
   */
  setInstanceCount(count) {}

  /**
   * InstancedMesh: draw as many instances as a kernel says, read on the GPU
   * each frame, with nothing read back. Word `index` of `buffer` (a u32 or
   * non-negative i32 the kernel wrote before the frame) is the count,
   * clamped to the node's instance rows; instances 0..n-1 draw, in every
   * pass (shadows and reflection probes too). Pair it with a custom vertex
   * hook that picks what instance k shows from a list the same kernel
   * wrote: a crowd dealt into levels of detail draws each level's node from
   * its own count. A node with a count casts as a moving caster. `null`
   * draws every row again. Not for a static batch.
   *
   * @param {KernelBuffer|null} buffer
   * @param {number} [index=0] - the word (4 bytes) the count is at
   * @returns {SceneNode}
   * @example
   *   const counts = bro.kernel.createBuffer(16);     // a kernel writes counts[0..2]
   *   near.setInstanceCountBuffer(counts, 0);
   *   mid.setInstanceCountBuffer(counts, 1);
   */
  setInstanceCountBuffer(buffer, index) {}

  /**
   * InstancedMesh: draw the rows a kernel wrote, read on the GPU each frame
   * with nothing read back: 16 floats a row, as `instances` has them (three
   * rows of the transform, then the colour). For more detail than is worth
   * laying down from JS, or keeping for a whole world: a kernel lays the
   * stones, grass or litter of the cells about the eye, and lays a cell
   * again when another takes its place. Give it setInstanceCullSpheres with
   * the spheres the same kernel writes (a radius below 0 marks a row with
   * nothing in it), which is what culls the rows view by view and picks each
   * one's level in a LOD chain, and setCullBounds, the box they all lie in:
   * without it the node is never culled and casts no shadow. A raycast does
   * not meet them.
   *
   * The same buffer and count set again say its rows were rewritten: with
   * editBoxes of where, a still caster redraws only the shadow pages there.
   * setInstances goes back to rows given; `null` leaves no instances.
   *
   * @param {KernelBuffer|null} buffer
   * @param {number} [count] - rows drawn (default: all the buffer holds).
   * @returns {SceneNode}
   * @example
   *   const rows = bro.kernel.createBuffer(64 * N), spheres = bro.kernel.createBuffer(16 * N);
   *   strew.dispatch(N, rows, spheres, eyeX, eyeZ);
   *   stones.setInstanceRows(rows, N);
   *   stones.setInstanceCullSpheres(spheres);
   *   stones.setCullBounds([-40, -2, -40], [40, 2, 40]);
   */
  setInstanceRows(buffer, count) {}

  /**
   * InstancedMesh: where the rows lie, a box a block of `per` rows: block b
   * is rows b * per to (b + 1) * per - 1, and its box holds their cull
   * spheres. The cull of each view then tests, and keeps room for, only the
   * rows of the blocks the view reaches (and that lie within a level of
   * detail's distances), and a view that reaches none skips the node. Without
   * it every view tests every row, which for a node of many thousand spread
   * wide about the eye, cast into some dozens of shadow views, is most of
   * what it costs. For a node whose rows are culled by their spheres
   * (setInstanceCullSpheres, or a LOD chain's own). Rows past the last
   * block, or of an empty one, are drawn in no culled view.
   *
   * Set it again, all the boxes, when a block moves: as with the rows, that
   * is an edit, and editBoxes says where.
   *
   * @param {number|null} per - rows a block; null takes the blocks away.
   * @param {ArrayLike<number>} [boxes] - six numbers a block (min x, y, z, max x, y, z; node space), min past max for one with nothing in it.
   * @returns {SceneNode}
   * @example
   *   // a kernel lays 64 stones in each of the cells about the eye
   *   stones.setInstanceBlocks(64, cells.flatMap((c) => [c.x, c.y - 1, c.z, c.x + 4, c.y + 1, c.z + 4]));
   */
  setInstanceBlocks(per, boxes) {}

  /**
   * InstancedMesh: each instance's sphere, read on the GPU each frame: four
   * floats an instance in row order (centre x, y, z in node space, radius;
   * a radius below 0 is an instance that is not drawn).
   * The camera and every shadow view the node casts into draw only the
   * instances whose sphere reaches them: a frame's first pass compacts
   * each view's instances (their rows, and their own indices: a vertex
   * hook's `instance_index` is still the instance's own), with the count of
   * setInstanceCountBuffer when there is one. For a crowd a hook places,
   * where each shadow clipmap level would otherwise draw every creature.
   * Views with none of their own (reflection probe faces) draw every row.
   * `null` stops culling.
   *
   * An opaque node's instances hidden from the camera behind what the frame
   * draws (other instances, a wall, the ground) are left out too, by the
   * frame's own depth: an instance buried in a heap costs nothing, and one
   * that comes into sight is drawn the frame it does. So a sphere must hold
   * everything its instance draws, a hook's displacement included: one too
   * small drops an instance whose sphere is hidden while a corner shows.
   *
   * `maxDistance` (m, 0 by default: none) also culls an instance whose
   * sphere lies wholly past it from the eye, in every view: a shadow page
   * is drawn with the instances in reach of the eye then, and keeps them
   * while it is cached, so a caster thinned by distance casts thinner into
   * the sun's coarse clipmap levels (drawn far from the eye) than into its
   * fine ones. `fade` (0 to 1) is the share of maxDistance over which they
   * drop out, each instance at its own hashed distance in
   * [maxDistance (1 - fade), maxDistance], so a set thins rather than ending
   * at a line. No hook runs for it: the cull pass does it per instance.
   * `minDistance` (m, 0 by default: none) culls an instance whose sphere
   * lies wholly nearer than it, in every view: a coarse level of detail
   * drawn from its `fadeInDist` out (with minDistance the same) spends
   * nothing on the near instances its fade would cut whole.
   *
   * The same buffer set again with the same options, its spheres rewritten,
   * is an edit, as a shader buffer bound again is: a still caster (a
   * `hookStill` node) has its cached shadow pages redrawn in place, not
   * taken to the moving cascades as though it moved.
   *
   * @param {KernelBuffer|null} buffer
   * @param {{maxDistance?: number, fade?: number, minDistance?: number}} [opts]
   * @returns {SceneNode}
   * @example
   *   // the kernel that deals creatures into levels writes each one's sphere
   *   far.setInstanceCullSpheres(farSpheres);
   */
  setInstanceCullSpheres(buffer) {}

  /**
   * InstancedMesh: instances whose sphere is narrower on the screen than
   * this many pixels are thinned (default 0: none are). Of those d pixels
   * wide about (d / thinPixels)^2 are drawn, each grown about its own origin
   * so that together they cover what all of them would: ground strewn with
   * stones keeps its look to the distance while what it costs stops growing
   * with how many there are. Each leaves by shrinking to nothing at a
   * distance of its own, the same for every level of a LOD chain, so none
   * pops and no line shows. For instances the GPU culls
   * (setInstanceCullSpheres, or a LOD chain's own spheres), as the camera
   * draws them: shadows are cast by all of them at their own size.
   *
   * For what reads as a texture: pebbles, litter, tufts. 3 or 4 pixels is
   * hard to tell from 0. Not for things meant to be counted or found.
   *
   * @type {number}
   * @example
   *   pebbles.thinPixels = 4;
   */
  thinPixels;

  /**
   * InstancedMesh: where the node draws, in node space, when a vertex hook
   * places its vertices (a crowd skinned from a kernel's poses, anywhere on
   * its field). The box replaces the instances' bounds for culling, the
   * camera's and every shadow view's: a shadow view that does not reach it
   * draws none of the node. `cullMargin` still pads it. No arguments (or
   * null) go back to the instances' bounds.
   *
   * @param {Array<number>|null} min - [x, y, z]
   * @param {Array<number>} [max] - [x, y, z]
   * @returns {SceneNode}
   * @example
   *   crowd.setCullBounds([-R, -1, -R], [R, 3, R]);   // the field the herd keeps to
   */
  setCullBounds(min, max) {}

  /**
   * Mesh / InstancedMesh: where the edits since the last frame (a still
   * hook's buffer or uniform bound again, cull spheres set again) changed
   * what the node casts, in world space, six numbers a box (min x, y, z,
   * max x, y, z). Only the cached shadow pages those boxes touch are redrawn,
   * not every page of the node's bounds, and edits bounded so every frame
   * stay in the cached depth instead of moving it to the moving cascades.
   * An empty list says the edit changed nothing it casts that matters (what
   * was laid down far off), and no page is redrawn.
   * Boxes given with no edit that frame are dropped; past 256 a frame they
   * are merged into one.
   * @param {ArrayLike<number>} boxes
   * @returns {SceneNode}
   * @example
   *   // a building taken down: the city's walls redraw its shadow alone
   *   walls.editBoxes([x - r, y0, z - r, x + r, y1, z + r]);
   *   walls.setShaderBuffer('masses', records);
   */
  editBoxes(boxes) {}

  /**
   * InstancedMesh: GPU foliage scatter. The node's mesh (a leaf card: +Z tip,
   * +Y card normal, +X side) is drawn once per leaf, each leaf placed along
   * its branch segment in the vertex shader - up bias, tilt / roll / scale
   * jitter as bromesh's placeLeavesOnBranches, from a hash of the leaf index,
   * so placement is deterministic. Replaces the instance rows. Leaves cast no
   * shadow unless they carry `vegetation` records (16 floats per segment,
   * "Vegetation"), which also sway them. The object
   * `world.emitScatterSegments()` (flora-api.js) returns.
   *
   * With `clumps: true` (what emitScatterSegments returns by default) each
   * "segment" is a crown clump instead - centre.xyz, radius, dir.xyz, 0 - and
   * its leaves fill three overlapping lobes of it (bromesh's
   * placeLeavesInClumps, bit for bit: the same hash draws), packed toward
   * the surface: in a shell `shell` of the lobe radius deep (default 0.4; 0
   * puts every leaf on the skin, 1 spreads them to the centre), facing outward with `upBias`, tilt and scale jitter. A clump's
   * vegetation record is its twig's, so a clump rides the twig it hangs on.
   *
   * @example
   *   const leaves = scene.createInstancedMesh({ mesh: Mesh.plane(0.08, 0.15), color: '#3a7', doubleSided: true });
   *   leaves.setScatterSegments({
   *     segments: new Float32Array([0, 0, 0, 0.05,  0, 2, 0, 40]),   // from.xyz, radius, dir.xyz, leaf count
   *     instSeg: new Float32Array(40),                               // each leaf's segment index
   *     seed: 1, upBias: 0.5, boundsMin: [-1, -0.5, -1], boundsMax: [1, 2.5, 1],
   *   });
   * @param {{segments: Float32Array, instSeg: Float32Array, seed?: number, upBias?: number,
   *   tiltJitter?: number, rollJitter?: number, baseScale?: number, scaleJitter?: number,
   *   scaleByRadius?: number, maxRadius?: number, densityFalloff?: number,
   *   clumps?: boolean, shell?: number,
   *   boundsMin?: Array<number>, boundsMax?: Array<number>, vegetation?: Float32Array}} opts
   */
  setScatterSegments(opts) {}

  /**
   * InstancedMesh: GPU branch tubes. Each segment (8 floats: from.xyz,
   * radiusFrom, to.xyz, radiusTo) draws a tapered `sides`-sided tube wall
   * with no end caps, built in the vertex shader - no mesh, no instance rows.
   * Lit with the node's material; casts and receives shadows; sways with
   * `vegetation` records (16 floats per segment, "Vegetation"). The object
   * `world.emitBranchTubes()` (flora-api.js) returns.
   *
   * `tangents` (6 floats per segment: the unit tube direction at its base and
   * at its tip) mitres the joints: each end ring is cut on the plane with
   * that normal instead of square to the segment, so a branch continuing
   * into its next segment at an angle bends without a crack on the outside
   * or an overlap on the inside (the ring slides at most 0.45 of the
   * segment's length). emitBranchTubes writes the bisector of each segment
   * and its thickest child. Without them every joint is square.
   *
   * @param {{segments: Float32Array, sides?: number, radiusScale?: number, tangents?: Float32Array,
   *   boundsMin?: Array<number>, boundsMax?: Array<number>, vegetation?: Float32Array}} opts
   */
  setTubeSegments(opts) {}

  /** InstancedMesh: true after setScatterSegments. @readonly @type {boolean} */
  isScatter;

  /** InstancedMesh: true after setTubeSegments. @readonly @type {boolean} */
  isTube;

  /**
   *  ReflectionProbe: where probe boxes overlap, a mesh takes the probe with
   *  the highest priority whose box holds its bounds centre; of those alike
   *  in that, the one that holds the most of its bounds, then the smaller
   *  box. Default 0; undefined on other nodes.
   * @type {number}
   */
  priority;

  /**
   *  ReflectionProbe: the margin (world units) over which the probe fades to
   *  the global environment near its box faces; undefined on other nodes.
   * @type {number}
   */
  interior;

  /**
   * @param {string} html
   * @returns {SceneNode}
   */
  setHtml(html) {}

  markHtmlDirty() {}

  /**
   * @param {number} count
   */
  burst(count) {}

  clear() {}

  probeCapture() {}

  /**
   *  ReflectionProbe: take it again, whole in the next frame; or with
   *  `spread` over seven frames, a face in each, what it last took applying
   *  until it is done: for one taken anew as a running scene's light changes.
   * @param {{spread?: boolean}} [opts]
   * @returns {SceneNode}
   */
  capture(opts) {}
  /** @param {number} cutoff @returns {SceneNode} */ setAlphaCutoff(cutoff) {}
  /** @param {boolean} enabled @returns {SceneNode} */ setDoubleSided(enabled) {}
  /** @param {number} index @param {Object|Array<number>|Float32Array} data @returns {SceneNode} */ updateInstance(index, data) {}
  /** @param {Array<Object>|Float32Array} instances @returns {SceneNode} */ updateInstances(instances) {}
  /** @param {(MeshGeometry|Mesh)} mesh @returns {SceneNode} */ setInstancedMesh(mesh) {}
  /** @param {number} cols @param {number} [rows] @returns {SceneNode} */ setAtlasGrid(cols, rows) {}

  /**
   * Mesh: the node's top surface (world y) on a grid, NaN where it has none:
   * texel (i, j) at world (x0 + i * cell, z0 + j * cell), row-major
   * (`cols` per row).
   * @param {number} x0
   * @param {number} z0
   * @param {number} cell
   * @param {number} cols
   * @param {number} rows
   * @returns {Float32Array}
   */
  sampleHeights(x0, z0, cell, cols, rows) {}

  /**
   *  Writes a Gaussian-splat node's cloud as a PLY file; false when the write fails.
   *
   * @param {string} path
   * @returns {boolean}
   */
  savePly(path) {}

}
