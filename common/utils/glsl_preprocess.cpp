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

#include <memory>

#ifndef HAVE_PTHREAD
#define HAVE_PTHREAD 1
#endif
#ifndef HAVE_STRUCT_TIMESPEC
#define HAVE_STRUCT_TIMESPEC 1
#endif
#if !defined(__APPLE__) && !defined(_WIN32) && !defined(HAVE_ENDIAN_H)
#define HAVE_ENDIAN_H 1
#endif

#include "main/mtypes.h"
#include "util/hash_table.h"
#include "util/ralloc.h"
#include "util/string_buffer.h"

extern "C" {
#include "glcpp.h"
}

namespace gfxstream {
namespace {

struct gl_context* getGlcppContext() {
    // gl_context is large (~100 KB) and read-only during glcpp_preprocess;
    // keep a single heap-allocated instance rather than placing it on the stack.
    static struct gl_context* ctx = []() {
        auto* c = new struct gl_context();
        c->API = API_OPENGLES2;
        c->Const.DisableGLSLLineContinuations = false;
        c->Const.AllowExtraPPTokens = true;
        return c;
    }();
    return ctx;
}

void addGlesExtensionDefines(struct _mesa_glsl_parse_state*,
                             void (*addBuiltinDefine)(glcpp_parser_t*, const char*, int),
                             glcpp_parser_t* parser, unsigned version, bool es) {
    if (!es) return;
    addBuiltinDefine(parser, "GL_OES_EGL_image_external", 1);
    if (version >= 300) {
        addBuiltinDefine(parser, "GL_OES_EGL_image_external_essl3", 1);
    }
}

}  // namespace

std::string PreprocessGlsl(const std::string& source) {
    void* memCtx = ralloc_context(nullptr);
    if (!memCtx) {
        return source;
    }

    const char* shader = source.c_str();
    char* infoLog = ralloc_strdup(memCtx, "");
    int errors = glcpp_preprocess(memCtx, &shader, &infoLog, &addGlesExtensionDefines, nullptr,
                                  getGlcppContext());
    std::string result = (errors == 0 && shader != nullptr) ? std::string(shader) : source;
    ralloc_free(memCtx);
    return result;
}

}  // namespace gfxstream
