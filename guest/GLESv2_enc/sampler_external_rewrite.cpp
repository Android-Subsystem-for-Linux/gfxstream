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

#include <string>
#include <vector>

#include "gfxstream/glsl_preprocess.h"

namespace gfxstream {
namespace guest {
namespace {

bool isIdentStart(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

bool isIdentChar(char c) {
    return isIdentStart(c) || (c >= '0' && c <= '9');
}

bool isHorizSpace(char c) {
    return c == ' ' || c == '\t' || c == '\v' || c == '\f';
}

bool isExternalExtensionLine(const std::string& s, size_t lineStart, size_t lineEnd) {
    size_t i = lineStart;
    while (i < lineEnd && isHorizSpace(s[i])) ++i;
    if (i >= lineEnd || s[i] != '#') return false;
    ++i;
    while (i < lineEnd && isHorizSpace(s[i])) ++i;
    size_t kwStart = i;
    while (i < lineEnd && isIdentChar(s[i])) ++i;
    if (s.compare(kwStart, i - kwStart, "extension") != 0) return false;
    while (i < lineEnd && isHorizSpace(s[i])) ++i;
    size_t extStart = i;
    while (i < lineEnd && isIdentChar(s[i])) ++i;
    size_t extLen = i - extStart;
    return s.compare(extStart, extLen, "GL_OES_EGL_image_external") == 0 ||
           s.compare(extStart, extLen, "GL_OES_EGL_image_external_essl3") == 0;
}

void collectUniformDeclarators(const std::string& pp, size_t pos,
                               std::vector<std::string>* outNames) {
    size_t i = pos;
    int bracketDepth = 0;
    bool expectName = true;
    while (i < pp.size()) {
        char c = pp[i];
        if (c == ';') break;
        if (c == '(' && bracketDepth == 0) break;
        if (c == '[') {
            ++bracketDepth;
            ++i;
        } else if (c == ']') {
            if (bracketDepth > 0) --bracketDepth;
            ++i;
        } else if (c == ',' && bracketDepth == 0) {
            expectName = true;
            ++i;
        } else if (bracketDepth == 0 && expectName && isIdentStart(c)) {
            size_t s = i;
            while (i < pp.size() && isIdentChar(pp[i])) ++i;
            outNames->push_back(pp.substr(s, i - s));
            expectName = false;
        } else {
            ++i;
        }
    }
}

}  // namespace

void ReplaceSamplerExternalWith2D(std::string& source, std::vector<std::string>* outNames,
                                  const char* enabledExtensions) {
    if (outNames) outNames->clear();
    if (source.find("samplerExternalOES") == std::string::npos &&
        source.find("GL_OES_EGL_image_external") == std::string::npos) {
        return;
    }

    std::string pp = PreprocessGlsl(source, enabledExtensions);
    std::string out;
    out.reserve(pp.size());

    bool modified = false;
    int braceDepth = 0;
    int parenDepth = 0;
    bool isUniformStmt = false;
    bool atLineStart = true;

    size_t i = 0;
    while (i < pp.size()) {
        if (atLineStart) {
            size_t lineStart = i;
            size_t scan = i;
            while (scan < pp.size() && isHorizSpace(pp[scan])) ++scan;
            if (scan < pp.size() && pp[scan] == '#') {
                size_t nl = pp.find('\n', lineStart);
                size_t lineEnd = (nl == std::string::npos) ? pp.size() : nl;
                if (isExternalExtensionLine(pp, lineStart, lineEnd)) {
                    modified = true;
                } else {
                    out.append(pp, lineStart, lineEnd - lineStart);
                }
                if (nl != std::string::npos) {
                    out.push_back('\n');
                    i = nl + 1;
                } else {
                    i = pp.size();
                }
                atLineStart = true;
                continue;
            }
            atLineStart = false;
        }

        char c = pp[i];
        if (c == '\n') {
            out.push_back(c);
            ++i;
            atLineStart = true;
            continue;
        }
        if (isIdentStart(c)) {
            size_t s = i;
            while (i < pp.size() && isIdentChar(pp[i])) ++i;
            size_t len = i - s;
            if (braceDepth == 0 && parenDepth == 0 && pp.compare(s, len, "uniform") == 0) {
                isUniformStmt = true;
                out.append(pp, s, len);
            } else if (pp.compare(s, len, "samplerExternalOES") == 0) {
                modified = true;
                out.append("sampler2D");
                if (outNames && isUniformStmt && braceDepth == 0 && parenDepth == 0) {
                    collectUniformDeclarators(pp, i, outNames);
                }
            } else {
                out.append(pp, s, len);
            }
            continue;
        }

        if (c == '{') {
            ++braceDepth;
            isUniformStmt = false;
        } else if (c == '}') {
            if (braceDepth > 0) --braceDepth;
            isUniformStmt = false;
        } else if (c == '(') {
            ++parenDepth;
        } else if (c == ')') {
            if (parenDepth > 0) --parenDepth;
        } else if (c == ';' && braceDepth == 0 && parenDepth == 0) {
            isUniformStmt = false;
        }
        out.push_back(c);
        ++i;
    }

    if (modified) {
        source = std::move(out);
    }
}

}  // namespace guest
}  // namespace gfxstream
