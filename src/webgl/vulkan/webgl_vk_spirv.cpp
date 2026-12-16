#include "webgl/vulkan/webgl_vk_spirv.h"

#include <cstring>
#include <unordered_set>

namespace bro::webgl::vk::spirv {

namespace {

constexpr size_t kHeaderWords = 5;
constexpr uint32_t kOpName = 5;
constexpr uint32_t kOpMemberName = 6;
constexpr uint32_t kOpLine = 8;
constexpr uint32_t kOpExtInst = 12;
constexpr uint32_t kOpEntryPoint = 15;
constexpr uint32_t kOpTypeBool = 20;
constexpr uint32_t kOpTypeInt = 21;
constexpr uint32_t kOpTypeFloat = 22;
constexpr uint32_t kOpTypeVector = 23;
constexpr uint32_t kOpTypeMatrix = 24;
constexpr uint32_t kOpTypeArray = 28;
constexpr uint32_t kOpTypeStruct = 30;
constexpr uint32_t kOpTypePointer = 32;
constexpr uint32_t kOpConstant = 43;
constexpr uint32_t kOpConstantNull = 46;
constexpr uint32_t kOpFunction = 54;
constexpr uint32_t kOpFunctionEnd = 56;
constexpr uint32_t kOpFunctionCall = 57;
constexpr uint32_t kOpVariable = 59;
constexpr uint32_t kOpImageTexelPointer = 60;
constexpr uint32_t kOpLoad = 61;
constexpr uint32_t kOpStore = 62;
constexpr uint32_t kOpCopyMemory = 63;
constexpr uint32_t kOpCopyMemorySized = 64;
constexpr uint32_t kOpAccessChain = 65;
constexpr uint32_t kOpInBoundsAccessChain = 66;
constexpr uint32_t kOpPtrAccessChain = 67;
constexpr uint32_t kOpArrayLength = 68;
constexpr uint32_t kOpDecorate = 71;
constexpr uint32_t kOpMemberDecorate = 72;
constexpr uint32_t kOpVectorShuffle = 79;
constexpr uint32_t kOpCompositeExtract = 81;
constexpr uint32_t kOpCompositeInsert = 82;
constexpr uint32_t kOpCopyObject = 83;
constexpr uint32_t kOpSelect = 169;
constexpr uint32_t kOpPhi = 245;
constexpr uint32_t kOpLoopMerge = 246;
constexpr uint32_t kOpSelectionMerge = 247;
constexpr uint32_t kOpLabel = 248;
constexpr uint32_t kOpBranch = 249;
constexpr uint32_t kOpBranchConditional = 250;
constexpr uint32_t kOpSwitch = 251;
constexpr uint32_t kOpDecorateId = 332;
constexpr uint32_t kOpDecorateString = 5632;

constexpr uint32_t kDecorationRelaxedPrecision = 0;
constexpr uint32_t kDecorationBuiltIn = 11;
constexpr uint32_t kDecorationNoPerspective = 13;
constexpr uint32_t kDecorationFlat = 14;
constexpr uint32_t kDecorationPatch = 15;
constexpr uint32_t kDecorationCentroid = 16;
constexpr uint32_t kDecorationSample = 17;
constexpr uint32_t kDecorationInvariant = 18;
constexpr uint32_t kDecorationLocation = 30;
constexpr uint32_t kDecorationComponent = 31;

constexpr uint32_t kStorageClassInput = 1;
constexpr uint32_t kStorageClassOutput = 3;
constexpr uint32_t kStorageClassPrivate = 6;
constexpr uint32_t kStorageClassFunction = 7;

uint32_t opcode(uint32_t word) { return word & 0xFFFFu; }
uint32_t wordCount(uint32_t word) { return word >> 16; }

bool hasZeroByte(uint32_t w) {
    return (w & 0x000000FFu) == 0 || (w & 0x0000FF00u) == 0 ||
           (w & 0x00FF0000u) == 0 || (w & 0xFF000000u) == 0;
}

// First interface variable operand offset in an OpEntryPoint instruction.
size_t entryPointInterfaceOffset(const std::vector<uint32_t>& words, size_t at, uint32_t n) {
    size_t p = at + 3;
    const size_t end = at + n;
    while (p < end) {
        if (hasZeroByte(words[p])) return p + 1;
        ++p;
    }
    return end;
}

bool isInterfaceOnlyDecoration(uint32_t dec) {
    switch (dec) {
        case kDecorationLocation:
        case kDecorationComponent:
        case kDecorationFlat:
        case kDecorationNoPerspective:
        case kDecorationPatch:
        case kDecorationCentroid:
        case kDecorationSample:
        case kDecorationInvariant:
            return true;
        default:
            return false;
    }
}

struct PtrTypeInfo {
    uint32_t storageClass = 0;
    uint32_t pointee = 0;
    size_t declEnd = 0;
};

struct TypeLayoutInfo {
    std::unordered_map<uint32_t, uint32_t> matrixCols;
    std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> arrayElemLen;  // type -> (elemType, lenConstId)
    std::unordered_map<uint32_t, std::vector<uint32_t>> structMembers;
    std::unordered_map<uint32_t, uint32_t> constU32;
};

uint32_t locationSlots(uint32_t typeId, const TypeLayoutInfo& info, int depth = 0) {
    if (depth > 16) return 1;
    if (auto it = info.matrixCols.find(typeId); it != info.matrixCols.end()) {
        return it->second > 0 ? it->second : 1;
    }
    if (auto it = info.arrayElemLen.find(typeId); it != info.arrayElemLen.end()) {
        auto lenIt = info.constU32.find(it->second.second);
        const uint32_t len = (lenIt != info.constU32.end() && lenIt->second > 0) ? lenIt->second : 1;
        return len * locationSlots(it->second.first, info, depth + 1);
    }
    if (auto it = info.structMembers.find(typeId); it != info.structMembers.end()) {
        uint32_t total = 0;
        for (uint32_t m : it->second) total += locationSlots(m, info, depth + 1);
        return total > 0 ? total : 1;
    }
    return 1;
}

// A literal string operand: UTF-8, NUL-terminated, packed into words.
std::string literalString(const uint32_t* words, size_t count) {
    std::string out;
    for (size_t i = 0; i < count; ++i) {
        char bytes[4];
        std::memcpy(bytes, &words[i], 4);
        for (char c : bytes) {
            if (c == '\0') return out;
            out.push_back(c);
        }
    }
    return out;
}

// Calls fn(offset, opcode, wordCount) for each instruction after the header;
// stops (returning false) at a malformed one.
template <typename Fn>
bool forEachInstruction(const std::vector<uint32_t>& words, Fn&& fn) {
    size_t at = kHeaderWords;
    while (at < words.size()) {
        const uint32_t n = wordCount(words[at]);
        if (n == 0 || at + n > words.size()) return false;
        fn(at, opcode(words[at]), n);
        at += n;
    }
    return true;
}

} // namespace

void stripRelaxedPrecision(std::vector<uint32_t>& words) {
    if (words.size() < kHeaderWords) return;
    std::vector<uint32_t> out(words.begin(), words.begin() + kHeaderWords);
    out.reserve(words.size());
    const bool ok = forEachInstruction(words, [&](size_t at, uint32_t op, uint32_t n) {
        const bool relaxed = (op == kOpDecorate && n >= 3 && words[at + 2] == kDecorationRelaxedPrecision) ||
                             (op == kOpMemberDecorate && n >= 4 && words[at + 3] == kDecorationRelaxedPrecision);
        if (!relaxed) out.insert(out.end(), words.begin() + at, words.begin() + at + n);
    });
    if (ok) words = std::move(out);
}

void zeroInitializeVariables(std::vector<uint32_t>& words) {
    if (words.size() < kHeaderWords) return;
    // Which types may have a null constant (scalars and composites of them),
    // where each is declared, and what each pointer type points to.
    std::unordered_map<uint32_t, bool> nullable;
    std::unordered_map<uint32_t, size_t> declEnd;
    std::unordered_map<uint32_t, uint32_t> pointee;
    std::unordered_map<uint32_t, std::pair<uint32_t, size_t>> nullOf;  // type -> (OpConstantNull id, offset)
    std::vector<size_t> uninit;                                         // offsets of OpVariables to give one
    forEachInstruction(words, [&](size_t at, uint32_t op, uint32_t n) {
        if (n < 2) return;
        const uint32_t id = words[at + 1];
        switch (op) {
            case kOpTypeBool: case kOpTypeInt: case kOpTypeFloat:
                nullable[id] = true; declEnd[id] = at + n; break;
            case kOpTypeVector: case kOpTypeMatrix: case kOpTypeArray:
                if (n >= 3) { nullable[id] = nullable[words[at + 2]]; declEnd[id] = at + n; }
                break;
            case kOpTypeStruct: {
                bool all = true;
                for (uint32_t k = 2; k < n; ++k) all = all && nullable[words[at + k]];
                nullable[id] = all;
                declEnd[id] = at + n;
                break;
            }
            case kOpTypePointer:
                if (n >= 4) pointee[id] = words[at + 3];
                break;
            case kOpConstantNull:
                if (n >= 3) nullOf[words[at + 1]] = {words[at + 2], at};
                break;
            case kOpVariable:
                if (n == 4 && (words[at + 3] == kStorageClassPrivate || words[at + 3] == kStorageClassFunction))
                    uninit.push_back(at);
                break;
            default: break;
        }
    });
    if (uninit.empty()) return;
    // New OpConstantNulls go right after their type's declaration; each
    // variable then gains its initializer operand. Edits are collected as
    // insertions keyed by offset and applied in one rebuild.
    uint32_t bound = words[3];
    std::unordered_map<size_t, std::vector<uint32_t>> insertAfter;  // offset -> words to insert there
    std::unordered_map<size_t, uint32_t> initFor;                    // OpVariable offset -> initializer id
    for (size_t at : uninit) {
        auto pt = pointee.find(words[at + 1]);
        if (pt == pointee.end() || !nullable[pt->second]) continue;
        const uint32_t type = pt->second;
        auto have = nullOf.find(type);
        uint32_t nullId;
        if (have != nullOf.end() && have->second.second < at) {
            nullId = have->second.first;
        } else {
            nullId = bound++;
            nullOf[type] = {nullId, declEnd[type]};
            auto& ins = insertAfter[declEnd[type]];
            ins.insert(ins.end(), {(3u << 16) | kOpConstantNull, type, nullId});
        }
        initFor[at] = nullId;
    }
    if (initFor.empty()) return;
    std::vector<uint32_t> out(words.begin(), words.begin() + kHeaderWords);
    out.reserve(words.size() + initFor.size() * 4);
    out[3] = bound;
    const bool ok = forEachInstruction(words, [&](size_t at, uint32_t, uint32_t n) {
        if (auto it = insertAfter.find(at); it != insertAfter.end()) out.insert(out.end(), it->second.begin(), it->second.end());
        auto init = initFor.find(at);
        if (init == initFor.end()) {
            out.insert(out.end(), words.begin() + at, words.begin() + at + n);
        } else {
            out.push_back((5u << 16) | kOpVariable);
            out.insert(out.end(), words.begin() + at + 1, words.begin() + at + 4);
            out.push_back(init->second);
        }
    });
    if (!ok) return;
    if (auto it = insertAfter.find(words.size()); it != insertAfter.end()) out.insert(out.end(), it->second.begin(), it->second.end());
    words = std::move(out);
}

namespace {

// Collect variable IDs referenced by any instruction inside a function body.
// `extInstPtrs` records IDs passed as operands to OpExtInst (e.g.
// InterpolateAtCentroid/Sample/Offset), which require Input storage class.
void collectFunctionUses(const std::vector<uint32_t>& words,
                         std::unordered_set<uint32_t>& used,
                         std::unordered_set<uint32_t>& extInstPtrs) {
    bool inFunction = false;
    forEachInstruction(words, [&](size_t at, uint32_t op, uint32_t n) {
        if (op == kOpFunction) { inFunction = true; return; }
        if (op == kOpFunctionEnd) { inFunction = false; return; }
        if (!inFunction) return;
        switch (op) {
            case kOpLine:
            case kOpLabel:
            case kOpBranch:
            case kOpBranchConditional:
            case kOpLoopMerge:
            case kOpSelectionMerge:
            case kOpSwitch:
                return;
            case kOpExtInst:
                for (uint32_t k = 5; k < n; ++k) {
                    used.insert(words[at + k]);
                    extInstPtrs.insert(words[at + k]);
                }
                return;
            case kOpLoad:
            case kOpArrayLength:
            case kOpCopyObject:
                if (n >= 4) used.insert(words[at + 3]);
                return;
            case kOpStore:
            case kOpCopyMemory:
                if (n >= 3) { used.insert(words[at + 1]); used.insert(words[at + 2]); }
                return;
            case kOpCopyMemorySized:
                if (n >= 4) { used.insert(words[at + 1]); used.insert(words[at + 2]); used.insert(words[at + 3]); }
                return;
            case kOpAccessChain:
            case kOpInBoundsAccessChain:
            case kOpPtrAccessChain:
            case kOpImageTexelPointer:
                for (uint32_t k = 3; k < n; ++k) used.insert(words[at + k]);
                return;
            case kOpFunctionCall:
                for (uint32_t k = 4; k < n; ++k) used.insert(words[at + k]);
                return;
            case kOpSelect:
                for (uint32_t k = 3; k < n && k < 6; ++k) used.insert(words[at + k]);
                return;
            case kOpPhi:
                for (uint32_t k = 3; k < n; k += 2) used.insert(words[at + k]);
                return;
            case kOpVectorShuffle:
            case kOpCompositeInsert:
                if (n >= 4) used.insert(words[at + 3]);
                if (n >= 5) used.insert(words[at + 4]);
                return;
            case kOpCompositeExtract:
                if (n >= 4) used.insert(words[at + 3]);
                return;
            default:
                for (uint32_t k = 3; k < n; ++k) used.insert(words[at + k]);
                return;
        }
    });
}

// Remove `stripIds` completely from the module, and convert `demoteIds` from
// StorageClass::Input to StorageClass::Private (stripping interface decorations
// and removing them from OpEntryPoint). Any derived AccessChain/CopyObject
// pointers inside functions are retyped to Private pointer types as well.
void stripOrDemoteInputs(std::vector<uint32_t>& words,
                         const std::unordered_set<uint32_t>& stripIds,
                         const std::unordered_set<uint32_t>& demoteIds) {
    if (stripIds.empty() && demoteIds.empty()) return;
    if (words.size() < kHeaderWords) return;

    std::unordered_map<uint32_t, PtrTypeInfo> ptrTypes;
    std::unordered_map<uint32_t, uint32_t> privatePtrOf;  // pointeeType -> OpTypePointer Private id
    std::unordered_map<uint32_t, size_t> varOffset;       // varId -> OpVariable offset
    std::unordered_map<uint32_t, uint32_t> varPtrType;    // varId -> OpTypePointer id

    forEachInstruction(words, [&](size_t at, uint32_t op, uint32_t n) {
        if (op == kOpTypePointer && n >= 4) {
            const uint32_t id = words[at + 1];
            const uint32_t sc = words[at + 2];
            const uint32_t pt = words[at + 3];
            ptrTypes[id] = {sc, pt, at + n};
            if (sc == kStorageClassPrivate) privatePtrOf[pt] = id;
        } else if (op == kOpVariable && n >= 4) {
            varOffset[words[at + 2]] = at;
            varPtrType[words[at + 2]] = words[at + 1];
        }
    });

    uint32_t bound = words[3];
    std::unordered_map<size_t, std::vector<uint32_t>> insertAfter;
    auto ensurePrivatePtr = [&](uint32_t oldPtrTypeId) -> uint32_t {
        auto ptIt = ptrTypes.find(oldPtrTypeId);
        if (ptIt == ptrTypes.end()) return 0;
        const uint32_t pointee = ptIt->second.pointee;
        if (auto have = privatePtrOf.find(pointee); have != privatePtrOf.end()) return have->second;
        const uint32_t newId = bound++;
        privatePtrOf[pointee] = newId;
        auto& ins = insertAfter[ptIt->second.declEnd];
        ins.insert(ins.end(), {(4u << 16) | kOpTypePointer, newId, kStorageClassPrivate, pointee});
        return newId;
    };

    std::unordered_map<size_t, uint32_t> demoteVarPtr;  // OpVariable offset -> new Private ptr type
    std::unordered_set<uint32_t> actualDemote;
    for (uint32_t id : demoteIds) {
        auto offIt = varOffset.find(id);
        auto ptIt = varPtrType.find(id);
        if (offIt == varOffset.end() || ptIt == varPtrType.end()) continue;
        const uint32_t newPtr = ensurePrivatePtr(ptIt->second);
        if (newPtr == 0) continue;
        demoteVarPtr[offIt->second] = newPtr;
        actualDemote.insert(id);
    }

    std::unordered_map<size_t, uint32_t> retypeInst;
    if (!actualDemote.empty()) {
        std::unordered_set<uint32_t> demotedPtrs = actualDemote;
        bool inFunction = false;
        forEachInstruction(words, [&](size_t at, uint32_t op, uint32_t n) {
            if (op == kOpFunction) { inFunction = true; return; }
            if (op == kOpFunctionEnd) { inFunction = false; return; }
            if (!inFunction) return;
            if ((op == kOpAccessChain || op == kOpInBoundsAccessChain ||
                 op == kOpPtrAccessChain || op == kOpCopyObject) && n >= 4) {
                if (demotedPtrs.count(words[at + 3])) {
                    const uint32_t newPtr = ensurePrivatePtr(words[at + 1]);
                    if (newPtr != 0) {
                        retypeInst[at] = newPtr;
                        demotedPtrs.insert(words[at + 2]);
                    }
                }
            }
        });
    }

    std::vector<uint32_t> out(words.begin(), words.begin() + kHeaderWords);
    out.reserve(words.size() + insertAfter.size() * 4);
    out[3] = bound;

    const bool ok = forEachInstruction(words, [&](size_t at, uint32_t op, uint32_t n) {
        if (auto it = insertAfter.find(at); it != insertAfter.end()) {
            out.insert(out.end(), it->second.begin(), it->second.end());
        }
        if (op == kOpEntryPoint && n >= 4) {
            const size_t ifaceStart = entryPointInterfaceOffset(words, at, n);
            const size_t outStart = out.size();
            out.insert(out.end(), words.begin() + at, words.begin() + ifaceStart);
            for (size_t k = ifaceStart; k < at + n; ++k) {
                const uint32_t id = words[k];
                if (!stripIds.count(id) && !actualDemote.count(id)) out.push_back(id);
            }
            const uint32_t newLen = static_cast<uint32_t>(out.size() - outStart);
            out[outStart] = (newLen << 16) | kOpEntryPoint;
            return;
        }
        if ((op == kOpName || op == kOpMemberName) && n >= 2 && stripIds.count(words[at + 1])) return;
        if ((op == kOpDecorate || op == kOpMemberDecorate || op == kOpDecorateId || op == kOpDecorateString) && n >= 2) {
            const uint32_t target = words[at + 1];
            if (stripIds.count(target)) return;
            if (op == kOpDecorate && n >= 3 && actualDemote.count(target) && isInterfaceOnlyDecoration(words[at + 2])) {
                return;
            }
        }
        if (op == kOpVariable && n >= 4) {
            if (stripIds.count(words[at + 2])) return;
            if (auto it = demoteVarPtr.find(at); it != demoteVarPtr.end()) {
                out.push_back((4u << 16) | kOpVariable);
                out.push_back(it->second);
                out.push_back(words[at + 2]);
                out.push_back(kStorageClassPrivate);
                return;
            }
        }
        if (auto it = retypeInst.find(at); it != retypeInst.end()) {
            out.push_back(words[at]);
            out.push_back(it->second);
            out.insert(out.end(), words.begin() + at + 2, words.begin() + at + n);
            return;
        }
        out.insert(out.end(), words.begin() + at, words.begin() + at + n);
    });
    if (!ok) return;
    if (auto it = insertAfter.find(words.size()); it != insertAfter.end()) {
        out.insert(out.end(), it->second.begin(), it->second.end());
    }
    words = std::move(out);
}

// Collect built-in variable IDs (decorated with BuiltIn directly, or whose
// pointee struct has a BuiltIn member such as gl_PerVertex).
std::unordered_set<uint32_t> collectBuiltInVars(const std::vector<uint32_t>& words) {
    std::unordered_set<uint32_t> builtInIds;
    std::unordered_set<uint32_t> builtInTypes;
    std::unordered_map<uint32_t, uint32_t> ptrPointee;
    std::unordered_map<uint32_t, uint32_t> varPtrType;
    forEachInstruction(words, [&](size_t at, uint32_t op, uint32_t n) {
        if (op == kOpDecorate && n >= 3 && words[at + 2] == kDecorationBuiltIn) {
            builtInIds.insert(words[at + 1]);
        } else if (op == kOpMemberDecorate && n >= 4 && words[at + 3] == kDecorationBuiltIn) {
            builtInTypes.insert(words[at + 1]);
        } else if (op == kOpTypePointer && n >= 4) {
            ptrPointee[words[at + 1]] = words[at + 3];
        } else if (op == kOpVariable && n >= 4) {
            varPtrType[words[at + 2]] = words[at + 1];
        }
    });
    for (const auto& [varId, ptrId] : varPtrType) {
        auto it = ptrPointee.find(ptrId);
        if (it != ptrPointee.end() && builtInTypes.count(it->second)) builtInIds.insert(varId);
    }
    return builtInIds;
}

} // namespace

bool setInputLocations(std::vector<uint32_t>& words,
                       const std::unordered_map<std::string, uint32_t>& locations) {
    if (words.size() < kHeaderWords) return locations.empty();

    std::unordered_map<uint32_t, std::string> names;
    std::unordered_set<uint32_t> inputVars;
    const std::unordered_set<uint32_t> builtIns = collectBuiltInVars(words);
    forEachInstruction(words, [&](size_t at, uint32_t op, uint32_t n) {
        if (op == kOpName && n >= 3) names[words[at + 1]] = literalString(&words[at + 2], n - 2);
        else if (op == kOpVariable && n >= 4 && words[at + 3] == kStorageClassInput) {
            const uint32_t id = words[at + 2];
            if (!builtIns.count(id)) inputVars.insert(id);
        }
    });

    std::unordered_set<uint32_t> activeIds;
    forEachInstruction(words, [&](size_t at, uint32_t op, uint32_t n) {
        if (op != kOpDecorate || n < 4 || words[at + 2] != kDecorationLocation) return;
        const uint32_t id = words[at + 1];
        if (!inputVars.count(id)) return;
        auto name = names.find(id);
        if (name == names.end()) return;
        auto loc = locations.find(name->second);
        if (loc == locations.end()) return;
        words[at + 3] = loc->second;
        activeIds.insert(id);
    });
    if (activeIds.size() != locations.size()) return false;

    // Any declared non-builtin vertex Input not in `locations` is inactive:
    // strip it if unreferenced in functions, or demote to Private if referenced
    // in dead helper code so it can neither collide with active locations nor
    // leave an unbound shader Input in VkGraphicsPipelineCreateInfo.
    if (activeIds.size() < inputVars.size()) {
        std::unordered_set<uint32_t> used;
        std::unordered_set<uint32_t> extInstPtrs;
        collectFunctionUses(words, used, extInstPtrs);
        std::unordered_set<uint32_t> stripIds;
        std::unordered_set<uint32_t> demoteIds;
        for (uint32_t id : inputVars) {
            if (activeIds.count(id)) continue;
            if (!used.count(id)) stripIds.insert(id);
            else if (!extInstPtrs.count(id)) demoteIds.insert(id);
        }
        stripOrDemoteInputs(words, stripIds, demoteIds);
    }
    return true;
}

void sanitizeFragmentInputs(const std::vector<uint32_t>& vertWords,
                            std::vector<uint32_t>& fragWords) {
    if (vertWords.size() < kHeaderWords || fragWords.size() < kHeaderWords) return;

    auto collectLayouts = [](const std::vector<uint32_t>& words,
                             std::unordered_map<uint32_t, uint32_t>& ptrPointee,
                             TypeLayoutInfo& layout) {
        forEachInstruction(words, [&](size_t at, uint32_t op, uint32_t n) {
            if (op == kOpTypePointer && n >= 4) {
                ptrPointee[words[at + 1]] = words[at + 3];
            } else if (op == kOpTypeMatrix && n >= 4) {
                layout.matrixCols[words[at + 1]] = words[at + 3];
            } else if (op == kOpTypeArray && n >= 4) {
                layout.arrayElemLen[words[at + 1]] = {words[at + 2], words[at + 3]};
            } else if (op == kOpTypeStruct && n >= 2) {
                auto& members = layout.structMembers[words[at + 1]];
                for (uint32_t k = 2; k < n; ++k) members.push_back(words[at + k]);
            } else if (op == kOpConstant && n >= 4) {
                layout.constU32[words[at + 2]] = words[at + 3];
            }
        });
    };

    // Gather every Location slot produced by a non-builtin vertex Output.
    std::unordered_map<uint32_t, uint32_t> vsPtrPointee;
    TypeLayoutInfo vsLayout;
    collectLayouts(vertWords, vsPtrPointee, vsLayout);
    const std::unordered_set<uint32_t> vsBuiltIns = collectBuiltInVars(vertWords);
    std::unordered_map<uint32_t, uint32_t> vsOutPtrType;
    std::unordered_map<uint32_t, uint32_t> vsOutLoc;
    forEachInstruction(vertWords, [&](size_t at, uint32_t op, uint32_t n) {
        if (op == kOpVariable && n >= 4 && vertWords[at + 3] == kStorageClassOutput) {
            const uint32_t id = vertWords[at + 2];
            if (!vsBuiltIns.count(id)) vsOutPtrType[id] = vertWords[at + 1];
        } else if (op == kOpDecorate && n >= 4 && vertWords[at + 2] == kDecorationLocation) {
            vsOutLoc[vertWords[at + 1]] = vertWords[at + 3];
        }
    });
    std::unordered_set<uint32_t> vsOutSlots;
    for (const auto& [id, ptrType] : vsOutPtrType) {
        auto locIt = vsOutLoc.find(id);
        if (locIt == vsOutLoc.end()) continue;
        const uint32_t slots = vsPtrPointee.count(ptrType) ? locationSlots(vsPtrPointee[ptrType], vsLayout) : 1;
        for (uint32_t s = 0; s < slots; ++s) vsOutSlots.insert(locIt->second + s);
    }

    // Inspect non-builtin fragment Inputs: strip dead ones, demote unmatched ones.
    std::unordered_map<uint32_t, uint32_t> fsPtrPointee;
    TypeLayoutInfo fsLayout;
    collectLayouts(fragWords, fsPtrPointee, fsLayout);
    const std::unordered_set<uint32_t> fsBuiltIns = collectBuiltInVars(fragWords);
    std::unordered_map<uint32_t, uint32_t> fsInPtrType;
    std::unordered_map<uint32_t, uint32_t> fsInLoc;
    forEachInstruction(fragWords, [&](size_t at, uint32_t op, uint32_t n) {
        if (op == kOpVariable && n >= 4 && fragWords[at + 3] == kStorageClassInput) {
            const uint32_t id = fragWords[at + 2];
            if (!fsBuiltIns.count(id)) fsInPtrType[id] = fragWords[at + 1];
        } else if (op == kOpDecorate && n >= 4 && fragWords[at + 2] == kDecorationLocation) {
            fsInLoc[fragWords[at + 1]] = fragWords[at + 3];
        }
    });
    if (fsInPtrType.empty()) return;

    std::unordered_set<uint32_t> used;
    std::unordered_set<uint32_t> extInstPtrs;
    collectFunctionUses(fragWords, used, extInstPtrs);

    std::unordered_set<uint32_t> stripIds;
    std::unordered_set<uint32_t> demoteIds;
    for (const auto& [id, ptrType] : fsInPtrType) {
        if (!used.count(id)) {
            stripIds.insert(id);
            continue;
        }
        if (extInstPtrs.count(id)) continue;
        auto locIt = fsInLoc.find(id);
        if (locIt == fsInLoc.end()) continue;
        const uint32_t slots = fsPtrPointee.count(ptrType) ? locationSlots(fsPtrPointee[ptrType], fsLayout) : 1;
        bool matched = true;
        for (uint32_t s = 0; s < slots; ++s) {
            if (!vsOutSlots.count(locIt->second + s)) { matched = false; break; }
        }
        if (!matched) demoteIds.insert(id);
    }
    stripOrDemoteInputs(fragWords, stripIds, demoteIds);
}

} // namespace bro::webgl::vk::spirv
