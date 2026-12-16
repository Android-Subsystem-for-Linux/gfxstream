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

#include "sampler_external_rewrite.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

void expect(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::exit(1);
    }
}

void testInactiveBranchIgnored() {
    const std::string orig = R"(#version 310 es
#define GSK_N_TEXTURES 1
#ifdef GSK_TEXTURE0_IS_EXTERNAL
#extension GL_OES_EGL_image_external_essl3 : require
uniform samplerExternalOES GSK_TEXTURE0;
#else
uniform sampler2D GSK_TEXTURE0;
#endif
void main() {}
)";
    std::string src = orig;
    std::vector<std::string> names = {"stale_name"};
    gfxstream::guest::ReplaceSamplerExternalWith2D(src, &names);
    expect(names.empty(), "inactive branch must not record external sampler names");
    expect(src == orig, "source with only inactive external sampler must stay untouched");
}

void testCommentedOutIgnored() {
    const std::string orig = R"(#version 300 es
// uniform samplerExternalOES lineComment;
/* uniform samplerExternalOES blockComment; */
uniform sampler2D realTex;
void main() {}
)";
    std::string src = orig;
    std::vector<std::string> names;
    gfxstream::guest::ReplaceSamplerExternalWith2D(src, &names);
    expect(names.empty(), "commented-out samplerExternalOES must not be recorded");
    expect(src == orig, "comment-only shader must stay untouched");
}

void testActiveExternalAndHelperParam() {
    std::string src = R"(#version 310 es
#define GSK_TEXTURE0_IS_EXTERNAL 1
#extension GL_OES_EGL_image_external_essl3 : require
#extension GL_OES_standard_derivatives : enable
#ifdef GSK_TEXTURE0_IS_EXTERNAL
uniform lowp samplerExternalOES GSK_TEXTURE0;
#else
uniform sampler2D GSK_TEXTURE0;
#endif
vec4 helper(samplerExternalOES tex, vec2 p) { return texture(tex, p); }
void main() {}
)";
    std::vector<std::string> names;
    gfxstream::guest::ReplaceSamplerExternalWith2D(src, &names);
    expect(names.size() == 1 && names[0] == "GSK_TEXTURE0",
           "must record only uniform name, not function param");
    expect(src.find("samplerExternalOES") == std::string::npos,
           "all active samplerExternalOES tokens must be replaced with sampler2D");
    expect(src.find("GL_OES_EGL_image_external") == std::string::npos,
           "external extension directive must be stripped");
    expect(src.find("GL_OES_standard_derivatives") != std::string::npos,
           "unrelated extension directive must be preserved");
    expect(src.find("vec4 helper(sampler2D tex, vec2 p)") != std::string::npos,
           "helper parameter type must become sampler2D");
}

void testMacroAliasAndMultiDecl() {
    std::string src = R"(#version 300 es
#extension GL_OES_EGL_image_external : require
#define EXT_SAMPLER samplerExternalOES
uniform EXT_SAMPLER s0, s1[2];
void main() {}
)";
    std::vector<std::string> names;
    gfxstream::guest::ReplaceSamplerExternalWith2D(src, &names);
    expect(names.size() == 2 && names[0] == "s0" && names[1] == "s1",
           "must record both declarators through macro alias");
    expect(src.find("samplerExternalOES") == std::string::npos, "no external type left");
}

}  // namespace

int main() {
    testInactiveBranchIgnored();
    testCommentedOutIgnored();
    testActiveExternalAndHelperParam();
    testMacroAliasAndMultiDecl();
    return 0;
}
