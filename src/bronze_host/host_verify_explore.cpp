#include "bronze_host/host_verify.h"

#include "bronze_host/host_access.h"
#include "engine/engine.h"
#include "eye/eye_visualize.h"
#include "util/time.h"

#include <broaudio/ear/ear.h>
#include <broaudio/engine.h>
#include <brogameagent/generic_mcts.h>
#include <broimage/encode.h>

#include <algorithm>
#include <cmath>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace bro::bronze_host {

namespace {

constexpr int kMaxMctsActions = 64;

struct CapturedFailurePanel {
    eye::EyeImage image;
    std::string label;
};

struct ExplorerContext {
    engine::Engine& engine;
    const VerifyConfig& cfg;
    VerifyCallbacks& callbacks;
    engine::DocumentView docView;
    std::vector<VerifyFormalProof>& formalProofs;
    std::vector<VerifyAction> formalWitnessActions;
    std::unordered_set<std::string> executedFormalSigs;

    std::unordered_map<std::string, VerifyStateSummary> visitedStates;
    std::vector<std::string> stateOrder;
    std::unordered_map<std::string, std::vector<VerifyAction>> shortestTrace;
    std::unordered_map<std::string, int> stateVisits;
    std::map<std::pair<std::string, std::string>, VerifyEdge> edgeTable;
    std::map<std::pair<std::string, std::string>, double> edgeRewardSum;
    std::unordered_set<std::string> allControlSigs;
    std::unordered_set<std::string> coveredControlSigs;

    std::map<std::string, VerifyIssue> issuesById;
    std::map<std::string, std::vector<VerifyAction>> issueTraces;
    std::vector<CapturedFailurePanel> failurePanels;
    std::vector<std::pair<std::string, broaudio::ear::Clip>> failureAudioClips;

    VerifyStateSummary currentState;
    std::vector<VerifyAction> currentTrace;
    int transitionsRun = 0;
    double startWallMs = 0.0;
    bool canSnapshot = false;
    bool canReset = false;
    bool stopRequested = false;
    VerifyConfig stateCfg = cfg.stateOnly();

    uint64_t rngState = 0xC0FFEEULL;
    uint64_t nextRand() {
        uint64_t x = rngState ? rngState : 0x9E3779B97F4A7C15ULL;
        x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
        rngState = x;
        return x * 0x2545F4914F6CDD1DULL;
    }

    bool withinBudget() const {
        if (stopRequested) return false;
        if (transitionsRun >= cfg.maxSteps) return false;
        if (static_cast<int>(visitedStates.size()) >= cfg.maxStates) return false;
        // A quarter of the time is kept for running the traces again.
        return (util::currentTimeMs() - startWallMs) < cfg.budgetMs * (canReplay() ? 0.75 : 1.0);
    }

    bool canReplay() const { return canSnapshot || canReset; }
    bool outOfTime() const { return (util::currentTimeMs() - startWallMs) >= cfg.budgetMs; }

    void settle() {
        const double frameDt = std::max(8.0, cfg.stepMs * 0.5);
        const int settleN = std::clamp(cfg.maxSettleFrames, 2, 12);
        for (int f = 0; f < settleN; ++f) {
            engine.advanceTime(frameDt);
            if (f >= 2 && engine.scenePendingWork().empty()) break;
        }
    }

    VerifyStateSummary readState(const std::string& actionLabel) {
        return auditCurrentState(engine, docView, stateCfg, callbacks, nullptr, nullptr, {}, nullptr, actionLabel, 0).state;
    }

    std::vector<VerifyAction> discoverLegal(const VerifyStateSummary& st) {
        return discoverVerifyLegalActions(engine, st, formalWitnessActions, executedFormalSigs,
                                          callbacks, allControlSigs, static_cast<size_t>(kMaxMctsActions));
    }

    StateAuditOutput executeAndAudit(const VerifyAction& act, bool recordGlobal) {
        VerifierErrorCaptureScope faultScope;
        broaudio::Engine* audio = engine.existingAudioEngine();
        bool startedTap = false;
        if (cfg.checkEar && audio && !audio->isMonitorTapActive()) {
            audio->resetLimiterStats();
            audio->startMonitorTap(4.0);
            startedTap = true;
        }

        const VerifyStateSummary prev = currentState;
        const bool okAct = applyVerifyRawAction(engine, docView, act, prev, callbacks, formalProofs);

        settle();

        broaudio::MonitorCapture cap;
        broaudio::LimiterStats lim{};
        bool hasCap = false;
        if (startedTap && audio) {
            hasCap = audio->stopMonitorTap(cap);
            lim = audio->limiterStats();
        }

        const auto faults = faultScope.drain();
        const int stepIdx = recordGlobal ? (transitionsRun + 1) : transitionsRun;
        StateAuditOutput aud = auditCurrentState(
            engine, docView, cfg, callbacks,
            hasCap ? &cap : nullptr,
            startedTap ? &lim : nullptr,
            faults, &prev, act.label, stepIdx);

        currentState = aud.state;
        currentTrace.push_back(act);

        if (recordGlobal && okAct) {
            ++transitionsRun;
            if (act.kind == VerifyAction::Kind::FormalWitness) {
                executedFormalSigs.insert(act.signature);
                if (aud.formalInvariantFailed || !aud.issues.empty()) {
                    for (auto& fp : formalProofs) {
                        if (fp.name == act.formalSpecName) fp.uiConfirmed = true;
                    }
                }
            }
            if (act.kind != VerifyAction::Kind::Key && act.kind != VerifyAction::Kind::FormalWitness &&
                act.kind != VerifyAction::Kind::Custom) {
                const std::string baseSig = act.role + ":" + act.name + ":" + act.selector;
                coveredControlSigs.insert(baseSig);
            }
            harvestStateAndIssues(prev.stateHash, act, aud);
        }
        return aud;
    }

    float harvestStateAndIssues(const std::string& fromHash,
                                const VerifyAction& act,
                                const StateAuditOutput& aud) {
        float reward = 0.0f;
        const std::string& toHash = aud.state.stateHash;
        if (visitedStates.find(toHash) == visitedStates.end()) {
            visitedStates[toHash] = aud.state;
            stateOrder.push_back(toHash);
            shortestTrace[toHash] = currentTrace;
            reward += 1.0f;
        } else if (currentTrace.size() < shortestTrace[toHash].size()) {
            shortestTrace[toHash] = currentTrace;
        }
        ++stateVisits[toHash];

        auto& edge = edgeTable[{fromHash, act.signature}];
        if (edge.visits == 0) {
            edge.fromHash = fromHash;
            edge.toHash = toHash;
            edge.actionSig = act.signature;
            edge.actionLabel = act.label;
            reward += 0.6f;
        }
        ++edge.visits;

        if (toHash == fromHash && aud.issues.empty()) reward -= 0.35f;
        if (aud.state.dialogOpen) reward += 0.25f;
        if (aud.state.minWcag < cfg.minContrast + 1.5) reward += 0.35f;
        if (aud.state.audioPresent && aud.state.audioPeakDb > -12.0) reward += 0.25f;

        int newIssuesHere = 0;
        std::string firstNewKind;
        bool hasNewEarIssue = false;
        for (const VerifyIssue& rawIss : aud.issues) {
            if (issuesById.find(rawIss.id) == issuesById.end()) {
                VerifyIssue stored = rawIss;
                stored.trace.clear();
                stored.traceCtl.clear();
                for (const auto& ta : currentTrace) {
                    stored.trace.push_back(ta.label);
                    stored.traceCtl.push_back(ta.ctlCmd);
                }
                issuesById[stored.id] = std::move(stored);
                issueTraces[rawIss.id] = currentTrace;
                ++newIssuesHere;
                if (firstNewKind.empty()) firstNewKind = rawIss.kind;
                if (rawIss.category == "ear") hasNewEarIssue = true;
                reward += (rawIss.severity == "error") ? 2.0f : 0.7f;
                if (cfg.stopOnFirstError && rawIss.severity == "error") stopRequested = true;
            }
        }
        edge.newIssues += newIssuesHere;

        if (newIssuesHere > 0 && !cfg.sheetPath.empty() &&
            static_cast<int>(failurePanels.size()) < cfg.maxCapturedFailures) {
            std::vector<uint8_t> rgba = engine.capturePixels();
            const int w = engine.framePixelWidth();
            const int h = engine.framePixelHeight();
            if (!rgba.empty() && w > 0 && h > 0) {
                eye::EyeVisualizeOptions vopts;
                vopts.mode = aud.hasEyeAudit ? "audit" : "sheet";
                vopts.audit = aud.hasEyeAudit ? &aud.eyeAudit : nullptr;
                vopts.maxPanelDim = 560;
                const std::string lbl = "Step " + std::to_string(aud.state.stepIndex) + ": " + firstNewKind;
                vopts.labels = {lbl};
                eye::EyeImageView view{rgba.data(), w, h, w * 4};
                eye::EyeVisualResult vis = eye::visualizeImages({view}, vopts);
                if (vis.width > 0 && vis.height > 0 && !vis.rgba.empty()) {
                    CapturedFailurePanel panel;
                    panel.image.width = vis.width;
                    panel.image.height = vis.height;
                    panel.image.rgba = std::move(vis.rgba);
                    panel.label = lbl;
                    failurePanels.push_back(std::move(panel));
                }
            }
        }

        if (hasNewEarIssue && aud.hasAudioClip && !cfg.audioSpectrogramPath.empty() &&
            failureAudioClips.size() < 4) {
            failureAudioClips.emplace_back(
                "Step " + std::to_string(aud.state.stepIndex) + ": " + act.label, aud.audioClip);
        }

        edgeRewardSum[{fromHash, act.signature}] += reward;
        return reward;
    }

    struct EnvSnapshot {
        std::shared_ptr<ev::Persistent> jsSnap;
        size_t snapDepth = 0;              // how many of `prefix` had been done when jsSnap was taken
        std::vector<VerifyAction> prefix;
    };

    EnvSnapshot takeEnvSnapshot() {
        EnvSnapshot s;
        s.prefix = currentTrace;
        s.snapDepth = currentTrace.size();
        if (canSnapshot) {
            auto r = ev::call(callbacks.snapshotFn.get(), ev::undefined(), {});
            if (!r.thrown) s.jsSnap = std::make_shared<ev::Persistent>(r.value);
        }
        return s;
    }

    void restoreEnvSnapshot(const EnvSnapshot& s) {
        size_t done = 0;
        if (canSnapshot && s.jsSnap) {
            Value arg = s.jsSnap->get();
            ev::call(callbacks.restoreFn.get(), ev::undefined(), std::span<const Value>(&arg, 1));
            done = s.snapDepth;
        } else if (canReset) {
            ev::call(callbacks.resetFn.get(), ev::undefined(), {});
        } else {
            return;
        }
        engine.advanceTime(16.0);
        engine.flush();
        currentTrace.assign(s.prefix.begin(), s.prefix.begin() + static_cast<std::ptrdiff_t>(done));
        currentState = readState("");
        for (; done < s.prefix.size(); ++done) {
            const VerifyAction& a = s.prefix[done];
            applyVerifyRawAction(engine, docView, a, currentState, callbacks, formalProofs);
            settle();
            currentState = readState(a.label);
            currentTrace.push_back(a);
        }
    }

    // Runs every issue's trace again from the start and says whether the issue
    // came back. Issues found along one trace share its run.
    void replayTraces(const EnvSnapshot& initialSnap) {
        struct Replay {
            std::unordered_set<std::string> seen;
            bool finished = false;
        };
        std::map<std::string, Replay> byTrace;
        for (const bool errors : {true, false}) {
            for (auto& [id, issue] : issuesById) {
                const auto tit = issueTraces.find(id);
                if (tit == issueTraces.end() || (issue.severity == "error") != errors) continue;
                if (tit->second.empty()) {
                    issue.reproduced = true;  // seen in the starting state itself
                    continue;
                }
                std::string key;
                for (const VerifyAction& a : tit->second) key += a.signature + "\x1f" + a.label + "\x1e";
                auto rit = byTrace.find(key);
                if (rit == byTrace.end()) {
                    if (outOfTime()) continue;
                    rit = byTrace.emplace(std::move(key), Replay{}).first;
                    restoreEnvSnapshot(initialSnap);
                    size_t i = 0;
                    for (; i < tit->second.size() && !outOfTime(); ++i) {
                        for (const auto& iss : executeAndAudit(tit->second[i], /*recordGlobal=*/false).issues) {
                            rit->second.seen.insert(iss.id);
                        }
                    }
                    rit->second.finished = i == tit->second.size();
                }
                if (rit->second.seen.count(id)) issue.reproduced = true;
                else if (rit->second.finished) issue.reproduced = false;
            }
        }
    }

    bool reproducesIssue(const EnvSnapshot& initialSnap,
                         const std::vector<VerifyAction>& cand,
                         const std::string& targetIssueId) {
        if (outOfTime()) return false;
        restoreEnvSnapshot(initialSnap);
        for (size_t i = 0; i < cand.size() && !outOfTime(); ++i) {
            StateAuditOutput aud = executeAndAudit(cand[i], /*recordGlobal=*/false);
            for (const auto& iss : aud.issues) {
                if (iss.id == targetIssueId) return true;
            }
        }
        return false;
    }

    void shrinkTraces(const EnvSnapshot& initialSnap) {
        int trialsUsed = 0;
        for (auto& [id, issue] : issuesById) {
            const auto tit = issueTraces.find(id);
            if (tit == issueTraces.end()) continue;
            std::vector<VerifyAction> best = tit->second;

            if (issue.severity == "error" && issue.reproduced.value_or(false) && cfg.shrink && best.size() >= 2 &&
                trialsUsed < cfg.maxShrinkTrials) {
                if (trialsUsed < cfg.maxShrinkTrials) {
                    ++trialsUsed;
                    std::vector<VerifyAction> lastOnly = {best.back()};
                    if (reproducesIssue(initialSnap, lastOnly, id)) best = std::move(lastOnly);
                }
                size_t gran = 2;
                while (best.size() >= 2 && gran <= best.size() && trialsUsed < cfg.maxShrinkTrials) {
                    bool shrunk = false;
                    const size_t chunk = (best.size() + gran - 1) / gran;
                    for (size_t start = 0; start < best.size() && trialsUsed < cfg.maxShrinkTrials; start += chunk) {
                        const size_t end = std::min(best.size(), start + chunk);
                        std::vector<VerifyAction> cand;
                        cand.reserve(best.size() - (end - start));
                        for (size_t i = 0; i < start; ++i) cand.push_back(best[i]);
                        for (size_t i = end; i < best.size(); ++i) cand.push_back(best[i]);
                        if (cand.empty()) continue;
                        ++trialsUsed;
                        if (reproducesIssue(initialSnap, cand, id)) {
                            best = std::move(cand);
                            gran = std::max<size_t>(2, gran - 1);
                            shrunk = true;
                            break;
                        }
                    }
                    if (!shrunk) {
                        if (gran >= best.size()) break;
                        gran = std::min(best.size(), gran * 2);
                    }
                }
                for (int idx = static_cast<int>(best.size()) - 1;
                     idx >= 0 && best.size() > 1 && trialsUsed < cfg.maxShrinkTrials; --idx) {
                    std::vector<VerifyAction> cand;
                    cand.reserve(best.size() - 1);
                    for (size_t j = 0; j < best.size(); ++j) {
                        if (static_cast<int>(j) != idx) cand.push_back(best[j]);
                    }
                    ++trialsUsed;
                    if (reproducesIssue(initialSnap, cand, id)) best = std::move(cand);
                }
            }

            issue.minimalTrace.clear();
            std::ostringstream ctlOss;
            std::ostringstream jsOss;
            jsOss << "// Minimal reproducer for " << issue.id << "\n";
            for (size_t i = 0; i < best.size(); ++i) {
                issue.minimalTrace.push_back(best[i].label);
                if (i > 0) ctlOss << "\n";
                ctlOss << best[i].ctlCmd;
                jsOss << "// Step " << (i + 1) << ": " << best[i].label << "\n";
            }
            issue.reproducerCtl = ctlOss.str();
            issue.reproducerJs = jsOss.str();
        }
    }

    int chooseOnlineUcbAction(const VerifyStateSummary& st, const std::vector<VerifyAction>& legal) {
        if (legal.empty()) return -1;
        const int sVisits = std::max(1, stateVisits[st.stateHash]);
        int bestIdx = 0;
        double bestScore = -1e9;
        for (size_t i = 0; i < legal.size(); ++i) {
            const auto& act = legal[i];
            const auto key = std::make_pair(st.stateHash, act.signature);
            const auto eit = edgeTable.find(key);
            const int n = (eit != edgeTable.end()) ? eit->second.visits : 0;
            double score = 0.0;
            if (act.kind == VerifyAction::Kind::FormalWitness) {
                score = act.isFormalCounterexample ? 100.0 : 40.0;
            } else if (n == 0) {
                const std::string baseSig = act.role + ":" + act.name + ":" + act.selector;
                const bool globallyUntried = (coveredControlSigs.count(baseSig) == 0);
                score = globallyUntried ? 12.0 : 6.0;
                if (act.kind == VerifyAction::Kind::SetText) score += 1.5;
                if (act.kind == VerifyAction::Kind::Key) score -= 2.0;
            } else {
                const double q = edgeRewardSum[key] / static_cast<double>(n);
                score = q + static_cast<double>(cfg.cPuct) * std::sqrt(std::log(static_cast<double>(sVisits) + 1.0) /
                                                                       static_cast<double>(n));
                if (eit->second.toHash == st.stateHash) score -= 2.5;
            }
            score += static_cast<double>(nextRand() & 0xFFu) * 1e-5;
            if (score > bestScore) {
                bestScore = score;
                bestIdx = static_cast<int>(i);
            }
        }
        return bestIdx;
    }

    int countUntriedAt(const VerifyStateSummary& st, const std::vector<VerifyAction>& legal) const {
        int untried = 0;
        for (const auto& a : legal) {
            if (a.kind == VerifyAction::Kind::FormalWitness && !executedFormalSigs.count(a.signature)) {
                ++untried;
            } else if (edgeTable.find({st.stateHash, a.signature}) == edgeTable.end()) {
                ++untried;
            }
        }
        return untried;
    }

    void runMctsWithGenericMcts(const EnvSnapshot& initialSnap) {
        brogameagent::mcts::GenericEnv env;
        env.num_actions = kMaxMctsActions;
        env.snapshot_fn = [this]() -> std::any {
            return std::make_shared<EnvSnapshot>(takeEnvSnapshot());
        };
        env.restore_fn = [this](const std::any& a) {
            auto sp = std::any_cast<std::shared_ptr<EnvSnapshot>>(a);
            if (sp) restoreEnvSnapshot(*sp);
        };
        env.legal_actions_fn = [this]() -> std::vector<int> {
            auto legal = discoverLegal(currentState);
            std::vector<int> out;
            out.reserve(legal.size());
            for (size_t i = 0; i < legal.size(); ++i) out.push_back(static_cast<int>(i));
            return out;
        };
        env.observe_fn = [this]() -> std::vector<float> {
            auto legal = discoverLegal(currentState);
            const float untriedFrac = legal.empty()
                                          ? 0.0f
                                          : static_cast<float>(countUntriedAt(currentState, legal)) /
                                                static_cast<float>(legal.size());
            return {
                untriedFrac,
                currentState.dialogOpen ? 1.0f : 0.0f,
                static_cast<float>(currentTrace.size()) / 16.0f,
                static_cast<float>(currentState.controlCount) / 32.0f,
                static_cast<float>(currentState.minWcag) / 21.0f,
            };
        };
        env.step_fn = [this](int actionIdx) -> brogameagent::mcts::GenericStepResult {
            brogameagent::mcts::GenericStepResult res;
            if (!withinBudget()) { res.done = true; return res; }
            std::vector<VerifyAction> legal = discoverLegal(currentState);
            if (actionIdx < 0 || static_cast<size_t>(actionIdx) >= legal.size()) {
                res.reward = -0.5f;
                res.done = true;
                return res;
            }
            const VerifyAction act = legal[static_cast<size_t>(actionIdx)];
            const std::string fromHash = currentState.stateHash;
            const auto prevIssues = issuesById.size();
            const auto prevStates = visitedStates.size();
            executeAndAudit(act, /*recordGlobal=*/true);
            float r = 0.0f;
            if (visitedStates.size() > prevStates) r += 1.0f;
            if (issuesById.size() > prevIssues) r += 2.0f * static_cast<float>(issuesById.size() - prevIssues);
            if (currentState.stateHash == fromHash && issuesById.size() == prevIssues) r -= 0.35f;
            res.reward = r;
            res.done = !withinBudget();
            return res;
        };

        brogameagent::mcts::GenericMcts mcts(std::move(env));
        brogameagent::mcts::GenericMctsConfig mcfg;
        mcfg.iterations = std::clamp(cfg.mctsIterations, 2, std::max(2, cfg.maxSteps / 2));
        mcfg.c_puct = cfg.cPuct;
        mcfg.gamma = 0.92f;
        mcfg.rollout_depth = std::clamp(cfg.rolloutDepth, 1, 6);
        mcfg.seed = cfg.seed;
        mcts.set_config(mcfg);
        mcts.set_prior_fn([this](const std::vector<float>&, const std::vector<int>& legal) -> std::vector<float> {
            std::vector<float> p(kMaxMctsActions, 0.0f);
            auto acts = discoverLegal(currentState);
            float sum = 0.0f;
            for (int idx : legal) {
                if (idx < 0 || static_cast<size_t>(idx) >= acts.size()) continue;
                const auto& a = acts[static_cast<size_t>(idx)];
                const std::string baseSig = a.role + ":" + a.name + ":" + a.selector;
                const auto eit = edgeTable.find({currentState.stateHash, a.signature});
                float w = 0.25f;
                if (a.kind == VerifyAction::Kind::FormalWitness) {
                    w = a.isFormalCounterexample ? 14.0f : 6.0f;
                } else if (eit == edgeTable.end()) {
                    w = (coveredControlSigs.count(baseSig) == 0) ? 10.0f : 4.5f;
                    if (a.kind == VerifyAction::Kind::Click) w *= 1.3f;
                } else if (eit->second.toHash == currentState.stateHash) {
                    w = 0.05f;
                } else {
                    // Prefer edges leading to states that still have untried controls
                    auto vit = visitedStates.find(eit->second.toHash);
                    if (vit != visitedStates.end()) {
                        auto destLegal = discoverLegal(vit->second);
                        w = countUntriedAt(vit->second, destLegal) > 0 ? 3.5f : 0.1f;
                    }
                }
                p[static_cast<size_t>(idx)] = w;
                sum += w;
            }
            if (sum > 0.0f) {
                for (int idx : legal) p[static_cast<size_t>(idx)] /= sum;
            }
            return p;
        });
        // Leaf curiosity value function: avoids wasteful blind random rollouts
        mcts.set_value_fn([](const std::vector<float>& obs) -> float {
            const float untriedFrac = !obs.empty() ? obs[0] : 0.0f;
            const float dialogBonus = (obs.size() > 1 && obs[1] > 0.5f) ? 0.25f : 0.0f;
            return std::clamp(untriedFrac * 0.75f + dialogBonus, 0.0f, 1.0f);
        });

        int episodeDepth = 0;
        const int maxEpDepth = std::max(3, cfg.rolloutDepth);
        while (withinBudget()) {
            auto curLegal = discoverLegal(currentState);
            const int untriedHere = countUntriedAt(currentState, curLegal);
            if (curLegal.empty()) {
                restoreEnvSnapshot(initialSnap);
                mcts.reset();
                episodeDepth = 0;
                continue;
            }
            // Dynamically size MCTS search budget to untried branching factor at this state
            // so small modal dialogs don't burn iterations repeating 2 buttons.
            mcfg.iterations = std::clamp(std::min(cfg.mctsIterations, std::max(2, untriedHere + 1)),
                                         2, std::max(2, cfg.maxSteps - transitionsRun));
            mcts.set_config(mcfg);
            const int chosen = mcts.search();
            if (!withinBudget() || chosen < 0) break;

            // Prefer an untried legal action at the current state if MCTS visits tied, else pick MCTS winner
            auto legal = discoverLegal(currentState);
            if (static_cast<size_t>(chosen) >= legal.size()) break;
            int execIdx = chosen;
            if (edgeTable.find({currentState.stateHash, legal[static_cast<size_t>(chosen)].signature}) != edgeTable.end()) {
                // If chosen edge is already visited and leads to a state with no untried actions,
                // pick an unvisited action at this state first (frontier completeness).
                const std::string& dstHash = edgeTable[{currentState.stateHash, legal[static_cast<size_t>(chosen)].signature}].toHash;
                auto dvit = visitedStates.find(dstHash);
                const bool dstExhausted = (dvit == visitedStates.end()) ||
                                          (countUntriedAt(dvit->second, discoverLegal(dvit->second)) == 0);
                if (dstExhausted) {
                    const int ucbAlt = chooseOnlineUcbAction(currentState, legal);
                    if (ucbAlt >= 0 && static_cast<size_t>(ucbAlt) < legal.size()) execIdx = ucbAlt;
                }
            }
            executeAndAudit(legal[static_cast<size_t>(execIdx)], /*recordGlobal=*/true);
            mcts.advance_root(execIdx);
            ++episodeDepth;

            auto nextLegal = discoverLegal(currentState);
            if (countUntriedAt(currentState, nextLegal) == 0 || episodeDepth >= maxEpDepth) {
                // Jump directly to a discovered state that still has untried actions, else root!
                bool jumped = false;
                for (const std::string& sh : stateOrder) {
                    auto vit = visitedStates.find(sh);
                    if (vit == visitedStates.end()) continue;
                    if (countUntriedAt(vit->second, discoverLegal(vit->second)) > 0) {
                        EnvSnapshot targetSnap = initialSnap;
                        targetSnap.prefix = shortestTrace[sh];
                        restoreEnvSnapshot(targetSnap);
                        mcts.reset();
                        episodeDepth = 0;
                        jumped = true;
                        break;
                    }
                }
                if (!jumped) {
                    restoreEnvSnapshot(initialSnap);
                    mcts.reset();
                    episodeDepth = 0;
                    break;  // All reachable discovered states' actions have been explored!
                }
            }
        }
        mcts.reset();
    }

    void runBfs() {
        std::deque<EnvSnapshot> q;
        std::unordered_set<std::string> expanded;
        q.push_back(takeEnvSnapshot());
        expanded.insert(currentState.stateHash);

        while (!q.empty() && withinBudget()) {
            EnvSnapshot cur = std::move(q.front());
            q.pop_front();
            restoreEnvSnapshot(cur);
            auto legal = discoverLegal(currentState);
            for (const VerifyAction& a : legal) {
                if (!withinBudget()) break;
                restoreEnvSnapshot(cur);
                executeAndAudit(a, /*recordGlobal=*/true);
                if (expanded.insert(currentState.stateHash).second) {
                    q.push_back(takeEnvSnapshot());
                }
            }
        }
    }

    void runOnlineWalk(bool randomMode) {
        while (withinBudget()) {
            auto legal = discoverLegal(currentState);
            if (legal.empty()) break;
            const int idx = randomMode ? static_cast<int>(nextRand() % legal.size())
                                       : chooseOnlineUcbAction(currentState, legal);
            if (idx < 0 || static_cast<size_t>(idx) >= legal.size()) break;
            executeAndAudit(legal[static_cast<size_t>(idx)], /*recordGlobal=*/true);
        }
    }
};

}  // namespace

VerifyReport runVerifyApp(engine::Engine& engine,
                          const VerifyConfig& cfg,
                          const std::vector<VerifyFormalSpec>& formalSpecs,
                          VerifyCallbacks& callbacks) {
    VerifyReport rep;
    rep.strategy = cfg.strategy;
    const double t0 = util::currentTimeMs();

    // Phase 0: Formal symbolic bitvector-SMT proofs & UI witness action synthesis
    std::vector<VerifyIssue> formalIssues;
    std::vector<VerifyAction> witnessActions;
    if (!formalSpecs.empty()) {
        runVerifyFormal(formalSpecs, rep.formalProofs, formalIssues, witnessActions);
    }

    ExplorerContext ctx{engine, cfg, callbacks, engine::DocumentView{}, rep.formalProofs, std::move(witnessActions)};
    ctx.startWallMs = t0;
    ctx.rngState = cfg.seed;
    ctx.canSnapshot = ev::isFunction(callbacks.snapshotFn.get()) && ev::isFunction(callbacks.restoreFn.get());
    ctx.canReset = ev::isFunction(callbacks.resetFn.get());

    for (auto& fiss : formalIssues) ctx.issuesById[fiss.id] = std::move(fiss);

    // Phase 1: Settle & audit initial State 0, which is where every trace starts:
    // with a reset, the state it leaves, not whatever the app was in.
    {
        VerifierErrorCaptureScope initFaultScope;
        if (ctx.canReset) ev::call(callbacks.resetFn.get(), ev::undefined(), {});
        engine.advanceTime(16.0);
        engine.flush();
        StateAuditOutput initAud = auditCurrentState(
            engine, ctx.docView, cfg, callbacks, nullptr, nullptr, initFaultScope.drain(), nullptr, "", 0);
        ctx.currentState = initAud.state;
        ctx.visitedStates[initAud.state.stateHash] = initAud.state;
        ctx.stateOrder.push_back(initAud.state.stateHash);
        ctx.shortestTrace[initAud.state.stateHash] = {};
        ctx.stateVisits[initAud.state.stateHash] = 1;
        for (const auto& iss : initAud.issues) {
            if (ctx.issuesById.find(iss.id) == ctx.issuesById.end()) {
                ctx.issuesById[iss.id] = iss;
                ctx.issueTraces[iss.id] = {};
            }
        }
        (void)ctx.discoverLegal(ctx.currentState);
    }

    ExplorerContext::EnvSnapshot initialSnap;
    if (ctx.canSnapshot || ctx.canReset) initialSnap = ctx.takeEnvSnapshot();

    // Phase 2: Autonomous State-Space Exploration
    if (cfg.maxSteps > 0 && ctx.withinBudget()) {
        if (cfg.strategy == "bfs" && (ctx.canSnapshot || ctx.canReset)) {
            ctx.runBfs();
        } else if (cfg.strategy == "random") {
            ctx.runOnlineWalk(/*randomMode=*/true);
        } else if (cfg.strategy == "mcts" && (ctx.canSnapshot || ctx.canReset)) {
            ctx.runMctsWithGenericMcts(initialSnap);
        } else {
            ctx.runOnlineWalk(/*randomMode=*/false);
        }
    }

    // Phase 3: Each trace run again, and the errors' that hold shrunk (delta-debugging)
    if (ctx.canReplay()) ctx.replayTraces(initialSnap);
    if (!ctx.issuesById.empty()) ctx.shrinkTraces(initialSnap);
    if (cfg.restoreInitialOnExit && (ctx.canSnapshot || ctx.canReset)) {
        ctx.restoreEnvSnapshot(initialSnap);
    }

    // Phase 4: Visual Contact Sheet & Audio Spectrogram Artifact Export
    if (!cfg.sheetPath.empty() && !ctx.failurePanels.empty()) {
        requireHarnessPathAccess(engine, cfg.sheetPath, true);
        std::vector<eye::EyeImageView> views;
        std::vector<std::string> labels;
        views.reserve(ctx.failurePanels.size());
        labels.reserve(ctx.failurePanels.size());
        for (const auto& p : ctx.failurePanels) {
            views.push_back(p.image.view());
            labels.push_back(p.label);
        }
        eye::EyeVisualizeOptions sopts;
        sopts.mode = "sheet";
        sopts.layout = "grid";
        sopts.labels = labels;
        sopts.maxPanelDim = 560;
        sopts.path = cfg.sheetPath;
        eye::EyeVisualResult sheet = eye::visualizeImages(views, sopts);
        if (!sheet.path.empty()) rep.sheetPath = sheet.path;
    }

    if (!cfg.audioSpectrogramPath.empty() && !ctx.failureAudioClips.empty()) {
        requireHarnessPathAccess(engine, cfg.audioSpectrogramPath, true);
        std::vector<const broaudio::ear::Clip*> ptrs;
        std::vector<std::string> labels;
        for (const auto& [lbl, clip] : ctx.failureAudioClips) {
            ptrs.push_back(&clip);
            labels.push_back(lbl);
        }
        broaudio::ear::SpectrogramImage spec = broaudio::ear::spectrogram(ptrs, labels);
        if (spec.width > 0 && spec.height > 0 && !spec.rgba.empty()) {
            const auto parent = std::filesystem::path(cfg.audioSpectrogramPath).parent_path();
            if (!parent.empty()) std::filesystem::create_directories(parent);
            if (broimage::encode_png_file(cfg.audioSpectrogramPath, spec.rgba.data(), spec.width, spec.height, 4)) {
                rep.audioSpectrogramPath = cfg.audioSpectrogramPath;
            }
        }
    }

    // Assemble final VerifyReport
    rep.statesVisited = static_cast<int>(ctx.visitedStates.size());
    rep.transitionsRun = ctx.transitionsRun;
    rep.controlsDiscovered = static_cast<int>(ctx.allControlSigs.size());
    rep.controlsCovered = static_cast<int>(ctx.coveredControlSigs.size());
    rep.controlCoverage = rep.controlsDiscovered > 0
                              ? std::min(1.0, static_cast<double>(rep.controlsCovered) /
                                                  static_cast<double>(rep.controlsDiscovered))
                              : 1.0;

    for (const std::string& h : ctx.stateOrder) rep.states.push_back(ctx.visitedStates[h]);
    for (const auto& [_, e] : ctx.edgeTable) rep.edges.push_back(e);

    auto tallyCat = [&](const std::string& cat, bool isErr) {
        VerifyCategoryStats* cs = nullptr;
        if (cat == "eye") cs = &rep.catEye;
        else if (cat == "a11y") cs = &rep.catA11y;
        else if (cat == "themes") cs = &rep.catThemes;
        else if (cat == "ear") cs = &rep.catEar;
        else if (cat == "runtime") cs = &rep.catRuntime;
        else cs = &rep.catFormal;
        if (isErr) ++cs->errors;
        else ++cs->warnings;
    };

    for (auto& [_, iss] : ctx.issuesById) {
        const bool isErr = (iss.severity == "error");
        if (isErr) ++rep.errorCount;
        else ++rep.warningCount;
        tallyCat(iss.category, isErr);
        rep.issues.push_back(std::move(iss));
    }

    rep.ok = (rep.errorCount == 0);
    rep.score = std::clamp(100.0 - rep.errorCount * 15.0 - rep.warningCount * 4.0, 0.0, 100.0);
    rep.elapsedMs = util::currentTimeMs() - t0;
    return rep;
}

}  // namespace bro::bronze_host
