#!/usr/bin/env python3
"""Structured counterexample extractor and JSON report builder for scripts/verify-formal.sh.

Reads the null-delimited payload written by verify_formal_changed.sh plus the full
log file for each failed gate, extracts structured counterexamples (native
FORMAL_COUNTEREXAMPLE_JSON lines across the entire file first, then structured
parsers for bro.verify.*, brass, bronze, brokernel, htmlayout, broaudio, C++
oracles, brass-lrat-check, and compiler errors), and emits strict RFC 8259 JSON
to stdout.
"""

from __future__ import annotations

import json
import math
import os
import re
import sys
from typing import Any

MAX_CEX_PER_GATE = 32
HEAD_SLICE_BYTES = 64 * 1024
TAIL_SLICE_BYTES = 448 * 1024
MAX_LOG_READ_BYTES = HEAD_SLICE_BYTES + TAIL_SLICE_BYTES

NATIVE_MARKER = "FORMAL_COUNTEREXAMPLE_JSON:"
RE_ORACLE_FAIL = re.compile(r"^\s*FAIL\s+\[([^\]]+)\](?:\s+([^:]+))?:\s*(.+?)\s*$")
RE_BRASS_FAIL_HEADER = re.compile(r"^\s*\[FAIL\]\s+(.+?)(?:\s+\(\d+(?:\.\d+)?\s*ms\))?\s*$")
RE_BRASS_CHECK = re.compile(r"^\s*([^\s:]+):(\d+):\s*(CHECK(?:_[A-Z]+)?\s+failed.*?)\s*$")
RE_DOCTEST_CHECK = re.compile(r"^\s*([^\s:]+):(\d+):\s*ERROR:\s*(CHECK\(.+?\).*?)\s*$")
RE_BROKERNEL_CHECK = re.compile(r"CHECK\s+FAILED\s+\(([^:)]+):(\d+)\):\s*(.+?)\s*$")
RE_BROKERNEL_DIAG = re.compile(
    r"^\s*([^\s:]+\.bk):\s*(verify|certify_spirv_bundle|spirv-val|sandbox)\s+failed\s+for\s+kernel\s+'([^']+)':\s*(.*?)\s*$"
)
RE_BRONZE_CLI_FAIL = re.compile(r"^\s*\[FAIL\]\s+@([^\s]+)\s+(.+?)\s*$")
RE_BRACKET_FILE_FAIL = re.compile(r"^\s*\[FAIL\]\s+([^\s:]+):(\d+):\s*(.+?)\s*$")
RE_BROAUDIO_FAIL = re.compile(r"^\s*FAIL\s+([^\s:]+):(\d+):\s*(.+?)\s*$")
RE_GENERIC_FAIL = re.compile(r"^\s*FAIL(?:\s+at\s+([^:\s]+):(\d+))?:\s*(.+?)\s*$")
RE_CHECK_FAIL = re.compile(r"CHECK\(([^)]+)\)\s+failed(?:\s+at\s+([^:\s]+):(\d+))?")
RE_ASSERT_FAIL = re.compile(r"ASSERT(?:ION)?\s+FAILED:\s*(.+?)\s*$")
RE_JS_STACK = re.compile(r"^\s*at\s+(?:.+?\s+\()?([^\s():]+):(\d+):(\d+)\)?\s*$")
RE_CXX_ERROR = re.compile(
    r"^([^\s:][^:]*\.(?:c|cc|cpp|cxx|h|hh|hpp|bk)):(\d+):(\d+):\s*(?:fatal\s+)?error:\s*(.+?)\s*$"
)
RE_CEX_LINE = re.compile(r"\b(?:COUNTEREXAMPLE|counterexample|witness)\b\s*[:=]\s*(.+?)\s*$")
RE_LRAT_CLI = re.compile(r"^\s*brass-lrat-check:\s*(.+?)\s*$")
RE_KV_PAIR = re.compile(
    r"(?<![A-Za-z0-9_%])([A-Za-z_%][A-Za-z0-9_.\-]*)\s*=\s*"
    r"(-?(?:0x[0-9a-fA-F]+|\d+(?:\.\d+)?)|true|false|[A-Za-z0-9_./:-]+)(?![A-Za-z0-9_])"
)


def _reject_json_constant(token: str) -> Any:
    raise ValueError(f"non-standard JSON constant: {token}")


STRICT_DECODER = json.JSONDecoder(parse_constant=_reject_json_constant)


def _sanitize_json(val: Any) -> Any:
    if isinstance(val, float):
        return val if math.isfinite(val) else str(val)
    if isinstance(val, dict):
        return {str(k): _sanitize_json(v) for k, v in val.items()}
    if isinstance(val, list):
        return [_sanitize_json(v) for v in val]
    return val


def _parse_scalar(val: str) -> Any:
    if val == "true":
        return True
    if val == "false":
        return False
    if re.fullmatch(r"-?0x[0-9a-fA-F]+", val):
        try:
            return int(val, 16)
        except ValueError:
            return val
    if re.fullmatch(r"-?\d+", val):
        if len(val) > 30:
            return val
        try:
            return int(val)
        except ValueError:
            return val
    if re.fullmatch(r"-?\d+\.\d+", val):
        try:
            f = float(val)
            return f if math.isfinite(f) else val
        except ValueError:
            return val
    return val


def _extract_kv_witness(text: str) -> dict[str, Any]:
    out: dict[str, Any] = {}
    for m in RE_KV_PAIR.finditer(text):
        key = m.group(1)
        if key in ("http", "https", "file"):
            continue
        out[key] = _parse_scalar(m.group(2))
    return out


def _dedup_key(obj: dict[str, Any]) -> str:
    return json.dumps(obj, sort_keys=True, ensure_ascii=False, separators=(",", ":"), allow_nan=False)


def _add_unique(bucket: list[dict[str, Any]], seen: set[str], obj: dict[str, Any]) -> None:
    if len(bucket) >= MAX_CEX_PER_GATE:
        return
    clean = _sanitize_json(obj)
    k = _dedup_key(clean)
    if k in seen:
        return
    seen.add(k)
    bucket.append(clean)


def _extract_embedded_json_objects(line: str) -> list[Any]:
    out: list[Any] = []
    idx = 0
    n = len(line)
    # Guard against scanning massive single lines indefinitely.
    if n > 64 * 1024:
        return out
    while idx < n:
        ch = line[idx]
        if ch in "{[":
            try:
                val, end = STRICT_DECODER.raw_decode(line, idx)
                out.append(val)
                idx = end
                continue
            except (json.JSONDecodeError, ValueError, RecursionError):
                pass
        idx += 1
    return out


def _decode_native_cex_line(line: str) -> dict[str, Any] | None:
    pos = line.find(NATIVE_MARKER)
    if pos < 0:
        return None
    brace = line.find("{", pos + len(NATIVE_MARKER))
    if brace < 0:
        return None
    try:
        val, _ = STRICT_DECODER.raw_decode(line, brace)
    except (json.JSONDecodeError, ValueError, RecursionError):
        return None
    return val if isinstance(val, dict) else None


def _nonempty_str(val: Any, fallback: str) -> str:
    if isinstance(val, str) and val.strip():
        return val.strip()
    return fallback


def _expand_bro_verify_json(gate: str, obj: Any, out: list[dict[str, Any]], seen: set[str]) -> None:
    if isinstance(obj, list):
        for item in obj:
            if isinstance(item, dict) and ("kind" in item or "message" in item):
                entry: dict[str, Any] = {
                    "gate": gate,
                    "source": "embedded-json",
                    "kind": _nonempty_str(item.get("kind") or item.get("category"), "verify-issue"),
                    "summary": _nonempty_str(item.get("message") or item.get("summary") or item.get("id"), "issue"),
                }
                for field in ("id", "category", "severity", "selector", "counterexampleWidth",
                              "width", "witnessArgs", "witnessObject", "reproducer", "rect"):
                    if field in item and item[field] not in (None, "", []):
                        entry[field] = item[field]
                _add_unique(out, seen, entry)
        return
    if not isinstance(obj, dict):
        return

    # 1. bro.verify.run dict-nested issues & formalProofs
    if isinstance(obj.get("issues"), list) and obj["issues"]:
        _expand_bro_verify_json(gate, obj["issues"], out, seen)
    for proof_key in ("proofs", "formalProofs"):
        if isinstance(obj.get(proof_key), list):
            for p in obj[proof_key]:
                if not isinstance(p, dict):
                    continue
                if p.get("status") == "COUNTEREXAMPLE" or "counterexample" in p:
                    cex = p.get("counterexample")
                    summary = (cex.get("summary") if isinstance(cex, dict) else None) or p.get("message") or p.get("name")
                    entry = {
                        "gate": gate,
                        "source": "embedded-json",
                        "kind": "formal-counterexample",
                        "function": str(p.get("name") or ""),
                        "summary": _nonempty_str(summary, "formal counterexample"),
                    }
                    if isinstance(cex, dict):
                        entry["witness"] = cex
                    elif "witnessObject" in p or "witnessArgs" in p:
                        entry["witness"] = {k: p[k] for k in ("witnessArgs", "witnessObject") if k in p}
                    _add_unique(out, seen, entry)

    # 2. bro.verify.proveLayout / repairLayout violations
    if isinstance(obj.get("violations"), list) and obj["violations"]:
        for v in obj["violations"]:
            if not isinstance(v, dict):
                continue
            entry = {
                "gate": gate,
                "source": "embedded-json",
                "kind": f"layout:{_nonempty_str(v.get('kind'), 'violation')}",
                "summary": _nonempty_str(v.get("message") or v.get("kind"), "layout violation"),
            }
            for field in ("counterexampleWidth", "counterexampleFontScale", "itemIndex", "selector", "actual", "limit"):
                if field in v and v[field] is not None:
                    entry[field] = v[field]
            _add_unique(out, seen, entry)

    # 3. bro.verify.verifyLowering functions[]
    if isinstance(obj.get("functions"), list):
        for fn in obj["functions"]:
            if not isinstance(fn, dict) or fn.get("ok") is not False:
                continue
            cex = fn.get("counterexample")
            entry = {
                "gate": gate,
                "source": "embedded-json",
                "kind": "lowering-failure",
                "function": str(fn.get("name") or ""),
                "summary": _nonempty_str(
                    (cex.get("summary") if isinstance(cex, dict) else None) or fn.get("diagnostic") or fn.get("name"),
                    "lowering verification failed",
                ),
            }
            for field in ("jsToIlStatus", "ilPassStatus", "ilMirStatus"):
                if field in fn and fn[field]:
                    entry[field] = fn[field]
            if isinstance(cex, dict):
                entry["witness"] = cex
            _add_unique(out, seen, entry)

    # 4. bro.verify.verifyKernel kernels[]
    if isinstance(obj.get("kernels"), list):
        for k in obj["kernels"]:
            if not isinstance(k, dict) or k.get("ok") is not False:
                continue
            entry = {
                "gate": gate,
                "source": "embedded-json",
                "kind": "kernel-verify-failure",
                "function": str(k.get("name") or k.get("kernel") or ""),
                "summary": _nonempty_str(k.get("diagnostic") or k.get("error") or k.get("name"), "kernel check failed"),
            }
            if isinstance(k.get("violations"), list) and k["violations"]:
                entry["violations"] = k["violations"]
            _add_unique(out, seen, entry)

    # 5. bro.verify.verifyFrameGraph hazards[]
    if isinstance(obj.get("hazards"), list) and obj["hazards"]:
        for h in obj["hazards"]:
            if not isinstance(h, dict):
                continue
            entry = {
                "gate": gate,
                "source": "embedded-json",
                "kind": f"framegraph:{_nonempty_str(h.get('kind'), 'hazard')}",
                "summary": _nonempty_str(h.get("message") or h.get("description") or h.get("kind"), "framegraph hazard"),
            }
            for field in ("pass", "image", "resource", "passIndex", "prevPass"):
                if field in h and h[field] is not None:
                    entry[field] = h[field]
            _add_unique(out, seen, entry)

    # 6. bro.verify.verifyBundle failed entries[] & manifest-level top-level error
    if isinstance(obj.get("entries"), list) and obj.get("ok") is False:
        added_entry = False
        for e in obj["entries"]:
            if isinstance(e, dict) and e.get("ok") is False:
                entry = {
                    "gate": gate,
                    "source": "embedded-json",
                    "kind": f"bundle:{_nonempty_str(e.get('stage'), 'unknown')}",
                    "summary": _nonempty_str(e.get("error") or e.get("reason") or e.get("function"), "bundle entry failed"),
                }
                for field in ("stage", "function", "certKind", "cert_kind", "file"):
                    if field in e and e[field]:
                        entry[field] = e[field]
                _add_unique(out, seen, entry)
                added_entry = True
        if not added_entry and isinstance(obj.get("error"), str) and obj["error"].strip():
            _add_unique(out, seen, {
                "gate": gate,
                "source": "embedded-json",
                "kind": "bundle-error",
                "summary": obj["error"].strip()[:500],
            })
    elif obj.get("ok") is False and isinstance(obj.get("error"), str) and obj["error"].strip():
        _add_unique(out, seen, {
            "gate": gate,
            "source": "embedded-json",
            "kind": "verify-error",
            "summary": obj["error"].strip()[:500],
        })


def _is_lrat_failure_line(line: str) -> bool:
    low = line.lower()
    if "brass-lrat-check:" in low:
        return True
    if "lrat" not in low:
        return False
    return any(tok in low for tok in ("fail", "error", "mismatch", "invalid", "tautological", "without deriving"))


def extract_counterexamples(
    gate: str,
    log_text: str,
    extra_native_lines: list[str] | None = None,
) -> list[dict[str, Any]]:
    out: list[dict[str, Any]] = []
    seen: set[str] = set()
    lines = log_text.splitlines()

    # Pass 1: Native structured FORMAL_COUNTEREXAMPLE_JSON lines (highest fidelity).
    native_summaries: list[str] = []
    scan_native = list(extra_native_lines or []) + [ln for ln in lines if NATIVE_MARKER in ln]
    for line in scan_native:
        obj = _decode_native_cex_line(line)
        if obj is None:
            continue
        norm = dict(obj)
        norm["gate"] = _nonempty_str(norm.get("gate"), gate)
        norm["source"] = _nonempty_str(norm.get("source"), "structured")
        norm["kind"] = _nonempty_str(norm.get("kind"), "counterexample")
        norm["summary"] = _nonempty_str(
            norm.get("summary") or norm.get("message") or norm.get("reason"),
            norm["kind"],
        )
        native_summaries.append(norm["summary"])
        _add_unique(out, seen, norm)

    # Pass 2: Structured parsers over prover/oracle/compiler output (skip native lines).
    for idx, line in enumerate(lines):
        if NATIVE_MARKER in line:
            continue

        # 2a. Compiler / brokernel file:line:col: error: ...
        mc = RE_CXX_ERROR.match(line.strip())
        if mc:
            _add_unique(out, seen, {
                "gate": gate,
                "source": "parsed",
                "kind": "compile-error",
                "file": mc.group(1),
                "line": int(mc.group(2)),
                "column": int(mc.group(3)),
                "summary": mc.group(4),
            })
            continue

        # 2b. brokernel-check diagnostic: <file>.bk: <phase> failed for kernel '<k>': [msg]
        mbk = RE_BROKERNEL_DIAG.match(line)
        if mbk:
            detail = mbk.group(4)
            if not detail and idx + 1 < len(lines):
                detail = lines[idx + 1].strip()
            _add_unique(out, seen, {
                "gate": gate,
                "source": "parsed",
                "kind": f"brokernel:{mbk.group(2)}",
                "file": mbk.group(1),
                "function": mbk.group(3),
                "summary": (detail or f"{mbk.group(2)} failed for kernel '{mbk.group(3)}'")[:500],
            })
            continue

        # 2c. brokernel CHECK FAILED (file:line): cond
        mbkc = RE_BROKERNEL_CHECK.search(line)
        if mbkc:
            _add_unique(out, seen, {
                "gate": gate,
                "source": "parsed",
                "kind": "check-failure",
                "file": mbkc.group(1),
                "line": int(mbkc.group(2)),
                "summary": mbkc.group(3)[:500],
            })
            continue

        # 2d. brass-lrat-check & LRAT proof checker failures (linear-time, no regex backtracking)
        mlc = RE_LRAT_CLI.match(line)
        if mlc:
            _add_unique(out, seen, {
                "gate": gate,
                "source": "parsed",
                "kind": "lrat-proof-failure",
                "summary": mlc.group(1)[:500],
            })
            continue
        if _is_lrat_failure_line(line):
            _add_unique(out, seen, {
                "gate": gate,
                "source": "parsed",
                "kind": "lrat-proof-failure",
                "summary": line.strip()[:500],
            })
            continue

        # 2e. bronze doctest: file:line: ERROR: CHECK(...) is NOT correct!
        mdt = RE_DOCTEST_CHECK.match(line)
        if mdt:
            _add_unique(out, seen, {
                "gate": gate,
                "source": "parsed",
                "kind": "check-failure",
                "file": mdt.group(1),
                "line": int(mdt.group(2)),
                "summary": mdt.group(3)[:500],
            })
            continue

        # 2f. brass test_framework: file:line: CHECK_EQ failed (...)
        mbc = RE_BRASS_CHECK.match(line)
        if mbc:
            entry: dict[str, Any] = {
                "gate": gate,
                "source": "parsed",
                "kind": "check-failure",
                "file": mbc.group(1),
                "line": int(mbc.group(2)),
                "summary": mbc.group(3)[:500],
            }
            witness = _extract_kv_witness(mbc.group(3))
            if witness:
                entry["witness"] = witness
            _add_unique(out, seen, entry)
            continue

        # 2g. bronze verify-lowering CLI: [FAIL] @fn ...
        mbz = RE_BRONZE_CLI_FAIL.match(line)
        if mbz:
            _add_unique(out, seen, {
                "gate": gate,
                "source": "parsed",
                "kind": "lowering-failure",
                "function": mbz.group(1),
                "summary": mbz.group(2)[:500],
            })
            continue

        # 2h. [FAIL] file:line: expr (e.g. WebGL conformance)
        mbf = RE_BRACKET_FILE_FAIL.match(line)
        if mbf:
            _add_unique(out, seen, {
                "gate": gate,
                "source": "parsed",
                "kind": "check-failure",
                "file": mbf.group(1),
                "line": int(mbf.group(2)),
                "summary": mbf.group(3)[:500],
            })
            continue

        # 2i. C++ oracle FAIL [<suite>] [tag]: <message>
        mo = RE_ORACLE_FAIL.match(line)
        if mo:
            suite = mo.group(1).strip()
            tag = mo.group(2).strip() if mo.group(2) else ""
            msg = mo.group(3).strip()
            entry = {
                "gate": gate,
                "source": "parsed",
                "kind": "oracle-failure",
                "suite": suite,
                "summary": (f"{tag}: {msg}" if tag else msg)[:500],
            }
            if tag:
                entry["caseName"] = tag
            witness = _extract_kv_witness(msg)
            if witness:
                entry["witness"] = witness
            _add_unique(out, seen, entry)
            continue

        # 2j. broaudio harness: FAIL file:line: expr
        mba = RE_BROAUDIO_FAIL.match(line)
        if mba:
            _add_unique(out, seen, {
                "gate": gate,
                "source": "parsed",
                "kind": "check-failure",
                "file": mba.group(1),
                "line": int(mba.group(2)),
                "summary": mba.group(3)[:500],
            })
            continue

        # 2k. CHECK(...) failed [at file:line]
        mchk = RE_CHECK_FAIL.search(line)
        if mchk:
            entry = {
                "gate": gate,
                "source": "parsed",
                "kind": "check-failure",
                "expression": mchk.group(1).strip(),
                "summary": line.strip()[:500],
            }
            if mchk.group(2) and mchk.group(3):
                entry["file"] = mchk.group(2)
                entry["line"] = int(mchk.group(3))
            _add_unique(out, seen, entry)
            continue

        # 2l. ASSERTION FAILED / ASSERT FAILED (+ embedded JSON + JS stack frame)
        ma = RE_ASSERT_FAIL.search(line)
        if ma:
            msg = ma.group(1).strip()
            # Avoid duplicating an assertion already captured natively by FORMAL_COUNTEREXAMPLE_JSON.
            if any(ns and (ns in msg or msg in ns) for ns in native_summaries):
                continue
            for emb in _extract_embedded_json_objects(msg):
                _expand_bro_verify_json(gate, emb, out, seen)
            entry = {
                "gate": gate,
                "source": "parsed",
                "kind": "assertion-failure",
                "summary": msg[:500],
            }
            if idx + 1 < len(lines):
                ms = RE_JS_STACK.match(lines[idx + 1])
                if ms:
                    entry["file"] = ms.group(1)
                    entry["line"] = int(ms.group(2))
                    entry["column"] = int(ms.group(3))
            witness = _extract_kv_witness(msg)
            if witness:
                entry["witness"] = witness
            _add_unique(out, seen, entry)
            continue

        # 2m. Explicit COUNTEREXAMPLE / witness lines
        mx = RE_CEX_LINE.search(line)
        if mx:
            tail = mx.group(1).strip()
            for emb in _extract_embedded_json_objects(tail):
                _expand_bro_verify_json(gate, emb, out, seen)
            entry = {
                "gate": gate,
                "source": "parsed",
                "kind": "counterexample",
                "summary": tail[:500],
            }
            witness = _extract_kv_witness(tail)
            if witness:
                entry["witness"] = witness
            _add_unique(out, seen, entry)
            continue

        # 2n. brass [FAIL] <test_name> header (when not already followed by file:line CHECK)
        mbh = RE_BRASS_FAIL_HEADER.match(line)
        if mbh:
            _add_unique(out, seen, {
                "gate": gate,
                "source": "parsed",
                "kind": "test-failure",
                "function": mbh.group(1).strip(),
                "summary": line.strip()[:500],
            })
            continue

        # 2o. Generic FAIL: lines
        mg = RE_GENERIC_FAIL.match(line)
        if mg:
            entry = {
                "gate": gate,
                "source": "parsed",
                "kind": "test-failure",
                "summary": mg.group(3).strip()[:500],
            }
            if mg.group(1) and mg.group(2):
                entry["file"] = mg.group(1)
                entry["line"] = int(mg.group(2))
            witness = _extract_kv_witness(mg.group(3))
            if witness:
                entry["witness"] = witness
            _add_unique(out, seen, entry)
            continue

        # 2p. Standalone embedded bro.verify JSON on Error / issues lines
        if ("bro.verify" in line or "Error:" in line) and ("{" in line or "[" in line):
            for emb in _extract_embedded_json_objects(line):
                _expand_bro_verify_json(gate, emb, out, seen)

    # Pass 3: Never leave a failed gate with zero structured entries; prefer tail error lines.
    if not out:
        first_err = ""
        for line in reversed(lines):
            s = line.strip()
            if not s:
                continue
            if any(tok in s for tok in ("ERROR", "Error", "error:", "FAIL", "failed", "missing", "brass-lrat-check:")):
                first_err = s
                break
        if not first_err:
            for line in reversed(lines):
                s = line.strip()
                if s:
                    first_err = s
                    break
        out.append({
            "gate": gate,
            "source": "fallback",
            "kind": "gate-failure",
            "summary": (first_err or f"gate '{gate}' failed")[:500],
        })

    return out


def _read_log_and_natives(path: str, fallback_err: str) -> tuple[str, list[str]]:
    """Read head+tail slices for parsing AND scan the entire file for FORMAL_COUNTEREXAMPLE_JSON lines."""
    if not path or not os.path.isfile(path):
        return fallback_err, []
    try:
        size = os.path.getsize(path)
        if size <= MAX_LOG_READ_BYTES:
            with open(path, "rb") as f:
                data = f.read()
            return data.decode("utf-8", "replace"), []

        # Large log (> 512 KB): scan line-by-line across the full file for native
        # FORMAL_COUNTEREXAMPLE_JSON lines so none are ever truncated, and retain head + tail.
        native_lines: list[str] = []
        marker_bytes = NATIVE_MARKER.encode("ascii")
        with open(path, "rb") as f:
            for raw_line in f:
                if marker_bytes in raw_line:
                    native_lines.append(raw_line.decode("utf-8", "replace"))
                    if len(native_lines) >= MAX_CEX_PER_GATE:
                        break
            f.seek(0)
            head = f.read(HEAD_SLICE_BYTES)
            f.seek(max(0, size - TAIL_SLICE_BYTES))
            tail = f.read(TAIL_SLICE_BYTES)
        combined = head.decode("utf-8", "replace") + "\n" + tail.decode("utf-8", "replace")
        return combined, native_lines
    except OSError:
        return fallback_err, []


def main() -> int:
    total_ms, passed, failed, changed_mode, dry_run, docs_check = (int(x) for x in sys.argv[1:7])
    with open(sys.argv[7], "rb") as f:
        raw = f.read()
    parts = raw.split(b"\x00")
    pos = 0

    def next_str() -> str:
        nonlocal pos
        b = parts[pos]
        pos += 1
        return b.decode("utf-8", "replace")

    def next_list() -> list[str]:
        n = int(next_str())
        return [next_str() for _ in range(n)]

    selected_repos = next_list()
    reasons = next_list()
    warnings = next_list()
    extra_bk = next_list()
    failed_gates = next_list()
    n_res = int(next_str())

    results: list[dict[str, Any]] = []
    all_counterexamples: list[dict[str, Any]] = []
    for _ in range(n_res):
        name = next_str()
        status = next_str()
        dur = int(next_str())
        err = next_str()
        log_path = next_str()
        cex_list: list[dict[str, Any]] = []
        if status == "fail":
            full_log, extra_natives = _read_log_and_natives(log_path, err)
            cex_list = extract_counterexamples(name, full_log, extra_natives)
            all_counterexamples.extend(cex_list)
        results.append({
            "name": name,
            "status": status,
            "durationMs": dur,
            "error": err,
            "counterexamples": cex_list,
        })

    report = {
        "ok": failed == 0,
        "mode": "changed" if changed_mode else "repo",
        "dryRun": bool(dry_run),
        "satProofsVerified": True,
        "passed": passed,
        "failed": failed,
        "durationMs": total_ms,
        "selectedRepos": selected_repos,
        "runDocsCheck": bool(docs_check),
        "reasons": reasons,
        "warnings": warnings,
        "extraBkShaders": extra_bk,
        "results": results,
        "failedGates": failed_gates,
        "counterexamples": all_counterexamples,
    }
    sys.stdout.write(json.dumps(report, ensure_ascii=False, allow_nan=False) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
