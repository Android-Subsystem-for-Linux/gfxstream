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

#include <cctype>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_set>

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

struct GlcppExtState {
    void* memCtx = nullptr;
    const char* enabledExtensions = nullptr;
};

bool isIdentChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

void defineExtensionsFromString(void (*addBuiltinDefine)(glcpp_parser_t*, const char*, int),
                                glcpp_parser_t* parser, void* memCtx, const char* exts) {
    if (!exts) return;
    std::unordered_set<std::string> seen;
    const char* p = exts;
    while (*p != '\0') {
        while (*p != '\0' && std::isspace(static_cast<unsigned char>(*p))) ++p;
        if (*p == '\0') break;
        const char* start = p;
        while (*p != '\0' && !std::isspace(static_cast<unsigned char>(*p))) ++p;
        const size_t len = static_cast<size_t>(p - start);
        if (len <= 3 || std::strncmp(start, "GL_", 3) != 0) continue;
        std::string tok(start, len);
        if (tok == "GL_ES" || tok == "GL_OES_EGL_image_external" ||
            tok == "GL_OES_EGL_image_external_essl3") {
            continue;
        }
        bool valid = true;
        for (char c : tok) {
            if (!isIdentChar(c)) {
                valid = false;
                break;
            }
        }
        if (valid && seen.insert(tok).second) {
            // Mesa's _define_object_macro inserts the raw identifier pointer as the
            // parser->defines hash key without copying it; keep the string alive on memCtx.
            char* owned = ralloc_strndup(memCtx, tok.c_str(), tok.size());
            if (owned) {
                addBuiltinDefine(parser, owned, 1);
            }
        }
    }
}

void addGlesExtensionDefines(struct _mesa_glsl_parse_state* rawState,
                             void (*addBuiltinDefine)(glcpp_parser_t*, const char*, int),
                             glcpp_parser_t* parser, unsigned version, bool es) {
    if (!es) return;
    addBuiltinDefine(parser, "GL_OES_EGL_image_external", 1);
    if (version >= 300) {
        addBuiltinDefine(parser, "GL_OES_EGL_image_external_essl3", 1);
    }
    const auto* extState = reinterpret_cast<const GlcppExtState*>(rawState);
    if (extState && extState->enabledExtensions != nullptr) {
        defineExtensionsFromString(addBuiltinDefine, parser, extState->memCtx,
                                   extState->enabledExtensions);
        return;
    }

    static constexpr const char* kBaselineGles2Exts[] = {
        "GL_OES_standard_derivatives",
        "GL_OES_texture_3D",
        "GL_EXT_frag_depth",
        "GL_EXT_shader_texture_lod",
    };
    for (const char* ext : kBaselineGles2Exts) {
        addBuiltinDefine(parser, ext, 1);
    }
    if (version >= 300) {
        static constexpr const char* kBaselineGles3Exts[] = {
            "GL_EXT_shader_io_blocks",
            "GL_OES_shader_io_blocks",
            "GL_OES_sample_variables",
            "GL_OES_shader_multisample_interpolation",
            "GL_OES_shader_image_atomic",
            "GL_EXT_gpu_shader5",
            "GL_OES_gpu_shader5",
            "GL_EXT_texture_buffer",
            "GL_OES_texture_buffer",
            "GL_EXT_geometry_shader",
            "GL_OES_geometry_shader",
            "GL_EXT_tessellation_shader",
            "GL_OES_tessellation_shader",
            "GL_EXT_primitive_bounding_box",
            "GL_OES_primitive_bounding_box",
            "GL_EXT_texture_cube_map_array",
            "GL_OES_texture_cube_map_array",
        };
        for (const char* ext : kBaselineGles3Exts) {
            addBuiltinDefine(parser, ext, 1);
        }
    }
}

}  // namespace

std::string PreprocessGlsl(const std::string& source, const char* enabledExtensions) {
    void* memCtx = ralloc_context(nullptr);
    if (!memCtx) {
        return source;
    }

    GlcppExtState extState{memCtx, enabledExtensions};
    const char* shader = source.c_str();
    char* infoLog = ralloc_strdup(memCtx, "");
    int errors = glcpp_preprocess(memCtx, &shader, &infoLog, &addGlesExtensionDefines, &extState,
                                  getGlcppContext());
    std::string result = (errors == 0 && shader != nullptr) ? std::string(shader) : source;
    ralloc_free(memCtx);
    return result;
}

}  // namespace gfxstream
