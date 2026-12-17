// Copyright (C) 2026 The Android Open Source Project
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//      http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include <common/framebuffer_data.h>
#include <common/gles_buffer.h>
#include <common/object_name_space.h>
#include <common/share_group.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

// Minimal link stubs for GL-context-dependent helpers referenced by unused
// ShareGroup methods (snapshot save/load, ensureObjectOnBind).
NameSpace::NameSpace(NamedObjectType p_type, GlobalNameSpace* globalNameSpace,
                     gfxstream::Stream*, const ObjectData::loadObject_t&)
    : m_type(p_type), m_globalNameSpace(globalNameSpace) {}
NameSpace::~NameSpace() {}
void NameSpace::preSave(GlobalNameSpace*) {}
void NameSpace::onSave(gfxstream::Stream*) {}
void NameSpace::postLoad(const ObjectData::getObjDataPtr_t&) {}
void NameSpace::postLoadRestore(const ObjectData::getGlobalName_t&) {}
ObjectLocalName NameSpace::genName(GenNameInfo, ObjectLocalName p_localName, bool) {
    return p_localName;
}
unsigned int NameSpace::getGlobalName(ObjectLocalName, bool* found) {
    if (found) *found = false;
    return 0;
}
ObjectLocalName NameSpace::getLocalName(unsigned int) { return 0; }
NamedObjectPtr NameSpace::getNamedObject(ObjectLocalName) { return {}; }
void NameSpace::deleteName(ObjectLocalName) {}
bool NameSpace::isObject(ObjectLocalName) { return false; }
void NameSpace::replaceGlobalObject(ObjectLocalName, NamedObjectPtr) {}
void NameSpace::setGlobalObject(ObjectLocalName, NamedObjectPtr) {}
void NameSpace::setObjectData(ObjectLocalName, ObjectDataPtr) {}
const ObjectDataPtr& NameSpace::getObjectDataPtr(ObjectLocalName) {
    static const ObjectDataPtr kNull;
    return kNull;
}
void NameSpace::forEachObjectData(
        const std::function<void(ObjectLocalName, const ObjectDataPtr&)>&) const {}
bool NameSpace::everBound(ObjectLocalName) const { return false; }
void NameSpace::setBoundAtLeastOnce(ObjectLocalName) {}
void RenderbufferData::makeTextureDirty() {}
GLESbuffer::~GLESbuffer() {}
void GLESbuffer::onSave(gfxstream::Stream*, unsigned int) const {}
void GLESbuffer::restore(ObjectLocalName, const getGlobalName_t&) {}

namespace {

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::abort();                                                      \
        }                                                                      \
    } while (0)

void testObjectNameManagerSingleEraseAndAttach() {
    GlobalNameSpace gns;
    ObjectNameManager mgr(&gns);

    int ctxA = 1, ctxB = 2, ctxC = 3;
    // Pass explicit id = 1 so m_nextSharedGroupID stays at 1. If
    // deleteShareGroup(&ctxA) erroneously erased every copy of 1 from the
    // multiset, the subsequent id = 0 allocation for ctxC would collide on 1.
    constexpr uint64_t kExplicitId = 1;
    auto sgA = mgr.attachOrCreateShareGroup(&ctxA, kExplicitId, nullptr, {});
    CHECK(sgA != nullptr);
    CHECK(sgA->getId() == kExplicitId);

    // Attaching a second context to the same share group ID must not deadlock
    // on m_lock and must return the identical ShareGroup instance.
    auto sgB = mgr.attachOrCreateShareGroup(&ctxB, kExplicitId, nullptr, {});
    CHECK(sgB == sgA);
    CHECK(mgr.getContextForShareGroup(kExplicitId) != nullptr);

    // Deleting ctxA must erase only a single entry from m_usedSharedGroupIDs so
    // ctxB's live share group ID stays reserved and is not handed out to ctxC.
    mgr.deleteShareGroup(&ctxA);
    CHECK(mgr.getContextForShareGroup(kExplicitId) == &ctxB);

    auto sgC = mgr.attachOrCreateShareGroup(&ctxC, 0, nullptr, {});
    CHECK(sgC != nullptr);
    CHECK(sgC != sgB);
    CHECK(sgC->getId() != kExplicitId);

    mgr.deleteShareGroup(&ctxB);
    CHECK(mgr.getContextForShareGroup(kExplicitId) == nullptr);
    mgr.deleteShareGroup(&ctxC);
}

void testDeferredRboDeleteQueue() {
    GlobalNameSpace gns;
    ObjectNameManager mgr(&gns);
    int ctx = 1;
    auto sg = mgr.attachOrCreateShareGroup(&ctx, 0, nullptr, {});
    CHECK(sg != nullptr);

    sg->queueDeferredRboDelete(0, 0);
    CHECK(sg->takeDeferredRboDeletes().empty());

    sg->queueDeferredRboDelete(11, 0);
    sg->queueDeferredRboDelete(0, 22);
    sg->queueDeferredRboDelete(33, 44);
    auto rbos = sg->takeDeferredRboDeletes();
    CHECK(rbos.size() == 4);
    CHECK(rbos[0] == 11 && rbos[1] == 22 && rbos[2] == 33 && rbos[3] == 44);
    CHECK(sg->takeDeferredRboDeletes().empty());

    // Verify concurrent queueing and draining preserves every RBO exactly once.
    constexpr int kPerThread = 200;
    std::vector<GLuint> drained;
    std::thread producer([&]() {
        for (int i = 1; i <= kPerThread; ++i) {
            sg->queueDeferredRboDelete(static_cast<GLuint>(i),
                                       static_cast<GLuint>(i + kPerThread));
        }
    });
    while (drained.size() < static_cast<size_t>(kPerThread * 2)) {
        auto batch = sg->takeDeferredRboDeletes();
        drained.insert(drained.end(), batch.begin(), batch.end());
        if (batch.empty()) {
            std::this_thread::yield();
        }
    }
    producer.join();
    auto tail = sg->takeDeferredRboDeletes();
    drained.insert(drained.end(), tail.begin(), tail.end());
    CHECK(drained.size() == static_cast<size_t>(kPerThread * 2));
    std::sort(drained.begin(), drained.end());
    for (int i = 0; i < kPerThread * 2; ++i) {
        CHECK(drained[i] == static_cast<GLuint>(i + 1));
    }

    mgr.deleteShareGroup(&ctx);
}

void testPerShareGroupGuestSyncIsolation() {
    GlobalNameSpace gns;
    ObjectNameManager mgr(&gns);
    int ctx1 = 1, ctx2 = 2;
    auto sg1 = mgr.attachOrCreateShareGroup(&ctx1, 0, nullptr, {});
    auto sg2 = mgr.attachOrCreateShareGroup(&ctx2, 0, nullptr, {});
    CHECK(sg1 != sg2);

    void* hostA = reinterpret_cast<void*>(static_cast<uintptr_t>(0x1001));
    void* hostB = reinterpret_cast<void*>(static_cast<uintptr_t>(0x2002));
    void* guest1 = sg1->createGuestSync(hostA);
    void* guest2 = sg2->createGuestSync(hostB);
    CHECK(guest1 != nullptr);
    CHECK(guest1 == guest2);  // Independent namespaces per share group.

    bool found = false;
    CHECK(sg1->lookupGuestSync(guest1, &found) == hostA && found);
    CHECK(sg2->lookupGuestSync(guest2, &found) == hostB && found);
    CHECK(sg1->isGuestSync(guest1));
    CHECK(sg2->isGuestSync(guest2));

    // Removing from sg1 must not affect sg2.
    CHECK(sg1->removeGuestSync(guest1, &found) == hostA && found);
    CHECK(!sg1->isGuestSync(guest1));
    CHECK(sg2->isGuestSync(guest2));
    CHECK(sg2->lookupGuestSync(guest2, &found) == hostB && found);

    // Null delete is a no-op without GL_INVALID_VALUE per ES3 spec.
    CHECK(sg1->removeGuestSync(nullptr, &found) == nullptr && found);

    // Removing an unknown handle reports not found.
    CHECK(sg1->removeGuestSync(guest1, &found) == nullptr && !found);

    mgr.deleteShareGroup(&ctx1);
    mgr.deleteShareGroup(&ctx2);
}

void testObjectDataMap64BitKeysAndRelease() {
    struct TestObjectData final : public ObjectData {
        explicit TestObjectData(ObjectDataType t) : ObjectData(t) {}
        void onSave(gfxstream::Stream*, unsigned int) const override {}
        void restore(ObjectLocalName, const getGlobalName_t&) override {}
    };

    ObjectDataMap map;
    constexpr ObjectLocalName kLowKey = 7;
    constexpr ObjectLocalName kHighKeyA = 0x100000001ULL;
    constexpr ObjectLocalName kHighKeyB = 0x100000007ULL;

    ObjectDataPtr objLow = std::make_shared<TestObjectData>(BUFFER_DATA);
    ObjectDataPtr objHighA = std::make_shared<TestObjectData>(TEXTURE_DATA);
    ObjectDataPtr objHighB = std::make_shared<TestObjectData>(TEXTURE_DATA);
    std::weak_ptr<ObjectData> weakLow = objLow;
    std::weak_ptr<ObjectData> weakHighA = objHighA;

    map.add(kLowKey, objLow);
    map.add(kHighKeyA, objHighA);
    map.add(kHighKeyB, objHighB);
    objLow.reset();
    objHighA.reset();
    objHighB.reset();

    CHECK(map.countLive() == 3);
    CHECK(map.get_const(kLowKey) != nullptr && (*map.get_const(kLowKey))->getDataType() == BUFFER_DATA);
    CHECK(map.get_const(kHighKeyA) != nullptr && (*map.get_const(kHighKeyA))->getDataType() == TEXTURE_DATA);
    CHECK(map.get_const(kHighKeyB) != nullptr && (*map.get_const(kHighKeyB))->getDataType() == TEXTURE_DATA);

    std::vector<ObjectLocalName> visitedKeys;
    map.forEachLiveKey_const([&](ObjectLocalName key, const ObjectDataPtr& val) {
        CHECK(val != nullptr);
        visitedKeys.push_back(key);
    });
    std::sort(visitedKeys.begin(), visitedKeys.end());
    CHECK(visitedKeys.size() == 3);
    CHECK(visitedKeys[0] == kLowKey);
    CHECK(visitedKeys[1] == kHighKeyA);
    CHECK(visitedKeys[2] == kHighKeyB);

    // Clearing slot before remove() must drop shared_ptr refcount immediately
    // (UnpackedComponentManager keeps backing vector elements allocated).
    if (map.get_const(kLowKey)) {
        map.get(kLowKey)->reset();
    }
    map.remove(kLowKey);
    CHECK(weakLow.expired());
    CHECK(map.countLive() == 2);

    if (map.get_const(kHighKeyA)) {
        map.get(kHighKeyA)->reset();
    }
    map.remove(kHighKeyA);
    CHECK(weakHighA.expired());
    CHECK(map.countLive() == 1);
}

}  // namespace

int main() {
    testObjectNameManagerSingleEraseAndAttach();
    testDeferredRboDeleteQueue();
    testPerShareGroupGuestSyncIsolation();
    testObjectDataMap64BitKeysAndRelease();
    return 0;
}
