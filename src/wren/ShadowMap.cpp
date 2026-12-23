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

#include "ShadowMap.hpp"

#include "Debug.hpp"
#include "DirectionalLight.hpp"
#include "GlState.hpp"
#include "Mesh.hpp"
#include "Renderable.hpp"
#include "Transform.hpp"
#include "UniformBuffer.hpp"

#ifdef __EMSCRIPTEN__
#include <GL/gl.h>
#include <GLES3/gl3.h>
#else
#include <glad/glad.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>

namespace wren {

  static const float cTexelSize = 0.02f;                // m, coarser if the covered area needs it
#ifdef __EMSCRIPTEN__
  static const int cMaxTextureSize = 4096;  // texels, for the graphics card of a notebook
#else
  static const int cMaxTextureSize = 8192;  // texels
#endif
  static const double cMaxTexelCount = 32.0 * 1048576;  // per layer
  static const float cGridSize = 4.0f;                  // m, the covered area grows and shrinks in these steps
  static const unsigned long cRestUpdateCount = 2000;   // a caster is at rest after this many updates without moving

  static float environmentValue(const char *name, float defaultValue) {
    const char *value = getenv(name);
    return value && value[0] ? static_cast<float>(atof(value)) : defaultValue;
  }

  bool ShadowMap::isEnabled() {
    static const bool enabled = environmentValue("WEBOTS_SHADOW_MAP", 1.0f) != 0.0f;
    return enabled;
  }

  ShadowMap::ShadowMap() :
    mUpdateCounter(0),
    mChangeCount(0),
    mNextRestCheck(0),
    mHasDynamicMesh(false),
    mDirection(gVec3Zeros),
    mWorldToLight(1.0f),
    mMin(gVec3Zeros),
    mMax(gVec3Zeros),
    mWorldToClip(gMat4Identity),
    mWorldToTexture(gMat4Identity),
    mHasMovingCasters(false),
    mIsMovingLayerEmpty(false),
    mIsUniformBufferEnabled(true),  // forces the first call to disable() to write the buffer
    mUniforms(),
    mGlNameProgram(0),
    mLocationTransform(-1),
    mGlNameTexture(0),
    mGlNameFrameBuffers{0, 0},
    mGlNameSamplers{0, 0},
    mWidth(0),
    mHeight(0),
    mHasFailed(false) {
  }

  ShadowMap::~ShadowMap() {
    if (glstate::isContextActive())
      cleanup();
  }

  void ShadowMap::cleanup() {
    if (mGlNameTexture) {
      for (unsigned int frameBuffer : mGlNameFrameBuffers)
        glstate::releaseFrameBuffer(frameBuffer);
      glDeleteFramebuffers(2, mGlNameFrameBuffers);
      glDeleteTextures(1, &mGlNameTexture);
      mGlNameTexture = 0;
    }
    if (mGlNameSamplers[0]) {
      glDeleteSamplers(2, mGlNameSamplers);
      mGlNameSamplers[0] = mGlNameSamplers[1] = 0;
    }
    if (mGlNameProgram) {
      glstate::releaseProgram(mGlNameProgram);
      glDeleteProgram(mGlNameProgram);
      mGlNameProgram = 0;
    }
  }

  bool ShadowMap::prepareProgram() {
    if (mGlNameProgram)
      return true;

    // a depth-only program without fragment outputs
#ifdef __EMSCRIPTEN__
#define GLSL_VERSION "#version 300 es\n"
#else
#define GLSL_VERSION "#version 330 core\n"
#endif
    static const char *vertexSource = GLSL_VERSION
                                      "layout(location = 0) in vec3 vCoord;\n"
                                      "uniform mat4 transform;\n"
                                      "void main() { gl_Position = transform * vec4(vCoord, 1.0); }\n";
    static const char *fragmentSource = GLSL_VERSION
                                        "void main() {}\n";
    const unsigned int vertexShader = glCreateShader(GL_VERTEX_SHADER);
    glShaderSource(vertexShader, 1, &vertexSource, NULL);
    glCompileShader(vertexShader);
    const unsigned int fragmentShader = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(fragmentShader, 1, &fragmentSource, NULL);
    glCompileShader(fragmentShader);

    mGlNameProgram = glCreateProgram();
    glAttachShader(mGlNameProgram, vertexShader);
    glAttachShader(mGlNameProgram, fragmentShader);
    glLinkProgram(mGlNameProgram);
    glDeleteShader(vertexShader);
    glDeleteShader(fragmentShader);

    int success = GL_FALSE;
    glGetProgramiv(mGlNameProgram, GL_LINK_STATUS, &success);
    if (success == GL_FALSE) {
      glDeleteProgram(mGlNameProgram);
      mGlNameProgram = 0;
      return false;
    }
    mLocationTransform = glGetUniformLocation(mGlNameProgram, "transform");
    return true;
  }

  bool ShadowMap::prepareTexture(int width, int height) {
    if (mGlNameTexture && width == mWidth && height == mHeight)
      return true;

    if (!mGlNameSamplers[0]) {
      glGenSamplers(2, mGlNameSamplers);
      for (int i = 0; i < 2; ++i) {
        const bool compare = i == 0;
        glSamplerParameteri(mGlNameSamplers[i], GL_TEXTURE_MIN_FILTER, compare ? GL_LINEAR : GL_NEAREST);
        glSamplerParameteri(mGlNameSamplers[i], GL_TEXTURE_MAG_FILTER, compare ? GL_LINEAR : GL_NEAREST);
        glSamplerParameteri(mGlNameSamplers[i], GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glSamplerParameteri(mGlNameSamplers[i], GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glSamplerParameteri(mGlNameSamplers[i], GL_TEXTURE_COMPARE_MODE, compare ? GL_COMPARE_REF_TO_TEXTURE : GL_NONE);
        glSamplerParameteri(mGlNameSamplers[i], GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
      }
    }

    if (mGlNameTexture) {
      for (unsigned int frameBuffer : mGlNameFrameBuffers)
        glstate::releaseFrameBuffer(frameBuffer);
      glDeleteFramebuffers(2, mGlNameFrameBuffers);
      glDeleteTextures(1, &mGlNameTexture);
    }

    // The same texture is read through two samplers, one comparing the depths and one returning them.
    // These units are not used by the materials, so they stay bound.
    glGenTextures(1, &mGlNameTexture);
    for (int i = 0; i < 2; ++i) {
      const int unit = i == 0 ? cCompareTextureUnit : cDepthTextureUnit;
      glstate::activateTextureUnit(unit);
      glBindTexture(GL_TEXTURE_2D_ARRAY, mGlNameTexture);
      glBindSampler(unit, mGlNameSamplers[i]);
    }
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_DEPTH_COMPONENT24, width, height, 2, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, 0);

    bool isComplete = true;
    glGenFramebuffers(2, mGlNameFrameBuffers);
    for (int i = 0; i < 2; ++i) {
      glstate::bindFrameBuffer(mGlNameFrameBuffers[i]);
      glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, mGlNameTexture, 0, i);
      const unsigned int drawBuffer = GL_NONE;
      glDrawBuffers(1, &drawBuffer);
      glReadBuffer(GL_NONE);
      isComplete = isComplete && glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    }
    mWidth = width;
    mHeight = height;
    return isComplete;
  }

  // Returns true if the covered volume changed
  bool ShadowMap::fitToCasters(const glm::vec3 &direction, const std::vector<Renderable *> &casters) {
    const bool isDirectionChanged = direction != mDirection;
    if (isDirectionChanged) {
      mDirection = direction;
      const glm::vec3 reference = std::abs(direction.x) < 0.9f ? gVec3UnitX : gVec3UnitY;
      const glm::vec3 up = glm::normalize(glm::cross(direction, reference));
      const glm::vec3 right = glm::cross(up, direction);
      mWorldToLight = glm::transpose(glm::mat3(right, up, direction));
    }

    const glm::mat3 absolute(glm::abs(mWorldToLight[0]), glm::abs(mWorldToLight[1]), glm::abs(mWorldToLight[2]));
    glm::vec3 minimum(std::numeric_limits<float>::max());
    glm::vec3 maximum(-std::numeric_limits<float>::max());
    for (Renderable *caster : casters) {
      const primitive::Aabb &aabb = caster->aabb();
      const glm::vec3 center = mWorldToLight * (0.5f * (aabb.mBounds[0] + aabb.mBounds[1]));
      const glm::vec3 halfSize = absolute * (0.5f * (aabb.mBounds[1] - aabb.mBounds[0]));
      minimum = glm::min(minimum, center - halfSize);
      maximum = glm::max(maximum, center + halfSize);
    }

    // The volume moves in steps: a map following the casters continuously would be redrawn all the time and its texels
    // would crawl over the scene. A free border lets the filter end outside of the casters.
    const glm::vec3 snappedMin = glm::floor((minimum - 0.5f) / cGridSize) * cGridSize;
    const glm::vec3 snappedMax = glm::ceil((maximum + 0.5f) / cGridSize) * cGridSize;
    const bool isCovered = glm::all(glm::lessThanEqual(mMin, minimum)) && glm::all(glm::greaterThanEqual(mMax, maximum));
    const glm::vec3 oldSize = mMax - mMin;
    const glm::vec3 newSize = snappedMax - snappedMin;
    const bool isTooLarge = oldSize.x * oldSize.y > 2.0f * newSize.x * newSize.y || oldSize.z > 4.0f * newSize.z;
    if (!isDirectionChanged && mGlNameTexture && isCovered && !isTooLarge)
      return false;

    mMin = snappedMin;
    mMax = snappedMax;

    // light space to clip space for drawing, to [0, 1] for reading
    const glm::vec3 size = mMax - mMin;
    glm::mat4 lightToTexture(1.0f);
    for (int i = 0; i < 3; ++i) {
      lightToTexture[i][i] = 1.0f / size[i];
      lightToTexture[3][i] = -mMin[i] / size[i];
    }
    mWorldToTexture = lightToTexture * glm::mat4(mWorldToLight);
    glm::mat4 textureToClip(2.0f);
    textureToClip[3] = glm::vec4(-1.0f, -1.0f, -1.0f, 1.0f);
#ifndef __EMSCRIPTEN__
    if (GLAD_GL_ARB_clip_control) {  // the clip space depth is [0, 1] then, see glstate::init
      textureToClip[2][2] = 1.0f;
      textureToClip[3][2] = 0.0f;
    }
#endif
    mWorldToClip = textureToClip * mWorldToTexture;
    return true;
  }

  void ShadowMap::renderLayer(int layer, const std::vector<Renderable *> &casters, bool moving) {
    glstate::bindFrameBuffer(mGlNameFrameBuffers[layer]);
    glViewport(0, 0, mWidth, mHeight);
    glstate::setDepthMask(true);
    glClear(GL_DEPTH_BUFFER_BIT);
    if (moving)
      mIsMovingLayerEmpty = !mHasMovingCasters;
    if (moving && !mHasMovingCasters)
      return;

    glstate::setDepthTest(true);
    glstate::setDepthFunc(GL_LESS);
    glstate::setDepthClamp(false);
    glstate::setStencilTest(false);
    glstate::setBlend(false);
    glstate::setCullFace(false);  // sheets and meshes with holes cast shadows as well
    glstate::setPolygonMode(GL_FILL);
    glstate::setPolygonOffset(true, 1.5f, 2.0f);
    glstate::bindProgram(mGlNameProgram);

    for (Renderable *caster : casters) {
      if (mCasters.at(caster).mIsMoving != moving)
        continue;
      const glm::mat4 transform = mWorldToClip * caster->parentMatrix();
      glUniformMatrix4fv(mLocationTransform, 1, false, glm::value_ptr(transform));
      caster->mesh()->render(caster->drawingMode());
    }

    glstate::setCullFace(true);
    glstate::setPolygonOffset(false, 0.0f, 0.0f);
  }

  bool ShadowMap::update(const DirectionalLight *light, const std::vector<Renderable *> &casters) {
    if (mHasFailed || casters.empty() || glm::length(light->direction()) == 0.0f)
      return false;

    // Nothing moved since the last viewport: the usual case from the second camera of a simulation step on
    ++mUpdateCounter;
    if (mChangeCount == Node::shadowCasterChangeCount() && mCasters.size() == casters.size() && !mHasDynamicMesh &&
        mUpdateCounter < mNextRestCheck && glm::normalize(light->direction()) == mDirection)
      return true;
    mChangeCount = Node::shadowCasterChangeCount();
    mNextRestCheck = mUpdateCounter + cRestUpdateCount;
    mHasDynamicMesh = false;

    // Compare the casters with the ones in the map
    bool isRestLayerDirty = false;
    bool isMovingLayerDirty = false;
    mHasMovingCasters = false;
    for (const Renderable *renderable : casters) {
      const glm::mat4 &matrix = renderable->parentMatrix();
      auto result = mCasters.emplace(renderable, Caster());
      Caster &caster = result.first->second;
      const bool isNew = result.second || caster.mMesh != renderable->mesh();
      if (isNew) {
        caster.mIsMoving = renderable->mesh()->isDynamic();
        caster.mMesh = renderable->mesh();
        caster.mLastMoved = mUpdateCounter;
        // the map may contain the previous mesh in either layer
        isRestLayerDirty = true;
        isMovingLayerDirty = true;
      } else if (renderable->mesh()->isDynamic())  // the vertices may have changed
        isMovingLayerDirty = true;
      else if (memcmp(&caster.mMatrix, &matrix, sizeof(glm::mat4)) != 0) {
        isRestLayerDirty = isRestLayerDirty || !caster.mIsMoving;
        isMovingLayerDirty = true;
        caster.mIsMoving = true;
        caster.mLastMoved = mUpdateCounter;
      } else if (caster.mIsMoving && mUpdateCounter - caster.mLastMoved > cRestUpdateCount) {
        isRestLayerDirty = true;
        isMovingLayerDirty = true;
        caster.mIsMoving = false;
      }
      caster.mMatrix = matrix;
      mHasDynamicMesh = mHasDynamicMesh || renderable->mesh()->isDynamic();
      caster.mLastSeen = mUpdateCounter;
      mHasMovingCasters = mHasMovingCasters || caster.mIsMoving;
    }

    if (mCasters.size() != casters.size()) {  // some are gone or hidden
      for (auto it = mCasters.begin(); it != mCasters.end();) {
        if (it->second.mLastSeen == mUpdateCounter) {
          ++it;
          continue;
        }
        if (it->second.mIsMoving)
          isMovingLayerDirty = true;
        else
          isRestLayerDirty = true;
        it = mCasters.erase(it);
      }
    }

    const glm::vec3 direction = glm::normalize(light->direction());
    if (!isRestLayerDirty && !isMovingLayerDirty && direction == mDirection)
      return true;

    if (fitToCasters(direction, casters)) {
      int maxTextureSize = 0;
      glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTextureSize);
      maxTextureSize = std::min(maxTextureSize, cMaxTextureSize);
      const glm::vec3 size = mMax - mMin;
      float texelSize = std::max(environmentValue("WEBOTS_SHADOW_TEXEL_SIZE", cTexelSize), 0.001f);
      texelSize = std::max(texelSize, std::max(size.x, size.y) / maxTextureSize);
      texelSize = std::max(texelSize, static_cast<float>(std::sqrt(static_cast<double>(size.x) * size.y / cMaxTexelCount)));
      const int width = std::min(maxTextureSize, static_cast<int>(std::ceil(size.x / texelSize)));
      const int height = std::min(maxTextureSize, static_cast<int>(std::ceil(size.y / texelSize)));
      if (!prepareProgram() || !prepareTexture(width, height)) {
        std::cerr << "The shadow map could not be created, using shadow volumes instead." << std::endl;
        mHasFailed = true;
        cleanup();
        return false;
      }
      isRestLayerDirty = true;
      isMovingLayerDirty = true;
      DEBUG("Shadow map: " << width << " x " << height << ", " << size.x << " m x " << size.y << " m");
    }

    if (isRestLayerDirty)
      renderLayer(0, casters, false);
    if (isMovingLayerDirty && (mHasMovingCasters || !mIsMovingLayerEmpty))
      renderLayer(1, casters, true);
    return true;
  }

  void ShadowMap::enable(int lightIndex, const glm::mat4 &view) {
    // apparent size of the light: width of the soft edge per distance to the caster
    static const float softness = environmentValue("WEBOTS_SHADOW_SOFTNESS", 0.25f);
    static const float maxRadius = environmentValue("WEBOTS_SHADOW_MAX_RADIUS", 0.4f);

    const glm::vec3 size = mMax - mMin;
    const glm::mat3 lightToView = glm::mat3(view) * glm::transpose(mWorldToLight);
    mUniforms.mViewToTexture = mWorldToTexture * glm::inverse(view);
    mUniforms.mRight = glm::vec4(lightToView[0], 1.0f / size.x);
    mUniforms.mUp = glm::vec4(lightToView[1], 1.0f / size.y);
    mUniforms.mDirection = glm::vec4(lightToView[2], 1.0f / size.z);
    mUniforms.mParameters = glm::vec4(softness, maxRadius, size.x / mWidth, 0.0f);
    mUniforms.mLightAndLayers = glm::ivec4(lightIndex, mHasMovingCasters ? 2 : 1, 0, 0);
    glstate::uniformBuffer(WR_GLSL_LAYOUT_UNIFORM_BUFFER_SHADOW_MAP)->writeValue(&mUniforms);
    mIsUniformBufferEnabled = true;
  }

  void ShadowMap::disable() {
    if (!mIsUniformBufferEnabled)
      return;
    mUniforms.mLightAndLayers = glm::ivec4(-1, 0, 0, 0);
    glstate::uniformBuffer(WR_GLSL_LAYOUT_UNIFORM_BUFFER_SHADOW_MAP)->writeValue(&mUniforms);
    mIsUniformBufferEnabled = false;
  }

}  // namespace wren
