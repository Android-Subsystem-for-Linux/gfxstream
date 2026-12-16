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

#include <cctype>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "gfxstream/glsl_preprocess.h"

namespace gfxstream {
namespace host {
namespace gl {
namespace {

enum class TokKind {
    Ident,
    Number,
    Punct,
    Directive,
};

struct Token {
    TokKind kind;
    size_t start;
    size_t len;
};

bool isIdentStart(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

bool isIdentChar(char c) {
    return isIdentStart(c) || (c >= '0' && c <= '9');
}

bool isHorizSpace(char c) {
    return c == ' ' || c == '\t' || c == '\v' || c == '\f';
}

std::string tokStr(const std::string& src, const Token& t) {
    return src.substr(t.start, t.len);
}

bool tokEq(const std::string& src, const Token& t, const char* lit) {
    return t.kind != TokKind::Directive && src.compare(t.start, t.len, lit) == 0;
}

bool tokChar(const std::string& src, const Token& t, char c) {
    return t.kind == TokKind::Punct && t.len == 1 && src[t.start] == c;
}

std::vector<Token> tokenize(const std::string& pp) {
    std::vector<Token> tokens;
    bool atLineStart = true;
    size_t i = 0;
    while (i < pp.size()) {
        if (atLineStart) {
            size_t scan = i;
            while (scan < pp.size() && isHorizSpace(pp[scan])) ++scan;
            if (scan < pp.size() && pp[scan] == '#') {
                size_t nl = pp.find('\n', scan);
                size_t end = (nl == std::string::npos) ? pp.size() : nl;
                tokens.push_back(Token{TokKind::Directive, scan, end - scan});
                i = (nl == std::string::npos) ? pp.size() : (nl + 1);
                atLineStart = true;
                continue;
            }
            atLineStart = false;
        }
        char c = pp[i];
        if (c == '\n') {
            ++i;
            atLineStart = true;
        } else if (isHorizSpace(c)) {
            ++i;
        } else if (isIdentStart(c)) {
            size_t s = i;
            while (i < pp.size() && isIdentChar(pp[i])) ++i;
            tokens.push_back(Token{TokKind::Ident, s, i - s});
        } else if (std::isdigit(static_cast<unsigned char>(c)) ||
                   (c == '.' && i + 1 < pp.size() &&
                    std::isdigit(static_cast<unsigned char>(pp[i + 1])))) {
            size_t s = i;
            if (pp[i] == '.') ++i;
            while (i < pp.size() && (isIdentChar(pp[i]) || pp[i] == '.')) {
                if ((pp[i] == 'e' || pp[i] == 'E') && i + 1 < pp.size() &&
                    (pp[i + 1] == '+' || pp[i + 1] == '-')) {
                    i += 2;
                    continue;
                }
                ++i;
            }
            tokens.push_back(Token{TokKind::Number, s, i - s});
        } else {
            tokens.push_back(Token{TokKind::Punct, i, 1});
            ++i;
        }
    }
    return tokens;
}

size_t skipBalanced(const std::string& pp, const std::vector<Token>& toks, size_t openIdx,
                    char openCh, char closeCh) {
    int depth = 1;
    size_t i = openIdx + 1;
    while (i < toks.size() && depth > 0) {
        if (tokChar(pp, toks[i], openCh)) {
            ++depth;
        } else if (tokChar(pp, toks[i], closeCh)) {
            --depth;
        }
        ++i;
    }
    return i;
}

bool isQualifierKeyword(const std::string& w) {
    static const std::unordered_set<std::string> kQuals = {
        "in",        "out",      "inout",    "uniform",  "buffer",    "shared",
        "const",     "flat",     "smooth",   "centroid", "sample",    "noperspective",
        "highp",     "mediump",  "lowp",     "invariant","precise",   "patch",
        "coherent",  "volatile", "restrict", "readonly", "writeonly", "attribute",
        "varying",
    };
    return kQuals.count(w) != 0;
}

bool isBuiltinType(const std::string& w) {
    static const std::unordered_set<std::string> kTypes = {
        "void",    "bool",    "int",     "uint",    "float",   "double",
        "vec2",    "vec3",    "vec4",    "bvec2",   "bvec3",   "bvec4",
        "ivec2",   "ivec3",   "ivec4",   "uvec2",   "uvec3",   "uvec4",
        "dvec2",   "dvec3",   "dvec4",   "mat2",    "mat3",    "mat4",
        "mat2x2",  "mat2x3",  "mat2x4",  "mat3x2",  "mat3x3",  "mat3x4",
        "mat4x2",  "mat4x3",  "mat4x4",
    };
    return kTypes.count(w) != 0;
}

struct StructInputDecl {
    std::string typeName;
    std::string varName;
    size_t semiTokenIdx;
};

void collectDeclarators(const std::string& pp, const std::vector<Token>& toks, size_t startIdx,
                        const std::string& typeName, std::vector<StructInputDecl>* outDecls,
                        size_t* endIdxOut) {
    std::vector<std::string> names;
    size_t i = startIdx;
    bool valid = true;
    while (i < toks.size() && !tokChar(pp, toks[i], ';')) {
        if (toks[i].kind != TokKind::Ident) {
            valid = false;
            break;
        }
        std::string varName = tokStr(pp, toks[i]);
        ++i;
        if (i < toks.size() && (tokChar(pp, toks[i], '(') || tokChar(pp, toks[i], '['))) {
            valid = false;
            break;
        }
        names.push_back(std::move(varName));
        if (i < toks.size() && tokChar(pp, toks[i], ',')) {
            ++i;
        } else if (i < toks.size() && tokChar(pp, toks[i], ';')) {
            break;
        } else {
            valid = false;
            break;
        }
    }
    if (valid && i < toks.size() && tokChar(pp, toks[i], ';') && !names.empty()) {
        for (const auto& name : names) {
            outDecls->push_back(StructInputDecl{typeName, name, i});
        }
        *endIdxOut = i + 1;
        return;
    }
    while (i < toks.size() && !tokChar(pp, toks[i], ';') && !tokChar(pp, toks[i], '{')) ++i;
    if (i < toks.size() && tokChar(pp, toks[i], '{')) {
        i = skipBalanced(pp, toks, i, '{', '}');
    } else if (i < toks.size()) {
        ++i;
    }
    *endIdxOut = i;
}

void scanTopLevelDecls(const std::string& pp, const std::vector<Token>& toks,
                       std::unordered_set<std::string>* structNames,
                       std::vector<StructInputDecl>* outDecls) {
    size_t i = 0;
    while (i < toks.size()) {
        if (toks[i].kind == TokKind::Directive || tokChar(pp, toks[i], ';')) {
            ++i;
            continue;
        }
        if (tokChar(pp, toks[i], '{')) {
            i = skipBalanced(pp, toks, i, '{', '}');
            continue;
        }

        bool hasIn = false;
        bool disqualified = false;
        while (i < toks.size()) {
            if (tokEq(pp, toks[i], "layout")) {
                ++i;
                if (i < toks.size() && tokChar(pp, toks[i], '(')) {
                    i = skipBalanced(pp, toks, i, '(', ')');
                }
                continue;
            }
            if (toks[i].kind == TokKind::Ident) {
                std::string w = tokStr(pp, toks[i]);
                if (isQualifierKeyword(w)) {
                    if (w == "in") {
                        hasIn = true;
                    } else if (w == "out" || w == "uniform" || w == "buffer" || w == "const" ||
                               w == "shared") {
                        disqualified = true;
                    }
                    ++i;
                    continue;
                }
            }
            break;
        }
        if (i >= toks.size()) break;

        if (tokEq(pp, toks[i], "struct")) {
            ++i;
            std::string sName;
            if (i < toks.size() && toks[i].kind == TokKind::Ident) {
                sName = tokStr(pp, toks[i]);
                ++i;
            }
            if (i < toks.size() && tokChar(pp, toks[i], '{')) {
                if (!sName.empty()) structNames->insert(sName);
                i = skipBalanced(pp, toks, i, '{', '}');
            }
            if (hasIn && !disqualified && !sName.empty() && i < toks.size() &&
                !tokChar(pp, toks[i], ';')) {
                size_t nextIdx = i;
                collectDeclarators(pp, toks, i, sName, outDecls, &nextIdx);
                i = nextIdx;
            } else {
                while (i < toks.size() && !tokChar(pp, toks[i], ';')) ++i;
                if (i < toks.size()) ++i;
            }
            continue;
        }

        if (toks[i].kind == TokKind::Ident) {
            std::string typeName = tokStr(pp, toks[i]);
            if (hasIn && !disqualified && structNames->count(typeName)) {
                size_t nextIdx = i + 1;
                collectDeclarators(pp, toks, i + 1, typeName, outDecls, &nextIdx);
                i = nextIdx;
                continue;
            }
        }

        while (i < toks.size() && !tokChar(pp, toks[i], ';') && !tokChar(pp, toks[i], '{')) {
            if (tokChar(pp, toks[i], '(')) {
                i = skipBalanced(pp, toks, i, '(', ')');
            } else {
                ++i;
            }
        }
        if (i < toks.size() && tokChar(pp, toks[i], '{')) {
            i = skipBalanced(pp, toks, i, '{', '}');
        } else if (i < toks.size()) {
            ++i;
        }
    }
}

void extractParamNames(const std::string& pp, const std::vector<Token>& toks, size_t openParen,
                       size_t closeParen, std::unordered_set<std::string>* outParams) {
    size_t i = openParen + 1;
    while (i < closeParen) {
        size_t paramEnd = i;
        int depth = 0;
        while (paramEnd < closeParen) {
            if (tokChar(pp, toks[paramEnd], '(') || tokChar(pp, toks[paramEnd], '[')) {
                ++depth;
            } else if (tokChar(pp, toks[paramEnd], ')') || tokChar(pp, toks[paramEnd], ']')) {
                if (depth > 0) --depth;
            } else if (tokChar(pp, toks[paramEnd], ',') && depth == 0) {
                break;
            }
            ++paramEnd;
        }
        // Strip trailing array brackets to find the parameter name token.
        size_t scanEnd = paramEnd;
        while (scanEnd > i && tokChar(pp, toks[scanEnd - 1], ']')) {
            --scanEnd;
            int bd = 1;
            while (scanEnd > i && bd > 0) {
                --scanEnd;
                if (tokChar(pp, toks[scanEnd], ']')) ++bd;
                else if (tokChar(pp, toks[scanEnd], '[')) --bd;
            }
        }
        // Parameter has both type and name when at least 2 tokens precede brackets.
        if (scanEnd >= i + 2 && toks[scanEnd - 1].kind == TokKind::Ident) {
            std::string name = tokStr(pp, toks[scanEnd - 1]);
            if (name != "void" && !isQualifierKeyword(name)) {
                outParams->insert(std::move(name));
            }
        }
        i = (paramEnd < closeParen) ? (paramEnd + 1) : closeParen;
    }
}

struct LocalDeclInfo {
    std::unordered_set<size_t> declNameTokens;
    std::unordered_map<size_t, std::vector<std::string>> scopeInsertAtToken;
};

void scanLocalDeclAt(const std::string& pp, const std::vector<Token>& toks, size_t stmtStart,
                     const std::unordered_set<std::string>& structNames, LocalDeclInfo* info) {
    size_t i = stmtStart;
    while (i < toks.size()) {
        if (tokEq(pp, toks[i], "layout")) {
            ++i;
            if (i < toks.size() && tokChar(pp, toks[i], '(')) {
                i = skipBalanced(pp, toks, i, '(', ')');
            }
            continue;
        }
        if (toks[i].kind == TokKind::Ident && isQualifierKeyword(tokStr(pp, toks[i]))) {
            ++i;
            continue;
        }
        break;
    }
    if (i >= toks.size() || toks[i].kind != TokKind::Ident) return;
    std::string typeName = tokStr(pp, toks[i]);
    if (!isBuiltinType(typeName) && !structNames.count(typeName)) return;
    ++i;
    if (i >= toks.size() || toks[i].kind != TokKind::Ident) return;
    // Type constructor expression like `Rect(...)` is not a local variable declaration.
    if (i + 1 < toks.size() && tokChar(pp, toks[i + 1], '(')) return;

    while (i < toks.size()) {
        if (toks[i].kind != TokKind::Ident) break;
        size_t nameIdx = i;
        std::string varName = tokStr(pp, toks[i]);
        info->declNameTokens.insert(nameIdx);
        ++i;
        int parenDepth = 0;
        int bracketDepth = 0;
        while (i < toks.size()) {
            if (tokChar(pp, toks[i], '(')) {
                ++parenDepth;
            } else if (tokChar(pp, toks[i], ')')) {
                if (parenDepth == 0) break;
                --parenDepth;
            } else if (tokChar(pp, toks[i], '[')) {
                ++bracketDepth;
            } else if (tokChar(pp, toks[i], ']')) {
                if (bracketDepth > 0) --bracketDepth;
            } else if (parenDepth == 0 && bracketDepth == 0 &&
                       (tokChar(pp, toks[i], ',') || tokChar(pp, toks[i], ';'))) {
                break;
            }
            ++i;
        }
        // Per GLSL ES 3.10 §4.2, a local variable enters scope after its initializer.
        size_t insertIdx = (i < toks.size()) ? i : nameIdx;
        info->scopeInsertAtToken[insertIdx].push_back(std::move(varName));
        if (i < toks.size() && tokChar(pp, toks[i], ',')) {
            ++i;
            continue;
        }
        break;
    }
}

enum class ScopeKind {
    Block,
    Header,
    PendingBody,
    Stmt,
};

struct Scope {
    ScopeKind kind = ScopeKind::Block;
    bool isIf = false;
    size_t headerOpenParen = 0;
    size_t headerCloseParen = 0;
    std::unordered_set<std::string> names;
};

bool isShadowed(const std::vector<Scope>& scopes, const std::string& name) {
    for (const auto& s : scopes) {
        if (s.names.count(name)) return true;
    }
    return false;
}

bool isInterpolateBuiltin(const std::string& src, const Token& tok) {
    return tokEq(src, tok, "interpolateAtCentroid") || tokEq(src, tok, "interpolateAtSample") ||
           tokEq(src, tok, "interpolateAtOffset");
}

void collectInterpolateFirstArgRootTokens(const std::string& pp, const std::vector<Token>& toks,
                                          size_t openParenIdx,
                                          std::unordered_set<size_t>* skipTokens) {
    int pDepth = 0;
    int bDepth = 0;
    for (size_t j = openParenIdx + 1; j < toks.size(); ++j) {
        if (tokChar(pp, toks[j], '(')) {
            ++pDepth;
        } else if (tokChar(pp, toks[j], ')')) {
            if (pDepth == 0 && bDepth == 0) break;
            if (pDepth > 0) --pDepth;
        } else if (tokChar(pp, toks[j], '[')) {
            ++bDepth;
        } else if (tokChar(pp, toks[j], ']')) {
            if (bDepth > 0) --bDepth;
        } else if (tokChar(pp, toks[j], ',') && pDepth == 0 && bDepth == 0) {
            break;
        } else if (bDepth == 0 && toks[j].kind == TokKind::Ident) {
            skipTokens->insert(j);
        }
    }
}

bool nextNonDirectiveIsElse(const std::string& pp, const std::vector<Token>& toks, size_t idx) {
    for (size_t j = idx + 1; j < toks.size(); ++j) {
        if (toks[j].kind == TokKind::Directive) continue;
        return tokEq(pp, toks[j], "else");
    }
    return false;
}

void popCompletedStmtScopes(std::vector<Scope>& scopes, bool nextIsElse) {
    while (!scopes.empty() && (scopes.back().kind == ScopeKind::Stmt ||
                               scopes.back().kind == ScopeKind::PendingBody)) {
        const bool wasIf = scopes.back().isIf;
        scopes.pop_back();
        if (nextIsElse && wasIf) {
            break;
        }
    }
}

}  // namespace

bool RewriteAdrenoFragmentStructInputs(std::string& source, const char* enabledExtensions) {
    if (source.find("struct") == std::string::npos) {
        return false;
    }

    std::string pp = PreprocessGlsl(source, enabledExtensions);
    if (pp.find("struct") == std::string::npos) {
        return false;
    }

    std::vector<Token> toks = tokenize(pp);
    std::unordered_set<std::string> structNames;
    std::vector<StructInputDecl> decls;
    scanTopLevelDecls(pp, toks, &structNames, &decls);
    if (decls.empty()) {
        return false;
    }

    std::unordered_map<size_t, std::vector<const StructInputDecl*>> declsAtSemi;
    for (const auto& d : decls) {
        declsAtSemi[d.semiTokenIdx].push_back(&d);
    }

    std::unordered_map<std::string, std::string> activeInputs;
    std::vector<Scope> scopes;
    std::unordered_set<std::string> pendingParamNames;
    LocalDeclInfo localDecls;
    std::unordered_set<size_t> interpolateSkipTokens;

    bool inFunctionBody = false;
    int braceDepth = 0;
    int structBodyDepth = 0;
    int funcParenDepth = 0;
    bool pendingStructBody = false;
    bool atStmtStart = false;

    std::string out;
    out.reserve(pp.size() + decls.size() * 128);
    size_t cursor = 0;

    for (size_t i = 0; i < toks.size(); ++i) {
        const Token& tok = toks[i];
        if (tok.start > cursor) {
            out.append(pp, cursor, tok.start - cursor);
        }

        if (braceDepth == 0 && tok.kind == TokKind::Ident && !tokEq(pp, tok, "layout") &&
            i + 1 < toks.size() && tokChar(pp, toks[i + 1], '(')) {
            size_t afterParen = skipBalanced(pp, toks, i + 1, '(', ')');
            if (afterParen < toks.size() && tokChar(pp, toks[afterParen], '{')) {
                pendingParamNames.clear();
                extractParamNames(pp, toks, i + 1, afterParen - 1, &pendingParamNames);
            }
        }

        if (inFunctionBody && structBodyDepth == 0 && tok.kind != TokKind::Directive) {
            if (!tokChar(pp, tok, '{') && !tokChar(pp, tok, ';') && !scopes.empty() &&
                scopes.back().kind == ScopeKind::PendingBody) {
                scopes.back().kind = ScopeKind::Stmt;
            }
            if (atStmtStart) {
                scanLocalDeclAt(pp, toks, i, structNames, &localDecls);
                atStmtStart = false;
            }
            if (tok.kind == TokKind::Ident && !(i > 0 && tokChar(pp, toks[i - 1], '.')) &&
                isInterpolateBuiltin(pp, tok) && i + 1 < toks.size() &&
                tokChar(pp, toks[i + 1], '(')) {
                collectInterpolateFirstArgRootTokens(pp, toks, i + 1, &interpolateSkipTokens);
            }
        }

        bool rewritten = false;
        if (inFunctionBody && structBodyDepth == 0 && tok.kind == TokKind::Ident &&
            !localDecls.declNameTokens.count(i) && !interpolateSkipTokens.count(i)) {
            std::string name = tokStr(pp, tok);
            auto it = activeInputs.find(name);
            if (it != activeInputs.end() && !isShadowed(scopes, name)) {
                bool afterDot = (i > 0 && tokChar(pp, toks[i - 1], '.'));
                bool beforeParen = (i + 1 < toks.size() && tokChar(pp, toks[i + 1], '('));
                if (!afterDot && !beforeParen) {
                    out.append(it->second);
                    rewritten = true;
                }
            }
        }
        if (!rewritten) {
            out.append(pp, tok.start, tok.len);
        }
        cursor = tok.start + tok.len;

        if (inFunctionBody && structBodyDepth == 0) {
            auto insIt = localDecls.scopeInsertAtToken.find(i);
            if (insIt != localDecls.scopeInsertAtToken.end() && !scopes.empty()) {
                for (const auto& name : insIt->second) {
                    scopes.back().names.insert(name);
                }
            }
        }

        const bool afterDot = (i > 0 && tokChar(pp, toks[i - 1], '.'));
        if (tokEq(pp, tok, "struct") && !afterDot) {
            pendingStructBody = true;
        } else if (inFunctionBody && structBodyDepth == 0 && !afterDot &&
                   (tokEq(pp, tok, "for") || tokEq(pp, tok, "if") || tokEq(pp, tok, "while")) &&
                   i + 1 < toks.size() && tokChar(pp, toks[i + 1], '(')) {
            size_t afterParen = skipBalanced(pp, toks, i + 1, '(', ')');
            if (afterParen > i + 1) {
                Scope sc;
                sc.kind = ScopeKind::Header;
                sc.isIf = tokEq(pp, tok, "if");
                sc.headerOpenParen = i + 1;
                sc.headerCloseParen = afterParen - 1;
                scopes.push_back(std::move(sc));
            }
        } else if (inFunctionBody && structBodyDepth == 0 && !afterDot &&
                   (tokEq(pp, tok, "else") || tokEq(pp, tok, "do"))) {
            Scope sc;
            sc.kind = ScopeKind::PendingBody;
            sc.isIf = false;
            scopes.push_back(std::move(sc));
            atStmtStart = true;
        } else if (inFunctionBody && structBodyDepth == 0 && tokChar(pp, tok, '(')) {
            ++funcParenDepth;
            if (!scopes.empty() && scopes.back().kind == ScopeKind::Header &&
                scopes.back().headerOpenParen == i) {
                atStmtStart = true;
            }
        } else if (inFunctionBody && structBodyDepth == 0 && tokChar(pp, tok, ')')) {
            if (funcParenDepth > 0) --funcParenDepth;
            if (!scopes.empty() && scopes.back().kind == ScopeKind::Header &&
                scopes.back().headerCloseParen == i) {
                scopes.back().kind = ScopeKind::PendingBody;
                atStmtStart = true;
            }
        } else if (tokChar(pp, tok, '{')) {
            if (pendingStructBody) {
                pendingStructBody = false;
                if (inFunctionBody) ++structBodyDepth;
            } else if (braceDepth == 0 && !pendingParamNames.empty()) {
                inFunctionBody = true;
                Scope fnScope;
                fnScope.kind = ScopeKind::Block;
                fnScope.names = std::move(pendingParamNames);
                scopes.push_back(std::move(fnScope));
                pendingParamNames.clear();
                funcParenDepth = 0;
                atStmtStart = true;
            } else if (braceDepth == 0) {
                // Function definition with zero parameters (`void main() {`).
                bool isFnDef = (i > 0 && tokChar(pp, toks[i - 1], ')'));
                if (isFnDef) {
                    inFunctionBody = true;
                    Scope fnScope;
                    fnScope.kind = ScopeKind::Block;
                    scopes.push_back(std::move(fnScope));
                    funcParenDepth = 0;
                    atStmtStart = true;
                }
            } else if (inFunctionBody && structBodyDepth == 0) {
                if (!scopes.empty() && scopes.back().kind == ScopeKind::PendingBody) {
                    scopes.back().kind = ScopeKind::Block;
                } else {
                    Scope blockScope;
                    blockScope.kind = ScopeKind::Block;
                    scopes.push_back(std::move(blockScope));
                }
                atStmtStart = true;
            } else if (structBodyDepth > 0) {
                ++structBodyDepth;
            }
            ++braceDepth;
        } else if (tokChar(pp, tok, '}')) {
            if (braceDepth > 0) --braceDepth;
            if (structBodyDepth > 0) {
                --structBodyDepth;
            } else if (inFunctionBody) {
                bool poppedIf = false;
                if (!scopes.empty()) {
                    poppedIf = scopes.back().isIf;
                    scopes.pop_back();
                }
                if (braceDepth == 0) {
                    inFunctionBody = false;
                    funcParenDepth = 0;
                    scopes.clear();
                    localDecls.declNameTokens.clear();
                    localDecls.scopeInsertAtToken.clear();
                    interpolateSkipTokens.clear();
                } else {
                    const bool nextIsElse = nextNonDirectiveIsElse(pp, toks, i);
                    if (!(nextIsElse && poppedIf)) {
                        popCompletedStmtScopes(scopes, nextIsElse);
                    }
                    atStmtStart = true;
                }
            }
        } else if (tokChar(pp, tok, ':') && inFunctionBody && structBodyDepth == 0) {
            atStmtStart = true;
        } else if (tokChar(pp, tok, ';')) {
            pendingStructBody = false;
            if (inFunctionBody && structBodyDepth == 0) {
                if (funcParenDepth == 0) {
                    popCompletedStmtScopes(scopes, nextNonDirectiveIsElse(pp, toks, i));
                }
                atStmtStart = true;
            }
            auto dIt = declsAtSemi.find(i);
            if (dIt != declsAtSemi.end()) {
                for (const StructInputDecl* d : dIt->second) {
                    std::string helperName = "__gfxstream_adreno_in_" + d->varName;
                    out.append("\n");
                    out.append(d->typeName);
                    out.append(" ");
                    out.append(helperName);
                    out.append("() { ");
                    out.append(d->typeName);
                    out.append(" __gfxstream_adreno_tmp = ");
                    out.append(d->varName);
                    out.append("; return __gfxstream_adreno_tmp; }\n");
                    activeInputs[d->varName] = helperName + "()";
                }
            }
        }
    }

    if (cursor < pp.size()) {
        out.append(pp, cursor, pp.size() - cursor);
    }

    source = std::move(out);
    return true;
}

}  // namespace gl
}  // namespace host
}  // namespace gfxstream
