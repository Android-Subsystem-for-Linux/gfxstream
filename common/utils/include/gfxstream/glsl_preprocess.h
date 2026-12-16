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

// Preprocesses a GLSL ES source string by splicing backslash-newline continuations,
// stripping comments, evaluating #if/#ifdef/#ifndef/#elif/#else/#endif conditionals,
// and expanding #define/#undef macros in active regions. Preserves active #version,
// #extension, #pragma, #line, and #error directives.
//
// When `enabledExtensions` is non-null (a space-separated GL_EXTENSIONS string from
// the active GL context), every listed `GL_*` token is predefined to 1 during
// preprocessing; when null, standard GLES shader extension macros are predefined so
// `#ifdef GL_OES_*` / `#ifdef GL_EXT_*` guards are not silently stripped.
std::string PreprocessGlsl(const std::string& source, const char* enabledExtensions = nullptr);

}  // namespace gfxstream
