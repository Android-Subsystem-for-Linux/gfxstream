/*
* Copyright (C) 2016 The Android Open Source Project
*
* Licensed under the Apache License, Version 2.0 (the "License");
* you may not use this file except in compliance with the License.
* You may obtain a copy of the License at
*
* http://www.apache.org/licenses/LICENSE-2.0
*
* Unless required by applicable law or agreed to in writing, software
* distributed under the License is distributed on an "AS IS" BASIS,
* WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
* See the License for the specific language governing permissions and
* limitations under the License.
*/

#include "common/object_name_space.h"

#include <assert.h>

#include "common/gles_context.h"
#include "common/translator_ifaces.h"
#include "gfxstream/containers/Lookup.h"
#include "gfxstream/files/PathUtils.h"
#include "gfxstream/host/stream_utils.h"
#include "gfxstream/synchronization/Lock.h"
#include "gfxstream/common/logging.h"

NameSpace::NameSpace(NamedObjectType p_type, GlobalNameSpace *globalNameSpace,
        gfxstream::Stream* stream, const ObjectData::loadObject_t& loadObject) :
    m_type(p_type),
    m_globalNameSpace(globalNameSpace) {
    if (!stream) return;
    // When loading from a snapshot, we restores translator states here, but
    // host GPU states are not touched until postLoadRestore is called.
    // GlobalNames are not yet generated.
    size_t objSize = stream->getBe32();
    for (size_t obj = 0; obj < objSize; obj++) {
        ObjectLocalName localName = stream->getBe64();
        ObjectDataPtr data = loadObject((NamedObjectType)m_type,
                localName, stream);
        if (m_type == NamedObjectType::TEXTURE) {
            // Texture data are managed differently
            // They are loaded by GlobalNameSpace before loading
            // share groups
            TextureData* texData = (TextureData*)data.get();
            if (!texData->getGlobalName()) {
                GFXSTREAM_DEBUG("%p: texture data %p is 0 texture.", this, texData);
                continue;
            }

            SaveableTexturePtr saveableTexture =
                    globalNameSpace->getSaveableTextureFromLoad(
                            texData->getGlobalName());
            texData->setSaveableTexture(std::move(saveableTexture));
            texData->setGlobalName(0);
        }
        setObjectData(localName, std::move(data));
    }
}

NameSpace::~NameSpace() {
}

void NameSpace::postLoad(const ObjectData::getObjDataPtr_t& getObjDataPtr) {
    m_objectDataMap.forEachLiveKey_const(
        [this, &getObjDataPtr](ObjectLocalName localName, const ObjectDataPtr& data) {
            GFXSTREAM_DEBUG("%p: try to load object %llu", this, localName);
            if (!data) {
                // bug: 130631787
                // GFXSTREAM_FATAL("Fatal: null object data ptr on restore\n");
                return;
            }
            data->postLoad(getObjDataPtr);
        });
}

void NameSpace::touchTextures() {
    assert(m_type == NamedObjectType::TEXTURE);
    m_objectDataMap.forEachLiveKey_const(
        [this](ObjectLocalName localName, const ObjectDataPtr& data) {
            if (!data) {
                return;
            }
            TextureData* texData = (TextureData*)data.get();
            if (!texData->needRestore()) {
                GFXSTREAM_DEBUG("%p: texture data %p does not need restore", this, texData);
                return;
            }
            const SaveableTexturePtr& saveableTexture = texData->getSaveableTexture();
            if (!saveableTexture.get()) {
                GFXSTREAM_DEBUG("%p: warning: no saveableTexture for texture data %p", this, texData);
                return;
            }

            NamedObjectPtr texNamedObj = saveableTexture->getGlobalObject();
            if (!texNamedObj) {
                GFXSTREAM_DEBUG("%p: fatal: global object null for texture data %p", this, texData);
                GFXSTREAM_FATAL("Null global texture object in NameSpace::touchTextures");
            }
            setGlobalObject(localName, texNamedObj);
            texData->setGlobalName(texNamedObj->getGlobalName());
            texData->restore(0, nullptr);
        });
}

void NameSpace::postLoadRestore(const ObjectData::getGlobalName_t& getGlobalName) {
    // Texture data are special, they got the global name from SaveableTexture
    // This is because texture data can be shared across multiple share groups
    if (m_type == NamedObjectType::TEXTURE) {
        touchTextures();
        return;
    }
    // 2 passes are needed for SHADER_OR_PROGRAM type, because (1) they
    // live in the same namespace (2) shaders must be created before
    // programs.
    int numPasses = m_type == NamedObjectType::SHADER_OR_PROGRAM
            ? 2 : 1;
    for (int pass = 0; pass < numPasses; pass ++) {
        m_objectDataMap.forEachLiveKey_const(
            [this, pass, &getGlobalName](ObjectLocalName localName, const ObjectDataPtr& data) {
                if (!data) {
                    return;
                }
                assert(m_type == ObjectDataType2NamedObjectType(
                        data->getDataType()));
                // get global names
                if ((data->getDataType() == PROGRAM_DATA && pass == 0)
                        || (data->getDataType() == SHADER_DATA &&
                                pass == 1)) {
                    return;
                }
                genName(data->getGenNameInfo(), localName, false);
                data->restore(localName, getGlobalName);
            });
    }
}

void NameSpace::preSave(GlobalNameSpace *globalNameSpace) {
    if (m_type != NamedObjectType::TEXTURE) {
        return;
    }
    // In case we loaded textures from a previous snapshot and have not yet
    // restore them to GPU, we do the restoration here.
    // TODO: skip restoration and write saveableTexture directly to the new
    // snapshot
    touchTextures();
    m_objectDataMap.forEachLiveKey_const(
        [globalNameSpace](ObjectLocalName /*localName*/, const ObjectDataPtr& data) {
            if (!data) {
                return;
            }
            globalNameSpace->preSaveAddTex((TextureData*)data.get());
        });
}

void NameSpace::onSave(gfxstream::Stream* stream) {
    stream->putBe32(m_objectDataMap.countLive());
    m_objectDataMap.forEachLiveKey_const(
        [this, stream](ObjectLocalName localName, const ObjectDataPtr& data) {
            stream->putBe64(localName);
            data->onSave(stream, getGlobalName(localName));
        });
}

static ObjectDataPtr* nullObjectData = new ObjectDataPtr;
static NamedObjectPtr* nullNamedObject = new NamedObjectPtr;

ObjectLocalName
NameSpace::genName(GenNameInfo genNameInfo, ObjectLocalName p_localName, bool genLocal)
{
    assert(m_type == genNameInfo.m_type);
    ObjectLocalName localName = p_localName;
    if (genLocal) {
        do {
            localName = ++m_nextName;
        } while(localName == 0 ||
                nullptr != m_localToGlobalMap.getExceptZero_const(localName));
    }

    auto newObjPtr = NamedObjectPtr( new NamedObject(genNameInfo, m_globalNameSpace));
    m_localToGlobalMap.add(localName, newObjPtr);

    unsigned int globalName = newObjPtr->getGlobalName();
    m_globalToLocalMap.add(globalName, localName);
    return localName;
}


unsigned int
NameSpace::getGlobalName(ObjectLocalName p_localName, bool* found)
{
    auto objPtrPtr = m_localToGlobalMap.getExceptZero_const(p_localName);

    if (!objPtrPtr) {
        if (found) *found = false;
        return 0;
    }

    if (found) *found = true;
    auto res =  (*objPtrPtr)->getGlobalName();
    return res;
}

ObjectLocalName
NameSpace::getLocalName(unsigned int p_globalName)
{
    auto localPtr = m_globalToLocalMap.get_const(p_globalName);
    if (!localPtr) return 0;
    return *localPtr;
}

NamedObjectPtr NameSpace::getNamedObject(ObjectLocalName p_localName) {
    auto objPtrPtr = m_localToGlobalMap.get_const(p_localName);
    if (!objPtrPtr || !(*objPtrPtr)) return nullptr;
    return *objPtrPtr;
}

void
NameSpace::deleteName(ObjectLocalName p_localName)
{
    auto objPtrPtr = m_localToGlobalMap.getExceptZero(p_localName);
    if (objPtrPtr) {
        m_globalToLocalMap.remove((*objPtrPtr)->getGlobalName());
        *objPtrPtr = *nullNamedObject;
        m_localToGlobalMap.remove(p_localName);
    }

    if (m_objectDataMap.get_const(p_localName)) {
        *m_objectDataMap.get(p_localName) = *nullObjectData;
        m_objectDataMap.remove(p_localName);
    }
    m_boundMap.remove(p_localName);
}

bool
NameSpace::isObject(ObjectLocalName p_localName)
{
    auto objPtrPtr = m_localToGlobalMap.getExceptZero_const(p_localName);
    return nullptr != objPtrPtr;
}

void
NameSpace::setGlobalObject(ObjectLocalName p_localName,
                               NamedObjectPtr p_namedObject) {

    auto objPtrPtr = m_localToGlobalMap.getExceptZero(p_localName);
    if (objPtrPtr) {
        m_globalToLocalMap.remove((*objPtrPtr)->getGlobalName());
        *objPtrPtr = p_namedObject;
    } else {
        m_localToGlobalMap.add(p_localName, p_namedObject);
    }

    m_globalToLocalMap.add(p_namedObject->getGlobalName(), p_localName);
}

void
NameSpace::replaceGlobalObject(ObjectLocalName p_localName,
                               NamedObjectPtr p_namedObject)
{
    auto objPtrPtr = m_localToGlobalMap.getExceptZero(p_localName);
    if (objPtrPtr) {
        m_globalToLocalMap.remove((*objPtrPtr)->getGlobalName());
        *objPtrPtr = p_namedObject;
        m_globalToLocalMap.add(p_namedObject->getGlobalName(), p_localName);
    }
}

// sets that the local name has been bound at least once, to save time later
void NameSpace::setBoundAtLeastOnce(ObjectLocalName p_localName) {
    m_boundMap.add(p_localName, true);
}

// sets that the local name has been bound at least once, to save time later
bool NameSpace::everBound(ObjectLocalName p_localName) const {
    const bool* boundPtr = m_boundMap.get_const(p_localName);
    if (!boundPtr) return false;
    return *boundPtr;
}

void NameSpace::forEachObjectData(
        const std::function<void(ObjectLocalName, const ObjectDataPtr&)>& func) const {
    m_objectDataMap.forEachLiveKey_const(func);
}

const ObjectDataPtr& NameSpace::getObjectDataPtr(
        ObjectLocalName p_localName) {
    const ObjectDataPtr* dataPtr = m_objectDataMap.get_const(p_localName);
    if (dataPtr && *dataPtr) {
        return *dataPtr;
    }
    return *nullObjectData;
}

void NameSpace::setObjectData(ObjectLocalName p_localName,
        ObjectDataPtr data) {
    if (!data) {
        if (m_objectDataMap.get_const(p_localName)) {
            *m_objectDataMap.get(p_localName) = *nullObjectData;
            m_objectDataMap.remove(p_localName);
        }
        return;
    }
    m_objectDataMap.add(p_localName, data);
}

void GlobalNameSpace::preSaveAddEglImage(EglImage* eglImage) {
    if (!eglImage->globalTexObj) {
        GFXSTREAM_DEBUG("%p: egl image %p with null texture object", this, eglImage);
        GFXSTREAM_FATAL("Fatal: egl image with null texture object\n");
    }
    unsigned int globalName = eglImage->globalTexObj->getGlobalName();
    gfxstream::base::AutoLock lock(m_lock);

    if (!globalName) {
        GFXSTREAM_DEBUG("%p: egl image %p has 0 texture object", this, eglImage);
        return;
    }

    const auto& saveableTexIt = m_textureMap.find(globalName);
    if (saveableTexIt == m_textureMap.end()) {
        assert(eglImage->saveableTexture);
        m_textureMap.emplace(globalName, eglImage->saveableTexture);
    } else {
        assert(m_textureMap[globalName] == eglImage->saveableTexture);
    }
}

void GlobalNameSpace::preSaveAddTex(TextureData* texture) {
    gfxstream::base::AutoLock lock(m_lock);
    const auto& saveableTexIt = m_textureMap.find(texture->getGlobalName());

    if (!texture->getGlobalName()) {
        GFXSTREAM_DEBUG("%p: texture data %p is 0 texture", this, texture);
        return;
    }

    if (saveableTexIt == m_textureMap.end()) {
        assert(texture->getSaveableTexture());
        m_textureMap.emplace(texture->getGlobalName(),
                             texture->getSaveableTexture());
    } else {
        assert(m_textureMap[texture->getGlobalName()] ==
               texture->getSaveableTexture());
    }
}

void GlobalNameSpace::onSave(gfxstream::Stream* stream,
                             const gfxstream::ITextureSaverPtr& textureSaver,
                             SaveableTexture::saver_t saver) {
    gfxstream::host::saveCollection(
            stream, m_textureMap,
            [saver, &textureSaver
                ](
                    gfxstream::Stream* stream,
                    const std::pair<const unsigned int, SaveableTexturePtr>&
                            tex) {
                stream->putBe32(tex.first);
                textureSaver->saveTexture(
                        tex.first,
                        [saver, &tex](gfxstream::Stream* stream,
                                      gfxstream::ITextureSaver::Buffer* buffer) {
                            if (!tex.second.get()) return;
                            saver(tex.second.get(), stream, buffer);
                        });
            });
    clearTextureMap();
}

void GlobalNameSpace::onLoad(gfxstream::Stream* stream,
                             const gfxstream::ITextureLoaderWPtr& textureLoaderWPtr,
                             SaveableTexture::creator_t creator) {
    const gfxstream::ITextureLoaderPtr textureLoader = textureLoaderWPtr.lock();
    assert(m_textureMap.size() == 0);
    if (!textureLoader->start()) {
        GFXSTREAM_FATAL("Texture file unsupported version or corrupted.\n");
        return;
    }
    gfxstream::host::loadCollection(
            stream, &m_textureMap,
            [this, creator, textureLoaderWPtr](gfxstream::Stream* stream) {
                unsigned int globalName = stream->getBe32();
                // A lot of function wrapping happens here.
                // When touched, saveableTexture triggers
                // textureLoader->loadTexture, which sets up the file position
                // and the mutex, and triggers saveableTexture->loadFromStream
                // for the real loading.
                SaveableTexture* saveableTexture = creator(
                        this, [globalName, textureLoaderWPtr](
                                      SaveableTexture* saveableTexture) {
                            auto textureLoader = textureLoaderWPtr.lock();
                            if (!textureLoader) return;
                            textureLoader->loadTexture(
                                    globalName,
                                    [saveableTexture](
                                            gfxstream::Stream* stream) {
                                        saveableTexture->loadFromStream(stream);
                                    });
                        });
                return std::make_pair(globalName,
                                      SaveableTexturePtr(saveableTexture));
            });

    m_backgroundLoader =
        std::make_shared<GLBackgroundLoader>(
            textureLoaderWPtr, *m_eglIface, *m_glesIface, m_textureMap);

    textureLoader->setAsyncUseCallbacks(
        gfxstream::ITextureLoader::AsyncUseCallbacks{
            .interrupt = [loader = m_backgroundLoader]() {
                loader->interrupt();
            },
            .join = [loader = m_backgroundLoader]() {
                loader->wait(nullptr);
            },
        });
}

void GlobalNameSpace::clearTextureMap() {
    decltype(m_textureMap)().swap(m_textureMap);
}

void GlobalNameSpace::postLoad(gfxstream::Stream* stream) {
    m_backgroundLoader->start();
    m_backgroundLoader.reset();
}

const SaveableTexturePtr& GlobalNameSpace::getSaveableTextureFromLoad(
        unsigned int oldGlobalName) {
    assert(m_textureMap.count(oldGlobalName));
    return m_textureMap[oldGlobalName];
}
