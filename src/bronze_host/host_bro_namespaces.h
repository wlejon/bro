#pragma once

// The host-built members of the `bro` root (host_bro_root.cpp assembles
// them): bro.math, bro.text, bro.gpu, bro.menu, bro.steam, and the stand-in
// for a namespace compiled out of this build. bro.media is host_media.h.

#include "embed/embed.h"

#include <string>
#include <vector>

namespace bro::engine { class Engine; struct AppRuntimeInfo; }

namespace bro::bronze_host {

namespace ev = bronze::embed;
using Value = bronze::Value;

// Math (host_math_classes.cpp / host_math_funcs.cpp)
Value makeBroMathValue();
void installMathGlobals();
void installMathDotRows(Value mathObj);  // host_math_dot_rows.cpp

// Text (host_text.cpp)
Value makeBroTextValue();

// bro.gpu (host_gpu.cpp): the runtime backend probe over brotensor/CPU fallback.
Value makeBroGpuValue();

// bro.ad (native_ad.cpp): native differentiable JS compiled via Bronze AST -> Brass MIR AD -> KernelJit.
Value makeBroAdValue();

// bro.prob (native_prob.cpp): HMC, Variational Inference, iLQR/MPC, and differentiable runtime auto-tuning.
Value makeBroProbValue();

// bro.timeline (native_timeline.cpp): content-addressed, forkable, time-travel live world & app engine.
Value makeBroTimelineValue();

// bro.table's tensor members (host_table_tensor.cpp), added to brotable's api
// before installTable.
void addTableTensorExtension();

// Menu (host_menu.cpp)
Value makeBroMenuValue();

// Steam (host_steam.cpp)
Value makeBroSteamValue();
void drainSteamEvents();
void cleanupSteamBindings();


// bro.terminal (host_element_terminal.cpp): { available, defaultShell } for
// the <terminal> element. Compiled out, host_bro_root.cpp puts the
// unavailable stub there instead.
Value makeBroTerminalValue();

// bro.app (host_app.cpp): the running app's identity, argv, per-app
// directories, permissions and single-instance hand-off.
Value makeBroAppValue();
// What bro.app.open was asked to start, oldest first (headless openedApps()).
Value appOpenRecordsValue();
void clearAppOpenRecords();
// bro.app.releaseInstance / claimInstance / revealPath (host_app_instance.cpp),
// installed on bro.app by makeBroAppValue; revealPath's headless record.
void installAppInstanceDefs(bronze::embed::ObjectBuilder& o);
// bro.app.update (host_app_update.cpp).
void installAppUpdate(bronze::embed::ObjectBuilder& app);
// bro.app.setOpenAtLogin and what goes with it (host_app_login.cpp).
void installAppLogin(bronze::embed::ObjectBuilder& app);
/// The command the OS starts `app` with, `flags` (bro's own) right after the
/// executable (host_app.cpp).
std::vector<std::string> appStartCommand(const engine::AppRuntimeInfo& app, const std::vector<std::string>& flags);
Value revealRecordsValue();
void clearRevealRecords();

// Stubs for unavailable / compiled-out subsystems (host_bro_root.cpp)
Value makeUnavailableNamespace(const std::string& name, const std::string& flag);

// Directly bound namespaces (embed_bind.h)
void installTimeApi(Value broRoot);
void installGizmoApi(Value broRoot);
void installPathsApi(Value broRoot);
void installSpellingApi(Value broRoot);  // bro.spelling (native_spelling.cpp)
void installServerApi(Value broRoot);
void installProfilerApi(Value broRoot);
void installMotionApi(Value broRoot);
void installModelsApi(Value broRoot);
void installCasApi(Value broRoot);
void installPdfReadApi(Value broRoot);   // bro.pdf.open and view (host_pdf_read.cpp)
void installPdfPrintApi(Value broRoot);  // bro.pdf.print, window.print (native_pdf_print.cpp)
void installPdfCheckApi(Value broRoot);  // bro.pdf.validate (native_pdf_check.cpp)
void installPdfPagesApi(Value broRoot);  // bro.pdf.pages (native_pdf_pages.cpp)
void installOcrApi(Value broRoot);       // bro.ocr (host_ocr.cpp)
void installCameraApi(Value broRoot);
void shutdownCameraForReload();
void installBroadcastApi(Value broRoot);
void installDunderBroApi(Value dunderRoot);
void installSettingsApi(Value broRoot);
void installVideoOutputApi(Value broRoot);   // bro.video.output (native_video_output.cpp)
void installWindowApi(Value broRoot);
void installNetApi(Value broRoot);
void installDynamicsApi(Value broRoot);
void installAnimationApi(Value broRoot);
void installTerrainApi(Value broRoot);
void installTileWorldApi(Value broRoot);
void installSceneApi(Value broRoot);
void installWorldAudioApi();
Value makeBroVerifyValue();
void registerVerifyControlCommand(engine::Engine& engine);

}  // namespace bro::bronze_host
