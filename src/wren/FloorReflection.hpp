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

#ifndef FLOOR_REFLECTION_HPP
#define FLOOR_REFLECTION_HPP

namespace wren {

  // Picture of the scene mirrored at the floor (z = 0), which the PBR shader blurs according to the roughness of the floor.
  // The second output holds the height of the objects above the floor. One picture is shared by all the viewports of a size.
  class FloorReflection {
  public:
    static const int cColorTextureUnit = 42;
    static const int cHeightTextureUnit = 43;

    // The picture for a viewport has half of its resolution. Returns NULL if it cannot be created.
    static FloorReflection *get(int viewportWidth, int viewportHeight);
    static void cleanup();

    int height() const { return mHeight; }

    void bind() const;            // to draw the mirrored scene
    void finish() const;          // computes the mipmaps
    void bindTextures() const;    // to draw the scene

  private:
    FloorReflection(int width, int height);
    ~FloorReflection();

    int mWidth;
    int mHeight;
    unsigned int mGlNameFrameBuffer;
    unsigned int mGlNameTextures[2];
    unsigned int mGlNameDepthBuffer;
    bool mIsComplete;
  };

}  // namespace wren

#endif  // FLOOR_REFLECTION_HPP
