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

#include "FloorReflection.hpp"

#include "GlState.hpp"

#include <glad/glad.h>

#include <algorithm>
#include <vector>

namespace wren {

  static std::vector<FloorReflection *> cReflections;

  FloorReflection *FloorReflection::get(int viewportWidth, int viewportHeight) {
    const int width = std::max(viewportWidth / 2, 1), height = std::max(viewportHeight / 2, 1);
    for (FloorReflection *reflection : cReflections) {
      if (reflection->mWidth == width && reflection->mHeight == height)
        return reflection->mIsComplete ? reflection : NULL;
    }
    cReflections.push_back(new FloorReflection(width, height));
    return cReflections.back()->mIsComplete ? cReflections.back() : NULL;
  }

  void FloorReflection::cleanup() {
    for (FloorReflection *reflection : cReflections)
      delete reflection;
    cReflections.clear();
  }

  FloorReflection::FloorReflection(int width, int height) : mWidth(width), mHeight(height) {
    glGenTextures(2, mGlNameTextures);
    glGenFramebuffers(1, &mGlNameFrameBuffer);
    glstate::bindFrameBuffer(mGlNameFrameBuffer);
    for (int i = 0; i < 2; ++i) {
      glstate::activateTextureUnit(cColorTextureUnit + i);
      glBindTexture(GL_TEXTURE_2D, mGlNameTextures[i]);
      glTexImage2D(GL_TEXTURE_2D, 0, i == 0 ? GL_RGBA16F : GL_R16F, width, height, 0, i == 0 ? GL_RGBA : GL_RED, GL_FLOAT, NULL);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, GL_TEXTURE_2D, mGlNameTextures[i], 0);
    }
    glGenRenderbuffers(1, &mGlNameDepthBuffer);
    glstate::bindRenderBuffer(mGlNameDepthBuffer);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, width, height);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, mGlNameDepthBuffer);
    mIsComplete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  }

  FloorReflection::~FloorReflection() {
    if (!glstate::isContextActive())
      return;
    glstate::releaseFrameBuffer(mGlNameFrameBuffer);
    glDeleteFramebuffers(1, &mGlNameFrameBuffer);
    glDeleteRenderbuffers(1, &mGlNameDepthBuffer);
    glDeleteTextures(2, mGlNameTextures);
  }

  void FloorReflection::bind() const {
    glstate::bindFrameBuffer(mGlNameFrameBuffer);
    static const unsigned int drawBuffers[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    glDrawBuffers(2, drawBuffers);
    glViewport(0, 0, mWidth, mHeight);
    glstate::setColorMask(true, true, true, true);
    glstate::setDepthMask(true);
    static const float zeros[4] = {0.0f, 0.0f, 0.0f, 0.0f};  // nothing there: alpha 0
    static const float farDepth = 1.0f;
    glClearBufferfv(GL_COLOR, 0, zeros);
    glClearBufferfv(GL_COLOR, 1, zeros);
    glClearBufferfv(GL_DEPTH, 0, &farDepth);
  }

  void FloorReflection::finish() const {
    bindTextures();
    for (int i = 0; i < 2; ++i) {
      glstate::activateTextureUnit(cColorTextureUnit + i);
      glGenerateMipmap(GL_TEXTURE_2D);
    }
  }

  void FloorReflection::bindTextures() const {
    for (int i = 0; i < 2; ++i) {
      glstate::activateTextureUnit(cColorTextureUnit + i);
      glBindTexture(GL_TEXTURE_2D, mGlNameTextures[i]);
    }
  }

}  // namespace wren
