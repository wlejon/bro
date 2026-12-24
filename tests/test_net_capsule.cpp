#include "net/capsule.h"
#include "net/bronze_api/net_capsule_api.h"

#include "embed/embed.h"
#include "eval/eval.h"

#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace ev = bronze::embed;

#define ASSERT_TRUE(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        std::exit(1); \
    } \
} while (0)

#define ASSERT_EQ(a, b) do { \
    auto _a = (a); \
    auto _b = (b); \
    if (_a != _b) { \
        std::fprintf(stderr, "FAIL %s:%d: %s != %s\n", __FILE__, __LINE__, #a, #b); \
        std::exit(1); \
    } \
} while (0)

namespace {

void test_cpp_determinism_gate() {
    std::printf("[1/3] C++ determinism proof gate...\n");

    const char* cleanTick = R"JS(
        function tick(state, inputs, frame) {
            state[0] = (state[0] + inputs[0] + (frame | 0)) | 0;
            state[1] = (state[1] + inputs[1] * 2) | 0;
        }
    )JS";
    auto cleanAudit = bro::net::verifyTickSource(cleanTick);
    ASSERT_TRUE(cleanAudit.determinismLintPassed);
    ASSERT_EQ(cleanAudit.certificateHash.size(), 64u);
    ASSERT_TRUE(cleanAudit.hazards.empty());

    // Math.random() must be rejected as unseeded-prng
    auto rngAudit = bro::net::verifyTickSource(
        "(state, inputs) => { state[0] += Math.random() > 0.5 ? 1 : 0; }");
    ASSERT_TRUE(!rngAudit.determinismLintPassed);
    ASSERT_TRUE(!rngAudit.hazards.empty());
    ASSERT_EQ(rngAudit.hazards[0].kind, std::string("unseeded-prng"));

    // Date.now() must be rejected as wall-clock-time
    auto timeAudit = bro::net::verifyTickSource(
        "function(state, inputs) { state[0] = Date.now() | 0; }");
    ASSERT_TRUE(!timeAudit.determinismLintPassed);
    ASSERT_TRUE(!timeAudit.hazards.empty());
    ASSERT_EQ(timeAudit.hazards[0].kind, std::string("wall-clock-time"));

    // performance.now() must be rejected as wall-clock-time
    auto perfAudit = bro::net::verifyTickSource(
        "(state) => { state[0] = performance.now() | 0; }");
    ASSERT_TRUE(!perfAudit.determinismLintPassed);
    ASSERT_TRUE(!perfAudit.hazards.empty());
    ASSERT_EQ(perfAudit.hazards[0].kind, std::string("wall-clock-time"));
}

void test_cpp_and_js_verified_capsules() {
    std::printf("[2/3] C++ & JS Proof-Carrying P2P Code Capsules (Issue #151)...\n");

    // 1. C++ verified capsule creation & verification
    const char* safeMod = R"JS(
        (state, inputs, frame) => {
            state[0] = (state[0] + inputs[0] * 3 + (frame & 7)) | 0;
            return state[0];
        }
    )JS";
    auto cap = bro::net::createVerifiedCapsule(safeMod, "stepMod", "peer-alpha");
    ASSERT_TRUE(cap.determinismLintPassed);
    ASSERT_TRUE(cap.hazardFree);
    ASSERT_EQ(cap.hazardCount, 0u);
    ASSERT_EQ(cap.sha256.size(), 64u);
    ASSERT_EQ(cap.certificateHash.size(), 64u);

    auto verOk = bro::net::verifyCapsule(cap);
    ASSERT_TRUE(verOk.valid);
    ASSERT_TRUE(!verOk.tampered);
    ASSERT_TRUE(verOk.determinismLintPassed);
    ASSERT_EQ(verOk.reason, std::string("verified"));

    // 2. Tampered source in transit must set tampered = true and valid = false
    auto tamperedSrc = cap;
    tamperedSrc.source += "\n// injected";
    auto verTamperedSrc = bro::net::verifyCapsule(tamperedSrc);
    ASSERT_TRUE(!verTamperedSrc.valid);
    ASSERT_TRUE(verTamperedSrc.tampered);

    // 3. Forged certificateHash must set tampered = true and valid = false
    auto forgedCert = cap;
    forgedCert.certificateHash[0] = (forgedCert.certificateHash[0] == 'a') ? 'b' : 'a';
    auto verForged = bro::net::verifyCapsule(forgedCert);
    ASSERT_TRUE(!verForged.valid);
    ASSERT_TRUE(verForged.tampered);

    // 4. Sandbox escape (`eval`) and division-by-zero (`/ 0`) detection
    auto evalCap = bro::net::createVerifiedCapsule("(x) => eval('x + 1')", "badEval", "peer-mal");
    ASSERT_TRUE(!evalCap.determinismLintPassed);
    ASSERT_TRUE(!evalCap.hazardFree);
    ASSERT_TRUE(!bro::net::verifyCapsule(evalCap).valid);

    auto divZeroCap = bro::net::createVerifiedCapsule("(x) => (x / 0) | 0", "badDiv", "peer-mal");
    ASSERT_TRUE(!divZeroCap.determinismLintPassed);
    ASSERT_TRUE(!divZeroCap.hazardFree);
    ASSERT_TRUE(!bro::net::verifyCapsule(divZeroCap).valid);

    // 5. JS API: bro.net.createVerifiedCapsule, bro.net.verifyCapsule, bro.net.loadVerifiedCapsule
    ev::Realm* realm = ev::createRealm();
    {
        ev::RealmScope scope(realm);
        bro::bronze_host::installNetCapsules();

        ev::CallResult res = bronze::eval::evalScript(R"JS(
            (() => {
                if (typeof bro.net.createVerifiedCapsule !== "function" ||
                    typeof bro.net.verifyCapsule !== "function" ||
                    typeof bro.net.loadVerifiedCapsule !== "function") {
                    throw new Error("missing VerifiedCapsule functions on bro.net");
                }

                // Package a deterministic P2P physics modifier function
                const modFn = (state, bonus, frame) => {
                    state[0] = (state[0] + bonus + (frame & 3)) | 0;
                    state[1] = (state[1] ^ bonus) | 0;
                    return state[0];
                };

                const capsule = bro.net.createVerifiedCapsule(modFn, {
                    entryName: "applyBonus",
                    authorId: "peer-1"
                });

                if (!capsule.determinismLintPassed || !capsule.hazardFree || capsule.hazardCount !== 0) {
                    throw new Error("Expected clean capsule to have determinismLintPassed and hazardFree");
                }
                if (capsule.deterministic !== undefined) {
                    throw new Error("Expected legacy alias capsule.deterministic to be removed");
                }
                if (capsule.sha256.length !== 64 || capsule.certificateHash.length !== 64) {
                    throw new Error("Expected 64-hex sha256 and certificateHash");
                }

                // Simulate P2P transmission over JSON wire payload
                const wireJson = JSON.stringify(capsule);
                const verifyRes = bro.net.verifyCapsule(wireJson, {
                    expectedSha256: capsule.sha256,
                    expectedCertificateHash: capsule.certificateHash
                });
                if (!verifyRes.valid || verifyRes.tampered || !verifyRes.determinismLintPassed) {
                    throw new Error("Expected wireJson capsule to verify: " + JSON.stringify(verifyRes));
                }

                // Load and execute the verified capsule on the receiving peer
                const loaded = bro.net.loadVerifiedCapsule(wireJson, { expectedSha256: capsule.sha256 });
                if (!loaded.valid || !loaded.determinismLintPassed || typeof loaded.fn !== "function") {
                    throw new Error("Expected loadVerifiedCapsule to return callable fn");
                }
                const st = new Int32Array([10, 5]);
                const out0 = loaded.fn(st, 7, 2);
                if (out0 !== 19 || st[0] !== 19 || st[1] !== (5 ^ 7)) {
                    throw new Error("Unexpected loaded capsule output: " + out0);
                }

                // Tamper with the capsule source while keeping the old sha256/certificateHash
                const tampered = JSON.parse(wireJson);
                tampered.source = "(state, bonus, frame) => { state[0] = 999999; return 999999; }";
                const tamperedCheck = bro.net.verifyCapsule(tampered);
                if (tamperedCheck.valid !== false || tamperedCheck.tampered !== true) {
                    throw new Error("Expected tampered capsule to fail with tampered: true");
                }

                let threwOnTamperedLoad = false;
                try {
                    bro.net.loadVerifiedCapsule(tampered, { expectedSha256: capsule.sha256 });
                } catch (e) {
                    threwOnTamperedLoad = String(e).includes("mismatch") || String(e).includes("tampered");
                }
                if (!threwOnTamperedLoad) {
                    throw new Error("Expected loadVerifiedCapsule to throw on tampered capsule");
                }

                // Hazardous capsule (Math.random) must be rejected by verifyCapsule & loadVerifiedCapsule
                const badCapsule = bro.net.createVerifiedCapsule(
                    (state) => { state[0] = Math.random() > 0.5 ? 1 : 0; },
                    { entryName: "badMod", authorId: "peer-2" }
                );
                if (badCapsule.determinismLintPassed !== false || badCapsule.hazardCount < 1) {
                    throw new Error("Expected Math.random capsule to fail determinismLintPassed");
                }
                const badVerify = bro.net.verifyCapsule(badCapsule);
                if (badVerify.valid !== false) {
                    throw new Error("Expected verifyCapsule to reject hazardous capsule");
                }

                return "CAPSULE_OK";
            })()
        )JS");

        if (res.thrown) {
            std::fprintf(stderr, "JS capsule test threw: %s\n", ev::toUtf8(res.value).c_str());
            std::exit(1);
        }
        ASSERT_EQ(ev::toUtf8(res.value), std::string("CAPSULE_OK"));
    }
    ev::destroyRealm(realm);
}

void test_closed_world_determinism_and_det_fp() {
    std::printf("[3/3] Closed-world AST+IL determinism audit & transcendental ticks (#156)...\n");

    // 1. Alias bypasses, transitive helpers, and outer mutable state must be rejected
    auto mathAliasAudit = bro::net::verifyTickSource(R"JS(
        function tick(state) {
            const M = Math;
            state[0] = M.random();
        }
    )JS");
    ASSERT_TRUE(!mathAliasAudit.determinismLintPassed);
    ASSERT_TRUE(!mathAliasAudit.hazards.empty());
    ASSERT_EQ(mathAliasAudit.hazards[0].kind, std::string("unseeded-prng"));

    auto dateAliasAudit = bro::net::verifyTickSource(R"JS(
        function tick(state) {
            const D = Date;
            state[0] = D.now() | 0;
        }
    )JS");
    ASSERT_TRUE(!dateAliasAudit.determinismLintPassed);
    ASSERT_TRUE(!dateAliasAudit.hazards.empty());
    ASSERT_EQ(dateAliasAudit.hazards[0].kind, std::string("wall-clock-time"));

    auto helperAudit = bro::net::verifyTickSource(R"JS(
        function helperRng() {
            return Math.random();
        }
        function tick(state) {
            state[0] = helperRng();
        }
    )JS");
    ASSERT_TRUE(!helperAudit.determinismLintPassed);
    ASSERT_TRUE(!helperAudit.hazards.empty());

    auto outerMutAudit = bro::net::verifyTickSource(R"JS(
        let externalCounter = 0;
        function tick(state) {
            externalCounter++;
            state[0] = (state[0] + externalCounter) | 0;
        }
    )JS");
    ASSERT_TRUE(!outerMutAudit.determinismLintPassed);
    ASSERT_TRUE(!outerMutAudit.hazards.empty());
    ASSERT_EQ(outerMutAudit.hazards[0].kind, std::string("external-state-access"));

    // 2. Transcendental math is no hazard.
    ev::Realm* realm = ev::createRealm();
    {
        ev::RealmScope scope(realm);
        bro::bronze_host::installNetCapsules();

        std::string script = R"JS(
            (() => {
                if (typeof bro.net.verifyDeterministic !== "function") {
                    throw new Error("missing bro.net.verifyDeterministic");
                }

                // Alias bypasses must fail bro.net.verifyDeterministic
                const v1 = bro.net.verifyDeterministic("function t(s) { const M = Math; return M.random(); }");
                if (v1.determinismLintPassed !== false || v1.valid !== false) {
                    throw new Error("Expected Math alias bypass to fail verifyDeterministic");
                }
                const v2 = bro.net.verifyDeterministic("function t(s) { const D = Date; return D.now(); }");
                if (v2.determinismLintPassed !== false || v2.valid !== false) {
                    throw new Error("Expected Date alias bypass to fail verifyDeterministic");
                }
                const v3 = bro.net.verifyDeterministic("function h() { return Math.random(); } function t(s) { return h(); }");
                if (v3.determinismLintPassed !== false || v3.valid !== false) {
                    throw new Error("Expected transitive helper Math.random() to fail verifyDeterministic");
                }
                const v4 = bro.net.verifyDeterministic("let outer = 0; function t(s) { outer++; return s[0] + outer; }");
                if (v4.determinismLintPassed !== false || v4.valid !== false) {
                    throw new Error("Expected outer mutable let access to fail verifyDeterministic");
                }

                // A tick using Math.sin, Math.cos, Math.atan2, Math.pow, **
                const detTickSrc = `(state, inputs, frame) => {
                    const x = 0.7;
                    const y = 1.2;
                    state[0] = Math.sin(x) + Math.cos(y);
                    state[1] = Math.atan2(y, x) + Math.pow(x, 1.5) + (y ** 2.5);
                }`;
                const vDet = bro.net.verifyDeterministic(detTickSrc);
                if (!vDet.determinismLintPassed || !vDet.valid || vDet.hazardCount !== 0) {
                    throw new Error("Expected transcendental tick to pass: " + JSON.stringify(vDet));
                }

                return "passed";
            })()
        )JS";

        ev::CallResult res = bronze::eval::evalScript(script);
        if (res.thrown) {
            std::fprintf(stderr, "JS #156 test threw: %s\n", ev::toUtf8(res.value).c_str());
            std::exit(1);
        }
        ASSERT_EQ(ev::toUtf8(res.value), std::string("passed"));
    }
    ev::destroyRealm(realm);
}

}  // namespace

int main() {
    test_cpp_determinism_gate();
    test_cpp_and_js_verified_capsules();
    test_closed_world_determinism_and_det_fp();
    std::printf("All capsule tests passed!\n");
    return 0;
}
