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

#include "WbWrenCameraLook.hpp"

#include "WbWrenOpenGlContext.hpp"
#include "WbWrenPostProcessingEffects.hpp"
#include "WbWrenRenderingContext.hpp"

#include <wren/post_processing_effect.h>
#include <wren/texture.h>
#include <wren/viewport.h>

static int gCameraCount = 0;

WbWrenCameraLook::WbWrenCameraLook() :
  WbWrenAbstractPostProcessingEffect(),
  mTone{1.0f, 1.0f},
  mOptics{0.0f, 0.0f},
  mGrain{0.0f, 0.0f},
  mCameraId(++gCameraCount) {
}

void WbWrenCameraLook::setup(WrViewport *viewport) {
  if (mWrenPostProcessingEffect) {
    // In case we want to update the viewport, the old postProcessingEffect has to be removed first
    if (mWrenViewport == viewport)
      wr_viewport_remove_post_processing_effect(mWrenViewport, mWrenPostProcessingEffect);

    wr_post_processing_effect_delete(mWrenPostProcessingEffect);
  }

  mWrenViewport = viewport;

  const float width = wr_viewport_get_width(mWrenViewport);
  const float height = wr_viewport_get_height(mWrenViewport);

  mWrenPostProcessingEffect = WbWrenPostProcessingEffects::cameraLook(width, height, WR_TEXTURE_INTERNAL_FORMAT_RGB16F);

  applyParametersToWren();

  WbWrenOpenGlContext::makeWrenCurrent();

  wr_viewport_add_post_processing_effect(mWrenViewport, mWrenPostProcessingEffect);
  wr_post_processing_effect_setup(mWrenPostProcessingEffect);

  WbWrenOpenGlContext::doneWren();
  mHasBeenSetup = true;
}

void WbWrenCameraLook::setLook(const WbCameraLook &look, float time) {
  mTone[0] = look.mGamma;
  mTone[1] = look.mGain;
  mOptics[0] = look.mBlur;
  mOptics[1] = look.mVignetting;
  mGrain[0] = look.mGrain;
  mGrain[1] = time;

  applyParametersToWren();
}

void WbWrenCameraLook::applyParametersToWren() {
  if (!mWrenPostProcessingEffect)
    return;

  WrPostProcessingEffectPass *pass = wr_post_processing_effect_get_first_pass(mWrenPostProcessingEffect);
  wr_post_processing_effect_pass_set_program_parameter(pass, "tone", reinterpret_cast<const char *>(mTone));
  wr_post_processing_effect_pass_set_program_parameter(pass, "optics", reinterpret_cast<const char *>(mOptics));
  wr_post_processing_effect_pass_set_program_parameter(pass, "grain", reinterpret_cast<const char *>(mGrain));
  wr_post_processing_effect_pass_set_program_parameter(pass, "cameraId", reinterpret_cast<const char *>(&mCameraId));
}
