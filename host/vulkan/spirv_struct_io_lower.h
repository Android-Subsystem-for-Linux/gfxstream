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

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace gfxstream {
namespace host {
namespace vk {

constexpr uint32_t kQualcommVendorId = 0x5143;

// Lowers non-Block OpTypeStruct stage Input/Output variables (e.g. GLSL
// `layout(location = N) flat out Rect _rect;` / `in RoundedRect _outline;`)
// into individual scalar/vector/matrix/array Input/Output variables assigned
// consecutive Vulkan Location slots per SPIR-V / Vulkan 1.1+ location rules.
//
// Qualcomm Adreno proprietary Vulkan drivers (libllvm-glnext.so) crash with a
// null-pointer dereference inside CreateQGLCShader when compiling shaders with
// non-Block struct-typed stage interface variables.
//
// Returns true and writes the rewritten SPIR-V binary into `outWords` if at
// least one struct Input/Output variable was lowered; returns false without
// modifying `outWords` if no lowering was needed or applicable.
bool LowerStructIoVariables(const uint32_t* words, size_t wordCount,
                            std::vector<uint32_t>* outWords);

}  // namespace vk
}  // namespace host
}  // namespace gfxstream
