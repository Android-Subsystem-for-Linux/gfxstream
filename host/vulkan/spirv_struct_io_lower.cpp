// Copyright (C) 2026 The Android Open Source Project
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "spirv_struct_io_lower.h"

#include <cstdint>
#include <limits>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace gfxstream {
namespace host {
namespace vk {
namespace {

constexpr uint32_t kSpvMagic = 0x07230203u;

// SPIR-V opcodes used by the struct I/O lowering pass.
constexpr uint16_t kOpName = 5;
constexpr uint16_t kOpEntryPoint = 15;
constexpr uint16_t kOpTypeBool = 20;
constexpr uint16_t kOpTypeInt = 21;
constexpr uint16_t kOpTypeFloat = 22;
constexpr uint16_t kOpTypeVector = 23;
constexpr uint16_t kOpTypeMatrix = 24;
constexpr uint16_t kOpTypeArray = 28;
constexpr uint16_t kOpTypeStruct = 30;
constexpr uint16_t kOpTypePointer = 32;
constexpr uint16_t kOpConstant = 43;
constexpr uint16_t kOpFunction = 54;
constexpr uint16_t kOpVariable = 59;
constexpr uint16_t kOpLoad = 61;
constexpr uint16_t kOpStore = 62;
constexpr uint16_t kOpAccessChain = 65;
constexpr uint16_t kOpInBoundsAccessChain = 66;
constexpr uint16_t kOpDecorate = 71;
constexpr uint16_t kOpMemberDecorate = 72;
constexpr uint16_t kOpCompositeConstruct = 80;
constexpr uint16_t kOpCompositeExtract = 81;

// SPIR-V storage classes.
constexpr uint32_t kStorageInput = 1;
constexpr uint32_t kStorageOutput = 3;

// SPIR-V decorations.
constexpr uint32_t kDecRelaxedPrecision = 0;
constexpr uint32_t kDecBlock = 2;
constexpr uint32_t kDecBufferBlock = 3;
constexpr uint32_t kDecBuiltIn = 11;
constexpr uint32_t kDecInvariant = 12;
constexpr uint32_t kDecNoPerspective = 13;
constexpr uint32_t kDecFlat = 14;
constexpr uint32_t kDecPatch = 15;
constexpr uint32_t kDecCentroid = 16;
constexpr uint32_t kDecSample = 17;
constexpr uint32_t kDecLocation = 30;

struct InstView {
    size_t offset;
    uint16_t wordCount;
    uint16_t opcode;
};

struct TypeInfo {
    uint16_t opcode = 0;
    uint32_t width = 0;       // Int / Float bit width
    uint32_t signedness = 0;  // Int signedness (0 = unsigned, 1 = signed)
    uint32_t elemType = 0;    // Vector / Matrix / Array element or column type
    uint32_t countOrLen = 0;  // Vector / Matrix count, or Array length constant ID
    std::vector<uint32_t> members;
};

struct PtrTypeInfo {
    uint32_t storageClass = 0;
    uint32_t pointeeType = 0;
};

struct Decoration {
    uint32_t kind = 0;
    std::vector<uint32_t> literals;
};

struct FlattenedLeaf {
    uint32_t typeId = 0;
    uint32_t ptrTypeId = 0;
    uint32_t varId = 0;
    uint32_t location = 0;
    std::vector<uint32_t> indexPath;
    std::vector<Decoration> decorations;
};

struct LoweredVar {
    uint32_t varId = 0;
    uint32_t storageClass = 0;
    uint32_t structTypeId = 0;
    std::vector<FlattenedLeaf> leaves;
    std::vector<std::pair<uint32_t, uint32_t>> newPtrTypes;  // (ptrTypeId, pointeeTypeId)
    bool emittedDecorations = false;
};

struct PtrTypeKeyHash {
    size_t operator()(const std::pair<uint32_t, uint32_t>& p) const noexcept {
        return (static_cast<size_t>(p.first) << 32) ^ static_cast<size_t>(p.second);
    }
};

struct MemberKeyHash {
    size_t operator()(const std::pair<uint32_t, uint32_t>& p) const noexcept {
        return (static_cast<size_t>(p.first) << 32) ^ static_cast<size_t>(p.second);
    }
};

bool isPropagatedLeafDecoration(uint32_t dec) {
    switch (dec) {
        case kDecRelaxedPrecision:
        case kDecInvariant:
        case kDecNoPerspective:
        case kDecFlat:
        case kDecPatch:
        case kDecCentroid:
        case kDecSample:
            return true;
        default:
            return false;
    }
}

bool isTypeConstantOrLaterOpcode(uint16_t op) {
    // SPIR-V §2.4: Annotations must precede all type declarations (OpTypeVoid=19..
    // OpTypeForwardPointer=39 plus extension types), constants (OpConstantTrue=41..
    // OpSpecConstantOp=52, OpUndef=1), global OpVariable, and OpFunction.
    return (op >= 19 && op <= 39) || (op >= 41 && op <= 52) || op == kOpVariable ||
           op == kOpFunction || op == 1 || op == 322 || op == 327 || op == 4419 || op == 4420 ||
           op == 4456 || op == 4472 || op == 5341;
}

void appendInst(std::vector<uint32_t>& out, uint16_t opcode,
                std::initializer_list<uint32_t> operands) {
    const uint32_t wc = static_cast<uint32_t>(1 + operands.size());
    out.push_back((wc << 16) | opcode);
    out.insert(out.end(), operands.begin(), operands.end());
}

void appendInstVec(std::vector<uint32_t>& out, uint16_t opcode,
                   const std::vector<uint32_t>& operands) {
    const uint32_t wc = static_cast<uint32_t>(1 + operands.size());
    out.push_back((wc << 16) | opcode);
    out.insert(out.end(), operands.begin(), operands.end());
}

std::optional<uint32_t> computeLocationSlots(
    uint32_t typeId, const std::unordered_map<uint32_t, TypeInfo>& types,
    const std::unordered_set<uint32_t>& blockStructs,
    const std::unordered_map<uint32_t, uint64_t>& intConstants) {
    const auto it = types.find(typeId);
    if (it == types.end()) return std::nullopt;
    const TypeInfo& t = it->second;
    switch (t.opcode) {
        case kOpTypeBool:
        case kOpTypeInt:
        case kOpTypeFloat:
            return 1;
        case kOpTypeVector: {
            const auto compIt = types.find(t.elemType);
            if (compIt == types.end()) return std::nullopt;
            if (compIt->second.width == 64 && t.countOrLen >= 3) {
                return 2;
            }
            return 1;
        }
        case kOpTypeMatrix: {
            if (t.countOrLen == 0) return std::nullopt;
            auto colSlots = computeLocationSlots(t.elemType, types, blockStructs, intConstants);
            if (!colSlots || *colSlots == 0) return std::nullopt;
            if (t.countOrLen > std::numeric_limits<uint32_t>::max() / *colSlots) {
                return std::nullopt;
            }
            return (*colSlots) * t.countOrLen;
        }
        case kOpTypeArray: {
            const auto lenIt = intConstants.find(t.countOrLen);
            if (lenIt == intConstants.end() || lenIt->second == 0 ||
                lenIt->second > std::numeric_limits<uint32_t>::max()) {
                return std::nullopt;
            }
            auto elemSlots = computeLocationSlots(t.elemType, types, blockStructs, intConstants);
            if (!elemSlots || *elemSlots == 0) return std::nullopt;
            if (lenIt->second > std::numeric_limits<uint32_t>::max() / *elemSlots) {
                return std::nullopt;
            }
            return static_cast<uint32_t>(lenIt->second * (*elemSlots));
        }
        case kOpTypeStruct: {
            if (blockStructs.count(typeId) > 0 || t.members.empty()) return std::nullopt;
            uint32_t total = 0;
            for (uint32_t m : t.members) {
                auto ms = computeLocationSlots(m, types, blockStructs, intConstants);
                if (!ms) return std::nullopt;
                if (*ms > std::numeric_limits<uint32_t>::max() - total) return std::nullopt;
                total += *ms;
            }
            return total;
        }
        default:
            return std::nullopt;
    }
}

bool flattenStructType(
    uint32_t structTypeId, uint32_t& nextLocation, bool hasBaseLocation,
    std::vector<uint32_t>& indexPath, const std::vector<Decoration>& inheritedDecs,
    const std::unordered_map<uint32_t, TypeInfo>& types,
    const std::unordered_set<uint32_t>& blockStructs,
    const std::unordered_map<uint32_t, uint64_t>& intConstants,
    const std::unordered_map<std::pair<uint32_t, uint32_t>, std::vector<Decoration>, MemberKeyHash>&
        memberDecs,
    std::vector<FlattenedLeaf>* outLeaves) {
    const auto it = types.find(structTypeId);
    if (it == types.end() || it->second.opcode != kOpTypeStruct ||
        blockStructs.count(structTypeId) > 0 || it->second.members.empty()) {
        return false;
    }

    for (uint32_t i = 0; i < it->second.members.size(); ++i) {
        const uint32_t memberType = it->second.members[i];
        std::vector<Decoration> mergedDecs = inheritedDecs;
        bool memberHasLocation = hasBaseLocation;

        if (auto mdIt = memberDecs.find({structTypeId, i}); mdIt != memberDecs.end()) {
            for (const auto& d : mdIt->second) {
                if (d.kind == kDecBuiltIn) {
                    return false;
                }
                if (d.kind == kDecLocation && !d.literals.empty()) {
                    nextLocation = d.literals[0];
                    memberHasLocation = true;
                } else if (isPropagatedLeafDecoration(d.kind)) {
                    mergedDecs.push_back(d);
                } else {
                    return false;
                }
            }
        }
        if (!memberHasLocation) {
            return false;
        }

        indexPath.push_back(i);
        const auto mtIt = types.find(memberType);
        if (mtIt != types.end() && mtIt->second.opcode == kOpTypeStruct) {
            if (!flattenStructType(memberType, nextLocation, true, indexPath, mergedDecs, types,
                                   blockStructs, intConstants, memberDecs, outLeaves)) {
                indexPath.pop_back();
                return false;
            }
        } else {
            auto slots = computeLocationSlots(memberType, types, blockStructs, intConstants);
            if (!slots || *slots > std::numeric_limits<uint32_t>::max() - nextLocation) {
                indexPath.pop_back();
                return false;
            }
            FlattenedLeaf leaf;
            leaf.typeId = memberType;
            leaf.location = nextLocation;
            leaf.indexPath = indexPath;
            leaf.decorations = std::move(mergedDecs);
            outLeaves->push_back(std::move(leaf));
            nextLocation += *slots;
        }
        indexPath.pop_back();
    }
    return true;
}

// Finds the leaf index matching a prefix of constant struct indices from an OpAccessChain.
// Returns (leafIndex, consumedIndexCount) or std::nullopt if invalid/partial.
std::optional<std::pair<size_t, size_t>> resolveAccessChainLeaf(
    const LoweredVar& lv, const uint32_t* idxWords, size_t idxCount,
    const std::unordered_map<uint32_t, uint64_t>& intConstants) {
    std::vector<uint32_t> path;
    for (size_t k = 0; k < idxCount; ++k) {
        auto cIt = intConstants.find(idxWords[k]);
        if (cIt == intConstants.end() ||
            cIt->second > std::numeric_limits<uint32_t>::max()) {
            break;
        }
        path.push_back(static_cast<uint32_t>(cIt->second));
        for (size_t li = 0; li < lv.leaves.size(); ++li) {
            if (lv.leaves[li].indexPath == path) {
                return std::make_pair(li, k + 1);
            }
        }
    }
    return std::nullopt;
}

uint32_t emitLoadStruct(uint32_t structTypeId, const std::vector<FlattenedLeaf>& leaves,
                        size_t& leafCursor, uint32_t finalResultId,
                        const std::vector<uint32_t>& extraMemOperands,
                        const std::unordered_map<uint32_t, TypeInfo>& types, uint32_t& nextId,
                        std::vector<uint32_t>& out) {
    const TypeInfo& st = types.at(structTypeId);
    std::vector<uint32_t> memberValues;
    memberValues.reserve(st.members.size());

    for (uint32_t memberType : st.members) {
        const auto mtIt = types.find(memberType);
        if (mtIt != types.end() && mtIt->second.opcode == kOpTypeStruct) {
            const uint32_t subId = nextId++;
            emitLoadStruct(memberType, leaves, leafCursor, subId, extraMemOperands, types, nextId,
                           out);
            memberValues.push_back(subId);
        } else {
            const FlattenedLeaf& leaf = leaves[leafCursor++];
            const uint32_t loadedId = nextId++;
            std::vector<uint32_t> ops = {leaf.typeId, loadedId, leaf.varId};
            ops.insert(ops.end(), extraMemOperands.begin(), extraMemOperands.end());
            appendInstVec(out, kOpLoad, ops);
            memberValues.push_back(loadedId);
        }
    }

    std::vector<uint32_t> constructOps;
    constructOps.reserve(2 + memberValues.size());
    constructOps.push_back(structTypeId);
    constructOps.push_back(finalResultId);
    constructOps.insert(constructOps.end(), memberValues.begin(), memberValues.end());
    appendInstVec(out, kOpCompositeConstruct, constructOps);
    return finalResultId;
}

}  // namespace

bool LowerStructIoVariables(const uint32_t* words, size_t wordCount,
                            std::vector<uint32_t>* outWords) {
    if (!words || !outWords || wordCount < 5 || words[0] != kSpvMagic || words[3] == 0) {
        return false;
    }

    std::vector<InstView> insts;
    insts.reserve(wordCount / 3);
    size_t pos = 5;
    while (pos < wordCount) {
        const uint32_t header = words[pos];
        const uint16_t wc = static_cast<uint16_t>(header >> 16);
        const uint16_t op = static_cast<uint16_t>(header & 0xFFFFu);
        if (wc == 0 || pos + wc > wordCount) {
            return false;
        }
        insts.push_back({pos, wc, op});
        pos += wc;
    }

    std::unordered_map<uint32_t, TypeInfo> types;
    std::unordered_map<uint32_t, PtrTypeInfo> ptrInfo;
    // (storageClass, pointeeType) -> (ptrTypeId, instruction index where declared)
    std::unordered_map<std::pair<uint32_t, uint32_t>, std::pair<uint32_t, size_t>, PtrTypeKeyHash>
        ptrByKey;
    std::unordered_map<uint32_t, uint64_t> intConstants;
    std::unordered_set<uint32_t> blockStructs;
    std::unordered_map<uint32_t, std::vector<Decoration>> varDecs;
    std::unordered_map<std::pair<uint32_t, uint32_t>, std::vector<Decoration>, MemberKeyHash>
        memberDecs;

    struct RawCandidate {
        uint32_t varId;
        uint32_t storageClass;
        uint32_t structTypeId;
        size_t instIdx;
    };
    std::vector<RawCandidate> rawCandidates;

    bool inFunctions = false;
    for (size_t instIdx = 0; instIdx < insts.size(); ++instIdx) {
        const auto& inst = insts[instIdx];
        const uint32_t* w = words + inst.offset;
        if (inst.opcode == kOpFunction) {
            inFunctions = true;
            break;
        }
        switch (inst.opcode) {
            case kOpDecorate:
                if (inst.wordCount >= 3) {
                    if (w[2] == kDecBlock || w[2] == kDecBufferBlock) {
                        blockStructs.insert(w[1]);
                    }
                    Decoration d;
                    d.kind = w[2];
                    for (uint16_t k = 3; k < inst.wordCount; ++k) d.literals.push_back(w[k]);
                    varDecs[w[1]].push_back(std::move(d));
                }
                break;
            case kOpMemberDecorate:
                if (inst.wordCount >= 4) {
                    Decoration d;
                    d.kind = w[3];
                    for (uint16_t k = 4; k < inst.wordCount; ++k) d.literals.push_back(w[k]);
                    memberDecs[{w[1], w[2]}].push_back(std::move(d));
                }
                break;
            case kOpTypeBool:
                if (inst.wordCount >= 2) types[w[1]] = {kOpTypeBool, 32, 0, 0, 0, {}};
                break;
            case kOpTypeInt:
                if (inst.wordCount >= 4) types[w[1]] = {kOpTypeInt, w[2], w[3], 0, 0, {}};
                break;
            case kOpTypeFloat:
                if (inst.wordCount >= 3) types[w[1]] = {kOpTypeFloat, w[2], 0, 0, 0, {}};
                break;
            case kOpTypeVector:
                if (inst.wordCount >= 4) types[w[1]] = {kOpTypeVector, 0, 0, w[2], w[3], {}};
                break;
            case kOpTypeMatrix:
                if (inst.wordCount >= 4) types[w[1]] = {kOpTypeMatrix, 0, 0, w[2], w[3], {}};
                break;
            case kOpTypeArray:
                if (inst.wordCount >= 4) types[w[1]] = {kOpTypeArray, 0, 0, w[2], w[3], {}};
                break;
            case kOpTypeStruct:
                if (inst.wordCount >= 2) {
                    TypeInfo ti;
                    ti.opcode = kOpTypeStruct;
                    for (uint16_t k = 2; k < inst.wordCount; ++k) ti.members.push_back(w[k]);
                    types[w[1]] = std::move(ti);
                }
                break;
            case kOpTypePointer:
                if (inst.wordCount >= 4) {
                    ptrInfo[w[1]] = {w[2], w[3]};
                    ptrByKey.emplace(std::make_pair(w[2], w[3]), std::make_pair(w[1], instIdx));
                }
                break;
            case kOpConstant:
                if (inst.wordCount >= 4) {
                    const auto tiIt = types.find(w[1]);
                    if (tiIt != types.end() && tiIt->second.opcode == kOpTypeInt) {
                        const uint32_t width = tiIt->second.width;
                        const bool isSigned = tiIt->second.signedness != 0;
                        if (width > 0 && width <= 32) {
                            uint32_t raw = w[3];
                            if (width < 32) {
                                raw &= (1u << width) - 1u;
                            }
                            const uint32_t signBit = 1u << (width - 1u);
                            if (!isSigned || (raw & signBit) == 0) {
                                intConstants[w[2]] = raw;
                            }
                        } else if (width == 64 && inst.wordCount >= 5) {
                            const uint64_t raw =
                                static_cast<uint64_t>(w[3]) | (static_cast<uint64_t>(w[4]) << 32);
                            if (!isSigned || (w[4] & 0x80000000u) == 0) {
                                intConstants[w[2]] = raw;
                            }
                        }
                    }
                }
                break;
            case kOpVariable:
                if (!inFunctions && inst.wordCount == 4 &&
                    (w[3] == kStorageInput || w[3] == kStorageOutput)) {
                    const auto pIt = ptrInfo.find(w[1]);
                    if (pIt != ptrInfo.end()) {
                        const uint32_t pointee = pIt->second.pointeeType;
                        const auto tIt = types.find(pointee);
                        if (tIt != types.end() && tIt->second.opcode == kOpTypeStruct &&
                            blockStructs.count(pointee) == 0) {
                            rawCandidates.push_back({w[2], w[3], pointee, instIdx});
                        }
                    }
                }
                break;
            default:
                break;
        }
    }

    if (rawCandidates.empty()) {
        return false;
    }

    std::unordered_map<uint32_t, LoweredVar> lowered;
    for (const auto& rc : rawCandidates) {
        bool unsupportedDec = false;
        bool hasLocation = false;
        uint32_t baseLocation = 0;
        std::vector<Decoration> propagated;

        if (auto dIt = varDecs.find(rc.varId); dIt != varDecs.end()) {
            for (const auto& d : dIt->second) {
                if (d.kind == kDecBuiltIn) {
                    unsupportedDec = true;
                    break;
                }
                if (d.kind == kDecLocation && !d.literals.empty()) {
                    baseLocation = d.literals[0];
                    hasLocation = true;
                } else if (isPropagatedLeafDecoration(d.kind)) {
                    propagated.push_back(d);
                } else {
                    unsupportedDec = true;
                    break;
                }
            }
        }
        if (unsupportedDec) continue;

        LoweredVar lv;
        lv.varId = rc.varId;
        lv.storageClass = rc.storageClass;
        lv.structTypeId = rc.structTypeId;
        uint32_t nextLoc = baseLocation;
        std::vector<uint32_t> path;
        if (!flattenStructType(rc.structTypeId, nextLoc, hasLocation, path, propagated, types,
                               blockStructs, intConstants, memberDecs, &lv.leaves) ||
            lv.leaves.empty()) {
            continue;
        }
        lowered.emplace(rc.varId, std::move(lv));
    }

    if (lowered.empty()) {
        return false;
    }

    // Validate every use of every candidate across the whole module.
    std::unordered_set<uint32_t> disqualified;
    for (const auto& inst : insts) {
        const uint32_t* w = words + inst.offset;
        switch (inst.opcode) {
            case kOpEntryPoint:
            case kOpName:
            case kOpDecorate:
                break;
            case kOpVariable:
                // Only allowed as the variable's own definition (word 2).
                if (inst.wordCount > 4 && lowered.count(w[4])) {
                    disqualified.insert(w[4]);
                }
                break;
            case kOpLoad:
                // w[3] is the pointer; any other operand position is disallowed.
                for (uint16_t k = 1; k < inst.wordCount; ++k) {
                    if (k != 3 && lowered.count(w[k])) disqualified.insert(w[k]);
                }
                break;
            case kOpStore:
                // w[1] is the destination pointer; object operand (w[2]) cannot be a lowered var.
                for (uint16_t k = 2; k < inst.wordCount; ++k) {
                    if (lowered.count(w[k])) disqualified.insert(w[k]);
                }
                break;
            case kOpAccessChain:
            case kOpInBoundsAccessChain:
                if (inst.wordCount >= 4 && lowered.count(w[3])) {
                    const auto& lv = lowered.at(w[3]);
                    if (!resolveAccessChainLeaf(lv, w + 4, inst.wordCount - 4, intConstants)) {
                        disqualified.insert(w[3]);
                    }
                }
                for (uint16_t k = 1; k < inst.wordCount; ++k) {
                    if (k != 3 && lowered.count(w[k])) disqualified.insert(w[k]);
                }
                break;
            default:
                for (uint16_t k = 1; k < inst.wordCount; ++k) {
                    if (lowered.count(w[k])) disqualified.insert(w[k]);
                }
                break;
        }
    }

    for (uint32_t bad : disqualified) {
        lowered.erase(bad);
    }
    if (lowered.empty()) {
        return false;
    }

    // Allocate fresh SPIR-V IDs for new OpTypePointer and leaf OpVariable declarations.
    uint32_t nextId = words[3];
    for (const auto& rc : rawCandidates) {
        auto it = lowered.find(rc.varId);
        if (it == lowered.end()) continue;
        LoweredVar& lv = it->second;
        for (auto& leaf : lv.leaves) {
            const auto key = std::make_pair(lv.storageClass, leaf.typeId);
            auto pIt = ptrByKey.find(key);
            if (pIt != ptrByKey.end() && pIt->second.second <= rc.instIdx) {
                leaf.ptrTypeId = pIt->second.first;
            } else {
                const uint32_t newPtrId = nextId++;
                ptrByKey[key] = std::make_pair(newPtrId, rc.instIdx);
                lv.newPtrTypes.emplace_back(newPtrId, leaf.typeId);
                leaf.ptrTypeId = newPtrId;
            }
            leaf.varId = nextId++;
        }
    }

    // Emit rewritten SPIR-V binary.
    std::vector<uint32_t> out;
    out.reserve(wordCount + lowered.size() * 32);
    out.insert(out.end(), words, words + 5);

    auto emitLeafDecorations = [&](LoweredVar& lv) {
        if (lv.emittedDecorations) return;
        lv.emittedDecorations = true;
        for (const auto& leaf : lv.leaves) {
            appendInst(out, kOpDecorate, {leaf.varId, kDecLocation, leaf.location});
            for (const auto& dec : leaf.decorations) {
                std::vector<uint32_t> ops = {leaf.varId, dec.kind};
                ops.insert(ops.end(), dec.literals.begin(), dec.literals.end());
                appendInstVec(out, kOpDecorate, ops);
            }
        }
    };

    for (const auto& inst : insts) {
        const uint32_t* w = words + inst.offset;
        switch (inst.opcode) {
            case kOpEntryPoint: {
                // Layout: [op|wc, executionModel, entryPointId, nameString..., interfaceIds...]
                if (inst.wordCount < 4) {
                    return false;
                }
                size_t nameEnd = 3;
                while (nameEnd < inst.wordCount) {
                    const uint32_t sw = w[nameEnd++];
                    if (((sw >> 0) & 0xFFu) == 0 || ((sw >> 8) & 0xFFu) == 0 ||
                        ((sw >> 16) & 0xFFu) == 0 || ((sw >> 24) & 0xFFu) == 0) {
                        break;
                    }
                }
                std::vector<uint32_t> ops(w + 1, w + nameEnd);
                for (size_t k = nameEnd; k < inst.wordCount; ++k) {
                    auto it = lowered.find(w[k]);
                    if (it != lowered.end()) {
                        for (const auto& leaf : it->second.leaves) {
                            ops.push_back(leaf.varId);
                        }
                    } else {
                        ops.push_back(w[k]);
                    }
                }
                appendInstVec(out, kOpEntryPoint, ops);
                break;
            }
            case kOpName:
                if (inst.wordCount >= 2 && lowered.count(w[1]) > 0) {
                    break;
                }
                out.insert(out.end(), w, w + inst.wordCount);
                break;
            case kOpDecorate:
                if (inst.wordCount >= 2) {
                    auto it = lowered.find(w[1]);
                    if (it != lowered.end()) {
                        emitLeafDecorations(it->second);
                        break;
                    }
                }
                out.insert(out.end(), w, w + inst.wordCount);
                break;
            case kOpVariable:
                if (inst.wordCount >= 4) {
                    auto it = lowered.find(w[2]);
                    if (it != lowered.end()) {
                        LoweredVar& lv = it->second;
                        for (const auto& [ptrId, pointeeType] : lv.newPtrTypes) {
                            appendInst(out, kOpTypePointer, {ptrId, lv.storageClass, pointeeType});
                        }
                        for (const auto& leaf : lv.leaves) {
                            appendInst(out, kOpVariable,
                                       {leaf.ptrTypeId, leaf.varId, lv.storageClass});
                        }
                        break;
                    }
                }
                out.insert(out.end(), w, w + inst.wordCount);
                break;
            case kOpStore:
                if (inst.wordCount >= 3) {
                    auto it = lowered.find(w[1]);
                    if (it != lowered.end()) {
                        const uint32_t objId = w[2];
                        std::vector<uint32_t> extraMem(w + 3, w + inst.wordCount);
                        for (const auto& leaf : it->second.leaves) {
                            const uint32_t extractedId = nextId++;
                            std::vector<uint32_t> extOps = {leaf.typeId, extractedId, objId};
                            extOps.insert(extOps.end(), leaf.indexPath.begin(),
                                          leaf.indexPath.end());
                            appendInstVec(out, kOpCompositeExtract, extOps);

                            std::vector<uint32_t> storeOps = {leaf.varId, extractedId};
                            storeOps.insert(storeOps.end(), extraMem.begin(), extraMem.end());
                            appendInstVec(out, kOpStore, storeOps);
                        }
                        break;
                    }
                }
                out.insert(out.end(), w, w + inst.wordCount);
                break;
            case kOpLoad:
                if (inst.wordCount >= 4) {
                    auto it = lowered.find(w[3]);
                    if (it != lowered.end()) {
                        const uint32_t resId = w[2];
                        std::vector<uint32_t> extraMem(w + 4, w + inst.wordCount);
                        size_t leafCursor = 0;
                        emitLoadStruct(it->second.structTypeId, it->second.leaves, leafCursor,
                                       resId, extraMem, types, nextId, out);
                        break;
                    }
                }
                out.insert(out.end(), w, w + inst.wordCount);
                break;
            case kOpAccessChain:
            case kOpInBoundsAccessChain:
                if (inst.wordCount >= 4) {
                    auto it = lowered.find(w[3]);
                    if (it != lowered.end()) {
                        const auto resolved = resolveAccessChainLeaf(
                            it->second, w + 4, inst.wordCount - 4, intConstants);
                        const FlattenedLeaf& leaf = it->second.leaves[resolved->first];
                        const size_t consumed = resolved->second;
                        if (4 + consumed == inst.wordCount) {
                            appendInst(out, kOpAccessChain, {w[1], w[2], leaf.varId});
                        } else {
                            std::vector<uint32_t> ops = {w[1], w[2], leaf.varId};
                            ops.insert(ops.end(), w + 4 + consumed, w + inst.wordCount);
                            appendInstVec(out, inst.opcode, ops);
                        }
                        break;
                    }
                }
                out.insert(out.end(), w, w + inst.wordCount);
                break;
            default:
                out.insert(out.end(), w, w + inst.wordCount);
                break;
        }
    }

    // If any candidate had only OpMemberDecorate locations (no OpDecorate on the var itself),
    // insert its leaf decorations at the end of the Annotations section (before the first type).
    bool missingDecorations = false;
    for (const auto& [_, lv] : lowered) {
        if (!lv.emittedDecorations) {
            missingDecorations = true;
            break;
        }
    }
    if (missingDecorations) {
        std::vector<uint32_t> extraDecs;
        for (const auto& rc : rawCandidates) {
            auto it = lowered.find(rc.varId);
            if (it == lowered.end() || it->second.emittedDecorations) continue;
            it->second.emittedDecorations = true;
            for (const auto& leaf : it->second.leaves) {
                appendInst(extraDecs, kOpDecorate, {leaf.varId, kDecLocation, leaf.location});
                for (const auto& dec : leaf.decorations) {
                    std::vector<uint32_t> ops = {leaf.varId, dec.kind};
                    ops.insert(ops.end(), dec.literals.begin(), dec.literals.end());
                    appendInstVec(extraDecs, kOpDecorate, ops);
                }
            }
        }
        size_t insertPos = 5;
        while (insertPos < out.size()) {
            const uint16_t wc = static_cast<uint16_t>(out[insertPos] >> 16);
            const uint16_t op = static_cast<uint16_t>(out[insertPos] & 0xFFFFu);
            if (isTypeConstantOrLaterOpcode(op)) {
                break;
            }
            insertPos += wc;
        }
        out.insert(out.begin() + static_cast<ptrdiff_t>(insertPos), extraDecs.begin(),
                   extraDecs.end());
    }

    out[3] = nextId;
    *outWords = std::move(out);
    return true;
}

}  // namespace vk
}  // namespace host
}  // namespace gfxstream
