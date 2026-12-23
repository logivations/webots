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

#ifndef MULTISAMPLE_TARGET_HPP
#define MULTISAMPLE_TARGET_HPP

namespace wren {

  class FrameBuffer;

  // Multisampled buffers to draw the scene to, resolved to the frame buffer of the viewport afterwards.
  // Viewports of the same size and format share them, they are only in use while a viewport is rendered.
  class MultisampleTarget {
  public:
    // Returns NULL if the buffers cannot be created
    static MultisampleTarget *get(const FrameBuffer *frameBuffer, int sampleCount);
    static void cleanup();

    void bind() const;
    // The normals are only needed by the ambient occlusion effect
    void resolve(const FrameBuffer *frameBuffer, bool includeNormals) const;

  private:
    MultisampleTarget(int width, int height, const int *formats, int sampleCount);
    ~MultisampleTarget();

    int mWidth;
    int mHeight;
    int mFormats[3];  // colors, normals (or 0) and depth
    int mSampleCount;
    unsigned int mGlNameFrameBuffer;
    unsigned int mGlNameRenderBuffers[3];
    bool mIsComplete;
  };

}  // namespace wren

#endif  // MULTISAMPLE_TARGET_HPP
