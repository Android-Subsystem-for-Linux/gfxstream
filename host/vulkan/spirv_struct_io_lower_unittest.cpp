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

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

namespace gfxstream {
namespace host {
namespace vk {
namespace {

constexpr uint32_t kSpvMagic = 0x07230203u;
constexpr uint16_t kOpName = 5;
constexpr uint16_t kOpEntryPoint = 15;
constexpr uint16_t kOpTypeVoid = 19;
constexpr uint16_t kOpTypeInt = 21;
constexpr uint16_t kOpTypeFloat = 22;
constexpr uint16_t kOpTypeVector = 23;
constexpr uint16_t kOpTypeArray = 28;
constexpr uint16_t kOpTypeStruct = 30;
constexpr uint16_t kOpTypePointer = 32;
constexpr uint16_t kOpTypeFunction = 33;
constexpr uint16_t kOpConstant = 43;
constexpr uint16_t kOpFunction = 54;
constexpr uint16_t kOpLabel = 248;
constexpr uint16_t kOpReturn = 253;
constexpr uint16_t kOpFunctionEnd = 56;
constexpr uint16_t kOpVariable = 59;
constexpr uint16_t kOpLoad = 61;
constexpr uint16_t kOpStore = 62;
constexpr uint16_t kOpAccessChain = 65;
constexpr uint16_t kOpDecorate = 71;
constexpr uint16_t kOpMemberDecorate = 72;
constexpr uint16_t kOpCompositeConstruct = 80;
constexpr uint16_t kOpCompositeExtract = 81;
constexpr uint16_t kOpCopyObject = 83;

constexpr uint32_t kStorageInput = 1;
constexpr uint32_t kStorageOutput = 3;
constexpr uint32_t kStorageFunction = 7;
constexpr uint32_t kDecBlock = 2;
constexpr uint32_t kDecFlat = 14;
constexpr uint32_t kDecLocation = 30;
constexpr uint32_t kDecComponent = 31;
constexpr uint32_t kDecPerVertexKHR = 5285;

void emit(std::vector<uint32_t>& m, uint16_t op, std::initializer_list<uint32_t> args) {
    const uint32_t wc = static_cast<uint32_t>(1 + args.size());
    m.push_back((wc << 16) | op);
    m.insert(m.end(), args.begin(), args.end());
}

std::vector<uint32_t> spvHeader(uint32_t bound) {
    return {kSpvMagic, 0x00010000u, 0, bound, 0};
}

struct ParsedInst {
    uint16_t op;
    std::vector<uint32_t> args;
};

std::vector<ParsedInst> parseModule(const std::vector<uint32_t>& m) {
    std::vector<ParsedInst> out;
    size_t pos = 5;
    while (pos < m.size()) {
        const uint16_t wc = static_cast<uint16_t>(m[pos] >> 16);
        const uint16_t op = static_cast<uint16_t>(m[pos] & 0xFFFFu);
        EXPECT_GE(wc, 1u);
        EXPECT_LE(pos + wc, m.size());
        out.push_back({op, std::vector<uint32_t>(m.begin() + pos + 1, m.begin() + pos + wc)});
        pos += wc;
    }
    return out;
}

TEST(SpirvStructIoLowerTest, LowersVertexStructOutputStore) {
    // Vertex shader with `layout(location = 1) flat out Rect _rect;` where `struct Rect { vec4; }`.
    auto m = spvHeader(20);
    // OpEntryPoint Vertex %4 "main" %11
    emit(m, kOpEntryPoint, {0, 4, 0x6e69616du, 0, 11});
    emit(m, kOpName, {11, 0x6365725fu, 0x00000074u});
    emit(m, kOpDecorate, {11, kDecFlat});
    emit(m, kOpDecorate, {11, kDecLocation, 1});
    emit(m, kOpTypeVoid, {1});
    emit(m, kOpTypeFunction, {2, 1});
    emit(m, kOpTypeFloat, {5, 32});
    emit(m, kOpTypeVector, {6, 5, 4});
    emit(m, kOpTypeStruct, {7, 6});
    emit(m, kOpTypePointer, {8, kStorageFunction, 7});
    emit(m, kOpTypePointer, {9, kStorageOutput, 7});
    emit(m, kOpVariable, {9, 11, kStorageOutput});
    emit(m, kOpFunction, {1, 4, 0, 2});
    emit(m, kOpLabel, {12});
    emit(m, kOpVariable, {8, 13, kStorageFunction});
    emit(m, kOpLoad, {7, 14, 13});
    emit(m, kOpStore, {11, 14});
    emit(m, kOpReturn, {});
    emit(m, kOpFunctionEnd, {});

    std::vector<uint32_t> lowered;
    ASSERT_TRUE(LowerStructIoVariables(m.data(), m.size(), &lowered));
    EXPECT_GT(lowered[3], 20u);

    const auto insts = parseModule(lowered);
    uint32_t leafVarId = 0;
    bool sawLocation1 = false;
    bool sawFlat = false;
    bool sawExtract = false;
    bool sawLeafStore = false;
    bool sawEntryPointLeaf = false;

    for (const auto& inst : insts) {
        if (inst.op == kOpVariable && inst.args[2] == kStorageOutput) {
            EXPECT_NE(inst.args[1], 11u);
            leafVarId = inst.args[1];
        }
        if (inst.op == kOpName) {
            EXPECT_NE(inst.args[0], 11u);
        }
    }
    ASSERT_NE(leafVarId, 0u);

    for (const auto& inst : insts) {
        if (inst.op == kOpEntryPoint && inst.args.back() == leafVarId) {
            sawEntryPointLeaf = true;
        }
        if (inst.op == kOpDecorate && inst.args[0] == leafVarId) {
            if (inst.args[1] == kDecLocation && inst.args[2] == 1u) sawLocation1 = true;
            if (inst.args[1] == kDecFlat) sawFlat = true;
        }
        if (inst.op == kOpCompositeExtract && inst.args[0] == 6u && inst.args[2] == 14u &&
            inst.args[3] == 0u) {
            sawExtract = true;
        }
        if (inst.op == kOpStore && inst.args[0] == leafVarId) {
            sawLeafStore = true;
        }
    }
    EXPECT_TRUE(sawEntryPointLeaf);
    EXPECT_TRUE(sawLocation1);
    EXPECT_TRUE(sawFlat);
    EXPECT_TRUE(sawExtract);
    EXPECT_TRUE(sawLeafStore);
}

TEST(SpirvStructIoLowerTest, LowersMultiMemberStructInputLoad) {
    // Fragment shader with `layout(location = 2) flat in RoundedRect _outline;` (3 x vec4).
    auto m = spvHeader(25);
    emit(m, kOpEntryPoint, {4, 4, 0x6e69616du, 0, 11});
    emit(m, kOpDecorate, {11, kDecFlat});
    emit(m, kOpDecorate, {11, kDecLocation, 2});
    emit(m, kOpTypeVoid, {1});
    emit(m, kOpTypeFunction, {2, 1});
    emit(m, kOpTypeFloat, {5, 32});
    emit(m, kOpTypeVector, {6, 5, 4});
    emit(m, kOpTypeStruct, {7, 6, 6, 6});
    emit(m, kOpTypePointer, {9, kStorageInput, 7});
    emit(m, kOpVariable, {9, 11, kStorageInput});
    emit(m, kOpFunction, {1, 4, 0, 2});
    emit(m, kOpLabel, {12});
    emit(m, kOpLoad, {7, 14, 11});
    emit(m, kOpReturn, {});
    emit(m, kOpFunctionEnd, {});

    std::vector<uint32_t> lowered;
    ASSERT_TRUE(LowerStructIoVariables(m.data(), m.size(), &lowered));

    const auto insts = parseModule(lowered);
    std::vector<uint32_t> inputVars;
    std::vector<uint32_t> locations;
    int leafLoads = 0;
    bool sawConstruct = false;

    for (const auto& inst : insts) {
        if (inst.op == kOpVariable && inst.args[2] == kStorageInput) {
            inputVars.push_back(inst.args[1]);
        }
    }
    ASSERT_EQ(inputVars.size(), 3u);

    for (const auto& inst : insts) {
        if (inst.op == kOpDecorate && inst.args[1] == kDecLocation) {
            locations.push_back(inst.args[2]);
        }
        if (inst.op == kOpLoad && inst.args[0] == 6u) {
            ++leafLoads;
        }
        if (inst.op == kOpCompositeConstruct && inst.args[0] == 7u && inst.args[1] == 14u &&
            inst.args.size() == 5u) {
            sawConstruct = true;
        }
    }
    EXPECT_EQ(locations, (std::vector<uint32_t>{2u, 3u, 4u}));
    EXPECT_EQ(leafLoads, 3);
    EXPECT_TRUE(sawConstruct);
}

TEST(SpirvStructIoLowerTest, SkipsBlockDecoratedInterfaceStructs) {
    auto m = spvHeader(20);
    emit(m, kOpEntryPoint, {0, 4, 0x6e69616du, 0, 11});
    emit(m, kOpDecorate, {7, kDecBlock});
    emit(m, kOpDecorate, {11, kDecLocation, 0});
    emit(m, kOpTypeVoid, {1});
    emit(m, kOpTypeFunction, {2, 1});
    emit(m, kOpTypeFloat, {5, 32});
    emit(m, kOpTypeVector, {6, 5, 4});
    emit(m, kOpTypeStruct, {7, 6});
    emit(m, kOpTypePointer, {9, kStorageOutput, 7});
    emit(m, kOpVariable, {9, 11, kStorageOutput});
    emit(m, kOpFunction, {1, 4, 0, 2});
    emit(m, kOpLabel, {12});
    emit(m, kOpReturn, {});
    emit(m, kOpFunctionEnd, {});

    std::vector<uint32_t> lowered;
    EXPECT_FALSE(LowerStructIoVariables(m.data(), m.size(), &lowered));
    EXPECT_TRUE(lowered.empty());
}

TEST(SpirvStructIoLowerTest, BailsOutOnNegativeSignedArrayLength) {
    auto m = spvHeader(25);
    emit(m, kOpEntryPoint, {4, 4, 0x6e69616du, 0, 11});
    emit(m, kOpDecorate, {11, kDecLocation, 0});
    emit(m, kOpTypeVoid, {1});
    emit(m, kOpTypeFunction, {2, 1});
    // Signed 32-bit int with constant -1 (0xFFFFFFFFu) as array length.
    emit(m, kOpTypeInt, {3, 32, 1});
    emit(m, kOpConstant, {3, 10, 0xFFFFFFFFu});
    emit(m, kOpTypeFloat, {5, 32});
    emit(m, kOpTypeVector, {6, 5, 4});
    emit(m, kOpTypeArray, {8, 6, 10});
    emit(m, kOpTypeStruct, {7, 8});
    emit(m, kOpTypePointer, {9, kStorageInput, 7});
    emit(m, kOpVariable, {9, 11, kStorageInput});
    emit(m, kOpFunction, {1, 4, 0, 2});
    emit(m, kOpLabel, {12});
    emit(m, kOpLoad, {7, 14, 11});
    emit(m, kOpReturn, {});
    emit(m, kOpFunctionEnd, {});

    std::vector<uint32_t> lowered;
    EXPECT_FALSE(LowerStructIoVariables(m.data(), m.size(), &lowered));
    EXPECT_TRUE(lowered.empty());
}

TEST(SpirvStructIoLowerTest, BailsOutOn64BitArrayLengthTruncationAndOverflow) {
    // 64-bit unsigned array length 0x100000001ULL must not truncate to 1.
    {
        auto m = spvHeader(25);
        emit(m, kOpEntryPoint, {4, 4, 0x6e69616du, 0, 11});
        emit(m, kOpDecorate, {11, kDecLocation, 0});
        emit(m, kOpTypeVoid, {1});
        emit(m, kOpTypeFunction, {2, 1});
        emit(m, kOpTypeInt, {3, 64, 0});
        emit(m, kOpConstant, {3, 10, 1u, 1u});
        emit(m, kOpTypeFloat, {5, 32});
        emit(m, kOpTypeVector, {6, 5, 4});
        emit(m, kOpTypeArray, {8, 6, 10});
        emit(m, kOpTypeStruct, {7, 8});
        emit(m, kOpTypePointer, {9, kStorageInput, 7});
        emit(m, kOpVariable, {9, 11, kStorageInput});
        emit(m, kOpFunction, {1, 4, 0, 2});
        emit(m, kOpLabel, {12});
        emit(m, kOpLoad, {7, 14, 11});
        emit(m, kOpReturn, {});
        emit(m, kOpFunctionEnd, {});

        std::vector<uint32_t> lowered;
        EXPECT_FALSE(LowerStructIoVariables(m.data(), m.size(), &lowered));
        EXPECT_TRUE(lowered.empty());
    }

    // 32-bit array length 0x80000000u * 2-slot dvec4 overflows uint32_t.
    {
        auto m = spvHeader(25);
        emit(m, kOpEntryPoint, {4, 4, 0x6e69616du, 0, 11});
        emit(m, kOpDecorate, {11, kDecLocation, 0});
        emit(m, kOpTypeVoid, {1});
        emit(m, kOpTypeFunction, {2, 1});
        emit(m, kOpTypeInt, {3, 32, 0});
        emit(m, kOpConstant, {3, 10, 0x80000000u});
        emit(m, kOpTypeFloat, {5, 64});
        emit(m, kOpTypeVector, {6, 5, 4});
        emit(m, kOpTypeArray, {8, 6, 10});
        emit(m, kOpTypeStruct, {7, 8});
        emit(m, kOpTypePointer, {9, kStorageInput, 7});
        emit(m, kOpVariable, {9, 11, kStorageInput});
        emit(m, kOpFunction, {1, 4, 0, 2});
        emit(m, kOpLabel, {12});
        emit(m, kOpLoad, {7, 14, 11});
        emit(m, kOpReturn, {});
        emit(m, kOpFunctionEnd, {});

        std::vector<uint32_t> lowered;
        EXPECT_FALSE(LowerStructIoVariables(m.data(), m.size(), &lowered));
        EXPECT_TRUE(lowered.empty());
    }

    // 64-bit OpAccessChain index 0x100000000ULL must not truncate to member 0.
    {
        auto m = spvHeader(25);
        emit(m, kOpEntryPoint, {0, 4, 0x6e69616du, 0, 11});
        emit(m, kOpDecorate, {11, kDecLocation, 0});
        emit(m, kOpTypeVoid, {1});
        emit(m, kOpTypeFunction, {2, 1});
        emit(m, kOpTypeInt, {3, 64, 0});
        emit(m, kOpConstant, {3, 10, 0u, 1u});
        emit(m, kOpTypeFloat, {5, 32});
        emit(m, kOpTypeVector, {6, 5, 4});
        emit(m, kOpTypeStruct, {7, 6});
        emit(m, kOpTypePointer, {9, kStorageOutput, 7});
        emit(m, kOpVariable, {9, 11, kStorageOutput});
        emit(m, kOpTypePointer, {15, kStorageOutput, 6});
        emit(m, kOpFunction, {1, 4, 0, 2});
        emit(m, kOpLabel, {12});
        emit(m, kOpAccessChain, {15, 16, 11, 10});
        emit(m, kOpReturn, {});
        emit(m, kOpFunctionEnd, {});

        std::vector<uint32_t> lowered;
        EXPECT_FALSE(LowerStructIoVariables(m.data(), m.size(), &lowered));
        EXPECT_TRUE(lowered.empty());
    }
}

TEST(SpirvStructIoLowerTest, RewritesLeafAccessChainToZeroIndexAccessChain) {
    // Existing OpTypePointer Output %vec4 (%15) is declared AFTER the struct OpVariable (%11),
    // forcing the lowering pass to allocate a distinct pointer type ID for the leaf variable.
    // The rewritten OpAccessChain must remain a zero-index OpAccessChain (not OpCopyObject).
    auto m = spvHeader(20);
    emit(m, kOpEntryPoint, {0, 4, 0x6e69616du, 0, 11});
    emit(m, kOpDecorate, {11, kDecLocation, 0});
    emit(m, kOpTypeVoid, {1});
    emit(m, kOpTypeFunction, {2, 1});
    emit(m, kOpTypeInt, {3, 32, 0});
    emit(m, kOpConstant, {3, 10, 0});
    emit(m, kOpTypeFloat, {5, 32});
    emit(m, kOpTypeVector, {6, 5, 4});
    emit(m, kOpTypeStruct, {7, 6});
    emit(m, kOpTypePointer, {9, kStorageOutput, 7});
    emit(m, kOpVariable, {9, 11, kStorageOutput});
    emit(m, kOpTypePointer, {15, kStorageOutput, 6});
    emit(m, kOpFunction, {1, 4, 0, 2});
    emit(m, kOpLabel, {12});
    emit(m, kOpAccessChain, {15, 16, 11, 10});
    emit(m, kOpReturn, {});
    emit(m, kOpFunctionEnd, {});

    std::vector<uint32_t> lowered;
    ASSERT_TRUE(LowerStructIoVariables(m.data(), m.size(), &lowered));

    const auto insts = parseModule(lowered);
    uint32_t leafVarId = 0;
    bool sawZeroIndexAccessChain = false;
    for (const auto& inst : insts) {
        EXPECT_NE(inst.op, kOpCopyObject);
        if (inst.op == kOpVariable && inst.args[2] == kStorageOutput) {
            leafVarId = inst.args[1];
        }
    }
    ASSERT_NE(leafVarId, 0u);
    for (const auto& inst : insts) {
        if (inst.op == kOpAccessChain && inst.args.size() == 3u && inst.args[0] == 15u &&
            inst.args[1] == 16u && inst.args[2] == leafVarId) {
            sawZeroIndexAccessChain = true;
        }
    }
    EXPECT_TRUE(sawZeroIndexAccessChain);
}

TEST(SpirvStructIoLowerTest, InsertsMemberDecorateLocationsBeforeTypeVoid) {
    // No OpDecorate on the variable itself; only OpMemberDecorate locations on the struct.
    // Newly synthesized OpDecorate instructions must appear before OpTypeVoid.
    auto m = spvHeader(20);
    emit(m, kOpEntryPoint, {4, 4, 0x6e69616du, 0, 11});
    emit(m, kOpMemberDecorate, {7, 0, kDecLocation, 3});
    emit(m, kOpTypeVoid, {1});
    emit(m, kOpTypeFunction, {2, 1});
    emit(m, kOpTypeFloat, {5, 32});
    emit(m, kOpTypeVector, {6, 5, 4});
    emit(m, kOpTypeStruct, {7, 6});
    emit(m, kOpTypePointer, {9, kStorageInput, 7});
    emit(m, kOpVariable, {9, 11, kStorageInput});
    emit(m, kOpFunction, {1, 4, 0, 2});
    emit(m, kOpLabel, {12});
    emit(m, kOpLoad, {7, 14, 11});
    emit(m, kOpReturn, {});
    emit(m, kOpFunctionEnd, {});

    std::vector<uint32_t> lowered;
    ASSERT_TRUE(LowerStructIoVariables(m.data(), m.size(), &lowered));

    const auto insts = parseModule(lowered);
    bool seenTypeVoid = false;
    bool sawLeafLocationBeforeTypeVoid = false;
    for (const auto& inst : insts) {
        if (inst.op == kOpTypeVoid) {
            seenTypeVoid = true;
        }
        if (inst.op == kOpDecorate && inst.args.size() == 3u && inst.args[1] == kDecLocation &&
            inst.args[2] == 3u) {
            EXPECT_FALSE(seenTypeVoid);
            sawLeafLocationBeforeTypeVoid = true;
        }
    }
    EXPECT_TRUE(seenTypeVoid);
    EXPECT_TRUE(sawLeafLocationBeforeTypeVoid);
}

TEST(SpirvStructIoLowerTest, BailsOutOnUnhandledInterfaceDecorations) {
    // Member decoration with Component must not be silently dropped.
    {
        auto m = spvHeader(20);
        emit(m, kOpEntryPoint, {4, 4, 0x6e69616du, 0, 11});
        emit(m, kOpDecorate, {11, kDecLocation, 0});
        emit(m, kOpMemberDecorate, {7, 0, kDecComponent, 2});
        emit(m, kOpTypeVoid, {1});
        emit(m, kOpTypeFunction, {2, 1});
        emit(m, kOpTypeFloat, {5, 32});
        emit(m, kOpTypeVector, {6, 5, 2});
        emit(m, kOpTypeStruct, {7, 6});
        emit(m, kOpTypePointer, {9, kStorageInput, 7});
        emit(m, kOpVariable, {9, 11, kStorageInput});
        emit(m, kOpFunction, {1, 4, 0, 2});
        emit(m, kOpLabel, {12});
        emit(m, kOpLoad, {7, 14, 11});
        emit(m, kOpReturn, {});
        emit(m, kOpFunctionEnd, {});

        std::vector<uint32_t> lowered;
        EXPECT_FALSE(LowerStructIoVariables(m.data(), m.size(), &lowered));
        EXPECT_TRUE(lowered.empty());
    }

    // Variable decoration with PerVertexKHR must not be silently dropped.
    {
        auto m = spvHeader(20);
        emit(m, kOpEntryPoint, {4, 4, 0x6e69616du, 0, 11});
        emit(m, kOpDecorate, {11, kDecLocation, 0});
        emit(m, kOpDecorate, {11, kDecPerVertexKHR});
        emit(m, kOpTypeVoid, {1});
        emit(m, kOpTypeFunction, {2, 1});
        emit(m, kOpTypeFloat, {5, 32});
        emit(m, kOpTypeVector, {6, 5, 4});
        emit(m, kOpTypeStruct, {7, 6});
        emit(m, kOpTypePointer, {9, kStorageInput, 7});
        emit(m, kOpVariable, {9, 11, kStorageInput});
        emit(m, kOpFunction, {1, 4, 0, 2});
        emit(m, kOpLabel, {12});
        emit(m, kOpLoad, {7, 14, 11});
        emit(m, kOpReturn, {});
        emit(m, kOpFunctionEnd, {});

        std::vector<uint32_t> lowered;
        EXPECT_FALSE(LowerStructIoVariables(m.data(), m.size(), &lowered));
        EXPECT_TRUE(lowered.empty());
    }
}

TEST(SpirvStructIoLowerTest, RejectsMalformedShortEntryPoint) {
    auto m = spvHeader(20);
    // Word count 3 (< 4): missing name string.
    emit(m, kOpEntryPoint, {0, 4});
    emit(m, kOpDecorate, {11, kDecLocation, 0});
    emit(m, kOpTypeVoid, {1});
    emit(m, kOpTypeFunction, {2, 1});
    emit(m, kOpTypeFloat, {5, 32});
    emit(m, kOpTypeVector, {6, 5, 4});
    emit(m, kOpTypeStruct, {7, 6});
    emit(m, kOpTypePointer, {9, kStorageOutput, 7});
    emit(m, kOpVariable, {9, 11, kStorageOutput});
    emit(m, kOpFunction, {1, 4, 0, 2});
    emit(m, kOpLabel, {12});
    emit(m, kOpReturn, {});
    emit(m, kOpFunctionEnd, {});

    std::vector<uint32_t> lowered;
    EXPECT_FALSE(LowerStructIoVariables(m.data(), m.size(), &lowered));
    EXPECT_TRUE(lowered.empty());
}

}  // namespace
}  // namespace vk
}  // namespace host
}  // namespace gfxstream
