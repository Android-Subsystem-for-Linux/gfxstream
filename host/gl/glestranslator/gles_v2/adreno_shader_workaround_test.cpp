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

#include "adreno_shader_workaround.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

void expect(bool cond, const char* msg, const std::string& ctx = "") {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n%s\n", msg, ctx.c_str());
        std::exit(1);
    }
}

void testNoStructInputsUntouched() {
    const std::string orig = R"(#version 310 es
precision highp float;
struct Helper { vec4 v; };
uniform Helper u_h;
flat in vec4 v_color;
out vec4 out_color;
vec4 f(Helper h) { return h.v; }
void main() { out_color = f(u_h) + v_color; }
)";
    std::string src = orig;
    bool changed = gfxstream::host::gl::RewriteAdrenoFragmentStructInputs(src);
    expect(!changed && src == orig, "uniform struct and vec4 in must not trigger rewrite", src);
}

void testMacroFlatStructInputRewritten() {
    std::string src = R"(#version 310 es
precision highp float;
#define PASS(_loc) in
#define PASS_FLAT(_loc) flat in
struct Rect { vec4 bounds; };
struct RoundedRect { vec4 bounds; vec4 cw; vec4 ch; };
float rect_cov(Rect r, vec2 p) { return r.bounds.x + p.x; }
float rrect_cov(RoundedRect r, vec2 p) { return r.bounds.y + p.y; }
PASS(0) vec2 _pos;
PASS_FLAT(1) Rect _rect;
PASS_FLAT(2) RoundedRect _outside, _inside;
out vec4 out_color;
void main() {
    float a = rect_cov(_rect, _pos);
    float b = rrect_cov(_outside, _pos) - rrect_cov(_inside, _pos);
    out_color = vec4(a, b, _rect.bounds.z, 1.0);
}
)";
    bool changed = gfxstream::host::gl::RewriteAdrenoFragmentStructInputs(src);
    expect(changed, "struct inputs must be rewritten", src);
    expect(src.find("Rect __gfxstream_adreno_in__rect()") != std::string::npos,
           "helper for _rect emitted", src);
    expect(src.find("RoundedRect __gfxstream_adreno_in__outside()") != std::string::npos,
           "helper for _outside emitted", src);
    expect(src.find("RoundedRect __gfxstream_adreno_in__inside()") != std::string::npos,
           "helper for _inside emitted", src);
    expect(src.find("rect_cov(__gfxstream_adreno_in__rect(), _pos)") != std::string::npos,
           "_rect arg rewritten", src);
    expect(src.find("rrect_cov(__gfxstream_adreno_in__outside(), _pos)") != std::string::npos,
           "_outside arg rewritten", src);
    expect(src.find("rrect_cov(__gfxstream_adreno_in__inside(), _pos)") != std::string::npos,
           "_inside arg rewritten", src);
    expect(src.find("__gfxstream_adreno_in__rect().bounds.z") != std::string::npos,
           "member access rewritten cleanly", src);
}

void testShadowingAndMemberAccessPreserved() {
    std::string src = R"(#version 310 es
precision highp float;
struct Rect { vec4 bounds; };
struct Wrap { Rect _rect; };
flat in Rect _rect;
out vec4 out_color;
vec4 use_param(Rect _rect) {
    return _rect.bounds;
}
vec4 use_local() {
    Rect _rect = Rect(vec4(1.0));
    return _rect.bounds;
}
vec4 use_member(Wrap w) {
    return w._rect.bounds;
}
vec4 use_varying() {
    Rect r = _rect;
    return r.bounds;
}
void main() {
    out_color = use_param(_rect) + use_local() + use_member(Wrap(_rect)) + use_varying();
}
)";
    bool changed = gfxstream::host::gl::RewriteAdrenoFragmentStructInputs(src);
    expect(changed, "varying must trigger rewrite", src);
    auto paramPos = src.find("vec4 use_param(Rect _rect)");
    auto localPos = src.find("vec4 use_local()");
    auto memberPos = src.find("vec4 use_member(Wrap w)");
    expect(paramPos != std::string::npos && localPos != std::string::npos &&
               memberPos != std::string::npos,
           "helper functions preserved", src);
    expect(src.substr(paramPos, localPos - paramPos).find("return _rect.bounds;") !=
               std::string::npos,
           "parameter shadowing must not be rewritten", src);
    expect(src.substr(localPos, memberPos - localPos).find("return _rect.bounds;") !=
               std::string::npos,
           "local variable shadowing must not be rewritten", src);
    expect(src.find("return w._rect.bounds;") != std::string::npos,
           "member access w._rect must not be rewritten", src);
    expect(src.find("Rect r = __gfxstream_adreno_in__rect();") != std::string::npos,
           "varying initializer must be rewritten", src);
    expect(src.find("use_param(__gfxstream_adreno_in__rect())") != std::string::npos,
           "call arg in main must be rewritten", src);
    expect(src.find("Wrap(__gfxstream_adreno_in__rect())") != std::string::npos,
           "constructor arg in main must be rewritten", src);
}

void testVarNamedLikeInternalTemp() {
    std::string src = R"(#version 310 es
precision highp float;
struct S { vec4 c; };
in S _v;
out vec4 o;
vec4 f(S s) { return s.c; }
void main() { o = f(_v); }
)";
    bool changed = gfxstream::host::gl::RewriteAdrenoFragmentStructInputs(src);
    expect(changed, "smooth struct input must trigger rewrite", src);
    expect(src.find("S __gfxstream_adreno_tmp = _v;") != std::string::npos,
           "helper temp must not shadow _v", src);
    expect(src.find("o = f(__gfxstream_adreno_in__v());") != std::string::npos,
           "call arg rewritten", src);
}

}  // namespace

int main() {
    testNoStructInputsUntouched();
    testMacroFlatStructInputRewritten();
    testShadowingAndMemberAccessPreserved();
    testVarNamedLikeInternalTemp();
    return 0;
}
