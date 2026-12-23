export let GtaoLevel = 4; // [0 - 4], 0 disable it
export let disableAntiAliasing = false;
export let disableShadows = false;
export const textureQuality = 2; // [0 - 2]
export const textureFiltering = 5; // [0 - 5]

function changeShadows() {
  disableShadows = !disableShadows;
  _wr_config_enable_shadows(!disableShadows);
}

function changeGtaoLevel(level) {
  GtaoLevel = level;
}

// Leaves out the next effect, returns false if there is none left
function reduceQuality() {
  if (GtaoLevel > 0)
    GtaoLevel = 0;
  else if (!disableAntiAliasing)
    disableAntiAliasing = true;
  else if (!disableShadows)
    changeShadows();
  else
    return false;
  return true;
}

export {changeShadows, changeGtaoLevel, reduceQuality};
