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

#ifndef RENDER_LIST_HPP
#define RENDER_LIST_HPP

#include "Cache.hpp"
#include "Constants.hpp"

#include <wren/renderable.h>

#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace wren {

  class Camera;
  class Material;
  class Mesh;
  class Renderable;
  class TextureTransform;

  // The visible Renderables of the scene tree in flat arrays, kept from one rendering to the next.
  //
  // The tree is only traversed again after a change of its structure, of a visibility or of a material (Node::sceneChangeCount).
  // Objects that moved are updated one by one.
  //
  // The static meshes share one vertex and one index buffer, the transforms of the objects and the parameters of the PBR
  // materials are in buffers on the GPU. A viewport only writes the indices of the objects it sees and one command per
  // different mesh, and all the objects with the same shader program and textures are drawn by a single OpenGL call.
  // WebGL has neither buffer textures nor indirect commands: there, the data is in textures and each command is a call.
  class RenderList {
  public:
    // these texture units are not used by the materials, see also ShadowMap
#ifdef __EMSCRIPTEN__  // WebGL only guarantees 32 units
    static const int cMaterialTextureUnit = 28;
    static const int cTransformTextureUnit = 29;
#else
    static const int cMaterialTextureUnit = 44;
    static const int cTransformTextureUnit = 45;
#endif

    struct Item {
      Renderable *mRenderable;
      Material *mMaterial;  // the one to render with, the default or an optional material of the Renderable
      unsigned int mObject;
      unsigned int mBatch;
      const unsigned int *mMaterialIndex;  // in the material buffer
      bool mIsTranslucent;
    };
    typedef std::vector<const Item *> Selection;

    RenderList();
    ~RenderList();

    // Called by a Renderable of the list when its transform changes
    static void notifyMoved(int object) {
      if (object < static_cast<int>(cIsMoved.size()) && !cIsMoved[object]) {
        cIsMoved[object] = true;
        cMovedObjects.push_back(object);
      }
    }
    // The parameters of a material which are in the material buffer changed
    static void notifyMaterialChanged(const Material *material) { cChangedMaterials.insert(material); }
    static void notifyMaterialDeleted(const Material *material) { cChangedMaterials.erase(material); }
    static void notifyMeshDeleted(const cache::MeshData *mesh) { cPooledMeshes.erase(mesh); }

    // Filling the list: isOutdated -> clear -> add all -> finish
    bool isOutdated() const;
    void clear();
    void add(Renderable *renderable);
    void addCamera(Camera *camera) { mCameras.push_back(camera); }
    void finish();

    void updateCameras() const;
    void updateMovedObjects();
    void updateChangedMaterials();

    // Selects the material of the Renderables for the next calls, NULL for the default material
    void setMaterialName(const char *name);

    const std::vector<Renderable *> &renderables() const { return mRenderables; }
    bool isEmpty(int drawingOrder) const { return mCurrentMode->mItems[drawingOrder].empty(); }

    // Finds the objects seen by a camera
    void cull(const Camera *camera, int visibilityMask, bool useFrustum);
    // Lists the objects found by cull() sorted by render state, and optionally the translucent ones apart from the others
    void select(int drawingOrder, Selection &opaque, Selection *translucent) const;
    static void sortByDistance(Selection &selection, const glm::mat4 &view);
    // Draws in the given order. With a depth pre-pass each pixel is only shaded once.
    void render(const Selection &selection, bool useDepthPrePass = false);

  private:
    // Objects which are drawn with the same OpenGL state
    struct Batch {
      Material *mMaterial;  // one of the materials binding this state
      unsigned int mState;
      WrRenderableDrawingMode mDrawingMode;
      float mPointSize;
      bool mIsFaceCullingEnabled;
      bool mIsFrontFaceInverted;
      bool mAreNormalsReversed;  // only for shader programs which do not read it from the material index
      bool mHasPremultipliedAlpha;
      bool mIsPooled;  // drawn from the shared buffers
    };

    struct MaterialEntry {
      unsigned int mState;
      unsigned int mIndex;  // in the material buffer
      bool mIsIndexShared;  // with other materials of the same parameters
    };

    // Items and batches when rendering with one of the materials of the Renderables
    struct Mode {
      Mode() : mIsValid(false) {}
      bool mIsValid;
      std::vector<Item> mItems[WR_RENDERABLE_DRAWING_ORDER_COUNT];  // sorted by batch and mesh
      std::vector<Batch> mBatches;
      std::unordered_map<const Material *, MaterialEntry> mMaterials;
    };

    // Part of the shared buffers
    struct PooledMesh {
      unsigned int mIndexCount;
      unsigned int mFirstIndex;
      unsigned int mBaseVertex;
    };

    struct Instance {
      unsigned int mObject;
      unsigned int mMaterialIndex;  // the highest bit reverses the normals
    };

    struct DrawCommand {  // as defined by OpenGL
      unsigned int mIndexCount;
      unsigned int mInstanceCount;
      unsigned int mFirstIndex;
      unsigned int mBaseVertex;
      unsigned int mBaseInstance;
    };

    struct Run {
      size_t mFirstItem;
      size_t mItemCount;
      size_t mFirstCommand;
      size_t mCommandCount;
    };

    enum { BUFFER_COORDS, BUFFER_NORMALS, BUFFER_TEX_COORDS, BUFFER_UNWRAPPED_TEX_COORDS, BUFFER_INDICES, BUFFER_INSTANCES,
           BUFFER_COMMANDS, BUFFER_TRANSFORMS, BUFFER_MATERIALS, BUFFER_COUNT };

    void buildMode(const std::string &name, Mode &mode);
    unsigned int addMaterial(const Material *material);
    void writeMaterial(const Material *material, unsigned int index);
    void updateObject(int object);

    void prepareBuffers();
    void updateMeshPool();
    void uploadObjectData();
    void drawPooled(size_t firstCommand, size_t commandCount) const;
    bool prepareDepthProgram();
    bool renderDepth(const Selection &selection);

    static std::vector<char> cIsMoved;
    static std::vector<int> cMovedObjects;
    static std::unordered_set<const Material *> cChangedMaterials;
    static std::unordered_map<const cache::MeshData *, PooledMesh> cPooledMeshes;

    unsigned long mChangeCount;
    std::vector<Camera *> mCameras;

    // per object
    std::vector<Renderable *> mRenderables;
    std::vector<const PooledMesh *> mObjectMeshes;  // NULL if the mesh is not in the shared buffers
    std::vector<glm::mat4> mTransforms;
    std::vector<char> mAreNormalsReversed;
    std::vector<int> mVisibilityFlags;
    std::vector<char> mIsAlwaysInFrustum;
    std::vector<float> mCenters[3];  // of the axis aligned bounding boxes
    std::vector<float> mExtents[3];  // half sizes
    std::vector<float> mFrustumDistances;
    std::vector<char> mIsSelected;
    std::vector<int> mDynamicObjects;

    std::map<std::string, Mode> mModes;
    Mode *mCurrentMode;

    // material buffer: parameters of the materials of the programs which read them there
    std::vector<float> mMaterialData;
    std::map<std::pair<const void *, const TextureTransform *>, unsigned int> mMaterialIndices;

    // scratch data of render()
    std::vector<Instance> mInstances;
    std::vector<DrawCommand> mCommands;
    std::vector<Run> mRuns;

    bool mAreTransformsOutdated;  // on the GPU
    bool mAreMaterialsOutdated;
    unsigned int mGlNameDepthProgram;
    unsigned int mGlNameVertexArray;
    unsigned int mGlNameBuffers[BUFFER_COUNT];
    unsigned int mGlNameTextures[2];
    int mTextureRowCounts[2];  // only for WebGL
    size_t mVertexCount;  // in the shared buffers, and what they have room for
    size_t mVertexCapacity;
    size_t mIndexCount;
    size_t mIndexCapacity;
  };

}  // namespace wren

#endif  // RENDER_LIST_HPP
