// Structured JSON serialization for @view snapshots and incremental diffs
// (engine/agent_view.h). Pure: no DOM, no engine, tested alongside agent_view.cpp.

#include "engine/agent_view.h"

#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::engine::view {

namespace {

void appendJsonStr(std::string& out, std::string_view s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    out.push_back('"');
}

void appendNum(std::string& out, float v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f", v);
    out += buf;
}

bool isToastRole(const std::string& role) {
    return role == "alert" || role == "status" || role == "log";
}

// Compute modal scope ("main" | "dialog" | "toast") per item from Snapshot nesting depth.
std::vector<const char*> computeScopes(const Snapshot& snap) {
    std::vector<const char*> scopes(snap.size(), "main");
    int dialogDepth = -1;
    int toastDepth = -1;
    for (size_t i = 0; i < snap.size(); ++i) {
        const Item& it = snap[i];
        if (it.isWindow()) {
            dialogDepth = -1;
            toastDepth = -1;
            scopes[i] = "window";
            continue;
        }
        if (dialogDepth >= 0 && it.depth <= dialogDepth) dialogDepth = -1;
        if (toastDepth >= 0 && it.depth <= toastDepth) toastDepth = -1;

        if (dialogDepth >= 0 && it.depth > dialogDepth) scopes[i] = "dialog";
        else if (toastDepth >= 0 && it.depth > toastDepth) scopes[i] = "toast";
        else if (it.role == "dialog") scopes[i] = "dialog";
        else if (isToastRole(it.role)) scopes[i] = "toast";
        else scopes[i] = "main";

        if (it.role == "dialog") dialogDepth = it.depth;
        else if (isToastRole(it.role) && toastDepth < 0) toastDepth = it.depth;
    }
    return scopes;
}

void appendWindowJson(std::string& out, const Item& it) {
    out += "{\"handle\":";
    appendJsonStr(out, it.handle);
    out += ",\"appId\":";
    appendJsonStr(out, it.role);
    out += ",\"title\":";
    appendJsonStr(out, it.name);
    out += ",\"flags\":";
    appendJsonStr(out, it.flags);
    out += ",\"focused\":";
    out += (it.flags.find('*') != std::string::npos) ? "true" : "false";
    if (!it.extra.empty()) {
        out += ",\"extra\":";
        appendJsonStr(out, it.extra);
    }
    if (it.hasRect) {
        out += ",\"rect\":{\"x\":";
        appendNum(out, it.x);
        out += ",\"y\":";
        appendNum(out, it.y);
        out += ",\"w\":";
        appendNum(out, it.w);
        out += ",\"h\":";
        appendNum(out, it.h);
        out += "}";
    }
    out += "}";
}

void appendItemJson(std::string& out, const Item& it, const char* scope, bool rects) {
    const bool enabled = it.flags.find('!') == std::string::npos;
    const bool selected = it.flags.find('*') != std::string::npos;
    const bool focused = it.flags.find('@') != std::string::npos;
    const bool expanded = it.flags.find('^') != std::string::npos;

    out += "{\"handle\":";
    appendJsonStr(out, it.handle);
    out += ",\"depth\":" + std::to_string(it.depth);
    out += ",\"role\":";
    appendJsonStr(out, it.role);
    out += ",\"flags\":";
    appendJsonStr(out, it.flags);
    out += ",\"scope\":";
    appendJsonStr(out, scope);
    out += ",\"inDialog\":";
    out += (std::string_view(scope) == "dialog" && it.role != "dialog") ? "true" : "false";
    out += ",\"enabled\":";
    out += enabled ? "true" : "false";
    out += ",\"selected\":";
    out += selected ? "true" : "false";
    out += ",\"focused\":";
    out += focused ? "true" : "false";
    out += ",\"expanded\":";
    out += expanded ? "true" : "false";
    out += ",\"name\":";
    appendJsonStr(out, it.name);
    if (it.hasValue) {
        out += ",\"value\":";
        appendJsonStr(out, it.value);
    } else {
        out += ",\"value\":null";
    }
    if (!it.extra.empty()) {
        out += ",\"extra\":";
        appendJsonStr(out, it.extra);
    }
    if (rects && it.hasRect) {
        out += ",\"rect\":{\"x\":";
        appendNum(out, it.x);
        out += ",\"y\":";
        appendNum(out, it.y);
        out += ",\"w\":";
        appendNum(out, it.w);
        out += ",\"h\":";
        appendNum(out, it.h);
        out += "}";
    }
    out += "}";
}

}  // namespace

std::string formatJsonReply(const History& history, const std::string& scope, uint64_t since, bool rects,
                            std::string_view excludeActor) {
    uint64_t rev = 0;
    const Snapshot* cur = history.latest(scope, &rev);
    if (!cur) return "{\"rev\":\"r0\",\"unchanged\":false,\"windows\":[],\"items\":[]}";

    const std::string revTag = "r" + std::to_string(rev);
    if (since > 0) {
        if (since == rev) {
            return "{\"rev\":\"" + revTag + "\",\"unchanged\":true,\"excludedSelf\":false}";
        }
        if (history.onlyActorSince(scope, since, excludeActor)) {
            return "{\"rev\":\"" + revTag + "\",\"unchanged\":true,\"excludedSelf\":true}";
        }
    }

    const Snapshot* old = (since > 0) ? history.find(scope, since) : nullptr;
    const auto scopes = computeScopes(*cur);
    const std::string actor = history.actorOf(scope, rev);

    std::string out = "{\"rev\":\"" + revTag + "\",\"unchanged\":false";
    if (since > 0) {
        out += ",\"since\":\"r" + std::to_string(since) + "\"";
        if (!old) out += ",\"full\":true";
    }
    if (!actor.empty()) {
        out += ",\"actor\":";
        appendJsonStr(out, actor);
    }

    // Windows & full items snapshot
    out += ",\"windows\":[";
    bool firstW = true;
    for (const Item& it : *cur) {
        if (!it.isWindow()) continue;
        if (!firstW) out.push_back(',');
        firstW = false;
        appendWindowJson(out, it);
    }
    out += "],\"items\":[";
    bool firstI = true;
    for (size_t i = 0; i < cur->size(); ++i) {
        if ((*cur)[i].isWindow()) continue;
        if (!firstI) out.push_back(',');
        firstI = false;
        appendItemJson(out, (*cur)[i], scopes[i], rects);
    }
    out += "]";

    // Structured delta arrays when diffing against an in-history revision
    if (old) {
        std::unordered_map<std::string, const Item*> beforeMap;
        beforeMap.reserve(old->size());
        for (const Item& it : *old) beforeMap[it.handle] = &it;

        std::unordered_map<std::string, size_t> afterMap;
        afterMap.reserve(cur->size());
        for (size_t i = 0; i < cur->size(); ++i) afterMap[(*cur)[i].handle] = i;

        std::vector<size_t> addedIdx, changedIdx;
        std::vector<std::string> removedHandles;
        for (size_t i = 0; i < cur->size(); ++i) {
            const Item& it = (*cur)[i];
            auto bi = beforeMap.find(it.handle);
            if (bi == beforeMap.end()) addedIdx.push_back(i);
            else if (!sameItem(*bi->second, it, rects)) changedIdx.push_back(i);
        }
        for (const Item& it : *old) {
            if (!afterMap.count(it.handle)) removedHandles.push_back(it.handle);
        }

        if (addedIdx.empty() && changedIdx.empty() && removedHandles.empty()) {
            return "{\"rev\":\"" + revTag + "\",\"unchanged\":true,\"excludedSelf\":false}";
        }

        out += ",\"added\":[";
        for (size_t k = 0; k < addedIdx.size(); ++k) {
            if (k > 0) out.push_back(',');
            const size_t idx = addedIdx[k];
            if ((*cur)[idx].isWindow()) appendWindowJson(out, (*cur)[idx]);
            else appendItemJson(out, (*cur)[idx], scopes[idx], rects);
        }
        out += "],\"removed\":[";
        for (size_t k = 0; k < removedHandles.size(); ++k) {
            if (k > 0) out.push_back(',');
            appendJsonStr(out, removedHandles[k]);
        }
        out += "],\"changed\":[";
        for (size_t k = 0; k < changedIdx.size(); ++k) {
            if (k > 0) out.push_back(',');
            const size_t idx = changedIdx[k];
            if ((*cur)[idx].isWindow()) appendWindowJson(out, (*cur)[idx]);
            else appendItemJson(out, (*cur)[idx], scopes[idx], rects);
        }
        out += "]";
    }

    out.push_back('}');
    return out;
}

}  // namespace bro::engine::view
