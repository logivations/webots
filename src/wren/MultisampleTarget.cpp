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

#include "MultisampleTarget.hpp"

#include "FrameBuffer.hpp"
#include "GlState.hpp"
#include "TextureRtt.hpp"

#ifdef __EMSCRIPTEN__
#include <GL/gl.h>
#include <GLES3/gl3.h>
#else
#include <glad/glad.h>
#endif

#include <algorithm>
#include <cstring>
#include <vector>

namespace wren {

  static std::vector<MultisampleTarget *> cTargets;

  MultisampleTarget *MultisampleTarget::get(const FrameBuffer *frameBuffer, int sampleCount) {
    const std::vector<TextureRtt *> &textures = frameBuffer->outputTextures();
    const TextureRtt *depthTexture = frameBuffer->depthTexture();
    if (textures.empty() || !depthTexture)
      return NULL;
    const int formats[3] = {static_cast<int>(textures[0]->glFormatParams().mInternalFormat),
                            textures.size() > 1 ? static_cast<int>(textures[1]->glFormatParams().mInternalFormat) : 0,
                            static_cast<int>(depthTexture->glFormatParams().mInternalFormat)};
    for (MultisampleTarget *target : cTargets) {
      if (target->mWidth == frameBuffer->width() && target->mHeight == frameBuffer->height() &&
          target->mSampleCount == sampleCount && memcmp(target->mFormats, formats, sizeof(formats)) == 0)
        return target->mIsComplete ? target : NULL;
    }
    MultisampleTarget *target = new MultisampleTarget(frameBuffer->width(), frameBuffer->height(), formats, sampleCount);
    cTargets.push_back(target);
    return target->mIsComplete ? target : NULL;
  }

  void MultisampleTarget::cleanup() {
    for (MultisampleTarget *target : cTargets)
      delete target;
    cTargets.clear();
  }

  MultisampleTarget::MultisampleTarget(int width, int height, const int *formats, int sampleCount) :
    mWidth(width),
    mHeight(height),
    mFormats{formats[0], formats[1], formats[2]},
    mSampleCount(sampleCount),
    mGlNameFrameBuffer(0),
    mGlNameRenderBuffers{0, 0, 0} {
    glGenFramebuffers(1, &mGlNameFrameBuffer);
    glstate::bindFrameBuffer(mGlNameFrameBuffer);
    glGenRenderbuffers(3, mGlNameRenderBuffers);
    const int depthAttachment = mFormats[2] == GL_DEPTH24_STENCIL8 ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT;
    const int attachments[3] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, depthAttachment};
    for (int i = 0; i < 3; ++i) {
      if (!mFormats[i])
        continue;
      glstate::bindRenderBuffer(mGlNameRenderBuffers[i]);
      glRenderbufferStorageMultisample(GL_RENDERBUFFER, mSampleCount, mFormats[i], mWidth, mHeight);
      glFramebufferRenderbuffer(GL_FRAMEBUFFER, attachments[i], GL_RENDERBUFFER, mGlNameRenderBuffers[i]);
    }
    mIsComplete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    while (glGetError() != GL_NO_ERROR) {  // out of memory or unsupported format: rendered without multisampling
      mIsComplete = false;
    }
  }

  MultisampleTarget::~MultisampleTarget() {
    if (!glstate::isContextActive())
      return;
    glstate::releaseFrameBuffer(mGlNameFrameBuffer);
    glDeleteFramebuffers(1, &mGlNameFrameBuffer);
    glDeleteRenderbuffers(3, mGlNameRenderBuffers);
  }

  void MultisampleTarget::bind() const {
    glstate::bindFrameBuffer(mGlNameFrameBuffer);
    static const unsigned int drawBuffers[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    glDrawBuffers(mFormats[1] ? 2 : 1, drawBuffers);
  }

  void MultisampleTarget::resolve(const FrameBuffer *frameBuffer, bool includeNormals) const {
    frameBuffer->bind();
    glstate::bindReadFrameBuffer(mGlNameFrameBuffer);
    for (int i = 0; i < (includeNormals && mFormats[1] ? 2 : 1); ++i) {
      const unsigned int attachment = GL_COLOR_ATTACHMENT0 + i;
      glReadBuffer(attachment);
      const unsigned int drawBuffers[2] = {static_cast<unsigned int>(i == 0 ? attachment : GL_NONE), attachment};
      glDrawBuffers(i + 1, drawBuffers);
      const int depthBits = i == 0 ? GL_DEPTH_BUFFER_BIT : 0;
      glBlitFramebuffer(0, 0, mWidth, mHeight, 0, 0, mWidth, mHeight, GL_COLOR_BUFFER_BIT | depthBits, GL_NEAREST);
    }
    frameBuffer->bind();
  }

}  // namespace wren
