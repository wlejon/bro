# --- bro's dependencies ---
#
# Every library below comes through bro_dependency() (cmake/bro_deps.cmake),
# declared in cmake/bro_pins.cmake: a working tree at ../<name> beside bro when
# there is one, otherwise its main (third-party code: its pinned commit)
# fetched from GitHub at configure.
# There are no submodules. -DFETCHCONTENT_SOURCE_DIR_<NAME>=<path> builds any
# of them from another tree. Order matters only where noted: a library a later
# one depends on is added first, so the later one's own lookup finds the target.

# --- bromath (header-only math library) ---
bro_dependency(bromath)

# --- brass (bronze's code generator) ---
# This is the only place brass is resolved inside bro: bronze's and the
# siblings' own lookups find the target added here. The BRASS_ROOT environment
# variable still names a tree to build it from; BRASS_ROOT in the cache reports
# the tree chosen, which bronze's shared runtime reads for brass's headers;
# set it with -DBRASS_ROOT=<path> to choose another (bronze reads it the same way).
if(NOT TARGET brass)
    if(DEFINED ENV{BRASS_ROOT} AND NOT "$ENV{BRASS_ROOT}" STREQUAL "")
        set(FETCHCONTENT_SOURCE_DIR_BRASS "$ENV{BRASS_ROOT}")
    elseif(BRASS_ROOT AND NOT BRASS_ROOT STREQUAL _BRONZE_BRASS_ROOT_CHOSEN)
        set(FETCHCONTENT_SOURCE_DIR_BRASS "${BRASS_ROOT}")
    endif()
    bro_dependency(brass)
    set(BRASS_ROOT "${brass_SOURCE_DIR}" CACHE PATH "brass source tree" FORCE)
    set(_BRONZE_BRASS_ROOT_CHOSEN "${brass_SOURCE_DIR}" CACHE INTERNAL "")
endif()

# --- bronze (the JavaScript compiler and runtime) ---
# Added here, before any sibling, because every sibling's bronze binding
# (<name>_api) links the one runtime bro loads apps into.
#
# bronze builds its runtime as a shared library only when asked, and its own
# default for the question is "am I the top-level project", which is OFF here.
# bro always needs it ON: an app arrives as a module bro LOADS, and host and
# module must bind to one runtime image. EXCLUDE_FROM_ALL (as for every
# dependency) keeps bronze's CLI, backend and test binaries out of bro's
# default target; bronze's own configure requires doctest. Its CLI, which
# compiles the engine's and the siblings' JS ahead of time, is likewise only
# built top-level unless BRONZE_BUILD_CLI asks for it.
bro_dependency(bronze TARGET bronze_runtime_shared
               OPTIONS BRONZE_BUILD_SHARED_RUNTIME=ON BRONZE_BUILD_TESTS=OFF BRONZE_BUILD_CLI=ON)
# Reported, not read: scripts/package-release.sh and the tests/bronze_host
# scripts take bronze's headers from the tree this names.
set(BRONZE_DIR "${bronze_SOURCE_DIR}" CACHE PATH "bronze source tree (chosen by bro_dependency)" FORCE)

# --- brotensor (tensor + ops, the AI-tower base) ---
# bro is the FIRST loader of brotensor, so its backend is the one the cache
# vars forwarded in the top-level CMakeLists.txt chose, and every later
# sibling finds the target instead of resolving its own.
bro_dependency(brotensor)

# --- brokernel (the GPU language: brass to SPIR-V + native) ---
# The engine's own GPU stages and bro.kernel script binding use brokernel.
# Added before broimage and broaudio so both detect TARGET brokernel.
bro_dependency(brokernel OPTIONS BROKERNEL_BUILD_TESTS=OFF BROKERNEL_BUILD_BENCH=OFF)

# --- brotable (reactive, SIMD-JIT columnar table engine) ---
bro_dependency(brotable OPTIONS BROTABLE_BUILD_TESTS=OFF BROTABLE_BUILD_BENCH=OFF)

# --- broimage (image decode/encode + composable kernels) ---
# Must be added before brokit, whose bro.image kernels delegate into broimage.
#
# One libjpeg per process. On macOS the prebuilt Skia carries its own
# libjpeg-turbo (build_skia_mac.sh: skia_use_libjpeg_turbo_decode, the jpeg62
# API), and its jpeg_* symbols, linked in with libskia.a, are what every
# jpeg_* call in bro binds to. broimage compiled against another copy's
# headers (Homebrew's 3.2.0, the jpeg8 API) then called Skia's:
# jpeg_CreateDecompress refused the struct, and every DCT-scaled decode fell
# back to a full one. So broimage uses the copy Skia carries, its headers and
# its symbols (broimage's jpeg_turbo.cmake takes a broimage_jpeg_turbo target
# that already exists). Linux's Skia uses the system libjpeg broimage finds
# too, and Windows' carries none.
set(_skia_jpeg_inc "${CMAKE_CURRENT_LIST_DIR}/skia/src/third_party/externals/libjpeg-turbo/src")
if(APPLE AND NOT TARGET broimage_jpeg_turbo)
    if(NOT EXISTS "${_skia_jpeg_inc}/jpeglib.h")
        bro_dependency(libjpeg-turbo SOURCE_ONLY)
        set(_skia_jpeg_cfg_dir "${CMAKE_BINARY_DIR}/skia_jpeg_inc")
        file(MAKE_DIRECTORY "${_skia_jpeg_cfg_dir}")
        file(WRITE "${_skia_jpeg_cfg_dir}/jconfig.h"
            "#define JPEG_LIB_VERSION 62\n"
            "#define LIBJPEG_TURBO_VERSION 3.2.0\n"
            "#define LIBJPEG_TURBO_VERSION_NUMBER 3002000\n"
            "#define MEM_SRCDST_SUPPORTED 1\n"
            "#define WITH_SIMD 1\n"
            "#define BITS_IN_JSAMPLE 8\n")
        file(WRITE "${_skia_jpeg_cfg_dir}/jversion.h" "")
        set(_skia_jpeg_inc "${_skia_jpeg_cfg_dir}" "${libjpeg-turbo_SOURCE_DIR}/src")
    endif()
    add_library(broimage_jpeg_turbo INTERFACE)
    target_include_directories(broimage_jpeg_turbo SYSTEM INTERFACE ${_skia_jpeg_inc})
    # A program that links broimage without drawing anything (bromux) still
    # needs the symbols: only the jpeg objects come out of the archive.
    target_link_libraries(broimage_jpeg_turbo INTERFACE skia)
    message(STATUS "broimage: libjpeg-turbo from the prebuilt Skia (its headers and symbols)")
endif()
bro_dependency(broimage)

# curl links whatever zstd it can find, and broimage's basisu transcoder
# carries its own decompress-only copy for Zstd-supercompressed KTX2. Both
# export ZSTD_createDStream and friends, so a build where curl found one is a
# build that fails at link with LNK2005 -- every executable, after everything
# has compiled. Whether curl finds one is a property of the machine (a vcpkg
# zstd on PATH), so pick one here, for everyone: basisu's copy is load-bearing,
# curl's only negotiates a Content-Encoding brokit never asks for.
set(CURL_ZSTD OFF CACHE BOOL "" FORCE)

# --- brokit (JS runtime APIs) ---
bro_dependency(brokit)

# --- htmlayout (CSS + layout library) ---
bro_dependency(htmlayout)

# --- SDL3: windows and input on X11 ---
# No KMSDRM video driver: bro's own DRM backend (src/platform) drives the
# display under --drm. SDL's driver went unresolved at link on GitHub's
# ubuntu-24.04 image from 20261021 on (KMSDRM_bootstrap undefined).
if(NOT WIN32 AND NOT APPLE)
bro_dependency(SDL TARGET SDL3-static
               OPTIONS SDL_SHARED=OFF SDL_STATIC=ON SDL_TEST_LIBRARY=OFF SDL_KMSDRM=OFF
                       SDL_AUDIO=OFF SDL_CAMERA=OFF)
endif()

# --- broaudio (audio engine library) ---
bro_dependency(broaudio)

# --- brolink (the agent control channel's, bromux's and broremote's transport) ---
# Local IPC and the ssh proxy, dependency-free. Added here, once, so bromux
# and broremote find the same target.
bro_dependency(brolink OPTIONS BROLINK_BUILD_TESTS=OFF)

# --- brosearch + brothemes + bropty + bromux (the <terminal> element + desktop substrate) ---
# bropty is the VT emulator and PTY/ConPTY layer behind <terminal>; brosearch
# is its regex scrollback search (and bro.search), brothemes its minimum-contrast
# adjustment (and bro.themes), bromux the server behind persistent sessions.
# Only their libraries are built: bro's own terminal tests (src/terminal) cover
# the integration, and the pty_child helper they drive is compiled from
# bropty's source by bro.
bro_dependency(brosearch OPTIONS BROSEARCH_BUILD_TESTS=OFF BROSEARCH_BUILD_TOOLS=OFF)
bro_dependency(brothemes OPTIONS BROTHEMES_BUILD_TESTS=OFF BROTHEMES_BUILD_TOOLS=OFF)
bro_dependency(bropty OPTIONS BROPTY_BUILD_TESTS=OFF BROPTY_BUILD_TOOLS=OFF)
# Its `bromux` executable (the server the client starts on demand) lands
# beside bro.
bro_dependency(bromux OPTIONS BROMUX_BUILD_TESTS=OFF)
# MSVC links an executable that exports symbols with an import library
# named after it in its ARCHIVE directory: for the `bromux` server that
# is <config>/bromux.lib, the static library it links, and the link fails
# (LNK1149). Name the import library apart.
if(TARGET bromux_cli AND MSVC)
    set_target_properties(bromux_cli PROPERTIES ARCHIVE_OUTPUT_NAME bromux_cli)
endif()

# --- bromesh (mesh generation + manipulation library) ---
bro_dependency(bromesh)

# --- broflora (ecosystem simulation: Makowski et al. "Synthetic Silviculture") ---
if("flora" IN_LIST BRO_ENABLED_PACKS)
    bro_dependency(broflora)
endif()

# --- brogameagent (game AI: navmesh, pathfinding, steering, behavior trees) ---
bro_dependency(brogameagent)

# --- The AI tower (optional capability packs) ---
# brolm before brosoundml (a brosoundml tokenizer links a brolm one) and before
# brodiffusion, which also needs brovisionml (TripoSplat).
if("lm" IN_LIST BRO_ENABLED_PACKS)
    bro_dependency(brolm)
endif()
if("soundml" IN_LIST BRO_ENABLED_PACKS)
    bro_dependency(brosoundml)
endif()
if("vision" IN_LIST BRO_ENABLED_PACKS)
    bro_dependency(brovisionml)
endif()
if("diffusion" IN_LIST BRO_ENABLED_PACKS)
    bro_dependency(brodiffusion)
endif()

# --- brocas (content-addressed storage: BLAKE3, FastCDC, Merkle DAG, BRCA sync) ---
bro_dependency(brocas OPTIONS BROCAS_BUILD_TESTS=OFF)

# --- Desktop substrate ---
# brodbus: the shared sd-bus layer of broseat on Linux (libsystemd).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(_bro_wants_brodbus OFF)
    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(_bro_libsystemd QUIET libsystemd)
        if(_bro_libsystemd_FOUND)
            set(_bro_wants_brodbus ON)
        endif()
    endif()
    if(_bro_wants_brodbus)
        bro_dependency(brodbus OPTIONS BRODBUS_BUILD_TESTS=OFF)
    endif()
    bro_dependency(broseat OPTIONS BROSEAT_BUILD_TESTS=OFF)
endif()
bro_dependency(brodisplays OPTIONS BRODISPLAYS_BUILD_TESTS=OFF)
if(DEFINED ENV{BRO_WLROOTS_PREFIX} AND EXISTS "$ENV{BRO_WLROOTS_PREFIX}/lib/pkgconfig")
    set(ENV{PKG_CONFIG_PATH} "$ENV{BRO_WLROOTS_PREFIX}/lib/pkgconfig:$ENV{PKG_CONFIG_PATH}")
elseif(EXISTS "$ENV{HOME}/opt/bc-wlr/lib/pkgconfig/wlroots-0.18.pc")
    set(ENV{PKG_CONFIG_PATH} "$ENV{HOME}/opt/bc-wlr/lib/pkgconfig:$ENV{PKG_CONFIG_PATH}")
endif()
# Its scripted Wayland clients (bc_wl_client, ...) come with bro's tests,
# beside bro-headless: the compositor tests drive them against bro's
# server, built from the same brocompositor.
bro_dependency(brocompositor OPTIONS BROCOMPOSITOR_BUILD_TESTS=OFF
               BROCOMPOSITOR_BUILD_TEST_CLIENTS=${BRO_BUILD_TESTS})
# The dependency is EXCLUDE_FROM_ALL; the clients are part of a test build.
if(TARGET bc_wl_client)
    add_custom_target(bro_wl_test_clients ALL)
    add_dependencies(bro_wl_test_clients bc_wl_client bc_wl_input_client bc_wl_session_client)
endif()
if(WIN32 AND TARGET brocompositor_win AND EXISTS "${CMAKE_BINARY_DIR}/cppwinrt")
    target_include_directories(brocompositor_win PRIVATE "${CMAKE_BINARY_DIR}/cppwinrt")
endif()
# bro_platform's Wayland window system links browl on Linux whatever the packs;
# the wl pack adds only its JS API (browl_api, BROWL_ENABLE_API above).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    bro_dependency(browl OPTIONS BROWL_BUILD_TESTS=OFF)
endif()
bro_dependency(broa11y OPTIONS BROA11Y_BUILD_TESTS=OFF)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    bro_dependency(brodmabuf OPTIONS BRODMABUF_BUILD_TESTS=OFF)
endif()

# --- brovideo + broremote (remote session hosting, bro.remote) ---
# brovideo is the cameras (bro.camera) and the hardware video codec layer that
# broremote streams the composited frame through; on Linux it takes brodmabuf
# from above. broremote's own tools, viewer and tests build in its own tree.
bro_dependency(brovideo OPTIONS BROVIDEO_BUILD_TESTS=OFF)
if(NOT APPLE AND "remote" IN_LIST BRO_ENABLED_PACKS)
    bro_dependency(broremote OPTIONS BROREMOTE_BUILD_TESTS=OFF BROREMOTE_BUILD_TOOLS=OFF
                                     BROREMOTE_BUILD_VIEWER=OFF)
endif()

# --- Box3D ---
# The fork (wlejon/box3d) of Erin Catto's rigid-body engine, under src/dynamics.
# Added as a subproject it builds its library alone: no samples, tests or docs.
if(NOT TARGET box3d)
    bro_dependency(box3d TARGET box3d)
endif()

# --- GameNetworkingSockets (via vcpkg; only required for the `net` pack) ---
if("net" IN_LIST BRO_ENABLED_PACKS)
    find_package(Protobuf CONFIG REQUIRED)
    find_package(GameNetworkingSockets CONFIG REQUIRED)
endif()

# --- Skia (pre-built, optional) ---
include(skia/skia.cmake)

# --- Skia modules: svg, skshaper (+ HarfBuzz/skunicode), skresources ---
#     (compiled from source against pre-built Skia)
include(skia/skia_modules.cmake)
