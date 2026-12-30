// ── Dictionaries ─────────────────────────────────────────────────────────────

/**
 * =============================================================================
 * bro Lighting, PBR Materials & Post-FX API Reference
 * =============================================================================
 *
 * Physical lights, PBR materials, post-processing stack, tonemapping, and environmental effects.
 * @typedef {Object} LightConfig
 * @property {string} [type]
 * @property {Array<number>} [color]
 * @property {number} [intensity]
 * @property {number} [range]
 * @property {number} [innerCone]
 * @property {number} [outerCone]
 * @property {boolean} [castShadow]
 */

/**
 * Image-based lighting from an HDR panorama, which also draws as the sky.
 * setEnvironment(null) clears it.
 * @typedef {Object} EnvironmentConfig
 * @property {string|{pixels: (Float32Array|Uint8Array|Uint8ClampedArray), width: number, height: number}|ImageData} [panorama]
 *   An equirectangular panorama (`hdr` is an alias): the path of an .hdr, or its pixels, 3 or 4 numbers
 *   a texel, the zenith's row first. Floats are linear light, as bright as you like. Bytes, an
 *   ImageData's among them, are a picture's, made linear by gamma 2.2. "" clears. On a load failure
 *   the previous environment stays.
 * @property {number} [intensity]  IBL strength multiplier.
 * @property {number} [rotation]  Y-axis rotation in radians, to line the panorama's sun up with a directional light.
 * @property {boolean} [background=true]  Whether the panorama also draws as the sky. false: it only
 *   lights and reflects (reflection probes still see it), and where nothing draws the canvas stays
 *   clear, so the canvas's CSS background shows: a studio backdrop under image-based lighting. An
 *   atmosphere or starfield still draws its sky. Kept until set again.
 */

/**
 * The tone curve the exposed HDR frame goes through (scene.setToneMap).
 * Exposure is scene.setExposure's, not the curve's.
 * @typedef {Object} ToneMapConfig
 * @property {string} [mode]  "aces" (default), "agx", "reinhard" or "linear". "aces" curves red, green
 *   and blue each alone: rich, but a bright coloured light turns hue as it clips (an orange sun goes
 *   yellow, a blue shade cyan). "agx" bleaches a bright colour toward white as film does, its hue kept,
 *   over a longer shoulder: a photograph's highlights, for scenes lit by a real sun.
 * @property {number} [gamma]  Display gamma (default 2.2; `whitePoint` is an alias).
 * @property {number} [whiteBalance]  The colour temperature (K, 1667-25000) of the light shown as white,
 *   as a camera's white balance: 5600 daylight, 7500 open shade, 10000 shade under a blue sky, 3200
 *   tungsten. A higher one warms the picture. 0, the default, leaves the frame as it is (D65).
 * @property {number} [nightVision]  0 (default) to 1: how far the picture's dim parts are seen as an eye
 *   sees by moonlight, by its rods: their colour lost to a blue grey, reds gone dark. What the exposure
 *   shows bright (a lamp, the moon, a window) keeps its colour, and what is bright in red sooner than the
 *   rest, so what a fire lights stays warm, and goes by a warm grey where the fire hardly reaches. Raise
 *   it as the light goes.
 */

/**
 * Exposure, in EV (scene.setExposure). Every call replaces the whole
 * exposure; a field left out is its default. The HDR frame is multiplied by
 *
 *     1 / (1.2 * 2^(EV - compensation))
 *
 * before the tone curve: EV is a camera's EV100, so scene units only need to
 * agree with each other. Two modes, one mechanism:
 *  - "fixed" (default): EV is the setting. Its default, -log2(1.2) (about
 *    -0.263), is a scale of exactly 1, for scenes lit in display units;
 *    compensation brightens (+1 is twice as bright) or darkens. Tests and
 *    stills want this: the frame does not depend on the frames before it.
 *  - "auto": EV is metered from the frame on the GPU (a 128-bin histogram of
 *    log2 luminance; L the log-average of the pixels between the lowPercent
 *    and highPercent shares, and EV the one that puts L at middle grey,
 *    log2(L / (1.2 * 0.18)), so a sunlit field lands where a camera would
 *    put it) and the applied EV
 *    follows it exponentially, at speedUp per second toward a brighter scene
 *    and speedDown toward a darker one: no overshoot, no oscillation. The
 *    tone pass reads the result on the GPU, so no frame waits on the meter;
 *    the first frame in auto takes the metered EV outright, and time is the
 *    scene's (headless advanceTime included). scene.cullStats() reports
 *    meteredEv, exposureEv and exposureScale a few frames late.
 *    `meter: 'incident'` meters the light instead of the frame: the sun
 *    through the air at the eye (the atmosphere's transmittance, the
 *    planet's shadow included) and the sky's light on a level surface, as
 *    a hand-held incident meter reads it, at the EV the reflected meter
 *    gives a grey card in that light, log2(E / (1.2 pi)). A dark scene
 *    stays dark and a bright one bright (a forest, a planet's ocean seen
 *    from orbit, a snowfield), where the reflected meter takes each to
 *    middle grey. Below a grey card's 3 cd/m^2 (about 52 lux) each stop
 *    less light is half a stop darker, as the eye's threshold goes as the
 *    square root of the light there (de Vries-Rose): dusk and night read
 *    dim instead of lifted to day. It is kept within 1 stop brighter and
 *    3 darker than the reflected reading, so shade and night are still
 *    seen, but brightened no further than puts the pixel at highPercent
 *    1.5 stops over middle grey (where the tone curve's shoulder begins):
 *    a frame half night or space, a terminator seen from orbit, reads low
 *    on the reflected meter, and its lit half is not taken past white.
 *    An eye above the air reads the sun through the air its ray crosses,
 *    none where it passes over it. With the atmosphere off the reflected
 *    meter stands. Volumes
 *    (scene.createVolume) dim the sun it reads by the share they pass from
 *    the eye toward it (over a cone of a few degrees) and the sky by the
 *    share they pass over its hemisphere, cosine-weighted as an incident
 *    meter's dome takes it, and add their own light from above the same
 *    way: under a deck it reads the deck's light, not the hidden sun, and a
 *    broken sky reads as its average rather than all cloud or none.
 *
 * Physical light values, for a scene lit in real units with auto exposure
 * (lux for directional lights, which are illuminance; candela-scale numbers
 * for point and spot lights, whose intensity is luminous intensity):
 *  - the sun above the air: 128,000 lux (the solar constant at ~94 lm/W);
 *    with the atmosphere on, give the sun light that and the air dims and
 *    reddens it (about 100,000 lux at the ground at noon, a few thousand at
 *    sunset). Without the atmosphere use the ground value directly.
 *  - an overcast day: 1,000 to 10,000 lux; an office: 300 to 500 lux; a
 *    living room: 50 to 150 lux; the full moon: 0.1 to 0.3 lux; a starlit
 *    night: 0.001 lux.
 *  - a 60 W incandescent bulb (800 lm): about 65 cd; a candle: 1 cd.
 *  - metered EVs to expect: a sunlit scene 13 to 15, an overcast one 11 to
 *    12, an interior 4 to 6, moonlight about -3. The meter is clamped to
 *    [minEv, maxEv].
 * @typedef {Object} ExposureConfig
 * @property {string} [mode]  "fixed" (default) or "auto".
 * @property {number} [ev]  Fixed: the exposure, EV100 (default -log2(1.2): a scale of 1).
 * @property {number} [compensation]  Stops added on top, both modes (default 0; +1 doubles the brightness).
 * @property {number} [speedUp]  Auto: adaptation rate per second toward a brighter scene (default 3).
 * @property {number} [speedDown]  Auto: adaptation rate per second toward a darker scene (default 1).
 * @property {number} [minEv]  Auto: the metered EV's lower clamp (default -6).
 * @property {number} [maxEv]  Auto: its upper clamp (default 20).
 * @property {number} [lowPercent]  Auto: the share of darkest pixels the meter ignores, 0..1 (default 0.1).
 * @property {number} [highPercent]  Auto: the share above which the brightest are ignored, 0..1 (default 0.9).
 * @property {string} [meter]  Auto: "reflected" (default, the frame's luminance) or "incident" (the sun's light at the eye).
 */

/**
 * @typedef {Object} AmbientConfig
 * @property {Array<number>} [color]  Linear RGB (default [0.03, 0.03, 0.03]; white when only an intensity is given).
 * @property {number} [intensity]  Times the color (default 1).
 * @property {boolean} [withSky]  Added to the atmosphere's light too, which replaces it otherwise (default false): what
 *   a night has beside the sun's light in the air (the stars, the air's own glow), the same from every side.
 */

/**
 * The receivers' shadow filter (scene.setShadowQuality). Per-light shadow
 * settings (bias, normal bias, shadowDistance) live on the LightNode.
 *
 * Shadows are cached virtual pages (scene/world/shadow_pages.h):
 * the sun's is a clipmap fixed in light space, its finest level about a
 * texel a screen pixel near the eye, each level twice the extent of the one
 * before; a surface the sun grazes (a low sun on the ground) reads a level
 * up to four times finer, a texel the width of a pixel as the sun sees it,
 * so a long shadow's edges are not texels stretched into stair steps.
 * Spots and points have their own maps on the same page pool, their
 * penumbra as wide as a light's `radius` makes it (searched for in its
 * coarsest mip, filtered at the mip it spans a couple of texels of). A page is
 * drawn when a view first needs it and kept until its light moves
 * or a caster over it changes, so a still scene draws no shadow casters.
 * A sun that turns is followed in steps of about 0.1 degree: the next
 * clipmap is drawn behind the shown one over the following frames and
 * shown when it is complete, every shadow moving by the step at once; while
 * the sun turns fast (a day run past in seconds) it is drawn coarser, so
 * that it is complete in about ten frames, and sharpens once the sun rests.
 * A lit surface eases between what one page and the next (or one step and
 * the next) give it over about 0.14 s of scene time, so neither shows as a
 * pop; renders with scene time held are each as they are, uneased.
 * What moves (skinned or moving nodes) is in no page of the sun's: it is
 * drawn every frame into three cascades snapped in whole texels about the
 * eye (some 32 m, 130 m and 500 m across), multiplied into the cached
 * shadow, so a moving shadow is whole wherever it goes in them; swaying
 * plants are drawn every frame into a fourth, about the eye, which the
 * finest levels read (farther off they hold still in the cached pages,
 * where a texel hides their sway). A spot or point light's pages that a
 * moving caster touches are redrawn each frame it moves. The sun's shadow
 * is as soft as its disc (setAtmosphere's `sunAngularRadius`) makes it: the
 * casters over a point are searched for a few levels coarser, and its
 * penumbra filtered with a disc as wide in metres as their height over it
 * gives, at the level where that disc is a few texels, two levels blended,
 * so a shadow sharpens toward its caster's foot and widens away from it
 * without steps (a radius of 0 gives the PCF filter alone). What moves is as
 * soft: its casters are searched for in the coarsest cascade holding the
 * point and its disc taken in the finest it spans a few texels of, so a
 * shadow keeps its edge when its caster stops. There is nothing to
 * size: resolution follows the screen. A custom vertex hook that moves
 * geometry past a node's bounds needs its `cullMargin` set, or the pages
 * its shadow falls in are not found. The margin widens only where shadows
 * are looked for: the sun's depth range follows the casters' bounds without
 * their margins, so a margin of "anywhere" costs no shadow its precision,
 * and geometry a hook carries past the range toward the sun still casts.
 * @typedef {Object} ShadowQualityConfig
 * @property {number} [pcfTaps] -  PCF filter grid side: 1 (single sample), 3 or 5 (default 3); any other value throws a RangeError.
 * @property {number} [contactShadows] -  How far, in pixels, the sun's contact shadows march toward it over the depth (default 16; 0 turns them off), and always far enough to rise past the shadow lookups' normal offset (`shadowNormalBias`). They darken the sun's light where a caster meets what it stands on, finer than the shadow maps' texels and bias: a foot on the ground, a kerb's edge, debris at rest. They come from the depth, so a node hidden from the shadow maps (`castsShadow` false) still casts them, and a surface never shades itself; leaves take none. What is a pixel or two wide, such as a blade of grass, takes a share of the sun and not all of it.
 */

/**
 * Every setFog call replaces the whole fog state; setFog({}) (or setFog(null)) turns it off.
 * With density > 0 the fog is exponential-squared, 1 - exp(-(density*d)^2)
 * for d the camera distance past `start`; otherwise a linear start..end ramp
 * when end > 0.
 * @typedef {Object} FogConfig
 * @property {boolean} [enabled]  false turns fog off, whatever else is given.
 * @property {string} [mode]  "linear" ignores density; "none" (or "off") turns fog off. Any other value, or none, picks by density as above.
 * @property {Array<number>|string} [color]  [r, g, b], or a CSS colour string as createMesh takes.
 * @property {number} [density]  Exponential mode density per world unit.
 * @property {number} [start]  Distance where fog begins (both modes). `startDistance` is an alias.
 * @property {number} [end]  Linear mode: distance of full fog.
 * @property {number} [heightFalloff]  Exponential mode: density thins by exp(-heightFalloff * (y - height)) with world height y.
 * @property {number} [height]  World y of the fog layer's base, where the density is `density` (default 0).
 */

/**
 * The atmosphere (scene.setAtmosphere): one model of the air from the ground
 * to orbit (Hillaire 2020), a shell of Rayleigh and Mie scattering and an
 * ozone layer over a spherical planet. Every call replaces the whole
 * atmosphere; omitted fields keep Earth's values; null or {enabled: false}
 * turns it off. While it is on it is the sky (the sun's disc and limb
 * included), the haze between the eye and every surface (aerial
 * perspective, from a camera-aligned 32^3 volume), the sun's light at every
 * surface (the sun light dimmed and reddened by the air it crosses, and
 * nothing once the sun is below a point's horizon), and the sky's light on
 * surfaces (directional: l <= 2 spherical harmonics of the sky and the lit
 * ground below, by sun angle and altitude), which replaces the flat ambient.
 * The eye can be anywhere: on the ground, in the air, above the shell.
 *
 * The sun is the brightest directional light: its direction and its colour
 * times intensity (the illuminance above the air, lux in physical units:
 * 128,000 for Earth's sun, ExposureConfig) are tracked unless pinned here.
 * Pair it with auto exposure (scene.setExposure({ mode: 'auto' })).
 *
 * The air's haze. Earth's default Mie (Hillaire's and Bruneton's reference
 * air) is near-pristine: an aerosol optical depth of 0.005 and over 200 km
 * of visibility, so ground tens of kilometres off is barely hazed. Most of a
 * real day's haze is the boundary layer's aerosol; `turbidity` scales it.
 * Visibility V (metres) wants Mie extinction 3.912 / V less the Rayleigh's
 * 13.6e-6 at sea level; the Mie extinction is 4.44e-6 per unit of turbidity:
 *   turbidity  1  pristine, 200+ km      turbidity 19  a fine day, 40 km (AOD 0.1)
 *   turbidity 10  clear, 65 km (AOD 0.05) turbidity 40  hazy, 20 km (AOD 0.2)
 * @typedef {Object} AtmosphereConfig
 * @property {boolean} [enabled]  false turns it off (default true).
 * @property {Array<number>} [rayleigh]  Rayleigh scattering per metre at the surface, [r, g, b] (default [5.802e-6, 13.558e-6, 33.1e-6]).
 * @property {number} [rayleighScaleHeight]  Metres (default 8000).
 * @property {number|Array<number>} [mie]  Mie scattering per metre (default 3.996e-6), or [that, g].
 * @property {number|Array<number>} [mieG]  Mie anisotropy in (-1, 1) (default 0.8), one value or [r, g, b]: Mars's dust forward-scatters the blue more than the red (g larger in b), which rings a low sun in blue.
 * @property {number|Array<number>} [mieScattering]  Mie scattering per metre as one value (as `mie`) or [r, g, b]: a coloured haze, such as a dusty air's.
 * @property {number|Array<number>} [mieAbsorption]  Per metre, one value or [r, g, b] (default 0.444e-6). Dust that absorbs the blue (more absorption in b than r) reddens the sky and the light through it.
 * @property {number} [mieScaleHeight]  Metres (default 1200).
 * @property {number} [turbidity]  Haze: multiplies the Mie coefficients (default 1).
 * @property {Array<number>} [ozone]  Ozone absorption per metre at its peak, [r, g, b] (default [0.650e-6, 1.881e-6, 0.085e-6]).
 * @property {number} [ozoneAltitude]  The ozone peak's altitude, metres (default 25000).
 * @property {number} [ozoneWidth]  Its half-width, metres (default 15000).
 * @property {Array<number>} [groundAlbedo]  The planet's surface, Lambertian [r, g, b] (default [0.3, 0.3, 0.3]): it lights the air and the lower half of every surface's sky light, and is what a smooth surface mirrors under the horizon.
 * @property {boolean} [groundWater]  That surface is water (default false), `groundAlbedo` its own colour (a sea's: [0.02, 0.06, 0.07]): it mirrors the sky too, all of it at the horizon. For a sea: the waves of a mesh there mirror each other as water, not as land (dark lines along their crests), and past the mesh's end the sea goes on.
 * @property {number} [planetRadius]  Metres (default 6360000).
 * @property {number} [thickness]  The air's depth above the surface, metres (default 100000).
 * @property {number} [seaLevel]  The world y that sits on the planet's surface, which is placed under the eye (default 0).
 * @property {Array<number>} [planetCenter]  Instead, the planet's centre in world space [x, y, z], for a world drawn as the whole planet (up away from the centre, not +Y): the eye is wherever it is about it (lifted to the surface if under it), and seaLevel is unused. A camera-relative world passes the centre less the camera every frame.
 * @property {Array<number>} [sunDirection]  Pins the direction towards the sun, [x, y, z] (`sunPosition` is an alias).
 * @property {Array<number>} [sunColor]  With sunIntensity, pins the sun's illuminance above the air (sunColor * sunIntensity).
 * @property {number} [sunIntensity]
 * @property {number} [sunAngularRadius]  Radians (default 0.004675, the real sun's): its disc, and its shadows' penumbra (twice this a metre of a caster's height over the ground).
 * @property {number} [overcast]  How far cloud closes the sky, 0 (default) to 1: the sky, its light on everything, what mirrors it and the haze go from the clear sky's to an even grey deck's, brightest overhead, and the disc is lost behind it. It costs nothing to change every frame (no table is made again). The sun's own light on things is dimmed at the light (`intensity`, or setLightCover where a map of clouds shades the land).
 * @property {number} [cloudCover]  The share of the sky under broken cloud that the sun lights, 0 (default) to 1: the sky's light on everything is whiter for it, and more with the sun high, as a fair day's shade is. Only that light: the sky is drawn clear, and the clouds in it are the app's to draw (createVolume). It gives way to `overcast`, and costs nothing to change every frame.
 * @property {Array<number>} [discLitFrom]  [x, y, z] towards the light the disc is lit by: the disc drawn as a sphere so lit, for a moon in the sun's place (the light the Moon at night, `discLitFrom` the real sun's direction: its phase and the crescent's tilt follow), its unlit side faint with earthshine, a full disc as bright in total as the sun's. Omitted, the disc shines itself, limb-darkened.
 */

/**
 * The starfield (scene.setStarfield): procedural stars added over the sky,
 * the atmosphere's included, at a fixed radiance, so under auto exposure
 * they show as the sky darkens (scale starSize with the sun's depth below
 * the horizon to hide them by day). setStarfield() is the default field;
 * setStarfield(null) or {enabled: false} turns it off; every call replaces
 * the whole field.
 * @typedef {Object} StarfieldConfig
 * @property {boolean} [enabled]  false turns it off (default true).
 * @property {number} [starCount]  Relative density: 1000 is the default field, about 0..2000.
 * @property {number} [starSize]  Brightness multiplier (default 1); star sprites have a fixed size.
 * @property {number} [rotation]  Radians the celestial sphere is turned about +Y (default 0): the sky's turn through the night.
 */

/**
 * The miniature look: outside a horizontal band of the frame a blurred copy
 * is mixed in (over a 0.1 feather). On when given options; off with none, or `enabled: false`.
 * @typedef {Object} TiltShiftConfig
 * @property {boolean} [enabled]  false turns it off (default true).
 * @property {number} [blur]  Blur strength (default 1).
 * @property {number} [focus]  Band centre, 0 = bottom of the frame, 1 = top (default 0.5).
 * @property {number} [range]  Band half-height in the same units (default 0.2).
 */

/**
 * Glow around HDR highlights, added before tonemapping. On when given options; off with none, or `enabled: false`.
 * @typedef {Object} BloomConfig
 * @property {boolean} [enabled]  false turns it off (default true).
 * @property {number} [threshold]  Luminance where the glow starts (default 1), with a soft knee one threshold wide: full strength at twice it.
 * @property {number} [intensity]  How much of the glow is added (default 1).
 * @property {number} [radius]  The blur's reach (default 1).
 */

/**
 * On when given options; off with none, or `enabled: false`.
 * @typedef {Object} SSAOConfig
 * @property {boolean} [enabled]  false turns it off (default true).
 * @property {number} [radius]
 * @property {number} [bias]
 * @property {number} [intensity]
 */

/**
 * The bounce light (scene.setBounce): the light the surfaces send onto each
 * other, on by default. Each frame, what the surfaces on screen are is
 * gathered into voxels about the camera: four nested levels of 64 voxels a
 * side, each level's voxels twice the size of the last level's. A voxel
 * keeps how solid it is, its normal, diffuse albedo and sky visibility, how
 * much of the sun reaches it, and its own light (its emission and what
 * lights other than the sun give it), each a running mean of what it has
 * been seen to be. Every frame each voxel is lit again by the sun and sky
 * as they are then and by the bounce light reaching it, so when the light
 * changes (dusk, night) every voxel changes with it, out of view too, and
 * each bounce keeps only the albedo's share of the light. Probes, one every
 * 4 voxels, trace the same rays through the voxels on every update and keep
 * the light reaching them as L1 spherical harmonics, an eighth of the
 * probes per frame, or all of them for a few frames when the sun and sky
 * change by more than twice. Every lit surface reads the probes about it as
 * the light from its surroundings, in place of a guess from the sun and the
 * occluders above it. A sunlit red wall reddens the shaded floor in front
 * of it, and a lit street lifts the shaded faces across it. A still view
 * holds still; an enclosed lit room takes a second or two to settle its
 * bounces after it first comes into view. Only what the camera has seen is
 * gathered, and it is kept until its voxel leaves the window. A test that
 * compares frames pixel for pixel turns the bounce off, because the frames
 * change while the light gathers. Costs about 0.13 ms of GPU time a frame at
 * 1080p, plus about 0.1 ms in the deferred light for the records it stores,
 * and 64 MB for the voxels.
 * @typedef {Object} BounceConfig
 * @property {number} [intensity=1]  Multiplies the bounced light; 0 turns it off.
 * @property {number} [voxel=0.5]  The finest level's voxel size, world units.
 *   Each level reaches 32 of its voxels out from the camera: 16, 32, 64 and
 *   128 m at the default. Changing it starts the gathering again.
 * @property {SceneNode|null} [frame=null]  Optional anchor `SceneNode` (e.g. a moving
 *   or rotating 6-DOF vessel root). When set, the bounce voxel grid translates and rotates
 *   with that node's orthonormal world frame so interior GI stays locked to the ship
 *   without smearing or voxel popping. Pass `null` to return to world-aligned GI.
 */

/**
 * Screen-space reflections: the view ray reflected about each surface's
 * shading normal is marched over the depth and the colour it meets is
 * mixed over the surface. While temporal antialiasing gathers renders, a
 * rough surface sends four rays a render within its roughness's lobe (each
 * render others), which gather to its blurred reflection; without it, the
 * mirror ray alone.
 * @typedef {Object} SSRConfig
 * @property {boolean} [enabled]      false (or no options at all) turns SSR off.
 * @property {number} [maxDistance]   Longest reflected ray, world units (default 30).
 * @property {number} [steps]         Linear march steps over maxDistance, 4..256 (default 48; `stepCount` is accepted too).
 * @property {number} [thickness]     How far behind a surface a ray still counts as hitting it, view units (default 0.3).
 * @property {number} [intensity]     Reflection weight, times each surface's reflectance at the angle it is seen at (Schlick's Fresnel, fading out from roughness 0.4 to none at 0.6, whose blurred reflection the environment's light gives); 0 is SSR off (default 1).
 * @property {number} [edgeFade]      Fade toward the screen border, fraction of the viewport 0..0.5 (default 0.1).
 */

/**
 * On when given options; off with none, or `enabled: false`.
 * @typedef {Object} DepthOfFieldConfig
 * @property {boolean} [enabled]  false turns it off (default true).
 * @property {number} [focusDistance]
 * @property {number} [focalLength]  The depth range around focusDistance that stays sharp (default 5).
 * @property {number} [maxBlur]  How blurred what is far out of focus is: its disc's radius is 6 pixels for each 1 (default 1).
 */

/**
 *  Options of `SceneGraph.setColorLUT`.
 * @typedef {Object} ColorLUTConfig
 * @property {string} [path=""] -  Path of the LUT strip image (N*N by N pixels); empty clears the LUT.
 * @property {number} [size=0] -  Cube size N; 0 infers it from the strip's aspect ratio.
 * @property {number} [amount=1] -  Blend between the ungraded (0) and fully graded (1) image.
 */

/**
 * @typedef {Object} FXAAConfig
 * @property {boolean} [enabled]
 */
