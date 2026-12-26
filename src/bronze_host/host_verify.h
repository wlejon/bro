#pragma once

// Autonomous Perceptual + Formal App Verifier (`bro.verify` and `bro-ctl verify`).
// Combines:
//   - 2D/3D visual perceptual critic (`bro::eye::auditDocument`, `auditScene`, `diagnoseScene`)
//   - Semantic accessibility & modal containment (`DocumentView` @view + `dom::Document`)
//   - WCAG 2.1 / APCA control-surface & theme palette checks + Oklch repair (`bro::themes`)
//   - Psychoacoustic & signal integrity checks (`broaudio::MonitorCapture` + `broaudio::ear`)
//   - Scoped runtime & `<appview>` compartment fault capture (`VerifierErrorCaptureScope`)
//   - Formal bitvector-SMT invariant proofs, concolic input synthesis, & live UI witness injection
//   - `brogameagent::mcts::GenericMcts` PUCT / BFS / coverage / online UCB1 state-space crawler
//   - Delta-debugging (`ddmin`) counterexample trace shrinking & annotated PNG artifact export

#include "bronze_host/host_runtime.h"
#include "engine/agent_view.h"
#include "engine/view_document.h"
#include "eye/eye_types.h"

#include <broaudio/ear/ear.h>
#include <broaudio/engine_types.h>

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace bro::engine { class Engine; }
namespace bro::scene { class SceneGraph; }

namespace bro::bronze_host {

// RAII thread-local scope that intercepts uncancelled uncaught JS exceptions,
// unhandled Promise rejections, and `<appview>` apperrors during verification
// so the verifier can catch, shrink, and report faults instead of aborting.
class VerifierErrorCaptureScope {
public:
    VerifierErrorCaptureScope();
    ~VerifierErrorCaptureScope();
    VerifierErrorCaptureScope(const VerifierErrorCaptureScope&) = delete;
    VerifierErrorCaptureScope& operator=(const VerifierErrorCaptureScope&) = delete;

    std::vector<CapturedRuntimeFault> drain();
};

struct VerifyAction {
    enum class Kind : uint8_t {
        Click,
        SetText,
        Slider,
        Scroll,
        Key,
        Custom,
        FormalWitness,
    };

    Kind kind = Kind::Click;
    std::string handle;          // "@view" handle, e.g. "0.4"
    std::string selector;        // CSS selector fallback, e.g. "button#apply"
    std::string role;
    std::string name;
    std::string value;
    bool submit = false;
    int scrollDy = 3;
    std::string keyCombo;
    float sliderFrac = 0.5f;
    int customIndex = -1;
    std::string formalSpecName;
    std::vector<std::pair<std::string, std::string>> formalAssignments;
    std::string formalSubmitTarget;
    bool isFormalCounterexample = false;
    std::string signature;       // stable cross-revision identity
    std::string label;           // human-readable action description
    std::string ctlCmd;          // bro-ctl batch command line
};

struct VerifyIssue {
    std::string id;              // dedup key: category:kind:targetKey
    std::string category;        // "eye" | "a11y" | "themes" | "ear" | "runtime" | "formal"
    std::string kind;
    std::string severity;        // "error" | "warning"
    std::string message;
    std::string selector;
    std::string handle;
    std::string stateHash;
    int stepIndex = 0;

    std::vector<std::string> trace;
    std::vector<std::string> traceCtl;
    std::vector<std::string> minimalTrace;
    std::string reproducerCtl;
    std::string reproducerJs;
    std::optional<bool> reproduced;  // its trace run again from the start; none: not run again

    bool hasRect = false;
    eye::EyeRect rect{};

    bool hasContrast = false;
    double wcag = 0.0;
    double apca = 0.0;
    std::string fgHex;
    std::string bgHex;
    std::string suggestedHex;

    bool hasAudio = false;
    double audioPeakDb = -120.0;
    double audioLufs = -120.0;
    double audioSones = 0.0;
    double audioSharpnessAcum = 0.0;
    double audioDcOffset = 0.0;
    double audioLimiterReductionDb = 0.0;
    int audioClippedFrames = 0;

    std::vector<int64_t> witnessArgs;
};

struct VerifyFormalSpec {
    std::string name;
    std::string fnSource;
    std::string equivToSource;
    std::string roundTripSource;
    int32_t domainMin = -10000;
    int32_t domainMax = 10000;
    uint32_t maxPaths = 32;
    std::unordered_map<std::string, std::pair<int64_t, int64_t>> bounds;
    std::vector<std::string> controls;
    std::string submitControl;
};

struct VerifyFormalHazard {
    std::string kind;
    std::string message;
    std::vector<int64_t> witnessArgs;
};

struct VerifyFormalProof {
    std::string name;
    bool proven = false;
    bool safe = true;
    bool smtCertified = false;
    std::string certKind;
    uint64_t proofStepsChecked = 0;
    std::string status = "UNVERIFIED";  // "PROVEN" | "COUNTEREXAMPLE" | "HAZARD" | "UNVERIFIED" | "ERROR"
    std::string error;
    std::vector<std::string> paramNames;
    std::vector<int64_t> witnessArgs;
    std::vector<VerifyFormalHazard> hazards;
    std::vector<std::vector<int64_t>> synthesizedInputs;
    bool injectedIntoUi = false;
    bool uiConfirmed = false;
    double elapsedMs = 0.0;
};

struct VerifyThemePair {
    std::string name;
    std::string fgHex;
    std::string bgHex;
    double minRatio = 4.5;
};

struct VerifyStateSummary {
    std::string stateHash;
    int stepIndex = 0;
    int windowCount = 1;
    int itemCount = 0;
    int controlCount = 0;
    bool dialogOpen = false;
    double eyeScore = 100.0;
    double minWcag = 21.0;
    double minApca = 108.0;
    bool audioPresent = false;
    double audioPeakDb = -120.0;
    double audioLufs = -120.0;
    double audioSones = 0.0;
    std::map<std::string, double> extractedNumFields;
    std::map<std::string, std::string> extractedStrFields;
    engine::view::Snapshot items;
    std::unordered_map<std::string, std::string> itemScopes;
    std::unordered_map<std::string, std::string> elementSelectors;
};

struct VerifyConfig {
    std::string strategy = "mcts";  // "mcts" | "bfs" | "coverage" | "random"
    int maxSteps = 32;
    int maxStates = 64;
    int mctsIterations = 24;
    int rolloutDepth = 4;
    float cPuct = 1.5f;
    uint64_t seed = 0xC0FFEEULL;
    double stepMs = 32.0;
    int maxSettleFrames = 8;
    double budgetMs = 15000.0;
    bool stopOnFirstError = false;
    bool shrink = true;
    int maxShrinkTrials = 24;
    bool restoreInitialOnExit = false;

    bool checkEye = true;
    bool checkScene = true;
    bool checkA11y = true;
    bool checkThemes = true;
    bool checkEar = true;
    bool checkRuntime = true;
    bool checkInvariants = true;

    // The same reading of the app's state, with nothing judged: what putting
    // the app back in a state it has been in needs.
    VerifyConfig stateOnly() const {
        VerifyConfig c = *this;
        c.checkEye = c.checkScene = c.checkA11y = c.checkThemes = false;
        c.checkEar = c.checkRuntime = c.checkInvariants = false;
        return c;
    }

    double minContrast = 4.5;
    double minApca = 45.0;
    double minUiContrast = 3.0;
    double minHitTarget = 24.0;

    double maxPeakDb = -0.05;
    double maxLufs = -1.0;
    double maxSones = 64.0;
    double maxSharpnessAcum = 4.5;
    double maxDcOffset = 0.03;
    double maxLimiterReductionDb = -6.0;
    double maxRingScore = 0.0;
    bool expectAudio = false;

    std::string selector;
    std::string sheetPath;
    std::string audioSpectrogramPath;
    int maxCapturedFailures = 8;
};

// Stack-owned JS callbacks held alive strictly during a single synchronous
// `bro.verify.*` call on the main thread (never inside GC handle finalizers).
struct VerifyCallbacks {
    struct ConcreteInvariant {
        std::string name;
        std::string severity = "error";
        ev::Persistent fn;
    };
    struct CustomAction {
        std::string name;
        ev::Persistent canRunFn;
        ev::Persistent runFn;
    };

    ev::Persistent resetFn;
    ev::Persistent snapshotFn;
    ev::Persistent restoreFn;
    ev::Persistent extractStateFn;
    std::vector<ConcreteInvariant> invariants;
    std::vector<CustomAction> customActions;
    std::unordered_map<std::string, std::vector<std::string>> inputCorpus;
    std::vector<VerifyThemePair> themePairs;
    scene::SceneGraph* explicitScene = nullptr;

    bool hasExplicitAudio = false;
    std::vector<float> explicitAudioSamples;
    int explicitAudioRate = 48000;
    int explicitAudioChannels = 1;
};

struct VerifyCategoryStats {
    int errors = 0;
    int warnings = 0;
    bool ok() const { return errors == 0; }
};

struct VerifyEdge {
    std::string fromHash;
    std::string toHash;
    std::string actionSig;
    std::string actionLabel;
    int visits = 0;
    int newIssues = 0;
};

struct VerifyReport {
    bool ok = true;
    double score = 100.0;
    std::string strategy = "mcts";
    int statesVisited = 0;
    int transitionsRun = 0;
    int controlsDiscovered = 0;
    int controlsCovered = 0;
    double controlCoverage = 1.0;
    int errorCount = 0;
    int warningCount = 0;
    double elapsedMs = 0.0;

    VerifyCategoryStats catEye;
    VerifyCategoryStats catA11y;
    VerifyCategoryStats catThemes;
    VerifyCategoryStats catEar;
    VerifyCategoryStats catRuntime;
    VerifyCategoryStats catFormal;

    std::vector<VerifyFormalProof> formalProofs;
    std::vector<VerifyIssue> issues;
    std::vector<VerifyStateSummary> states;
    std::vector<VerifyEdge> edges;

    std::string sheetPath;
    std::string audioSpectrogramPath;
};

struct StateAuditOutput {
    VerifyStateSummary state;
    std::vector<VerifyIssue> issues;
    eye::EyeAuditResult eyeAudit;
    bool hasEyeAudit = false;
    broaudio::ear::Clip audioClip;
    bool hasAudioClip = false;
    bool formalInvariantFailed = false;
};

// Audit helpers (host_verify_audit.cpp & host_verify_audio_audit.cpp)
bool isInteractiveRole(const std::string& role);
std::string buildVerifySelector(const dom::Element* el);
Value buildVerifyStateJs(const VerifyStateSummary& s);
Value buildVerifyViewJs(const VerifyStateSummary& s);
void auditVerifyAudioSignal(const float* samples,
                            size_t totalFrames,
                            int channels,
                            int sampleRate,
                            const broaudio::LimiterStats* limiterDelta,
                            const VerifyConfig& cfg,
                            int stepIndex,
                            VerifyStateSummary& summary,
                            std::vector<VerifyIssue>& issues,
                            broaudio::ear::Clip& outMonoClip,
                            bool& outHasClip);
StateAuditOutput auditCurrentState(engine::Engine& engine,
                                   engine::DocumentView& docView,
                                   const VerifyConfig& cfg,
                                   VerifyCallbacks& callbacks,
                                   const broaudio::MonitorCapture* audioCap,
                                   const broaudio::LimiterStats* limiterDelta,
                                   const std::vector<CapturedRuntimeFault>& runtimeFaults,
                                   const VerifyStateSummary* prevState,
                                   const std::string& actionLabel,
                                   int stepIndex);

// Input & action synthesis helpers (host_verify_input.cpp)
std::vector<VerifyAction> discoverVerifyLegalActions(
    engine::Engine& engine,
    const VerifyStateSummary& st,
    const std::vector<VerifyAction>& formalWitnessActions,
    const std::unordered_set<std::string>& executedFormalSigs,
    const VerifyCallbacks& callbacks,
    std::unordered_set<std::string>& allControlSigs,
    size_t maxActions);

bool applyVerifyRawAction(engine::Engine& engine,
                          engine::DocumentView& docView,
                          const VerifyAction& act,
                          const VerifyStateSummary& st,
                          VerifyCallbacks& callbacks,
                          std::vector<VerifyFormalProof>& formalProofs);

// Formal SMT & concolic synthesis (host_verify_formal.cpp)
struct FormalSynthesisResult {
    std::vector<std::string> paramNames;
    std::vector<std::vector<int64_t>> inputs;
    std::vector<VerifyFormalHazard> hazards;
    std::string error;
};

FormalSynthesisResult synthesizeInputsForFunction(const std::string& fnSource,
                                                  int32_t domainMin,
                                                  int32_t domainMax,
                                                  uint32_t maxPaths);
void runVerifyFormal(const std::vector<VerifyFormalSpec>& specs,
                     std::vector<VerifyFormalProof>& outProofs,
                     std::vector<VerifyIssue>& outIssues,
                     std::vector<VerifyAction>& outWitnessActions);

// Autonomous exploration, shrinking & artifact export (host_verify_explore.cpp)
VerifyReport runVerifyApp(engine::Engine& engine,
                          const VerifyConfig& cfg,
                          const std::vector<VerifyFormalSpec>& formalSpecs,
                          VerifyCallbacks& callbacks);

// JS & JSON formatting / control command (host_verify.cpp)
std::string verifyReportToJson(const VerifyReport& rep);
std::string formatVerifyTextSummary(const VerifyReport& rep);
Value makeBroVerifyValue();
void registerVerifyControlCommand(engine::Engine& engine);

// Formally verified continuous layout prover & CEGIS auto-repair (host_verify_layout.cpp)
Value jsVerifyProveLayout(Value, std::span<const Value> args);
Value jsVerifyRepairLayout(Value, std::span<const Value> args);

// Certified compiler-lowering TV, GPU kernel SPIR-V TV, zero-SAT proof-bundle
// verification & Vulkan frame-graph hazard verification
// (host_verify_formal_ext.cpp, host_verify_kernel.cpp, host_verify_bundle.cpp, host_verify_framegraph.cpp)
Value jsVerifyLowering(Value, std::span<const Value> args);
Value jsVerifyKernel(Value, std::span<const Value> args);
Value jsVerifyBundle(Value, std::span<const Value> args);
Value jsVerifyFrameGraph(Value, std::span<const Value> args);

}  // namespace bro::bronze_host
