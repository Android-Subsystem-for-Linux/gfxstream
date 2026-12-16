// Copyright 2026 The Android Open Source Project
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

#include <string>

namespace gfxstream {
namespace host {
namespace gl {

// Qualcomm Adreno proprietary GLES drivers miscompile GLSL ES 3.x fragment
// shaders that pass a struct-typed `in` varying directly as a function argument
// or `return` expression (the callee reads all zeros). Copying the varying into
// a local variable first avoids the compiler bug.
//
// Rewrites `source` in-place (preserving original semantics) if it declares any
// fragment shader `in` variables of struct type. Returns true if `source` was
// modified, false if no rewrite was needed.
bool RewriteAdrenoFragmentStructInputs(std::string& source,
                                       const char* enabledExtensions = nullptr);

}  // namespace gl
}  // namespace host
}  // namespace gfxstream
