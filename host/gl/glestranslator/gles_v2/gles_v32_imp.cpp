// Copyright 2025 The Android Open Source Project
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

GL_APICALL void GL_APIENTRY glDebugMessageControl(GLenum source, GLenum type, GLenum severity, GLsizei count, const GLuint* ids, GLboolean enabled) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glDebugMessageControl);
    ctx->dispatcher().glDebugMessageControl(source, type, severity, count, ids, enabled);
}

GL_APICALL void GL_APIENTRY glDebugMessageInsert(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei length, const GLchar* buf) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glDebugMessageInsert);
    ctx->dispatcher().glDebugMessageInsert(source, type, id, severity, length, buf);
}

GL_APICALL void GL_APIENTRY glDebugMessageCallback(GFXSTREAM_GLES32_GLDEBUGPROC callback, const void* userParam) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glDebugMessageCallback);
    ctx->dispatcher().glDebugMessageCallback(callback, userParam);
}

GL_APICALL GLuint GL_APIENTRY glGetDebugMessageLog(GLuint count, GLsizei bufSize, GLenum* sources, GLenum* types, GLuint* ids, GLenum* severities, GLsizei* lengths, GLchar* messageLog) {
    GET_CTX_V2_RET(0);
    RET_AND_SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glGetDebugMessageLog, 0);
    return ctx->dispatcher().glGetDebugMessageLog(count, bufSize, sources, types, ids, severities, lengths, messageLog);
}

GL_APICALL void GL_APIENTRY glPushDebugGroup(GLenum source, GLuint id, GLsizei length, const GLchar* message) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glPushDebugGroup);
    ctx->dispatcher().glPushDebugGroup(source, id, length, message);
}

GL_APICALL void GL_APIENTRY glPopDebugGroup() {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glPopDebugGroup);
    ctx->dispatcher().glPopDebugGroup();
}

GL_APICALL void GL_APIENTRY glBlendBarrier() {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glBlendBarrier);
    ctx->dispatcher().glBlendBarrier();
}

GL_APICALL void GL_APIENTRY glCopyImageSubData(
    GLuint srcName, GLenum srcTarget, GLint srcLevel, GLint srcX, GLint srcY, GLint srcZ,
    GLuint dstName, GLenum dstTarget, GLint dstLevel, GLint dstX, GLint dstY, GLint dstZ,
    GLsizei srcWidth, GLsizei srcHeight, GLsizei srcDepth) {
    GET_CTX_V2();
    auto fn = ctx->dispatcher().glCopyImageSubData ? ctx->dispatcher().glCopyImageSubData
                                                   : ctx->dispatcher().glCopyImageSubDataEXT;
    SET_ERROR_IF(!fn, GL_INVALID_OPERATION);
    if (!ctx->shareGroup().get()) return;
    const NamedObjectType srcObjType =
        (srcTarget == GL_RENDERBUFFER) ? NamedObjectType::RENDERBUFFER : NamedObjectType::TEXTURE;
    const NamedObjectType dstObjType =
        (dstTarget == GL_RENDERBUFFER) ? NamedObjectType::RENDERBUFFER : NamedObjectType::TEXTURE;
    const GLuint globalSrc = ctx->shareGroup()->getGlobalName(srcObjType, srcName);
    const GLuint globalDst = ctx->shareGroup()->getGlobalName(dstObjType, dstName);
    SET_ERROR_IF(globalSrc == 0 || globalDst == 0, GL_INVALID_VALUE);
    fn(globalSrc, srcTarget, srcLevel, srcX, srcY, srcZ,
       globalDst, dstTarget, dstLevel, dstX, dstY, dstZ,
       srcWidth, srcHeight, srcDepth);
    if (dstTarget != GL_RENDERBUFFER) {
        TextureData* dstTex = getTextureData(dstName);
        if (dstTex) {
            dstTex->makeDirty();
        }
    }
}

GL_APICALL void GL_APIENTRY glCopyImageSubDataEXT(
    GLuint srcName, GLenum srcTarget, GLint srcLevel, GLint srcX, GLint srcY, GLint srcZ,
    GLuint dstName, GLenum dstTarget, GLint dstLevel, GLint dstX, GLint dstY, GLint dstZ,
    GLsizei srcWidth, GLsizei srcHeight, GLsizei srcDepth) {
    glCopyImageSubData(srcName, srcTarget, srcLevel, srcX, srcY, srcZ,
                       dstName, dstTarget, dstLevel, dstX, dstY, dstZ,
                       srcWidth, srcHeight, srcDepth);
}

GL_APICALL void GL_APIENTRY glEnablei(GLenum target, GLuint index) {
    GET_CTX_V2();
    auto fn = ctx->dispatcher().glEnablei ? ctx->dispatcher().glEnablei
                                          : ctx->dispatcher().glEnableiEXT;
    SET_ERROR_IF(!fn, GL_INVALID_OPERATION);
    ctx->setEnablei(target, index, true);
    fn(target, index);
}

GL_APICALL void GL_APIENTRY glDisablei(GLenum target, GLuint index) {
    GET_CTX_V2();
    auto fn = ctx->dispatcher().glDisablei ? ctx->dispatcher().glDisablei
                                           : ctx->dispatcher().glDisableiEXT;
    SET_ERROR_IF(!fn, GL_INVALID_OPERATION);
    ctx->setEnablei(target, index, false);
    fn(target, index);
}

GL_APICALL void GL_APIENTRY glBlendEquationi(GLuint buf, GLenum mode) {
    GET_CTX_V2();
    auto fn = ctx->dispatcher().glBlendEquationi ? ctx->dispatcher().glBlendEquationi
                                                 : ctx->dispatcher().glBlendEquationiEXT;
    SET_ERROR_IF(!fn, GL_INVALID_OPERATION);
    ctx->setBlendEquationSeparatei(buf, mode, mode);
    fn(buf, mode);
}

GL_APICALL void GL_APIENTRY glBlendEquationSeparatei(GLuint buf, GLenum modeRGB, GLenum modeAlpha) {
    GET_CTX_V2();
    auto fn = ctx->dispatcher().glBlendEquationSeparatei
                  ? ctx->dispatcher().glBlendEquationSeparatei
                  : ctx->dispatcher().glBlendEquationSeparateiEXT;
    SET_ERROR_IF(!fn, GL_INVALID_OPERATION);
    ctx->setBlendEquationSeparatei(buf, modeRGB, modeAlpha);
    fn(buf, modeRGB, modeAlpha);
}

GL_APICALL void GL_APIENTRY glBlendFunci(GLuint buf, GLenum src, GLenum dst) {
    GET_CTX_V2();
    auto fn = ctx->dispatcher().glBlendFunci ? ctx->dispatcher().glBlendFunci
                                             : ctx->dispatcher().glBlendFunciEXT;
    SET_ERROR_IF(!fn, GL_INVALID_OPERATION);
    ctx->setBlendFuncSeparatei(buf, src, dst, src, dst);
    fn(buf, src, dst);
}

GL_APICALL void GL_APIENTRY glBlendFuncSeparatei(GLuint buf, GLenum srcRGB, GLenum dstRGB,
                                                 GLenum srcAlpha, GLenum dstAlpha) {
    GET_CTX_V2();
    auto fn = ctx->dispatcher().glBlendFuncSeparatei ? ctx->dispatcher().glBlendFuncSeparatei
                                                     : ctx->dispatcher().glBlendFuncSeparateiEXT;
    SET_ERROR_IF(!fn, GL_INVALID_OPERATION);
    ctx->setBlendFuncSeparatei(buf, srcRGB, dstRGB, srcAlpha, dstAlpha);
    fn(buf, srcRGB, dstRGB, srcAlpha, dstAlpha);
}

GL_APICALL void GL_APIENTRY glColorMaski(GLuint index, GLboolean r, GLboolean g, GLboolean b,
                                         GLboolean a) {
    GET_CTX_V2();
    auto fn = ctx->dispatcher().glColorMaski ? ctx->dispatcher().glColorMaski
                                             : ctx->dispatcher().glColorMaskiEXT;
    SET_ERROR_IF(!fn, GL_INVALID_OPERATION);
    ctx->setColorMaski(index, r, g, b, a);
    fn(index, r, g, b, a);
}

GL_APICALL GLboolean GL_APIENTRY glIsEnabledi(GLenum target, GLuint index) {
    GET_CTX_V2_RET(GL_FALSE);
    auto fn = ctx->dispatcher().glIsEnabledi ? ctx->dispatcher().glIsEnabledi
                                             : ctx->dispatcher().glIsEnablediEXT;
    RET_AND_SET_ERROR_IF(!fn, GL_INVALID_OPERATION, GL_FALSE);
    return fn(target, index);
}

GL_APICALL void GL_APIENTRY glDrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type,
                                                     const void* indices, GLint basevertex) {
    GET_CTX_V2();
    SET_ERROR_IF(count < 0, GL_INVALID_VALUE);
    SET_ERROR_IF(!(GLESv2Validate::drawMode(mode) && GLESv2Validate::drawType(type)),
                 GL_INVALID_ENUM);
    auto fn = ctx->dispatcher().glDrawElementsBaseVertex
                  ? ctx->dispatcher().glDrawElementsBaseVertex
                  : (ctx->dispatcher().glDrawElementsBaseVertexEXT
                         ? ctx->dispatcher().glDrawElementsBaseVertexEXT
                         : ctx->dispatcher().glDrawElementsBaseVertexOES);
    SET_ERROR_IF(!fn, GL_INVALID_OPERATION);

    if (ctx->isBindedBuffer(GL_ELEMENT_ARRAY_BUFFER) && ctx->vertexAttributesBufferBacked()) {
        s_glDrawPre(ctx, mode, type);
        fn(mode, count, type, indices, basevertex);
        s_glDrawPost(ctx, mode);
    } else {
        ctx->drawWithEmulations(GLESv2Context::DrawCallCmd::ElementsBaseVertex, mode, 0, count,
                                type, indices, 0, 0, 0, basevertex);
    }
}

GL_APICALL void GL_APIENTRY glDrawRangeElementsBaseVertex(GLenum mode, GLuint start, GLuint end,
                                                          GLsizei count, GLenum type,
                                                          const void* indices, GLint basevertex) {
    GET_CTX_V2();
    SET_ERROR_IF(count < 0 || end < start, GL_INVALID_VALUE);
    SET_ERROR_IF(!(GLESv2Validate::drawMode(mode) && GLESv2Validate::drawType(type)),
                 GL_INVALID_ENUM);
    auto fn = ctx->dispatcher().glDrawRangeElementsBaseVertex
                  ? ctx->dispatcher().glDrawRangeElementsBaseVertex
                  : (ctx->dispatcher().glDrawRangeElementsBaseVertexEXT
                         ? ctx->dispatcher().glDrawRangeElementsBaseVertexEXT
                         : ctx->dispatcher().glDrawRangeElementsBaseVertexOES);
    SET_ERROR_IF(!fn, GL_INVALID_OPERATION);

    if (ctx->isBindedBuffer(GL_ELEMENT_ARRAY_BUFFER) && ctx->vertexAttributesBufferBacked()) {
        s_glDrawPre(ctx, mode, type);
        fn(mode, start, end, count, type, indices, basevertex);
        s_glDrawPost(ctx, mode);
    } else {
        ctx->drawWithEmulations(GLESv2Context::DrawCallCmd::RangeElementsBaseVertex, mode, 0, count,
                                type, indices, 0, start, end, basevertex);
    }
}

GL_APICALL void GL_APIENTRY glDrawElementsInstancedBaseVertex(GLenum mode, GLsizei count,
                                                              GLenum type, const void* indices,
                                                              GLsizei instancecount,
                                                              GLint basevertex) {
    GET_CTX_V2();
    SET_ERROR_IF(count < 0 || instancecount < 0, GL_INVALID_VALUE);
    SET_ERROR_IF(!(GLESv2Validate::drawMode(mode) && GLESv2Validate::drawType(type)),
                 GL_INVALID_ENUM);
    auto fn = ctx->dispatcher().glDrawElementsInstancedBaseVertex
                  ? ctx->dispatcher().glDrawElementsInstancedBaseVertex
                  : (ctx->dispatcher().glDrawElementsInstancedBaseVertexEXT
                         ? ctx->dispatcher().glDrawElementsInstancedBaseVertexEXT
                         : ctx->dispatcher().glDrawElementsInstancedBaseVertexOES);
    SET_ERROR_IF(!fn, GL_INVALID_OPERATION);

    if (ctx->isBindedBuffer(GL_ELEMENT_ARRAY_BUFFER) && ctx->vertexAttributesBufferBacked()) {
        s_glDrawPre(ctx, mode, type);
        fn(mode, count, type, indices, instancecount, basevertex);
        s_glDrawPost(ctx, mode);
    } else {
        ctx->drawWithEmulations(GLESv2Context::DrawCallCmd::ElementsInstancedBaseVertex, mode, 0,
                                count, type, indices, instancecount, 0, 0, basevertex);
    }
}

GL_APICALL void GL_APIENTRY glDrawElementsBaseVertexOES(GLenum mode, GLsizei count, GLenum type,
                                                        const void* indices, GLint basevertex) {
    glDrawElementsBaseVertex(mode, count, type, indices, basevertex);
}

GL_APICALL void GL_APIENTRY glDrawRangeElementsBaseVertexOES(GLenum mode, GLuint start, GLuint end,
                                                             GLsizei count, GLenum type,
                                                             const void* indices,
                                                             GLint basevertex) {
    glDrawRangeElementsBaseVertex(mode, start, end, count, type, indices, basevertex);
}

GL_APICALL void GL_APIENTRY glDrawElementsInstancedBaseVertexOES(GLenum mode, GLsizei count,
                                                                 GLenum type, const void* indices,
                                                                 GLsizei instancecount,
                                                                 GLint basevertex) {
    glDrawElementsInstancedBaseVertex(mode, count, type, indices, instancecount, basevertex);
}

GL_APICALL void GL_APIENTRY glDrawElementsBaseVertexEXT(GLenum mode, GLsizei count, GLenum type,
                                                        const void* indices, GLint basevertex) {
    glDrawElementsBaseVertex(mode, count, type, indices, basevertex);
}

GL_APICALL void GL_APIENTRY glDrawRangeElementsBaseVertexEXT(GLenum mode, GLuint start, GLuint end,
                                                             GLsizei count, GLenum type,
                                                             const void* indices,
                                                             GLint basevertex) {
    glDrawRangeElementsBaseVertex(mode, start, end, count, type, indices, basevertex);
}

GL_APICALL void GL_APIENTRY glDrawElementsInstancedBaseVertexEXT(GLenum mode, GLsizei count,
                                                                 GLenum type, const void* indices,
                                                                 GLsizei instancecount,
                                                                 GLint basevertex) {
    glDrawElementsInstancedBaseVertex(mode, count, type, indices, instancecount, basevertex);
}

GL_APICALL void GL_APIENTRY glMultiDrawArraysEXT(GLenum mode, const GLint* first,
                                                 const GLsizei* count, GLsizei primcount) {
    GET_CTX_V2();
    SET_ERROR_IF(primcount < 0, GL_INVALID_VALUE);
    SET_ERROR_IF(!GLESv2Validate::drawMode(mode), GL_INVALID_ENUM);
    if (primcount == 0) return;
    SET_ERROR_IF(!first || !count, GL_INVALID_VALUE);

    if (ctx->vertexAttributesBufferBacked()) {
        s_glDrawPre(ctx, mode);
        if (ctx->dispatcher().glMultiDrawArraysEXT) {
            ctx->dispatcher().glMultiDrawArraysEXT(mode, first, count, primcount);
        } else {
            for (GLsizei i = 0; i < primcount; ++i) {
                if (count[i] > 0) {
                    ctx->dispatcher().glDrawArrays(mode, first[i], count[i]);
                }
            }
        }
        s_glDrawPost(ctx, mode);
    } else {
        for (GLsizei i = 0; i < primcount; ++i) {
            if (count[i] > 0) {
                glDrawArrays(mode, first[i], count[i]);
            }
        }
    }
}

GL_APICALL void GL_APIENTRY glMultiDrawElementsEXT(GLenum mode, const GLsizei* count, GLenum type,
                                                   const void* const* indices, GLsizei primcount) {
    GET_CTX_V2();
    SET_ERROR_IF(primcount < 0, GL_INVALID_VALUE);
    SET_ERROR_IF(!(GLESv2Validate::drawMode(mode) && GLESv2Validate::drawType(type)),
                 GL_INVALID_ENUM);
    if (primcount == 0) return;
    SET_ERROR_IF(!count || !indices, GL_INVALID_VALUE);
    SET_ERROR_IF(!ctx->isBindedBuffer(GL_ELEMENT_ARRAY_BUFFER), GL_INVALID_OPERATION);

    if (ctx->vertexAttributesBufferBacked()) {
        s_glDrawPre(ctx, mode, type);
        if (ctx->dispatcher().glMultiDrawElementsEXT) {
            ctx->dispatcher().glMultiDrawElementsEXT(mode, count, type, indices, primcount);
        } else {
            for (GLsizei i = 0; i < primcount; ++i) {
                if (count[i] > 0) {
                    ctx->dispatcher().glDrawElements(mode, count[i], type, indices[i]);
                }
            }
        }
        s_glDrawPost(ctx, mode);
    } else {
        for (GLsizei i = 0; i < primcount; ++i) {
            if (count[i] > 0) {
                glDrawElements(mode, count[i], type, indices[i]);
            }
        }
    }
}

GL_APICALL void GL_APIENTRY glMultiDrawElementsBaseVertexEXT(GLenum mode, const GLsizei* count,
                                                             GLenum type,
                                                             const void* const* indices,
                                                             GLsizei drawcount,
                                                             const GLint* basevertex) {
    GET_CTX_V2();
    SET_ERROR_IF(drawcount < 0, GL_INVALID_VALUE);
    SET_ERROR_IF(!(GLESv2Validate::drawMode(mode) && GLESv2Validate::drawType(type)),
                 GL_INVALID_ENUM);
    if (drawcount == 0) return;
    SET_ERROR_IF(!count || !indices || !basevertex, GL_INVALID_VALUE);
    SET_ERROR_IF(!ctx->isBindedBuffer(GL_ELEMENT_ARRAY_BUFFER), GL_INVALID_OPERATION);

    if (ctx->vertexAttributesBufferBacked()) {
        s_glDrawPre(ctx, mode, type);
        if (ctx->dispatcher().glMultiDrawElementsBaseVertexEXT) {
            ctx->dispatcher().glMultiDrawElementsBaseVertexEXT(mode, count, type, indices,
                                                               drawcount, basevertex);
        } else {
            auto fn = ctx->dispatcher().glDrawElementsBaseVertex
                          ? ctx->dispatcher().glDrawElementsBaseVertex
                          : (ctx->dispatcher().glDrawElementsBaseVertexEXT
                                 ? ctx->dispatcher().glDrawElementsBaseVertexEXT
                                 : ctx->dispatcher().glDrawElementsBaseVertexOES);
            if (!fn) {
                s_glDrawPost(ctx, mode);
                ctx->setGLerror(GL_INVALID_OPERATION);
                return;
            }
            for (GLsizei i = 0; i < drawcount; ++i) {
                if (count[i] > 0) {
                    fn(mode, count[i], type, indices[i], basevertex[i]);
                }
            }
        }
        s_glDrawPost(ctx, mode);
    } else {
        for (GLsizei i = 0; i < drawcount; ++i) {
            if (count[i] > 0) {
                glDrawElementsBaseVertex(mode, count[i], type, indices[i], basevertex[i]);
            }
        }
    }
}

GL_APICALL void GL_APIENTRY glMultiDrawArraysIndirectEXT(GLenum mode, const void* indirect,
                                                         GLsizei drawcount, GLsizei stride) {
    GET_CTX_V2();
    SET_ERROR_IF(drawcount < 0 || stride < 0 || (stride % 4) != 0, GL_INVALID_VALUE);
    SET_ERROR_IF(!GLESv2Validate::drawMode(mode), GL_INVALID_ENUM);
    if (drawcount == 0) return;
    if (ctx->dispatcher().glMultiDrawArraysIndirectEXT) {
        ctx->dispatcher().glMultiDrawArraysIndirectEXT(mode, indirect, drawcount, stride);
    } else {
        SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glDrawArraysIndirect);
        const uintptr_t effStride = (stride == 0) ? 16 : static_cast<uintptr_t>(stride);
        const uintptr_t base = reinterpret_cast<uintptr_t>(indirect);
        for (GLsizei i = 0; i < drawcount; ++i) {
            ctx->dispatcher().glDrawArraysIndirect(
                mode, reinterpret_cast<const void*>(base + static_cast<uintptr_t>(i) * effStride));
        }
    }
}

GL_APICALL void GL_APIENTRY glMultiDrawElementsIndirectEXT(GLenum mode, GLenum type,
                                                           const void* indirect, GLsizei drawcount,
                                                           GLsizei stride) {
    GET_CTX_V2();
    SET_ERROR_IF(drawcount < 0 || stride < 0 || (stride % 4) != 0, GL_INVALID_VALUE);
    SET_ERROR_IF(!(GLESv2Validate::drawMode(mode) && GLESv2Validate::drawType(type)),
                 GL_INVALID_ENUM);
    if (drawcount == 0) return;
    if (ctx->dispatcher().glMultiDrawElementsIndirectEXT) {
        ctx->dispatcher().glMultiDrawElementsIndirectEXT(mode, type, indirect, drawcount, stride);
    } else {
        SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glDrawElementsIndirect);
        const uintptr_t effStride = (stride == 0) ? 20 : static_cast<uintptr_t>(stride);
        const uintptr_t base = reinterpret_cast<uintptr_t>(indirect);
        for (GLsizei i = 0; i < drawcount; ++i) {
            ctx->dispatcher().glDrawElementsIndirect(
                mode, type,
                reinterpret_cast<const void*>(base + static_cast<uintptr_t>(i) * effStride));
        }
    }
}

GL_APICALL void GL_APIENTRY glFramebufferTexture(GLenum target, GLenum attachment, GLuint texture,
                                                 GLint level) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glFramebufferTexture);
    SET_ERROR_IF(!(GLESv2Validate::framebufferTarget(ctx, target) &&
                   GLESv2Validate::framebufferAttachment(ctx, attachment)),
                 GL_INVALID_ENUM);
    SET_ERROR_IF(ctx->isDefaultFBOBound(target), GL_INVALID_OPERATION);
    GLenum textarget = GL_TEXTURE_2D;
    if (texture && ctx->shareGroup().get()) {
        if (!ctx->shareGroup()->isObject(NamedObjectType::TEXTURE, texture)) {
            ctx->shareGroup()->genName(NamedObjectType::TEXTURE, texture);
        }
        TextureData* texData = getTextureData(texture);
        if (texData && texData->target) {
            textarget = texData->target;
        }
    }
    if (ctx->shareGroup().get()) {
        const GLuint globalTextureName =
            ctx->shareGroup()->getGlobalName(NamedObjectType::TEXTURE, texture);
        ctx->dispatcher().glFramebufferTexture(target, attachment, globalTextureName, level);
    }
    GLuint fbName = ctx->getFramebufferBinding(target);
    auto fbObj = ctx->getFBOData(fbName);
    if (fbObj) {
        fbObj->setAttachment(ctx, attachment, textarget, texture, ObjectDataPtr());
    }
}

GL_APICALL void GL_APIENTRY glPrimitiveBoundingBox(GLfloat minX, GLfloat minY, GLfloat minZ,
                                                   GLfloat minW, GLfloat maxX, GLfloat maxY,
                                                   GLfloat maxZ, GLfloat maxW) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glPrimitiveBoundingBox);
    ctx->dispatcher().glPrimitiveBoundingBox(minX, minY, minZ, minW, maxX, maxY, maxZ, maxW);
}

GL_APICALL GLenum GL_APIENTRY glGetGraphicsResetStatus() {
    GET_CTX_RET(GL_NO_ERROR);
    GLenum error = ctx->dispatcher().glGetError();
    if (error && !ctx->getGLerror()) {
        ctx->setGLerror(error);
    }
    auto fptr = ctx->dispatcher().glGetGraphicsResetStatus
                    ? ctx->dispatcher().glGetGraphicsResetStatus
                    : ctx->dispatcher().glGetGraphicsResetStatusEXT;
    if (!fptr) {
        return GL_NO_ERROR;
    }
    GLenum res = fptr();
    ctx->dispatcher().glGetError();
    return res;
}

static size_t s_readPixelsBytesPerPixel(GLenum format, GLenum type) {
    switch (type) {
        case GL_UNSIGNED_SHORT_5_6_5:
        case GL_UNSIGNED_SHORT_4_4_4_4:
        case GL_UNSIGNED_SHORT_5_5_5_1:
            return 2;
        case GL_UNSIGNED_INT_2_10_10_10_REV:
        case GL_UNSIGNED_INT_10F_11F_11F_REV:
        case GL_UNSIGNED_INT_5_9_9_9_REV:
        case GL_UNSIGNED_INT_24_8:
            return 4;
        case GL_FLOAT_32_UNSIGNED_INT_24_8_REV:
            return 8;
        default:
            break;
    }

    size_t compBytes = 0;
    switch (type) {
        case GL_UNSIGNED_BYTE:
        case GL_BYTE:
            compBytes = 1;
            break;
        case GL_UNSIGNED_SHORT:
        case GL_SHORT:
        case GL_HALF_FLOAT:
        case GL_HALF_FLOAT_OES:
            compBytes = 2;
            break;
        case GL_UNSIGNED_INT:
        case GL_INT:
        case GL_FLOAT:
            compBytes = 4;
            break;
        default:
            return 0;
    }

    size_t comps = 0;
    switch (format) {
        case GL_RED:
        case GL_RED_INTEGER:
        case GL_ALPHA:
        case GL_LUMINANCE:
        case GL_DEPTH_COMPONENT:
        case GL_STENCIL_INDEX:
            comps = 1;
            break;
        case GL_RG:
        case GL_RG_INTEGER:
        case GL_LUMINANCE_ALPHA:
            comps = 2;
            break;
        case GL_RGB:
        case GL_RGB_INTEGER:
        case GL_SRGB_EXT:
            comps = 3;
            break;
        case GL_RGBA:
        case GL_RGBA_INTEGER:
        case GL_BGRA_EXT:
        case GL_SRGB_ALPHA_EXT:
            comps = 4;
            break;
        default:
            return 0;
    }
    return comps * compBytes;
}

static bool s_computeReadPixelsBytes(GLESv2Context* ctx, GLsizei width, GLsizei height,
                                     GLenum format, GLenum type, uint64_t* outBytes) {
    if (width < 0 || height < 0) return false;
    if (width == 0 || height == 0) {
        *outBytes = 0;
        return true;
    }
    const uint64_t bpp = s_readPixelsBytesPerPixel(format, type);
    if (bpp == 0) return false;

    GLint packAlignment = 4;
    GLint packRowLength = 0;
    GLint packSkipPixels = 0;
    GLint packSkipRows = 0;
    ctx->dispatcher().glGetIntegerv(GL_PACK_ALIGNMENT, &packAlignment);
    if (ctx->getMajorVersion() >= 3) {
        ctx->dispatcher().glGetIntegerv(GL_PACK_ROW_LENGTH, &packRowLength);
        ctx->dispatcher().glGetIntegerv(GL_PACK_SKIP_PIXELS, &packSkipPixels);
        ctx->dispatcher().glGetIntegerv(GL_PACK_SKIP_ROWS, &packSkipRows);
    }
    if (packAlignment <= 0 || packRowLength < 0 || packSkipPixels < 0 || packSkipRows < 0) {
        return false;
    }

    const uint64_t w = static_cast<uint64_t>(width);
    const uint64_t h = static_cast<uint64_t>(height);
    const uint64_t rowPixels = (packRowLength > 0) ? static_cast<uint64_t>(packRowLength) : w;
    const uint64_t align = static_cast<uint64_t>(packAlignment);
    const uint64_t maxU64 = UINT64_MAX;
    if (rowPixels > maxU64 / bpp || w > maxU64 / bpp) return false;
    const uint64_t rawRowBytes = rowPixels * bpp;
    if (rawRowBytes > maxU64 - (align - 1)) return false;
    const uint64_t rowStride = ((rawRowBytes + align - 1) / align) * align;

    const uint64_t skipRows = static_cast<uint64_t>(packSkipRows);
    const uint64_t skipPixels = static_cast<uint64_t>(packSkipPixels);
    if ((rowStride > 0 && skipRows > maxU64 / rowStride) || skipPixels > maxU64 / bpp) {
        return false;
    }
    const uint64_t skipRowsBytes = skipRows * rowStride;
    const uint64_t skipPixelsBytes = skipPixels * bpp;
    if (skipRowsBytes > maxU64 - skipPixelsBytes) return false;
    const uint64_t startOffset = skipRowsBytes + skipPixelsBytes;

    const uint64_t lastRowBytes = w * bpp;
    if (rowStride > 0 && (h - 1) > maxU64 / rowStride) return false;
    const uint64_t bodyBytes = (h - 1) * rowStride;
    if (bodyBytes > maxU64 - lastRowBytes) return false;
    const uint64_t imageBytes = bodyBytes + lastRowBytes;
    if (startOffset > maxU64 - imageBytes) return false;
    *outBytes = startOffset + imageBytes;
    return true;
}

static size_t s_uniformTypeComponentCount(GLenum type) {
    switch (type) {
        case GL_FLOAT:
        case GL_INT:
        case GL_UNSIGNED_INT:
        case GL_BOOL:
        case GL_SAMPLER_2D:
        case GL_SAMPLER_3D:
        case GL_SAMPLER_CUBE:
        case GL_SAMPLER_2D_SHADOW:
        case GL_SAMPLER_2D_ARRAY:
        case GL_SAMPLER_2D_ARRAY_SHADOW:
        case GL_SAMPLER_CUBE_SHADOW:
        case GL_INT_SAMPLER_2D:
        case GL_INT_SAMPLER_3D:
        case GL_INT_SAMPLER_CUBE:
        case GL_INT_SAMPLER_2D_ARRAY:
        case GL_UNSIGNED_INT_SAMPLER_2D:
        case GL_UNSIGNED_INT_SAMPLER_3D:
        case GL_UNSIGNED_INT_SAMPLER_CUBE:
        case GL_UNSIGNED_INT_SAMPLER_2D_ARRAY:
        case GL_SAMPLER_2D_MULTISAMPLE:
        case GL_INT_SAMPLER_2D_MULTISAMPLE:
        case GL_UNSIGNED_INT_SAMPLER_2D_MULTISAMPLE:
        case GL_SAMPLER_2D_MULTISAMPLE_ARRAY:
        case GL_INT_SAMPLER_2D_MULTISAMPLE_ARRAY:
        case GL_UNSIGNED_INT_SAMPLER_2D_MULTISAMPLE_ARRAY:
        case GL_SAMPLER_BUFFER:
        case GL_INT_SAMPLER_BUFFER:
        case GL_UNSIGNED_INT_SAMPLER_BUFFER:
        case GL_SAMPLER_CUBE_MAP_ARRAY:
        case GL_SAMPLER_CUBE_MAP_ARRAY_SHADOW:
        case GL_INT_SAMPLER_CUBE_MAP_ARRAY:
        case GL_UNSIGNED_INT_SAMPLER_CUBE_MAP_ARRAY:
        case GL_SAMPLER_EXTERNAL_OES:
        case GL_IMAGE_2D:
        case GL_IMAGE_3D:
        case GL_IMAGE_CUBE:
        case GL_IMAGE_BUFFER:
        case GL_IMAGE_2D_ARRAY:
        case GL_IMAGE_CUBE_MAP_ARRAY:
        case GL_INT_IMAGE_2D:
        case GL_INT_IMAGE_3D:
        case GL_INT_IMAGE_CUBE:
        case GL_INT_IMAGE_BUFFER:
        case GL_INT_IMAGE_2D_ARRAY:
        case GL_INT_IMAGE_CUBE_MAP_ARRAY:
        case GL_UNSIGNED_INT_IMAGE_2D:
        case GL_UNSIGNED_INT_IMAGE_3D:
        case GL_UNSIGNED_INT_IMAGE_CUBE:
        case GL_UNSIGNED_INT_IMAGE_BUFFER:
        case GL_UNSIGNED_INT_IMAGE_2D_ARRAY:
        case GL_UNSIGNED_INT_IMAGE_CUBE_MAP_ARRAY:
        case GL_UNSIGNED_INT_ATOMIC_COUNTER:
            return 1;
        case GL_FLOAT_VEC2:
        case GL_INT_VEC2:
        case GL_UNSIGNED_INT_VEC2:
        case GL_BOOL_VEC2:
            return 2;
        case GL_FLOAT_VEC3:
        case GL_INT_VEC3:
        case GL_UNSIGNED_INT_VEC3:
        case GL_BOOL_VEC3:
            return 3;
        case GL_FLOAT_VEC4:
        case GL_INT_VEC4:
        case GL_UNSIGNED_INT_VEC4:
        case GL_BOOL_VEC4:
        case GL_FLOAT_MAT2:
            return 4;
        case GL_FLOAT_MAT2x3:
        case GL_FLOAT_MAT3x2:
            return 6;
        case GL_FLOAT_MAT2x4:
        case GL_FLOAT_MAT4x2:
            return 8;
        case GL_FLOAT_MAT3:
            return 9;
        case GL_FLOAT_MAT3x4:
        case GL_FLOAT_MAT4x3:
            return 12;
        case GL_FLOAT_MAT4:
            return 16;
        default:
            return 0;
    }
}

static size_t s_getHostUniformByteSize(GLESv2Context* ctx, GLuint globalProgramName, GLint hostLoc,
                                       size_t elemBytes) {
    if (hostLoc < 0) return 0;
    GLint linkStatus = 0;
    ctx->dispatcher().glGetProgramiv(globalProgramName, GL_LINK_STATUS, &linkStatus);
    if (!linkStatus) return 0;

    GLint numUniforms = 0;
    GLint maxLen = 0;
    ctx->dispatcher().glGetProgramiv(globalProgramName, GL_ACTIVE_UNIFORMS, &numUniforms);
    ctx->dispatcher().glGetProgramiv(globalProgramName, GL_ACTIVE_UNIFORM_MAX_LENGTH, &maxLen);
    if (numUniforms <= 0 || maxLen <= 0) return 0;

    std::vector<GLchar> nameBuf(static_cast<size_t>(maxLen) + 1, '\0');
    for (GLint i = 0; i < numUniforms; ++i) {
        GLsizei len = 0;
        GLint size = 0;
        GLenum type = 0;
        ctx->dispatcher().glGetActiveUniform(globalProgramName, static_cast<GLuint>(i), maxLen,
                                             &len, &size, &type, nameBuf.data());
        nameBuf[static_cast<size_t>(maxLen)] = '\0';
        const GLint baseLoc = ctx->dispatcher().glGetUniformLocation(globalProgramName, nameBuf.data());
        if (baseLoc == hostLoc) {
            return s_uniformTypeComponentCount(type) * elemBytes;
        }
        if (size > 1 && baseLoc >= 0) {
            std::string baseName(nameBuf.data(), static_cast<size_t>(len));
            if (baseName.size() >= 3 && baseName.compare(baseName.size() - 3, 3, "[0]") == 0) {
                baseName.resize(baseName.size() - 3);
            }
            for (GLint elem = 1; elem < size; ++elem) {
                std::string elemName = baseName + "[" + std::to_string(elem) + "]";
                if (ctx->dispatcher().glGetUniformLocation(globalProgramName, elemName.c_str()) ==
                    hostLoc) {
                    return s_uniformTypeComponentCount(type) * elemBytes;
                }
            }
        }
    }
    return 0;
}

GL_APICALL void GL_APIENTRY glReadnPixels(GLint x, GLint y, GLsizei width, GLsizei height,
                                          GLenum format, GLenum type, GLsizei bufSize, void* data) {
    GET_CTX_V2();
    SET_ERROR_IF(bufSize < 0, GL_INVALID_VALUE);
    SET_ERROR_IF(width < 0 || height < 0, GL_INVALID_VALUE);
    SET_ERROR_IF(!(GLESv2Validate::pixelOp(format, type)), GL_INVALID_OPERATION);
    SET_ERROR_IF(glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE,
                 GL_INVALID_FRAMEBUFFER_OPERATION);
    if (ctx->dispatcher().glReadnPixels &&
        !(ctx->isDefaultFBOBound(GL_READ_FRAMEBUFFER) && ctx->getDefaultFBOMultisamples())) {
        ctx->dispatcher().glReadnPixels(x, y, width, height, format, type, bufSize, data);
    } else {
        uint64_t requiredBytes = 0;
        SET_ERROR_IF(!s_computeReadPixelsBytes(ctx, width, height, format, type, &requiredBytes) ||
                         requiredBytes > static_cast<uint64_t>(bufSize),
                     GL_INVALID_OPERATION);
        glReadPixels(x, y, width, height, format, type, data);
    }
}

GL_APICALL void GL_APIENTRY glGetnUniformfv(GLuint program, GLint location, GLsizei bufSize,
                                            GLfloat* params) {
    GET_CTX_V2();
    SET_ERROR_IF(bufSize < 0, GL_INVALID_VALUE);
    SET_ERROR_IF(location < 0, GL_INVALID_OPERATION);
    if (ctx->shareGroup().get()) {
        const GLuint globalProgramName =
            ctx->shareGroup()->getGlobalName(NamedObjectType::SHADER_OR_PROGRAM, program);
        SET_ERROR_IF(globalProgramName == 0, GL_INVALID_VALUE);
        auto objData = ctx->shareGroup()->getObjectData(NamedObjectType::SHADER_OR_PROGRAM, program);
        SET_ERROR_IF(!objData || objData->getDataType() != PROGRAM_DATA, GL_INVALID_OPERATION);
        ProgramData* pData = (ProgramData*)objData;
        GLint hostLoc = pData->getHostUniformLocation(location);
        if (ctx->dispatcher().glGetnUniformfv) {
            ctx->dispatcher().glGetnUniformfv(globalProgramName, hostLoc, bufSize, params);
        } else {
            const size_t requiredBytes =
                s_getHostUniformByteSize(ctx, globalProgramName, hostLoc, sizeof(GLfloat));
            SET_ERROR_IF(requiredBytes == 0 || static_cast<size_t>(bufSize) < requiredBytes,
                         GL_INVALID_OPERATION);
            GLfloat tmp[16] = {};
            ctx->dispatcher().glGetUniformfv(globalProgramName, hostLoc, tmp);
            memcpy(params, tmp, requiredBytes);
        }
    }
}

GL_APICALL void GL_APIENTRY glGetnUniformiv(GLuint program, GLint location, GLsizei bufSize,
                                            GLint* params) {
    GET_CTX_V2();
    SET_ERROR_IF(bufSize < 0, GL_INVALID_VALUE);
    SET_ERROR_IF(location < 0, GL_INVALID_OPERATION);
    if (ctx->shareGroup().get()) {
        const GLuint globalProgramName =
            ctx->shareGroup()->getGlobalName(NamedObjectType::SHADER_OR_PROGRAM, program);
        SET_ERROR_IF(globalProgramName == 0, GL_INVALID_VALUE);
        auto objData = ctx->shareGroup()->getObjectData(NamedObjectType::SHADER_OR_PROGRAM, program);
        SET_ERROR_IF(!objData || objData->getDataType() != PROGRAM_DATA, GL_INVALID_OPERATION);
        ProgramData* pData = (ProgramData*)objData;
        GLint hostLoc = pData->getHostUniformLocation(location);
        if (ctx->dispatcher().glGetnUniformiv) {
            ctx->dispatcher().glGetnUniformiv(globalProgramName, hostLoc, bufSize, params);
        } else {
            const size_t requiredBytes =
                s_getHostUniformByteSize(ctx, globalProgramName, hostLoc, sizeof(GLint));
            SET_ERROR_IF(requiredBytes == 0 || static_cast<size_t>(bufSize) < requiredBytes,
                         GL_INVALID_OPERATION);
            GLint tmp[16] = {};
            ctx->dispatcher().glGetUniformiv(globalProgramName, hostLoc, tmp);
            memcpy(params, tmp, requiredBytes);
        }
    }
}

GL_APICALL void GL_APIENTRY glGetnUniformuiv(GLuint program, GLint location, GLsizei bufSize,
                                             GLuint* params) {
    GET_CTX_V2();
    SET_ERROR_IF(bufSize < 0, GL_INVALID_VALUE);
    SET_ERROR_IF(location < 0, GL_INVALID_OPERATION);
    if (ctx->shareGroup().get()) {
        const GLuint globalProgramName =
            ctx->shareGroup()->getGlobalName(NamedObjectType::SHADER_OR_PROGRAM, program);
        SET_ERROR_IF(globalProgramName == 0, GL_INVALID_VALUE);
        auto objData = ctx->shareGroup()->getObjectData(NamedObjectType::SHADER_OR_PROGRAM, program);
        SET_ERROR_IF(!objData || objData->getDataType() != PROGRAM_DATA, GL_INVALID_OPERATION);
        ProgramData* pData = (ProgramData*)objData;
        GLint hostLoc = pData->getHostUniformLocation(location);
        if (ctx->dispatcher().glGetnUniformuiv) {
            ctx->dispatcher().glGetnUniformuiv(globalProgramName, hostLoc, bufSize, params);
        } else {
            SET_ERROR_IF(!ctx->dispatcher().glGetUniformuiv, GL_INVALID_OPERATION);
            const size_t requiredBytes =
                s_getHostUniformByteSize(ctx, globalProgramName, hostLoc, sizeof(GLuint));
            SET_ERROR_IF(requiredBytes == 0 || static_cast<size_t>(bufSize) < requiredBytes,
                         GL_INVALID_OPERATION);
            GLuint tmp[16] = {};
            ctx->dispatcher().glGetUniformuiv(globalProgramName, hostLoc, tmp);
            memcpy(params, tmp, requiredBytes);
        }
    }
}

GL_APICALL void GL_APIENTRY glMinSampleShading(GLfloat value) {
    GET_CTX_V2();
    auto fn = ctx->dispatcher().glMinSampleShading ? ctx->dispatcher().glMinSampleShading
                                                   : ctx->dispatcher().glMinSampleShadingOES;
    SET_ERROR_IF(!fn, GL_INVALID_OPERATION);
    fn(value);
}

GL_APICALL void GL_APIENTRY glMinSampleShadingOES(GLfloat value) {
    glMinSampleShading(value);
}

GL_APICALL void GL_APIENTRY glPatchParameteri(GLenum pname, GLint value) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glPatchParameteri);
    ctx->dispatcher().glPatchParameteri(pname, value);
}

GL_APICALL void GL_APIENTRY glTexParameterIiv(GLenum target, GLenum pname, const GLint* params) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glTexParameterIiv);
    SET_ERROR_IF(!(GLESv2Validate::textureTarget(ctx, target) &&
                   GLESv2Validate::textureParams(ctx, pname)),
                 GL_INVALID_ENUM);
    ctx->dispatcher().glTexParameterIiv(target, pname, params);
}

GL_APICALL void GL_APIENTRY glTexParameterIuiv(GLenum target, GLenum pname, const GLuint* params) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glTexParameterIuiv);
    SET_ERROR_IF(!(GLESv2Validate::textureTarget(ctx, target) &&
                   GLESv2Validate::textureParams(ctx, pname)),
                 GL_INVALID_ENUM);
    ctx->dispatcher().glTexParameterIuiv(target, pname, params);
}

GL_APICALL void GL_APIENTRY glGetTexParameterIiv(GLenum target, GLenum pname, GLint* params) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glGetTexParameterIiv);
    SET_ERROR_IF(!(GLESv2Validate::textureTarget(ctx, target) &&
                   GLESv2Validate::textureParams(ctx, pname)),
                 GL_INVALID_ENUM);
    ctx->dispatcher().glGetTexParameterIiv(target, pname, params);
}

GL_APICALL void GL_APIENTRY glGetTexParameterIuiv(GLenum target, GLenum pname, GLuint* params) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glGetTexParameterIuiv);
    SET_ERROR_IF(!(GLESv2Validate::textureTarget(ctx, target) &&
                   GLESv2Validate::textureParams(ctx, pname)),
                 GL_INVALID_ENUM);
    ctx->dispatcher().glGetTexParameterIuiv(target, pname, params);
}

GL_APICALL void GL_APIENTRY glSamplerParameterIiv(GLuint sampler, GLenum pname,
                                                  const GLint* param) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glSamplerParameterIiv);
    if (ctx->shareGroup().get()) {
        const GLuint globalSampler =
            ctx->shareGroup()->getGlobalName(NamedObjectType::SAMPLER, sampler);
        ctx->dispatcher().glSamplerParameterIiv(globalSampler, pname, param);
    }
}

GL_APICALL void GL_APIENTRY glSamplerParameterIuiv(GLuint sampler, GLenum pname,
                                                   const GLuint* param) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glSamplerParameterIuiv);
    if (ctx->shareGroup().get()) {
        const GLuint globalSampler =
            ctx->shareGroup()->getGlobalName(NamedObjectType::SAMPLER, sampler);
        ctx->dispatcher().glSamplerParameterIuiv(globalSampler, pname, param);
    }
}

GL_APICALL void GL_APIENTRY glGetSamplerParameterIiv(GLuint sampler, GLenum pname, GLint* params) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glGetSamplerParameterIiv);
    if (ctx->shareGroup().get()) {
        const GLuint globalSampler =
            ctx->shareGroup()->getGlobalName(NamedObjectType::SAMPLER, sampler);
        ctx->dispatcher().glGetSamplerParameterIiv(globalSampler, pname, params);
    }
}

GL_APICALL void GL_APIENTRY glGetSamplerParameterIuiv(GLuint sampler, GLenum pname,
                                                      GLuint* params) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glGetSamplerParameterIuiv);
    if (ctx->shareGroup().get()) {
        const GLuint globalSampler =
            ctx->shareGroup()->getGlobalName(NamedObjectType::SAMPLER, sampler);
        ctx->dispatcher().glGetSamplerParameterIuiv(globalSampler, pname, params);
    }
}

GL_APICALL void GL_APIENTRY glTexBuffer(GLenum target, GLenum internalformat, GLuint buffer) {
    GET_CTX_V2();
    auto fn = ctx->dispatcher().glTexBuffer
                  ? ctx->dispatcher().glTexBuffer
                  : (ctx->dispatcher().glTexBufferEXT ? ctx->dispatcher().glTexBufferEXT
                                                      : ctx->dispatcher().glTexBufferOES);
    SET_ERROR_IF(!fn, GL_INVALID_OPERATION);
    if (ctx->shareGroup().get()) {
        const GLuint globalBufferName =
            ctx->shareGroup()->getGlobalName(NamedObjectType::VERTEXBUFFER, buffer);
        fn(target, internalformat, globalBufferName);
        TextureData* texData = getTextureTargetData(target);
        if (texData) {
            texData->internalFormat = internalformat;
            texData->makeDirty();
        }
    }
}

GL_APICALL void GL_APIENTRY glTexBufferRange(GLenum target, GLenum internalformat, GLuint buffer,
                                             GLintptr offset, GLsizeiptr size) {
    GET_CTX_V2();
    auto fn = ctx->dispatcher().glTexBufferRange
                  ? ctx->dispatcher().glTexBufferRange
                  : (ctx->dispatcher().glTexBufferRangeEXT ? ctx->dispatcher().glTexBufferRangeEXT
                                                           : ctx->dispatcher().glTexBufferRangeOES);
    SET_ERROR_IF(!fn, GL_INVALID_OPERATION);
    if (ctx->shareGroup().get()) {
        const GLuint globalBufferName =
            ctx->shareGroup()->getGlobalName(NamedObjectType::VERTEXBUFFER, buffer);
        fn(target, internalformat, globalBufferName, offset, size);
        TextureData* texData = getTextureTargetData(target);
        if (texData) {
            texData->internalFormat = internalformat;
            texData->makeDirty();
        }
    }
}

GL_APICALL void GL_APIENTRY glTexStorage3DMultisample(GLenum target, GLsizei samples,
                                                      GLenum internalformat, GLsizei width,
                                                      GLsizei height, GLsizei depth,
                                                      GLboolean fixedsamplelocations) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glTexStorage3DMultisample);
    GLenum format = GL_RGBA;
    GLenum type = GL_UNSIGNED_BYTE;
    GLESv2Validate::getCompatibleFormatTypeForInternalFormat(internalformat, &format, &type);
    s_glInitTexImage3D(target, 0, internalformat, width, height, depth, 0, format, type);
    TextureData* texData = getTextureTargetData(target);
    if (texData) {
        texData->texStorageLevels = 1;
    }
    ctx->dispatcher().glTexStorage3DMultisample(target, samples, internalformat, width, height,
                                                depth, fixedsamplelocations);
}

GL_APICALL void GL_APIENTRY glClipControlEXT(GLenum origin, GLenum depth) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glClipControlEXT);
    ctx->dispatcher().glClipControlEXT(origin, depth);
}

GL_APICALL void GL_APIENTRY glBindFragDataLocationEXT(GLuint program, GLuint color,
                                                      const GLchar* name) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glBindFragDataLocationEXT);
    if (ctx->shareGroup().get()) {
        const GLuint globalProgramName =
            ctx->shareGroup()->getGlobalName(NamedObjectType::SHADER_OR_PROGRAM, program);
        SET_ERROR_IF(globalProgramName == 0, GL_INVALID_VALUE);
        ctx->dispatcher().glBindFragDataLocationEXT(globalProgramName, color, name);
    }
}

GL_APICALL void GL_APIENTRY glBindFragDataLocationIndexedEXT(GLuint program, GLuint colorNumber,
                                                             GLuint index, const GLchar* name) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glBindFragDataLocationIndexedEXT);
    if (ctx->shareGroup().get()) {
        const GLuint globalProgramName =
            ctx->shareGroup()->getGlobalName(NamedObjectType::SHADER_OR_PROGRAM, program);
        SET_ERROR_IF(globalProgramName == 0, GL_INVALID_VALUE);
        ctx->dispatcher().glBindFragDataLocationIndexedEXT(globalProgramName, colorNumber, index,
                                                           name);
    }
}

GL_APICALL GLint GL_APIENTRY glGetFragDataIndexEXT(GLuint program, const GLchar* name) {
    GET_CTX_V2_RET(-1);
    RET_AND_SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glGetFragDataIndexEXT, -1);
    if (ctx->shareGroup().get()) {
        const GLuint globalProgramName =
            ctx->shareGroup()->getGlobalName(NamedObjectType::SHADER_OR_PROGRAM, program);
        RET_AND_SET_ERROR_IF(globalProgramName == 0, GL_INVALID_VALUE, -1);
        return ctx->dispatcher().glGetFragDataIndexEXT(globalProgramName, name);
    }
    return -1;
}

GL_APICALL void GL_APIENTRY glQueryCounterEXT(GLuint id, GLenum target) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glQueryCounterEXT);
    if (ctx->shareGroup().get()) {
        const GLuint globalQuery = ctx->shareGroup()->getGlobalName(NamedObjectType::QUERY, id);
        ctx->dispatcher().glQueryCounterEXT(globalQuery, target);
    }
}

GL_APICALL void GL_APIENTRY glGetQueryObjectivEXT(GLuint id, GLenum pname, GLint* params) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glGetQueryObjectivEXT);
    if (ctx->shareGroup().get()) {
        const GLuint globalQuery = ctx->shareGroup()->getGlobalName(NamedObjectType::QUERY, id);
        ctx->dispatcher().glGetQueryObjectivEXT(globalQuery, pname, params);
    }
}

GL_APICALL void GL_APIENTRY glGetQueryObjectuivEXT(GLuint id, GLenum pname, GLuint* params) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glGetQueryObjectuivEXT);
    if (ctx->shareGroup().get()) {
        const GLuint globalQuery = ctx->shareGroup()->getGlobalName(NamedObjectType::QUERY, id);
        ctx->dispatcher().glGetQueryObjectuivEXT(globalQuery, pname, params);
    }
}

GL_APICALL void GL_APIENTRY glGetQueryObjecti64vEXT(GLuint id, GLenum pname, GLint64* params) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glGetQueryObjecti64vEXT);
    if (ctx->shareGroup().get()) {
        const GLuint globalQuery = ctx->shareGroup()->getGlobalName(NamedObjectType::QUERY, id);
        ctx->dispatcher().glGetQueryObjecti64vEXT(globalQuery, pname, params);
    }
}

GL_APICALL void GL_APIENTRY glGetQueryObjectui64vEXT(GLuint id, GLenum pname, GLuint64* params) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glGetQueryObjectui64vEXT);
    if (ctx->shareGroup().get()) {
        const GLuint globalQuery = ctx->shareGroup()->getGlobalName(NamedObjectType::QUERY, id);
        ctx->dispatcher().glGetQueryObjectui64vEXT(globalQuery, pname, params);
    }
}

GL_APICALL void GL_APIENTRY glPolygonModeNV(GLenum face, GLenum mode) {
    GET_CTX_V2();
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glPolygonModeNV);
    ctx->dispatcher().glPolygonModeNV(face, mode);
}

GL_APICALL void GL_APIENTRY glBufferStorageEXT(GLenum target, GLsizeiptr size, const void* data,
                                               GLbitfield flags) {
    GET_CTX_V2();
    SET_ERROR_IF(!ctx->getCaps()->ext_GL_EXT_buffer_storage, GL_INVALID_OPERATION);
    SET_ERROR_IF_DISPATCHER_NOT_SUPPORT(glBufferStorageEXT);
    SET_ERROR_IF(!GLESv2Validate::bufferTarget(ctx, target), GL_INVALID_ENUM);
    SET_ERROR_IF(!ctx->isBindedBuffer(target), GL_INVALID_OPERATION);
    SET_ERROR_IF(size <= 0, GL_INVALID_VALUE);
    SET_ERROR_IF(!gfxstream::host::gl::validateBufferStorageFlags(flags), GL_INVALID_VALUE);
    GLESbuffer* vbo = ctx->getBoundBufferObject(target);
    SET_ERROR_IF(vbo && vbo->isImmutable(), GL_INVALID_OPERATION);
    ctx->setBufferStorage(target, size, data, flags);
    ctx->dispatcher().glBufferStorageEXT(target, size, data, flags);
}

GL_APICALL GLenum GL_APIENTRY glBufferStorageExternalBlobAEMU(GLenum target, GLsizeiptr size,
                                                              GLbitfield flags,
                                                              GLuint64* outBlobId,
                                                              GLuint64* outAlignedSize) {
    if (outBlobId) *outBlobId = 0;
    if (outAlignedSize) *outAlignedSize = 0;
    GET_CTX_V2_RET(GL_INVALID_OPERATION);
    if (!ctx->getCaps()->ext_GL_EXT_buffer_storage) {
        return GL_INVALID_OPERATION;
    }
    if (!GLESv2Validate::bufferTarget(ctx, target)) {
        return GL_INVALID_ENUM;
    }
    if (!ctx->isBindedBuffer(target)) {
        return GL_INVALID_OPERATION;
    }
    if (size <= 0 || !gfxstream::host::gl::validateBufferStorageFlags(flags)) {
        return GL_INVALID_VALUE;
    }
    GLESbuffer* vbo = ctx->getBoundBufferObject(target);
    if (!vbo || vbo->isImmutable()) {
        return GL_INVALID_OPERATION;
    }

    GLenum preErr = GL_NO_ERROR;
    while ((preErr = ctx->dispatcher().glGetError()) != GL_NO_ERROR) {
        if (!ctx->getGLerror()) {
            ctx->setGLerror(preErr);
        }
    }

    gfxstream::host::gl::ExternalBufferAllocation alloc = {};
    const GLenum err = gfxstream::host::gl::allocateAndBindExternalBuffer(
        target, size, flags, []() -> GLenum { return GLEScontext::dispatcher().glGetError(); },
        &alloc);
    if (err != GL_NO_ERROR) {
        return err;
    }

    if (!ctx->setExternalBufferStorage(target, size, flags, alloc.ahb, alloc.alignedSize)) {
        const uint32_t virtioCtxId = gfxstream::host::getCurrentVirtioGpuContextId();
        if (virtioCtxId != 0) {
            gfxstream::host::ExternalObjectManager::get()->releaseBlobDescriptorInfo(virtioCtxId,
                                                                                     alloc.blobId);
        }
        gfxstream::host::gl::releaseExternalBufferAhb(alloc.ahb, alloc.alignedSize);
        return GL_INVALID_OPERATION;
    }

    if (outBlobId) *outBlobId = alloc.blobId;
    if (outAlignedSize) *outAlignedSize = alloc.alignedSize;
    return GL_NO_ERROR;
}

GL_APICALL void GL_APIENTRY glReleaseExternalBlobAEMU(GLuint64 blobId) {
    if (blobId == 0) {
        return;
    }
    const uint32_t virtioCtxId = gfxstream::host::getCurrentVirtioGpuContextId();
    if (virtioCtxId != 0) {
        gfxstream::host::ExternalObjectManager::get()->releaseBlobDescriptorInfo(virtioCtxId,
                                                                                 blobId);
    }
}
