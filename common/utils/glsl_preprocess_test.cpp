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

#include "gfxstream/glsl_preprocess.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

void expectContains(const std::string& haystack, const std::string& needle, const char* label) {
    if (haystack.find(needle) == std::string::npos) {
        std::fprintf(stderr, "FAIL [%s]: expected to find [%s] in:\n%s\n", label, needle.c_str(),
                     haystack.c_str());
        std::exit(1);
    }
}

void expectNotContains(const std::string& haystack, const std::string& needle, const char* label) {
    if (haystack.find(needle) != std::string::npos) {
        std::fprintf(stderr, "FAIL [%s]: did not expect to find [%s] in:\n%s\n", label,
                     needle.c_str(), haystack.c_str());
        std::exit(1);
    }
}

void testConditionalsAndVersion() {
    const std::string src = R"(
#version 310 es
#define GSK_GLES 1
#define GSK_N_TEXTURES 1
#if __VERSION__ < 420 || (defined(GSK_GLES) && __VERSION__ < 310)
layout(std140)
#else
layout(std140, binding = 0)
#endif
uniform PushConstants { mat4 mvp; } push;

#if GSK_N_TEXTURES > 0
#ifdef GSK_TEXTURE0_IS_EXTERNAL
uniform samplerExternalOES GSK_TEXTURE0;
#else
uniform sampler2D GSK_TEXTURE0;
#endif
#endif
)";
    std::string out = gfxstream::PreprocessGlsl(src);
    expectContains(out, "#version 310 es", "version preserved");
    expectContains(out, "layout(std140)", "if true branch taken");
    expectNotContains(out, "binding = 0", "if else branch dropped");
    expectContains(out, "uniform sampler2D GSK_TEXTURE0;", "else branch taken");
    expectNotContains(out, "samplerExternalOES", "inactive ifdef branch dropped");
}

void testCommentsAndFunctionMacros() {
    const std::string src = R"(
#version 310 es
#define PASS_FLAT(_loc) flat in
#define MUL(a, b) ((a) * (b))
#define FLAG 2u
/*
 * #define GSK_TEXTURE0_IS_EXTERNAL 1
 * uniform samplerExternalOES fake_block;
 */
// uniform samplerExternalOES fake_line;
PASS_FLAT(1) Rect _rect;
#if (FLAG & 3u) == 2u
int v = MUL(1 + 2,
            3 + 4);
#elif 1
int bad_elif = 1;
#endif
)";
    std::string out = gfxstream::PreprocessGlsl(src);
    expectNotContains(out, "fake_block", "block comment stripped");
    expectNotContains(out, "fake_line", "line comment stripped");
    expectContains(out, "flat in Rect _rect;", "function macro expanded");
    expectContains(out, "((1 + 2) * (3 + 4))", "multiline function macro expanded");
    expectNotContains(out, "bad_elif", "elif skipped after taken if");
}

void testRecursionAndUndef() {
    const std::string src = R"(
#define A B
#define B A
#define X 1
int a = A;
int x1 = X;
#undef X
#ifdef X
int bad = 1;
#endif
#define X 2
int x2 = X;
)";
    std::string out = gfxstream::PreprocessGlsl(src);
    expectContains(out, "int a = A;", "recursive macro terminates");
    expectContains(out, "int x1 = 1;", "first X value");
    expectNotContains(out, "bad", "undef disables ifdef");
    expectContains(out, "int x2 = 2;", "redefined X value");
}

void testLineSplicingAndNumericSuffix() {
    const std::string src =
        "#define u SHOULD_NOT_EXPAND\n"
        "#define FOO(x) \\\n"
        "  ((x) + 2u)\n"
        "uint y = FOO(0xFFu);\n";
    std::string out = gfxstream::PreprocessGlsl(src);
    expectNotContains(out, "SHOULD_NOT_EXPAND", "u suffix in number not expanded");
    expectContains(out, "((0xFFu) + 2u)", "spliced macro expanded");
}

void testGlesBuiltinsAndExtensions() {
    const std::string src = R"(#version 300 es
#if defined(GL_ES) && defined(GL_OES_EGL_image_external) && defined(GL_OES_EGL_image_external_essl3)
#extension GL_OES_EGL_image_external_essl3 : require
uniform samplerExternalOES tex;
#else
uniform sampler2D tex;
#endif
)";
    std::string out = gfxstream::PreprocessGlsl(src);
    expectContains(out, "#extension GL_OES_EGL_image_external_essl3 : require",
                   "extension preserved");
    expectContains(out, "uniform samplerExternalOES tex;", "gles extension macros defined");
}

}  // namespace

int main() {
    testConditionalsAndVersion();
    testCommentsAndFunctionMacros();
    testRecursionAndUndef();
    testLineSplicingAndNumericSuffix();
    testGlesBuiltinsAndExtensions();
    return 0;
}
