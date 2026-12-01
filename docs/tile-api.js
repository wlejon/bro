// =============================================================================
// bro TileWorld API Reference, scene.createTileWorld
// =============================================================================
//
// A TileWorld renders a `bro::tile` grid as chunked, flat-topped tile geometry
// inside the 3D scene. It is the scene-side bridge over the pure tile core:
// authoring/query happen on a square or hex grid of cells, each carrying a tile
// id per named layer, a signed elevation level, and a 32-bit flag mask; the
// world meshes that grid into chunk MeshNodes parented under one root node.
//
// Because tiles are real 3D geometry, "2D top-down", "isometric", and "3D" are
// just camera choices (see scene.setCamera, orthographic + tilt gives iso) over
// the same data. Flat maps are simply elevation-0 fields.
//
// Each solid cell (non-empty tile on the ground layer, index 0) emits a flat top
// quad at its elevation height, plus vertical CLIFF quads on any edge where the
// neighbour sits lower, or is empty / off the map, dropping to `baseLevel`.
// Top-face corners are darkened by an ambient-occlusion term from taller
// neighbours, so steps and valleys read with contact shading.
//
// Surface appearance is one of two modes:
//   • Palette, `palette` gives an RGBA per ground-tile id (flat colour).
//   • Atlas, `atlas` (a tileset image) maps each ground-tile id to an
//                 atlas cell on the top faces, with a `cliffCell` on the sides.
//                 The AO term rides in per-vertex shading, so steps still read.
// (Autotiling, multi-layer compositing, animation, object layers and ray→cell
// picking build on this foundation.)

class SceneGraph {
  /**
   * Create a TileWorld and add its root node to the scene.
   *
   * @example
   *   const palette = new Float32Array([
   *     0,0,0,1,            // 0 = empty (unused)
   *     0.42,0.70,0.27,1,   // 1 = grass
   *     0.55,0.38,0.20,1,   // 2 = dirt
   *     0.56,0.56,0.62,1,   // 3 = stone
   *   ]);
   *   const world = scene.createTileWorld({
   *     width: 32, height: 32,
   *     cellSize: 1.0, heightStep: 0.5, chunkSize: 16,
   *     palette,
   *   });
   *   world.fillTile(0, 0, 31, 31, 1);          // grass everywhere
   *   world.fillTile(4, 4, 11, 11, 2);          // a dirt patch
   *   world.fillElevation(4, 4, 11, 11, 3);     // raised 3 levels
   *   world.rebuild();                          // remesh dirty chunks
   *
   * @example
   *   // Tileset-atlas texturing: a 4-wide atlas; tile id N samples cell N.
   *   const world = scene.createTileWorld({
   *     width: 32, height: 32, heightStep: 0.5,
   *     atlas: 'tiles.png',          // app-relative image path
   *     atlasColumns: 4, atlasRows: 4,
   *     cliffCell: 2,                // dirt-side cell for all cliffs
   *     atlasInset: 0.5,             // half-texel inset, fights cell bleeding
   *   });
   *
   * @param {Object} opts
   * @param {number} [opts.width=16]  - grid size in cells (X)
   * @param {number} [opts.height=16] - grid size in cells (Z)
   * @param {string} [opts.topology="square"] - "square" or "hex". Hex cells are
   *        pointy-top regular hexagons (flat left/right sides, points top/bottom).
   * @param {string[]} [opts.layers=["ground"]] - named tile layers; layer 0 is
   *                                               the ground/solidity layer
   * @param {number} [opts.cellSize=1.0]   - world units per cell along X/Z
   *                                         (zero, negative or NaN is 1.0).
   *        In hex mode this is the hexagon's edge length (== its circumradius).
   * @param {number} [opts.heightStep=0.5] - world units per elevation level (Y)
   * @param {number} [opts.chunkSize=16]   - cells per chunk edge (remesh granularity)
   * @param {number} [opts.baseLevel=0]    - elevation the map-edge / hole skirt drops to
   * @param {number} [opts.aoStrength=0.45]- corner ambient occlusion, 0..1
   * @param {number[]} [opts.origin=[0,0,0]] - world position of the grid origin
   * @param {Float32Array|number[]} [opts.palette] - RGBA per ground-tile id
   *        (4 floats each); index 0 is empty. Absent → flat grey. Ignored when
   *        an atlas is set. Colours pass through the PBR lighting + ACES
   *        tonemap, so fully saturated values (e.g. pure 1,0,0) wash out
   *        under a strong directional light: author palettes a step darker /
   *        desaturated from the colour you want on screen.
   *
   * Tileset atlas (optional: replaces palette colour with a texture):
   * @param {string} [opts.atlas] - app-relative path to a tileset image. The
   *        atlas is a regular grid of cells (see atlasColumns/atlasRows).
   *        A path that does not exist or fails to decode is ignored SILENTLY,
   * no throw, no warning; the world just renders untextured. Check
   *        the atlas path first if tiles come out flat grey.
   * @param {Uint8Array|Uint8ClampedArray} [opts.atlasPixels] - raw RGBA8 alternative to `atlas`
   *        (any byte view, e.g. `getImageData().data`);
   *        requires `atlasWidth` + `atlasHeight`.
   * @param {number} [opts.atlasWidth] - atlas pixel width (with atlasPixels)
   * @param {number} [opts.atlasHeight] - atlas pixel height (with atlasPixels)
   * @param {number} [opts.atlasColumns=1] - atlas cells per row
   * @param {number} [opts.atlasRows=1] - atlas cell rows
   * @param {number[]} [opts.tileAtlas] - ground tile id → atlas cell index.
   *        Absent → cell index equals the tile id (id 1 draws cell 1).
   * @param {number} [opts.cliffCell=-1] - atlas cell for vertical cliff faces;
   *        -1 reuses each column's top cell.
   * @param {number} [opts.atlasInset=0] - UV inset per cell edge in texels, to
   *        fight bilinear/mip bleeding between neighbouring cells.
   *
   * Autotiling (optional; requires an atlas). Each rule turns a field of one
   * tile id into bordered/edge art: a cell's TOP-face atlas cell is chosen from
   * a neighbour bitmask via the `cells` variant table instead of the flat per-id
   * cell. Cliff faces are unaffected. Edits restyle the 3x3 neighbourhood, so
   * borders update as you paint.
   * @param {Object[]} [opts.autotiles] - array of rules:
   * @param {number}   opts.autotiles[].id   - ground tile id the rule applies to
   * @param {string}   opts.autotiles[].mode - "edge" (4-bit edge mask → 16
   *        variants, E,N,W,S = bits 0..3), "blob47" (8-neighbour blob → 47
   *        variants), or "wang" (4-bit corner mask → 16, NE,SE,SW,NW = bits 0..3).
   *        Any other string: including a typo, silently becomes "blob47",
   *        so a misspelled mode misrenders instead of erroring.
   * @param {number}   [opts.autotiles[].layer=0] - layer the rule + family run
   *        on (use the overlay layer index for autotiled decals)
   * @param {string}   [opts.autotiles[].family="id"] - which neighbours "join":
   *        "id" (same tile id) or "nonEmpty" (any non-empty cell on that layer)
   * @param {number[]} opts.autotiles[].cells - variant index → atlas cell index
   *        (length 16 for edge/wang, 47 for blob47)
   *
   * blob47 variant ordering (for authoring the 47-entry `cells` table): the
   * 8-neighbour mask is E=1, NE=2, N=4, NW=8, W=16, SW=32, S=64, SE=128; a
   * corner bit only counts when BOTH adjacent edge bits are set (NE needs
   * N+E, etc.), which normalizes the 256 raw masks to 47 distinct ones; the
   * variant index is the rank of the normalized mask in ascending numeric
   * order (variant 0 = mask 0 = isolated, variant 46 = mask 255 = fully
   * surrounded). Atlas orientation: a tile's top edge in the atlas image
   * faces grid north (-y).
   *
   * Multi-layer overlays (optional; require an atlas). Name more than one layer
   * (`layers`) and tiles placed on layers >= 1 render as atlas-textured DECAL
   * quads floating just above each cell's ground top face, drawn bottom-up by
   * layer index: roads, crops, decals over the base tile. `overlays` styles
   * them, aligned to `layers` (index 0 = ground, ignored):
   * @param {Object[]} [opts.overlays] - per-layer style array
   * @param {number}   [opts.overlays[].opacity=1] - <1 makes the whole layer
   *        translucent (engine "over" blend)
   * @param {number}   [opts.overlays[].alphaCutoff=0] - >0 cuts decal shapes
   *        from the atlas alpha channel
   *
   * Animated tiles (optional; require an atlas). A tile id cycles through a
   * sequence of atlas cells over time: flowing water, swaying crops, torch
   * flicker. Drive it from your frame loop with world.advance(dtMs); only
   * chunks holding animated tiles remesh, and only when the frame changes.
   * NOTE: animations are keyed by tile id across ALL layers, the same id on
   * the ground layer and an overlay layer animates in both places. Use
   * globally unique ids for tiles that animate.
   * @param {Object[]} [opts.animations] - array of animations:
   * @param {number}   opts.animations[].id     - tile id to animate
   * @param {number}   [opts.animations[].fps=4] - frames per second
   * @param {number[]} opts.animations[].frames - atlas cell per frame
   * @returns {TileWorld}
   * @throws {RangeError} width/height < 1 or > 65536, width*height over
   *         16,777,216 cells, or chunkSize < 1. The grid is allocated eagerly,
   *         so these are rejected before the allocation rather than wedging.
   *         configure() validates identically.
   */
  createTileWorld(opts) {}
}

class TileWorld {
  // --- Authoring (marks affected chunks dirty; call rebuild() to remesh) -----

  /** Set the tile id at (x, y) on `layer` (default 0). 0 = empty. */
  setTile(x, y, id, layer) {}

  /** Set the signed elevation level at (x, y). */
  setElevation(x, y, level) {}

  /** Set or clear flag bits at (x, y). `bit` is a bitmask; geometry unaffected. */
  setFlag(x, y, bit, on) {}

  /** Fill an inclusive rectangle of tiles on `layer` (default 0). */
  fillTile(x0, y0, x1, y1, id, layer) {}

  /** Fill the w x h rectangle at (x, y) on `layer`; clipped to the grid. */
  fillRect(layer, x, y, w, h, id) {}

  /** Set every tile on `layer` to 0 (empty). */
  clearLayer(layer) {}

  /** Fill an inclusive rectangle of elevation levels. */
  fillElevation(x0, y0, x1, y1, level) {}

  /**
   * Set a per-cell RGB(A) tint (0..1), multiplied into the cell's ground and
   * overlay colour. Default white = no tint. Alpha is stored but only bites
   * with a layer's alphaCutoff; for translucency use an overlay layer opacity.
   * Values are stored quantized to 8 bits per channel and clamped to 0..1.
   * Don't rely on float-exact round-trips or >1 "overbright" tints.
   */
  setTint(x, y, r, g, b, a = 1) {}

  /** Fill an inclusive rectangle with a per-cell tint. */
  fillTint(x0, y0, x1, y1, r, g, b, a = 1) {}

  /**
   * The stored tint of cell (x, y) as { r, g, b, a } in 0..1 (the 8-bit-
   * quantized values setTint stored). White {1,1,1,1} for untinted or
   * out-of-bounds cells. Lets tint compositors diff against actual state
   * instead of shadowing it in JS.
   */
  getTint(x, y) {}

  /**
   * Set a per-cell shade (0..1): a scalar multiplied into the LIT colour of
   * everything the world draws on that cell — the ground top, its cliff
   * faces, overlay decals and every placed object — after lighting, ambient
   * and scene fog, so 0 is black whatever the lights do. A tint cannot do
   * that: it darkens the albedo and leaves specular and ambient on the
   * surface. Default 1 = no change.
   *
   * The lookup is by the fragment's world XZ on this grid, nudged a little
   * behind the surface along its normal, so a cliff or a wall standing on a
   * cell edge shows the cell behind each of its faces. An object straddling
   * an edge therefore takes one shade per face, never a per-pixel coin toss.
   *
   * Shade is stored at 8 bits per cell and uploaded as one texture the nodes
   * sample; changing it never remeshes a chunk, so it is the channel for
   * anything that changes every tick (fog of war, a light front, a burn).
   * Values are clamped to 0..1; out-of-bounds cells are ignored.
   */
  setShade(x, y, v) {}

  /** Fill an inclusive rectangle of cells with one shade. */
  fillShade(x0, y0, x1, y1, v) {}

  /**
   * Replace the whole shade map in one call: a Float32Array of 0..1, a
   * Uint8Array of 0..255, or a plain Array of numbers, width*height long and
   * row-major (index = y * width + x). Shorter input fills the cells it
   * covers and leaves the rest. Only the rows that changed are re-uploaded.
   */
  setShadeMap(values) {}

  /** The stored (8-bit-quantized) shade of cell (x, y); 1 for out-of-bounds. */
  getShade(x, y) {}

  // --- Query -----------------------------------------------------------------

  /** Tile id at (x, y) on `layer` (default 0). 0 if empty / out of bounds. */
  getTile(x, y, layer) {}

  /** Elevation level at (x, y). 0 if out of bounds. */
  getElevation(x, y) {}

  /**
   * Whether ALL bits of `bit` are set in the flags at (x, y). Note this is
   * stricter than the blockMask used by isWalkable/findPath/distanceField,
   * which blocks on ANY shared bit.
   */
  hasFlag(x, y, bit) {}

  /**
   * Map a world XZ position to a grid cell (flat top-down projection; ignores
   * elevation). Returns { x, y } or null if outside the grid.
   */
  worldToCell(worldX, worldZ) {}

  /**
   * The cell under a world XZ point, as worldToCell, plus what is there:
   * { tileX, tileY, layer, tileId, worldPosition: [x, groundY, z] } where
   * tileId is the ground (layer 0) tile, `layer` is always 0 and groundY is
   * sampleHeight at the point. null outside the grid.
   */
  pickTile(worldX, worldZ) {}

  /**
   * World-space XZ center of cell (x, y), topology-aware (square cell center
   * or hex pointy-top pixel center). Returns { x, z }. Useful for camera
   * framing, minimaps, and object anchoring without reimplementing the hex
   * pixel-center formula in JS.
   */
  cellCenterWorldXZ(x, y) {}

  /**
   * Axis-aligned XZ bounding box of the whole grid in world space, topology-
   * aware (a hex grid's extent isn't a clean width*cellSize box. This sweeps
   * the actual border-cell corners). Returns { minX, minZ, maxX, maxZ }.
   */
  worldBounds() {}

  // --- Picking / collision / navigation -------------------------------------

  /**
   * Cast a world-space ray against the tile surface: the per-cell top faces
   * AND the cliff sides between them: front-to-back with elevation occlusion
   * (a near plateau hides the ground behind it). Analytic grid traversal; no
   * BVH, so it works the instant the grid is authored, before any mesh build.
   *
   * TILES ONLY — objects placed with addObject() are NOT tested. A ray aimed at
   * a prop or a building passes straight through it and returns the ground
   * behind, which under an isometric camera is a miss of √2 metres of ground
   * per metre of object height (a 16 m block mis-picks by nearly six 4 m cells).
   * To pick the objects, use scene.raycast(), whose result carries the node and
   * an `instance` index; keep this call for "which cell is under the cursor" on
   * bare terrain.
   *
   * Pair it with scene.unprojectLocal(screenX, screenY) for click picking:
   *
   *     const r = scene.unprojectLocal(mouseX, mouseY);   // { origin, dir }
   *     const hit = world.raycastCell(r.origin, r.dir);
   *     if (hit) paintAt(hit.x, hit.y);
   *
   * @param {number[]} origin   [x, y, z] world-space ray origin
   * @param {number[]} dir      [x, y, z] ray direction (need not be normalized)
   * @param {number} [maxDist]  max world distance to search (default 1e6)
   * @returns {{cell:number[], x:number, y:number, point:number[],
   *            distance:number, side:boolean} | null}
   *          `cell`/`x`/`y` is the hit cell, `point` the world hit position,
   *          `side` true when a cliff face was struck (not a flat top). null on
   *          a miss.
   *
   * Hex worlds use a marching+bisection approximation instead of square's exact
   * analytic DDA (hex neighbour steps aren't axis-aligned, so there's no clean
   * equivalent): precision is bounded but more than sufficient for interactive
   * picking.
   */
  raycastCell(origin, dir, maxDist) {}

  /**
   * World Y of the top surface of the cell under a world XZ position, the
   * ground height an agent stands at. Returns a number, or null when that XZ is
   * off the grid or over an empty (hole) cell.
   */
  sampleHeight(worldX, worldZ) {}

  /**
   * Whether cell (x, y) is walkable: it carries ground (non-empty tile on layer
   * 0) and none of `blockMask`'s flag bits are set on it, ANY shared bit
   * blocks, so a multi-bit mask means "blocked by any of these" (identical to
   * findPath/distanceField's blockMask). blockMask 0 (default) => every solid
   * cell is walkable. This is the predicate the nav-grid export uses per cell.
   */
  isWalkable(x, y, blockMask) {}

  /**
   * Build a fresh bro.ai.game nav grid sized to this world (bounds = the grid's
   * world extent, `cellSize: 1.0` in grid cell coordinates so cells map 1:1) with every
   * non-walkable cell stamped as a blocked obstacle. Returns the AINavGrid, so
   * steering agents and findPath() route over the tiles immediately:
   *
   *     const nav = world.toNavGrid({ blockMask: WATER });
   *     const path = nav.findPath(ax, az, bx, bz);   // routes around water
   *
   * @param {Object} [opts]
   * @param {number} [opts.blockMask=0]  flag bits that mark a cell impassable
   * @param {number} [opts.padding=0]    extra clearance around blocked cells
   * @returns {AINavGrid}
   */
  toNavGrid(opts) {}

  /**
   * Stamp this world's non-walkable cells into an EXISTING bro.ai.game nav grid
   * (additive: leaves its other obstacles intact). Returns the number of cells
   * blocked. Use when the nav grid spans more than just the tiles.
   * @param {AINavGrid} navGrid
   * @param {Object} [opts] { blockMask=0, padding=0 }
   */
  syncNavGrid(navGrid, opts) {}

  // --- Grid search / regions / coordinate math ------------------------------
  // Deterministic integer queries over the cell grid (the bro::tile pathfind /
  // region / coord layers). Distinct from toNavGrid(): that feeds continuous-
  // space steering agents; these are the turn-based / game-logic primitives,
  // movement ranges, creep pathing, blast propagation, zoning. Passability is
  // everywhere the isWalkable() predicate: non-empty ground tile and none of
  // `blockMask`'s flag bits set. Options common to the search calls:
  //   blockMask, flag bits that make a cell impassable (default 0)
  //   costs, per-ground-tile-id step cost array (entering a cell costs
  //               costs[tileId], clamped >= 1; missing ids cost 1). Terrain
  //               movement costs for findPath.
  //   conn, "edge" (default; 4-way on square) or "vertex" (8-way with
  //               diagonals). Hex is always 6-way and ignores conn.

  /**
   * A* shortest path from (x0,y0) to (x1,y1), endpoints inclusive. Returns an
   * array of {x, y} cells, or [] when no path exists / the goal is impassable,
   * with `.reachable` (boolean) and `.totalCost` (number) attached to the
   * returned array. The start may be impassable (you can path OUT of a blocked cell).
   *
   *     const path = world.findPath(ux, uy, tx, ty,
   *         { blockMask: WATER, costs: [0, 1, 2, 4] });  // forest 2, hills 4
   */
  findPath(x0, y0, x1, y1, opts) {}

  /**
   * Multi-source distance field. `sources` is one {x,y} (or [x,y]) or an
   * array of them. Returns a field of length width*height (row-major:
   * index = y*width + x) holding the distance to the nearest source, or
   * -1 for unreachable/impassable cells. Without `costs` it's a uniform-step
   * BFS returning an Int32Array; with `costs` (per-tile-id step cost, as in
   * findPath) it's a weighted Dijkstra returning a Float32Array.
   * Sources need not be passable themselves: a source on a blocked cell
   * seeds distance 0 and spreads through its passable neighbours (matches
   * findPath's "you can path OUT of a blocked cell").
   * Movement ranges (field[i] <= moveRange), tower-defense creep flow (walk
   * downhill), influence maps.
   * Returns null (not an empty field) when the world has no grid or
   * `sources` is omitted: null-check before indexing.
   */
  distanceField(sources, opts) {}

  /**
   * All cells connected to seed (x, y) through cells matching the rule, BFS
   * order. Default rule: same tile id as the seed on `layer`. Options:
   * { layer=0, id (match this tile id instead), flag (match cells with ALL
   * these flag bits), conn }. Returns [{x,y}, ...]; [] if the seed doesn't match.
   */
  floodFill(x, y, opts) {}

  /**
   * Every maximal connected component of matching cells, scan order. Default
   * rule: any non-empty cell on `layer`; { id } or { flag } narrow it as in
   * floodFill. Returns [ [{x,y},...], ... ], "how many separate districts".
   */
  components(opts) {}

  /**
   * Edge-connected regions of non-empty tiles on `layer`, scan order:
   * [{ regionId, area, tiles: [[x, y], ...] }]. components({ layer }) with
   * edge connectivity, shaped for region bookkeeping.
   */
  computeRegions(layer) {}

  /**
   * Topology grid distance between two cells: Manhattan (edge) / Chebyshev
   * (vertex) on square, cube metric on hex. `conn` is an optional "vertex".
   * Returns -1 when fewer than four coordinates are passed, or the world has
   * no grid; a real distance is never negative.
   */
  cellDistance(x0, y0, x1, y1, conn) {}

  /**
   * The cells adjacent to (x, y) in canonical direction order, in-bounds only.
   * Topology-aware: 4 on square edge, 8 on square vertex, 6 on hex. So apps
   * never hand-roll odd-r hex offset tables.
   */
  cellNeighbors(x, y, conn) {}

  /** Cells at EXACTLY `radius` from (x, y), the hollow ring, in-bounds only. */
  cellRing(x, y, radius, conn) {}

  /**
   * Cells within `radius` of (x, y) inclusive, the filled disk (diamond/box/
   * hex per topology+conn), in-bounds only. Attack and movement ranges.
   */
  cellsInRange(x, y, radius, conn) {}

  /**
   * A connected cell line from (x0,y0) to (x1,y1) inclusive (Bresenham
   * supercover on square: no diagonal gaps; cube-lerp on hex), in-bounds
   * only. Line-of-sight and projectile traces.
   */
  cellLine(x0, y0, x1, y1) {}

  // --- Placement / rebuild / teardown ---------------------------------------

  /** Move the whole map's root node to a world position. */
  setOrigin(x, y, z) {}

  /**
   * Advance animated tiles by `dtMs` milliseconds (call from your frame loop).
   * Remeshes only the chunks that contain animated tiles, and only when a frame
   * index actually changed. Returns true if anything was remeshed.
   */
  advance(dtMs) {}

  // --- Objects / entities ----------------------------------------------------
  // Real 3D props placed on cells, GPU-instanced: one shared mesh per "kind"
  // drawn across all its placements in a single draw call, anchored to each
  // cell's top-surface centre. Author with addObject(), then rebuild().

  /**
   * Register a prop kind from a mesh + material. Returns the kind index (-1 on
   * failure). `mesh` is a bro.mesh object (e.g. Mesh.cone(...)).
   * @param {Mesh} mesh
   * @param {Object} [style]
   * @param {number[]} [style.color=[1,1,1,1]] - base colour (RGBA)
   * @param {number} [style.roughness=0.8]
   * @param {number} [style.metallic=0]
   * @param {boolean} [style.doubleSided=false] - for leaf-card / billboard props
   * @param {number} [style.alphaCutoff=0] - >0 cuts cut-out textures
   * @param {boolean} [style.castsShadow=true]
   * @param {number} [style.atlasColumns=1] - texture atlas grid (variant picks a cell)
   * @param {number} [style.atlasRows=1]
   * @param {string} [style.texture] - app-relative baseColor texture path
   * @returns {number} kind index
   */
  addObjectKind(mesh, style) {}

  /**
   * Place an instance of `kind` on cell (x, y). Returns the instance index, or
   * -1 on a bad kind/cell. Mark for rebuild; flushed by rebuild().
   * @param {number} kind
   * @param {number} x
   * @param {number} y
   * @param {Object} [opts]
   * @param {number} [opts.yaw=0] - rotation about Y (radians)
   * @param {number} [opts.scale=1] - uniform scale
   * @param {number} [opts.yOffset=0] - lift above the cell top. The anchor Y
   *        is the ANCHOR cell's top surface; a mover crossing cells of
   *        different elevation should re-anchor (or lerp yOffset) per frame.
   * @param {number} [opts.offsetX=0] - sub-cell offset in cell units. -0.5..0.5
   *        keeps the prop over its own cell; values beyond that are NOT
   *        clamped (useful for smooth movers straddling cells, but the Y
   *        anchor stays the anchor cell's).
   * @param {number} [opts.offsetZ=0]
   * @param {number} [opts.variant=0] - atlas cell when the kind has an atlas
   * @param {number[]} [opts.color=[1,1,1,1]] - per-instance tint. RGB only on
   *        atlased kinds (atlasColumns/atlasRows > 1): the alpha channel is
   *        the variant carrier there, so whatever alpha you pass is
   *        overwritten by `variant` and per-instance transparency is
   *        unavailable. Alpha is honoured on non-atlased kinds.
   * @returns {number} instance index
   */
  addObject(kind, x, y, opts) {}

  /**
   * Remove one placement of `kind`. The placements after it move down one
   * index, so a caller keyed by index shifts its own indices to match. Flushed
   * by rebuildObjects().
   * @param {number} kind
   * @param {number} index - as returned by addObject()
   * @returns {boolean} false on a dead kind or an index out of range
   */
  removeObject(kind, index) {}

  /**
   * Re-place one placement of `kind` on cell (x, y) with fresh `opts` (the same
   * shape as addObject's, every field defaulted again). The index is kept.
   * Flushed by rebuildObjects().
   * @param {number} kind
   * @param {number} index
   * @param {number} x
   * @param {number} y
   * @param {Object} [opts]
   * @returns {boolean} false on a dead kind, an index out of range or a bad cell
   */
  replaceObject(kind, index, x, y, opts) {}

  /**
   * Swap the mesh of a live kind in place, and its material when `style` is
   * given (same shape as addObjectKind's; omitted fields take their defaults,
   * not the old values). The kind keeps its id and every placement, so a
   * batched layer can be re-baked without re-placing it. Takes effect on the
   * next frame; no rebuildObjects() needed.
   * @example
   * const kind = world.addObjectKind(Mesh.box(1, 3, 1), { color: [0.6, 0.6, 0.6, 1] });
   * world.addObject(kind, 4, 4);
   * world.rebuildObjects();
   * world.replaceObjectKind(kind, Mesh.box(1, 1, 1));   // same placement, rubble-high
   * @param {number} kind
   * @param {Mesh} mesh - copied; non-empty
   * @param {Object} [style]
   * @returns {boolean} false on a dead kind or an empty mesh
   */
  replaceObjectKind(kind, mesh, style) {}

  /**
   * Destroy a kind: its GPU mesh, material and placements go at once. The id
   * is never handed out again, and every call naming it afterwards is a no-op
   * (addObject returns -1, objectCount 0). Use it to drop geometry that is no
   * longer wanted, or to release a whole layer when a new map is built on the
   * same world.
   * @param {number} kind
   * @returns {boolean} false if `kind` was not a live kind
   */
  removeObjectKind(kind) {}

  /** True while `kind` is a live kind (added and not removed). */
  hasObjectKind(kind) {}

  /** Remove all placements of `kind` (or every kind when kind is omitted/<0). */
  clearObjects(kind) {}

  /** Number of placed instances of `kind`. */
  objectCount(kind) {}

  /** Flush object-kind instance buffers changed since the last rebuild. */
  rebuildObjects() {}

  /** Remesh only the chunks touched since the last rebuild. */
  rebuild() {}

  /** Remesh every chunk (use after mutating the grid out-of-band). */
  rebuildAll() {}

  /** Reconfigure from scratch, rebuilds the grid and all chunks. */
  configure(opts) {}

  /**
   * Serialize the grid (tiles/elevation/flags: not rendering config like
   * palette/atlas/autotiles) to a versioned binary blob. Round-trips exactly
   * with load(): save() -> load(bytes) restores the same grid contents.
   * @returns {Uint8Array}
   */
  save() {}

  /**
   * Replace the grid from bytes produced by save(). Dimensions/topology/layers
   * are taken from the saved data (may differ from the current config);
   * rendering config (cellSize, atlas, autotiles, overlays, animations, ...)
   * is preserved. Registered object KINDS survive too (kind indices stay
   * valid), but their instance placements are cleared, cell coordinates are
   * meaningless against the new grid, so re-place with addObject() after a
   * load. configure(), by contrast, is a full reset and destroys kinds.
   * Remeshes every chunk on success.
   * @param {Uint8Array} bytes
   * @returns {boolean} false if `bytes` is corrupt or an unrecognized format
   */
  load(bytes) {}

  /** Destroy all nodes and release the grid. */
  destroy() {}

  // --- Stats & scene nodes (read-only) ---------------------------------------

  /** Root SceneNode parenting all chunk and object nodes. @type {SceneNode} */
  get node() {}
  /** Array of chunk MeshNodes. @type {Array<SceneNode>} */
  get chunks() {}
  get width() {}
  get height() {}
  get chunkCount() {}
  get vertexCount() {}
  get triangleCount() {}
}

