// Copyright 1996-2026 Cyberbotics Ltd.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     https://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "RenderList.hpp"

#include "Camera.hpp"
#include "Config.hpp"
#include "GlState.hpp"
#include "GlslLayout.hpp"
#include "Material.hpp"
#include "Mesh.hpp"
#include "Renderable.hpp"
#include "ShaderProgram.hpp"
#include "StaticMesh.hpp"
#include "TextureTransform.hpp"
#include "Transform.hpp"

#ifdef __EMSCRIPTEN__
#include <GL/gl.h>
#include <GLES3/gl3.h>
#else
#include <glad/glad.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>

namespace wren {

  std::vector<char> RenderList::cIsMoved;
  std::vector<int> RenderList::cMovedObjects;
  std::unordered_set<const Material *> RenderList::cChangedMaterials;
  std::unordered_map<const cache::MeshData *, RenderList::PooledMesh> RenderList::cPooledMeshes;

  static const unsigned int cNoInstance = 0xFFFFFFFF;  // tells the shaders to use the uniforms instead of the buffers
  static const unsigned int cReversedNormalsBit = 0x80000000;
  static const size_t cMaterialSize = 48;            // floats of a material: 8 vectors and the 4x4 texture transform
  static const size_t cTextureTransformOffset = 32;  // floats
#ifdef __EMSCRIPTEN__
  static const int cDataTextureWidth = 1536;  // vectors, as in the shaders: a multiple of the size of a transform and a material
#endif

  RenderList::RenderList() :
    mChangeCount(0),
    mCurrentMode(NULL),
    mAreTransformsOutdated(true),
    mAreMaterialsOutdated(true),
    mGlNameDepthProgram(0),
    mGlNameVertexArray(0),
    mGlNameBuffers(),
    mGlNameTextures(),
    mTextureRowCounts(),
    mVertexCount(0),
    mVertexCapacity(0),
    mIndexCount(0),
    mIndexCapacity(0) {
  }

  RenderList::~RenderList() {
    if (mGlNameVertexArray && glstate::isContextActive()) {
      glstate::releaseVertexArrayObject(mGlNameVertexArray);
      glDeleteVertexArrays(1, &mGlNameVertexArray);
      glDeleteTextures(2, mGlNameTextures);
      glDeleteBuffers(BUFFER_COUNT, mGlNameBuffers);
      if (mGlNameDepthProgram) {
        glstate::releaseProgram(mGlNameDepthProgram);
        glDeleteProgram(mGlNameDepthProgram);
      }
    }
  }

  bool RenderList::isOutdated() const {
    return !mCurrentMode || mChangeCount != Node::sceneChangeCount();
  }

  void RenderList::clear() {
    mCameras.clear();
    mRenderables.clear();
    mDynamicObjects.clear();
    mMaterialData.clear();
    mMaterialIndices.clear();
    for (auto &mode : mModes) {
      mode.second.mIsValid = false;
      mode.second.mBatches.clear();
      mode.second.mMaterials.clear();
      for (std::vector<Item> &items : mode.second.mItems)
        items.clear();
    }
  }

  void RenderList::add(Renderable *renderable) {
    renderable->setListIndex(mRenderables.size());
    if (renderable->mesh()->isDynamic())
      mDynamicObjects.push_back(mRenderables.size());
    mRenderables.push_back(renderable);
  }

  void RenderList::finish() {
    const size_t count = mRenderables.size();
    mObjectMeshes.resize(count);
    mTransforms.resize(count);
    mAreNormalsReversed.assign(count, false);
    mVisibilityFlags.resize(count);
    mIsAlwaysInFrustum.resize(count);
    mFrustumDistances.resize(count);
    mIsSelected.resize(count);
    for (int i = 0; i < 3; ++i) {
      mCenters[i].resize(count);
      mExtents[i].resize(count);
    }
    for (size_t i = 0; i < count; ++i) {
      mVisibilityFlags[i] = mRenderables[i]->visibilityFlags();
      mIsAlwaysInFrustum[i] = !mRenderables[i]->sceneCulling();
      updateObject(i);
    }
    prepareBuffers();
    updateMeshPool();
    cIsMoved.assign(count, false);
    cMovedObjects.clear();
    cChangedMaterials.clear();
    mAreTransformsOutdated = true;
    mChangeCount = Node::sceneChangeCount();
  }

  void RenderList::updateObject(int object) {
    Renderable *renderable = mRenderables[object];
    mTransforms[object] = renderable->parentMatrix();
    const primitive::Aabb &aabb = renderable->aabb();
    for (int i = 0; i < 3; ++i) {
      mCenters[i][object] = 0.5f * (aabb.mBounds[1][i] + aabb.mBounds[0][i]);
      mExtents[i][object] = 0.5f * (aabb.mBounds[1][i] - aabb.mBounds[0][i]);
    }

    const glm::vec3 &scale = renderable->parent()->scale();
    const bool isMirrored = scale.x * scale.y * scale.z < 0.0f;
    const char areNormalsReversed = isMirrored != renderable->invertFrontFace();
    if (areNormalsReversed != mAreNormalsReversed[object]) {
      mAreNormalsReversed[object] = areNormalsReversed;
      for (auto &mode : mModes)  // the object belongs to another batch now
        mode.second.mIsValid = false;
    }
  }

  void RenderList::updateCameras() const {
    for (Camera *camera : mCameras)
      camera->updateViewFromParent();
  }

  void RenderList::updateMovedObjects() {
    for (const int object : mDynamicObjects)
      notifyMoved(object);  // the vertices may have changed
    if (cMovedObjects.empty())
      return;
    for (const int object : cMovedObjects) {
      cIsMoved[object] = false;
      updateObject(object);
    }
    cMovedObjects.clear();
    mAreTransformsOutdated = true;
  }

  void RenderList::setMaterialName(const char *name) {
    const std::string key(name ? name : "");
    mCurrentMode = &mModes[key];
    if (!mCurrentMode->mIsValid)
      buildMode(key, *mCurrentMode);
  }

  void RenderList::writeMaterial(const Material *material, unsigned int index) {
    const size_t offset = index * cMaterialSize;
    if (mMaterialData.size() < offset + cMaterialSize)
      mMaterialData.resize(offset + cMaterialSize, 0.0f);
    size_t count;
    const float *values = material->parameterValues(count);
    memcpy(&mMaterialData[offset], values, std::min(count, cTextureTransformOffset) * sizeof(float));
    const glm::mat4 &matrix = material->textureTransform() ? material->textureTransform()->matrix() : gMat4Identity;
    memcpy(&mMaterialData[offset + cTextureTransformOffset], glm::value_ptr(matrix), 16 * sizeof(float));
    mAreMaterialsOutdated = true;
  }

  unsigned int RenderList::addMaterial(const Material *material) {
    const auto key = std::make_pair(material->parameters(), material->textureTransform());
    const unsigned int newIndex = mMaterialData.size() / cMaterialSize;
    const auto result = mMaterialIndices.insert(std::make_pair(key, newIndex));
    if (result.second)
      writeMaterial(material, newIndex);
    return result.first->second;
  }

  void RenderList::updateChangedMaterials() {
    if (cChangedMaterials.empty())
      return;
    mMaterialIndices.clear();  // its pointers may be outdated
    for (auto &mode : mModes) {
      for (const Material *material : cChangedMaterials) {
        const auto entry = mode.second.mMaterials.find(material);
        if (entry == mode.second.mMaterials.end())
          continue;
        if (entry->second.mIsIndexShared) {
          entry->second.mIndex = mMaterialData.size() / cMaterialSize;
          entry->second.mIsIndexShared = false;
        }
        writeMaterial(material, entry->second.mIndex);
      }
    }
    cChangedMaterials.clear();
  }

  void RenderList::buildMode(const std::string &name, Mode &mode) {
    mode.mBatches.clear();
    for (std::vector<Item> &items : mode.mItems)
      items.clear();

    mode.mMaterials.clear();
    std::unordered_map<const Material *, MaterialEntry> &materials = mode.mMaterials;
    std::map<std::vector<size_t>, unsigned int> states;
    std::map<std::vector<size_t>, unsigned int> batches;
    std::vector<size_t> sortingIds;  // per batch
    std::vector<size_t> key;
    for (size_t i = 0; i < mRenderables.size(); ++i) {
      Renderable *renderable = mRenderables[i];
      Material *material = name.empty() ? renderable->defaultMaterial() : renderable->optionalMaterial(name);
      if (!material || !material->defaultProgram())
        continue;
      const ShaderProgram *program = material->defaultProgram();

      auto entry = materials.find(material);
      if (entry == materials.end()) {
        key.clear();
        material->appendState(key);
        const unsigned int state = states.insert(std::make_pair(key, states.size())).first->second;
        const MaterialEntry newEntry = {state, program->readsMaterialBuffer() ? addMaterial(material) : 0, true};
        entry = materials.insert(std::make_pair(material, newEntry)).first;
      }

      Batch batch;
      batch.mMaterial = material;
      batch.mState = entry->second.mState;
      batch.mDrawingMode = renderable->drawingMode();
      batch.mPointSize = renderable->pointSize();
      batch.mIsFaceCullingEnabled = renderable->faceCulling();
      batch.mIsFrontFaceInverted = renderable->invertFrontFace();
      batch.mHasPremultipliedAlpha = renderable->defaultMaterial() && renderable->defaultMaterial()->hasPremultipliedAlpha();
      batch.mIsPooled =
        mObjectMeshes[i] && program->readsInstances() && batch.mDrawingMode == WR_RENDERABLE_DRAWING_MODE_TRIANGLES;
      const bool isMirrorHandledByShader =
        program->reverseNormalsLocation() < 0 || (batch.mIsPooled && program->readsMaterialBuffer());
      batch.mAreNormalsReversed = !isMirrorHandledByShader && mAreNormalsReversed[i];

      key.clear();
      key.push_back(batch.mState);
      key.push_back((batch.mIsFaceCullingEnabled ? 1 : 0) | (batch.mIsFrontFaceInverted ? 2 : 0) |
                    (batch.mAreNormalsReversed ? 4 : 0) | (batch.mHasPremultipliedAlpha ? 8 : 0) | (batch.mIsPooled ? 16 : 0));
      if (!batch.mIsPooled) {
        key.push_back(batch.mDrawingMode);
        size_t pointSize = 0;
        memcpy(&pointSize, &batch.mPointSize, sizeof(float));
        key.push_back(pointSize);
      }
      const auto result = batches.insert(std::make_pair(key, mode.mBatches.size()));
      if (result.second) {
        mode.mBatches.push_back(batch);
        sortingIds.push_back(renderable->defaultMaterial() ? renderable->sortingId() : 0);
      }

      const Item item = {renderable,           material, static_cast<unsigned int>(i), result.first->second, &entry->second.mIndex,
                         renderable->isTranslucent()};
      mode.mItems[renderable->drawingOrder()].push_back(item);
    }

    // Same order as without batches: by shader program and texture
    std::vector<unsigned int> order(mode.mBatches.size());
    for (size_t i = 0; i < order.size(); ++i)
      order[i] = i;
    std::stable_sort(order.begin(), order.end(),
                     [&sortingIds](unsigned int a, unsigned int b) -> bool { return sortingIds[a] > sortingIds[b]; });
    std::vector<unsigned int> rank(order.size());
    std::vector<Batch> sortedBatches;
    sortedBatches.reserve(order.size());
    for (size_t i = 0; i < order.size(); ++i) {
      rank[order[i]] = i;
      sortedBatches.push_back(mode.mBatches[order[i]]);
    }
    mode.mBatches.swap(sortedBatches);
    for (std::vector<Item> &items : mode.mItems) {
      for (Item &item : items)
        item.mBatch = rank[item.mBatch];
      std::stable_sort(items.begin(), items.end(), [this](const Item &a, const Item &b) -> bool {
        if (a.mBatch != b.mBatch)
          return a.mBatch < b.mBatch;
        const PooledMesh *meshA = mObjectMeshes[a.mObject], *meshB = mObjectMeshes[b.mObject];
        return (meshA ? meshA->mFirstIndex : 0) < (meshB ? meshB->mFirstIndex : 0);
      });
    }
    mode.mIsValid = true;
  }

  void RenderList::cull(const Camera *camera, int visibilityMask, bool useFrustum) {
    const size_t count = mRenderables.size();
    if (!useFrustum) {
      for (size_t i = 0; i < count; ++i)
        mIsSelected[i] = (mVisibilityFlags[i] & visibilityMask) != 0;
      return;
    }

    // Smallest distance of the farthest corner of a box to the planes: negative if the box is outside of one of them.
    // Plain loops over arrays, the compiler vectorizes them.
    float *distances = mFrustumDistances.data();
    std::fill(mFrustumDistances.begin(), mFrustumDistances.end(), 0.0f);
    const float *cx = mCenters[0].data(), *cy = mCenters[1].data(), *cz = mCenters[2].data();
    const float *ex = mExtents[0].data(), *ey = mExtents[1].data(), *ez = mExtents[2].data();
    for (int i = Frustum::FRUSTUM_PLANE_LEFT; i <= Frustum::FRUSTUM_PLANE_FAR; ++i) {
      const primitive::Plane &plane = camera->frustum().plane(static_cast<Frustum::FrustumPlane>(i));
      const float nx = plane.mNormal.x, ny = plane.mNormal.y, nz = plane.mNormal.z, d = plane.mNegativeDistance;
      const float ax = std::fabs(nx), ay = std::fabs(ny), az = std::fabs(nz);
      for (size_t j = 0; j < count; ++j) {
        const float distance = nx * cx[j] + ny * cy[j] + nz * cz[j] + d + ax * ex[j] + ay * ey[j] + az * ez[j];
        distances[j] = distance < distances[j] ? distance : distances[j];
      }
    }
    // center and extents are rounded, unlike the bounds of the box
    for (size_t i = 0; i < count; ++i)
      mIsSelected[i] = (mVisibilityFlags[i] & visibilityMask) != 0 && (distances[i] >= -1e-3f || mIsAlwaysInFrustum[i]);
  }

  void RenderList::select(int drawingOrder, Selection &opaque, Selection *translucent) const {
    opaque.clear();
    if (translucent)
      translucent->clear();
    for (const Item &item : mCurrentMode->mItems[drawingOrder]) {
      if (mIsSelected[item.mObject])
        (translucent && item.mIsTranslucent ? *translucent : opaque).push_back(&item);
    }
  }

  void RenderList::sortByDistance(Selection &selection, const glm::mat4 &view) {
    std::vector<std::pair<float, const Item *>> distances;
    distances.reserve(selection.size());
    for (const Item *item : selection) {
      Renderable *renderable = item->mRenderable;
      renderable->recomputeBoundingSphereInViewSpace(view);
      distances.push_back(std::make_pair(renderable->isInViewSpace() ?
                                           std::fabs(renderable->parent()->position()[2]) :
                                           glm::length2(renderable->boundingSphereInViewSpace().mCenter),
                                         item));
    }
    std::stable_sort(distances.begin(), distances.end(),
                     [](const std::pair<float, const Item *> &a, const std::pair<float, const Item *> &b) -> bool {
                       return a.first > b.first;
                     });
    for (size_t i = 0; i < selection.size(); ++i)
      selection[i] = distances[i].second;
  }

  void RenderList::prepareBuffers() {
    if (mGlNameVertexArray)
      return;

    glGenBuffers(BUFFER_COUNT, mGlNameBuffers);
    glGenTextures(2, mGlNameTextures);
    for (int i = 0; i < 2; ++i) {
#ifdef __EMSCRIPTEN__
      glstate::activateTextureUnit(i == 0 ? cTransformTextureUnit : cMaterialTextureUnit);
      glBindTexture(GL_TEXTURE_2D, mGlNameTextures[i]);  // stays bound
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
#else
      const unsigned int buffer = mGlNameBuffers[i == 0 ? BUFFER_TRANSFORMS : BUFFER_MATERIALS];
      glBindBuffer(GL_TEXTURE_BUFFER, buffer);
      glBufferData(GL_TEXTURE_BUFFER, 64, NULL, GL_STREAM_DRAW);
      glstate::activateTextureUnit(i == 0 ? cTransformTextureUnit : cMaterialTextureUnit);
      glBindTexture(GL_TEXTURE_BUFFER, mGlNameTextures[i]);  // stays bound
      glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, buffer);
#endif
    }

    glGenVertexArrays(1, &mGlNameVertexArray);
    glstate::bindVertexArrayObject(mGlNameVertexArray);
    glstate::bindElementArrayBuffer(mGlNameBuffers[BUFFER_INDICES]);
    static const unsigned int locations[4] = {GlslLayout::gLocationCoords, GlslLayout::gLocationNormals,
                                              GlslLayout::gLocationTexCoords, GlslLayout::gLocationUnwrappedTexCoords};
    for (int i = 0; i < 4; ++i) {
      const int size = i < 2 ? 3 : 2;
      glBindBuffer(GL_ARRAY_BUFFER, mGlNameBuffers[BUFFER_COORDS + i]);
      glVertexAttribPointer(locations[i], size, GL_FLOAT, GL_FALSE, size * sizeof(float), NULL);
      glEnableVertexAttribArray(locations[i]);
    }
    glBindBuffer(GL_ARRAY_BUFFER, mGlNameBuffers[BUFFER_INSTANCES]);
    glVertexAttribIPointer(GlslLayout::gLocationInstance, 2, GL_UNSIGNED_INT, sizeof(Instance), NULL);
    glVertexAttribDivisor(GlslLayout::gLocationInstance, 1);
    glEnableVertexAttribArray(GlslLayout::gLocationInstance);
  }

  // Adds the meshes of the objects which are not in the shared buffers yet
  void RenderList::updateMeshPool() {
    std::fill(mObjectMeshes.begin(), mObjectMeshes.end(), static_cast<const PooledMesh *>(NULL));
#ifndef __EMSCRIPTEN__
    int maxTexelCount = 0;
    glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &maxTexelCount);
    if (!GLAD_GL_ARB_multi_draw_indirect || !GLAD_GL_ARB_base_instance ||
        2 * cMaterialSize / 4 * mRenderables.size() > static_cast<size_t>(maxTexelCount))
      return;
#endif

    std::vector<const cache::MeshData *> meshes(mRenderables.size(), NULL);
    std::vector<const cache::MeshData *> newMeshes;
    for (int pass = 0; pass < 2; ++pass) {
      size_t newVertexCount = 0, newIndexCount = 0;
      newMeshes.clear();
      for (size_t i = 0; i < mRenderables.size(); ++i) {
        const StaticMesh *staticMesh = dynamic_cast<const StaticMesh *>(mRenderables[i]->mesh());
        // the shared buffers have no vertex colors
        if (!staticMesh || !staticMesh->cacheData() || !staticMesh->cacheData()->mGlNameBufferCoords ||
            staticMesh->cacheData()->mGlNameBufferColors)
          continue;
        const cache::MeshData *mesh = staticMesh->cacheData();
        meshes[i] = mesh;
        if (cPooledMeshes.find(mesh) == cPooledMeshes.end()) {
          const PooledMesh pooledMesh = {mesh->mIndexCount, static_cast<unsigned int>(mIndexCount + newIndexCount),
                                         static_cast<unsigned int>(mVertexCount + newVertexCount)};
          cPooledMeshes[mesh] = pooledMesh;
          newMeshes.push_back(mesh);
          newVertexCount += mesh->mVertexCount;
          newIndexCount += mesh->mIndexCount;
        }
      }
      if (mVertexCount + newVertexCount <= mVertexCapacity && mIndexCount + newIndexCount <= mIndexCapacity) {
        mVertexCount += newVertexCount;
        mIndexCount += newIndexCount;
        break;
      }

      // No room: start again with larger buffers, which also drops the meshes that are gone
      assert(pass == 0);
      cPooledMeshes.clear();
      mVertexCapacity = 2 * (mVertexCount + newVertexCount);
      mIndexCapacity = 2 * (mIndexCount + newIndexCount);
      mVertexCount = mIndexCount = 0;
      for (int i = BUFFER_COORDS; i <= BUFFER_INDICES; ++i) {
        const size_t size = i == BUFFER_INDICES ? mIndexCapacity * sizeof(unsigned int) :
                                                  mVertexCapacity * (i <= BUFFER_NORMALS ? 3 : 2) * sizeof(float);
        glBindBuffer(GL_COPY_WRITE_BUFFER, mGlNameBuffers[i]);
        glBufferData(GL_COPY_WRITE_BUFFER, size, NULL, GL_STATIC_DRAW);
      }
    }

    for (const cache::MeshData *mesh : newMeshes) {
      const PooledMesh &pooledMesh = cPooledMeshes[mesh];
      const unsigned int sources[5] = {mesh->mGlNameBufferCoords, mesh->mGlNameBufferNormals, mesh->mGlNameBufferTexCoords,
                                       mesh->mGlNameBufferUnwrappedTexCoords, mesh->mGlNameBufferIndices};
      for (int i = 0; i < 5; ++i) {
        const size_t elementSize = i == BUFFER_INDICES ? sizeof(unsigned int) : (i <= BUFFER_NORMALS ? 3 : 2) * sizeof(float);
        const size_t offset = elementSize * (i == BUFFER_INDICES ? pooledMesh.mFirstIndex : pooledMesh.mBaseVertex);
        const size_t size = elementSize * (i == BUFFER_INDICES ? mesh->mIndexCount : mesh->mVertexCount);
        glBindBuffer(GL_COPY_WRITE_BUFFER, mGlNameBuffers[i]);
#ifdef __EMSCRIPTEN__
        if (i == BUFFER_INDICES) {  // the draw calls have no base vertex
          std::vector<unsigned int> indices(mesh->mIndices);
          for (unsigned int &index : indices)
            index += pooledMesh.mBaseVertex;
          glBufferSubData(GL_COPY_WRITE_BUFFER, offset, size, indices.data());
          continue;
        }
#endif
        if (sources[i]) {
          glBindBuffer(GL_COPY_READ_BUFFER, sources[i]);
          glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, offset, size);
        } else {  // same value as a disabled vertex attribute
          const std::vector<char> zeros(size, 0);
          glBufferSubData(GL_COPY_WRITE_BUFFER, offset, size, zeros.data());
        }
      }
    }

    for (size_t i = 0; i < mRenderables.size(); ++i) {
      if (meshes[i])
        mObjectMeshes[i] = &cPooledMeshes[meshes[i]];
    }
  }

#ifdef __EMSCRIPTEN__
  static void uploadDataTexture(int textureUnit, const float *data, size_t vectorCount, int &rowCount) {
    glstate::activateTextureUnit(textureUnit);
    const int fullRowCount = vectorCount / cDataTextureWidth;
    const int remainder = vectorCount % cDataTextureWidth;
    if (fullRowCount + 1 > rowCount) {
      rowCount = 2 * (fullRowCount + 1);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, cDataTextureWidth, rowCount, 0, GL_RGBA, GL_FLOAT, NULL);
    }
    if (fullRowCount)
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, cDataTextureWidth, fullRowCount, GL_RGBA, GL_FLOAT, data);
    if (remainder)
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, fullRowCount, remainder, 1, GL_RGBA, GL_FLOAT,
                      data + 4 * static_cast<size_t>(cDataTextureWidth) * fullRowCount);
  }

  void RenderList::uploadObjectData() {
    if (mAreTransformsOutdated && !mTransforms.empty()) {
      uploadDataTexture(cTransformTextureUnit, glm::value_ptr(mTransforms[0]), 4 * mTransforms.size(), mTextureRowCounts[0]);
      mAreTransformsOutdated = false;
    }
    if (mAreMaterialsOutdated && !mMaterialData.empty()) {
      uploadDataTexture(cMaterialTextureUnit, mMaterialData.data(), mMaterialData.size() / 4, mTextureRowCounts[1]);
      mAreMaterialsOutdated = false;
    }
    glBindBuffer(GL_ARRAY_BUFFER, mGlNameBuffers[BUFFER_INSTANCES]);
    glBufferData(GL_ARRAY_BUFFER, mInstances.size() * sizeof(Instance), mInstances.data(), GL_STREAM_DRAW);
  }

  void RenderList::drawPooled(size_t firstCommand, size_t commandCount) const {
    glstate::bindVertexArrayObject(mGlNameVertexArray);
    glstate::bindElementArrayBuffer(mGlNameBuffers[BUFFER_INDICES]);
    glBindBuffer(GL_ARRAY_BUFFER, mGlNameBuffers[BUFFER_INSTANCES]);
    for (size_t i = firstCommand; i < firstCommand + commandCount; ++i) {
      const DrawCommand &command = mCommands[i];
      glVertexAttribIPointer(GlslLayout::gLocationInstance, 2, GL_UNSIGNED_INT, sizeof(Instance),
                             reinterpret_cast<void *>(command.mBaseInstance * sizeof(Instance)));
      glDrawElementsInstanced(GL_TRIANGLES, command.mIndexCount, GL_UNSIGNED_INT,
                              reinterpret_cast<void *>(command.mFirstIndex * sizeof(unsigned int)), command.mInstanceCount);
    }
  }
#else
  // The buffers get a new storage each time because the GPU may still draw with the previous content
  void RenderList::uploadObjectData() {
    if (mAreTransformsOutdated && !mTransforms.empty()) {
      glBindBuffer(GL_TEXTURE_BUFFER, mGlNameBuffers[BUFFER_TRANSFORMS]);
      glBufferData(GL_TEXTURE_BUFFER, mTransforms.size() * sizeof(glm::mat4), mTransforms.data(), GL_STREAM_DRAW);
      mAreTransformsOutdated = false;
    }
    if (mAreMaterialsOutdated && !mMaterialData.empty()) {
      glBindBuffer(GL_TEXTURE_BUFFER, mGlNameBuffers[BUFFER_MATERIALS]);
      glBufferData(GL_TEXTURE_BUFFER, mMaterialData.size() * sizeof(float), mMaterialData.data(), GL_STREAM_DRAW);
      mAreMaterialsOutdated = false;
    }
    glBindBuffer(GL_ARRAY_BUFFER, mGlNameBuffers[BUFFER_INSTANCES]);
    glBufferData(GL_ARRAY_BUFFER, mInstances.size() * sizeof(Instance), mInstances.data(), GL_STREAM_DRAW);
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, mGlNameBuffers[BUFFER_COMMANDS]);
    glBufferData(GL_DRAW_INDIRECT_BUFFER, mCommands.size() * sizeof(DrawCommand), mCommands.data(), GL_STREAM_DRAW);
  }

  void RenderList::drawPooled(size_t firstCommand, size_t commandCount) const {
    glstate::bindVertexArrayObject(mGlNameVertexArray);
    glstate::bindElementArrayBuffer(mGlNameBuffers[BUFFER_INDICES]);
    glMultiDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_INT, reinterpret_cast<void *>(firstCommand * sizeof(DrawCommand)),
                                commandCount, 0);
  }
#endif

  bool RenderList::prepareDepthProgram() {
    if (mGlNameDepthProgram)
      return true;

    // The position has to be exactly the one of the shaders drawing the materials (pbr.vert, phong.vert)
    static const char *vertexSource =
#ifdef __EMSCRIPTEN__
      "#version 300 es\n"
      "precision highp sampler2D;\n"
      "#define samplerBuffer sampler2D\n"
      "#define fetchVector(vectors, i) texelFetch(vectors, ivec2((i) % 1536, (i) / 1536), 0)\n"
#else
      "#version 330 core\n"
      "#define fetchVector(vectors, i) texelFetch(vectors, i)\n"
#endif
      "layout(location = 0) in vec3 vCoord;\n"
      "layout(location = 5) in uvec2 instance;\n"
      "uniform samplerBuffer transforms;\n"
      "layout(std140) uniform CameraTransforms { mat4 view; mat4 projection; mat4 infiniteProjection; } cameraTransforms;\n"
      "invariant gl_Position;\n"
      "void main() {\n"
      "  int i = 4 * int(instance.x);\n"
      "  mat4 transform = mat4(fetchVector(transforms, i), fetchVector(transforms, i + 1), fetchVector(transforms, i + 2),\n"
      "                        fetchVector(transforms, i + 3));\n"
      "  mat4 modelView = cameraTransforms.view * transform;\n"
      "  vec4 vCoordTransformed = modelView * vec4(vCoord, 1.0);\n"
      "  gl_Position = cameraTransforms.infiniteProjection * vCoordTransformed;\n"
      "}\n";
#ifdef __EMSCRIPTEN__
    static const char *fragmentSource = "#version 300 es\nvoid main() {}\n";
#else
    static const char *fragmentSource = "#version 330 core\nvoid main() {}\n";
#endif
    const unsigned int program = glCreateProgram();
    for (int i = 0; i < 2; ++i) {
      const unsigned int shader = glCreateShader(i == 0 ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER);
      glShaderSource(shader, 1, i == 0 ? &vertexSource : &fragmentSource, NULL);
      glCompileShader(shader);
      glAttachShader(program, shader);
      glDeleteShader(shader);
    }
    glLinkProgram(program);
    int success = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &success);
    if (success == GL_FALSE) {
      glDeleteProgram(program);
      return false;
    }
    mGlNameDepthProgram = program;
    glstate::bindProgram(program);
    glUniform1i(glGetUniformLocation(program, "transforms"), cTransformTextureUnit);
    glUniformBlockBinding(program, glGetUniformBlockIndex(program, "CameraTransforms"),
                          WR_GLSL_LAYOUT_UNIFORM_BUFFER_CAMERA_TRANSFORMS);
    return true;
  }

  // Draws the depth of the objects in the shared buffers, runs of the same orientation with one call
  bool RenderList::renderDepth(const Selection &selection) {
    if (!prepareDepthProgram())
      return false;

    glstate::bindProgram(mGlNameDepthProgram);
    glstate::setColorMask(false, false, false, false);
    const unsigned int frontFaceMode = glstate::getFrontFace();
    for (size_t i = 0; i < mRuns.size();) {
      const Batch &batch = mCurrentMode->mBatches[selection[mRuns[i].mFirstItem]->mBatch];
      size_t end = i, commandCount = 0;
      for (; end < mRuns.size(); ++end) {
        const Batch &other = mCurrentMode->mBatches[selection[mRuns[end].mFirstItem]->mBatch];
        if (other.mIsPooled && (other.mIsFaceCullingEnabled != batch.mIsFaceCullingEnabled ||
                                other.mIsFrontFaceInverted != batch.mIsFrontFaceInverted))
          break;
        commandCount += mRuns[end].mCommandCount;  // 0 for the other runs
      }
      if (commandCount) {
        glstate::setCullFace(batch.mIsFaceCullingEnabled);
        glstate::setFrontFace(batch.mIsFrontFaceInverted == (frontFaceMode == GL_CCW) ? GL_CW : GL_CCW);
        drawPooled(mRuns[i].mFirstCommand, commandCount);
      }
      i = std::max(end, i + 1);
    }
    glstate::setFrontFace(frontFaceMode);
    glstate::setColorMask(true, true, true, true);
    return true;
  }

  void RenderList::render(const Selection &selection, bool useDepthPrePass) {
    if (selection.empty())
      return;

    mInstances.clear();
    mCommands.clear();
    mRuns.clear();
    for (size_t i = 0; i < selection.size();) {
      Run run = {i, 0, mCommands.size(), 0};
      const unsigned int batch = selection[i]->mBatch;
      const bool isPooled = mCurrentMode->mBatches[batch].mIsPooled;
      const PooledMesh *previousMesh = NULL;
      for (; i < selection.size() && selection[i]->mBatch == batch; ++i) {
        if (!isPooled)
          continue;
        const Item *item = selection[i];
        const PooledMesh *mesh = mObjectMeshes[item->mObject];
        if (mesh == previousMesh)
          ++mCommands.back().mInstanceCount;
        else {
          const DrawCommand command = {mesh->mIndexCount, 1, mesh->mFirstIndex, mesh->mBaseVertex,
                                       static_cast<unsigned int>(mInstances.size())};
          mCommands.push_back(command);
          previousMesh = mesh;
        }
        const Instance instance = {item->mObject,
                                   *item->mMaterialIndex | (mAreNormalsReversed[item->mObject] ? cReversedNormalsBit : 0)};
        mInstances.push_back(instance);
      }
      run.mItemCount = i - run.mFirstItem;
      run.mCommandCount = mCommands.size() - run.mFirstCommand;
      mRuns.push_back(run);
    }
    if (!mCommands.empty())
      uploadObjectData();
    if (useDepthPrePass && !mCommands.empty() && renderDepth(selection))
      glstate::setDepthFunc(GL_LEQUAL);

    const ShaderProgram *program = NULL;
    const Material *boundMaterial = NULL;
    unsigned int state = static_cast<unsigned int>(-1);
    int areNormalsReversed = -1;
    for (const Run &run : mRuns) {
      const Batch &batch = mCurrentMode->mBatches[selection[run.mFirstItem]->mBatch];
      if (batch.mState != state) {
        batch.mMaterial->setEffectiveProgram(Material::MATERIAL_PROGRAM_DEFAULT);
        batch.mMaterial->bind(true);
        program = batch.mMaterial->effectiveProgram();
        boundMaterial = batch.mMaterial;
        state = batch.mState;
        areNormalsReversed = -1;
      }

      const unsigned int blendSrcFactor = glstate::blendSrcFactor();
      const unsigned int blendDestFactor = glstate::blendDestFactor();
      if (batch.mHasPremultipliedAlpha)
        glstate::setBlendFunc(GL_ONE, blendDestFactor);
      glstate::setCullFace(batch.mIsFaceCullingEnabled);
      const unsigned int frontFaceMode = glstate::getFrontFace();
      if (batch.mIsFrontFaceInverted)
        glstate::setFrontFace(frontFaceMode == GL_CCW ? GL_CW : GL_CCW);
      if (program->reverseNormalsLocation() >= 0 && batch.mAreNormalsReversed != areNormalsReversed) {
        glUniform1i(program->reverseNormalsLocation(), batch.mAreNormalsReversed);
        areNormalsReversed = batch.mAreNormalsReversed;
      }

      if (batch.mIsPooled)
        drawPooled(run.mFirstCommand, run.mCommandCount);
      else {
        glVertexAttribI4ui(GlslLayout::gLocationInstance, cNoInstance, cNoInstance, 0, 0);
        if (config::isPointSizeEnabled() && batch.mPointSize > 0.0f)
          glUniform1f(program->uniformLocation(WR_GLSL_LAYOUT_UNIFORM_POINT_SIZE), batch.mPointSize);
        for (size_t i = run.mFirstItem; i < run.mFirstItem + run.mItemCount; ++i) {
          const Item *item = selection[i];
          if (program->readsMaterialBuffer() && item->mMaterial != boundMaterial) {  // the parameters are not in the state
            item->mMaterial->setEffectiveProgram(Material::MATERIAL_PROGRAM_DEFAULT);
            item->mMaterial->bind(true);
            boundMaterial = item->mMaterial;
            glUniform1i(program->reverseNormalsLocation(), batch.mAreNormalsReversed);
          }
          glUniformMatrix4fv(program->uniformLocation(WR_GLSL_LAYOUT_UNIFORM_MODEL_TRANSFORM), 1, false,
                             glm::value_ptr(mTransforms[item->mObject]));
          item->mRenderable->mesh()->render(batch.mDrawingMode);
        }
      }

      if (batch.mIsFrontFaceInverted)
        glstate::setFrontFace(frontFaceMode);
      if (batch.mHasPremultipliedAlpha)
        glstate::setBlendFunc(blendSrcFactor, blendDestFactor);
    }

    // for the Renderables drawn without this list
    glVertexAttribI4ui(GlslLayout::gLocationInstance, cNoInstance, cNoInstance, 0, 0);
  }

}  // namespace wren
