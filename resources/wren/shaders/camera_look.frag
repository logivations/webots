#version 330 core

precision highp float;

in vec2 texUv;

out vec4 fragColor;

uniform sampler2D inputTextures[1];

uniform vec2 tone;       // x: gamma, y: gain
uniform vec2 optics;     // x: standard deviation of the blur in pixels, y: darkening of the corners (0: none, 1: black)
uniform vec2 grain;      // x: standard deviation of the noise, y: time
uniform float cameraId;  // the cameras of a scene have different noise

uint hash(uint x) {
  uint state = x * 747796405u + 2891336453u;
  uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
  return (word >> 22u) ^ word;
}

// Uniform in [-1, 1], independent for each pixel
float whiteNoise(ivec2 pixel, uint seed) {
  return float(hash(uint(pixel.x + 16) + hash(uint(pixel.y + 16) + seed))) / 2147483647.5 - 1.0;
}

void main() {
  ivec2 size = textureSize(inputTextures[0], 0);
  ivec2 pixel = ivec2(gl_FragCoord.xy);

  vec3 color = vec3(0.0);
  float total = 0.0;
  int radius = int(min(ceil(2.5 * optics.x), 6.0));
  for (int y = -radius; y <= radius; ++y) {
    for (int x = -radius; x <= radius; ++x) {
      float weight = radius == 0 ? 1.0 : exp(-float(x * x + y * y) / (2.0 * optics.x * optics.x));
      vec3 texel = texelFetch(inputTextures[0], clamp(pixel + ivec2(x, y), ivec2(0), size - 1), 0).rgb;
      color += weight * pow(max(texel, vec3(0.0)), vec3(tone.x));
      total += weight;
    }
  }
  color *= tone.y / total;

  vec2 fromCenter = 2.0 * texUv - 1.0;
  color *= 1.0 - 0.5 * optics.y * dot(fromCenter, fromCenter);

  // Demosaicing and denoising spread the noise of the sensor over adjacent pixels and colors: a gray grain
  if (grain.x > 0.0) {
    uint seed = hash(floatBitsToUint(grain.y) + hash(uint(cameraId)));
    float noise = 0.0;
    for (int y = -1; y <= 1; ++y) {
      for (int x = -1; x <= 1; ++x)
        noise += exp(-float(x * x + y * y)) * whiteNoise(pixel + ivec2(x, y), seed);
    }
    // sum of the squares of the weights: 1.614, variance of the uniform noise: 1/3
    color += grain.x * noise * sqrt(3.0 / 1.614);
  }

  fragColor = vec4(clamp(color, 0.0, 1.0), 1.0);
}
