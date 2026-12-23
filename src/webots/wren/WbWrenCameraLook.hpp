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

#ifndef WB_WREN_CAMERA_LOOK_HPP
#define WB_WREN_CAMERA_LOOK_HPP

#include "WbWrenAbstractPostProcessingEffect.hpp"

// What the optics, the sensor and the image processing of a real camera do to the image
struct WbCameraLook {
  float mGamma = 1.0f;
  float mGain = 1.0f;
  float mBlur = 0.0f;        // standard deviation in pixels
  float mVignetting = 0.0f;  // darkening of the corners
  float mGrain = 0.0f;       // standard deviation of the noise

  bool isNeutral() const {
    return mGamma == 1.0f && mGain == 1.0f && mBlur == 0.0f && mVignetting == 0.0f && mGrain == 0.0f;
  }
};

class WbWrenCameraLook : public WbWrenAbstractPostProcessingEffect {
public:
  WbWrenCameraLook();

  void setup(WrViewport *viewport) override;
  void setLook(const WbCameraLook &look, float time);

private:
  void applyParametersToWren() override;

  // WREN keeps pointers to these values of the shader
  float mTone[2];
  float mOptics[2];
  float mGrain[2];
  float mCameraId;
};

#endif  // WB_WREN_CAMERA_LOOK_HPP
