// Copyright 1996-2024 Cyberbotics Ltd.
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

#ifndef SHADOW_MAP_HPP
#define SHADOW_MAP_HPP

#include "GlslLayout.hpp"
#include "Primitive.hpp"

#include <unordered_map>
#include <vector>

namespace wren {

  class DirectionalLight;
  class Mesh;
  class Renderable;

  // Shadow map of one directional light, used instead of the shadow volumes when that light is the only one casting shadows:
  // the scene is then lit in a single pass, whatever the number of lights.
  //
  // - The map is fixed in the space of the light and covers all the shadow casters, not the view frustum of one camera. It is
  //   therefore the same for every viewport and is drawn once per simulation step, however many cameras there are.
  // - It has two layers: one for the casters at rest, kept until one of them moves, and one for the moving casters.
  // - The shaders filter it with a kernel growing with the distance to the caster (percentage-closer soft shadows).
  class ShadowMap {
  public:
    // texture units above the ones used by the materials
#ifdef __EMSCRIPTEN__
    static const int cCompareTextureUnit = 30;
    static const int cDepthTextureUnit = 31;
#else
    static const int cCompareTextureUnit = 46;
    static const int cDepthTextureUnit = 47;
#endif

    ShadowMap();
    ~ShadowMap();

    static bool isEnabled();

    // Redraws the layers whose casters changed. Returns false if the map can't be used.
    // Binds its own framebuffer and viewport: the caller has to restore them.
    bool update(const DirectionalLight *light, const std::vector<Renderable *> &casters);

    // Sets the uniforms for the current viewport, lightIndex is the position of the light in the Lights uniform buffer
    void enable(int lightIndex, const glm::mat4 &view);
    void disable();

  private:
    struct Caster {
      glm::mat4 mMatrix;
      const Mesh *mMesh;
      unsigned long mLastSeen;
      unsigned long mLastMoved;
      bool mIsMoving;
    };

    bool prepareProgram();
    bool prepareTexture(int width, int height);
    bool fitToCasters(const glm::vec3 &direction, const std::vector<Renderable *> &casters);
    void renderLayer(int layer, const std::vector<Renderable *> &casters, bool moving);
    void cleanup();

    std::unordered_map<const Renderable *, Caster> mCasters;
    unsigned long mUpdateCounter;
    unsigned long mChangeCount;  // Node::shadowCasterChangeCount() of the last comparison
    unsigned long mNextRestCheck;
    bool mHasDynamicMesh;

    glm::vec3 mDirection;
    glm::mat3 mWorldToLight;    // rows: right, up, direction of the light
    glm::vec3 mMin;             // covered volume, in light space
    glm::vec3 mMax;
    glm::mat4 mWorldToClip;
    glm::mat4 mWorldToTexture;
    bool mHasMovingCasters;
    bool mIsMovingLayerEmpty;

    bool mIsUniformBufferEnabled;
    GlslLayout::ShadowMap mUniforms;

    unsigned int mGlNameProgram;
    int mLocationTransform;
    unsigned int mGlNameTexture;
    unsigned int mGlNameFrameBuffers[2];
    unsigned int mGlNameSamplers[2];
    int mWidth;
    int mHeight;
    bool mHasFailed;
  };

}  // namespace wren

#endif  // SHADOW_MAP_HPP
