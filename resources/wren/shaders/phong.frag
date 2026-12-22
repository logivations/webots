#version 330 core

precision highp float;

// These constants must be kept in sync with the values in Constants.hpp
const int maxDirectionalLights = 48;
const int maxPointLights = 48;
const int maxSpotLights = 48;

const int mainTextureIndex = 0;
const int penTextureIndex = 1;
const int backgroundTextureIndex = 2;

in vec3 fragmentPosition;
in vec3 normalTransformed;
in vec2 texUv;
in vec2 penTexUv;

layout(location = 0) out vec4 fragColor;
layout(location = 1) out vec4 fragNormal;

uniform sampler2D inputTextures[3];
uniform bool reverseNormals;

struct DirectionalLight {
  vec4 colorAndIntensity;
  vec4 direction;
};

struct PointLight {
  vec4 colorAndIntensity;
  vec4 position;
  vec4 attenuationAndRadius;
};

struct SpotLight {
  vec4 colorAndIntensity;
  vec4 position;
  vec4 direction;
  vec4 attenuationAndRadius;
  vec4 spotParams;  // x: innerCutOffAngle, y: outerCutOffAngle, z: inverse range, w: unused
};

// List of active lights and ambient intensity for this frame
layout(std140) uniform Lights {
  DirectionalLight directionalLights[maxDirectionalLights];
  PointLight pointLights[maxPointLights];
  SpotLight spotLights[maxSpotLights];
  vec4 ambientLight;
  ivec3 mLightCount;
}
lights;

// Material parameters for this renderable
layout(std140) uniform PhongMaterial {
  vec4 ambient;
  vec4 diffuse;
  vec4 specularAndExponent;
  vec4 emissiveAndOpacity;
  vec4 textureFlags;  // x, y, z, w: materialTexture[0]..[3]
}
material;

layout(std140) uniform Fog {
  vec2 mode;    // x: fogType, y: depthType
  vec4 params;  // x: density, y: density2, z: fog end, w: inverse range
  vec4 color;
}
fog;

// Shadow map of a directional light (ShadowMap.hpp), the axes are in view space
layout(std140) uniform ShadowMap {
  mat4 viewToTexture;
  vec4 right;            // w: 1 / covered width in meters
  vec4 up;               // w: 1 / covered height in meters
  vec4 direction;        // w: 1 / covered depth in meters
  vec4 parameters;       // x: softness, y: max. filter radius in meters, z: texel size in meters
  ivec4 lightAndLayers;  // x: index of the directional light (-1: no shadow map), y: number of layers in use
}
shadow;

// The two layers of one texture: casters at rest and moving casters
uniform sampler2DArrayShadow shadowMap;
uniform sampler2DArray shadowDepth;

const int shadowSearchCount = 16;
const int shadowFilterCount = 32;

// Evenly spread points in the unit circle (Vogel spiral)
vec2 shadowDiskPoint(int i, int count, float rotation) {
  float angle = float(i) * 2.39996323 + rotation;
  return sqrt((float(i) + 0.5) / float(count)) * vec2(cos(angle), sin(angle));
}

// Part of the light reaching the fragment: percentage-closer soft shadows, n is the normal of the surface in view space
float shadowVisibility(vec3 position, vec3 n) {
  float nd = -dot(n, shadow.direction.xyz);
  if (nd <= 0.0)
    return 1.0;  // faces away from the light, not lit anyway

  // leave the surface by a bit more than a texel to avoid that it shadows itself
  vec3 p = position + n * (1.5 * shadow.parameters.z);
  vec3 center = (shadow.viewToTexture * vec4(p, 1.0)).xyz;
  if (any(lessThan(center.xy, vec2(0.0))) || any(greaterThan(center.xy, vec2(1.0))) || center.z <= 0.0)
    return 1.0;

  vec2 toTexture = vec2(shadow.right.w, shadow.up.w);
  float toDepth = shadow.direction.w;
  // depth of the surface at a distance from the center, so that a wide filter does not hit the surface itself
  vec2 slope = clamp(vec2(dot(n, shadow.right.xyz), dot(n, shadow.up.xyz)) / nd, -4.0, 4.0) * toDepth;

  // interleaved gradient noise: trades the bands of a small sample count for a fine grain
  float rotation = 6.2831853 * fract(52.9829189 * fract(dot(floor(gl_FragCoord.xy), vec2(0.06711056, 0.00583715))));
  int layers = shadow.lightAndLayers.y;

  // mean distance of the casters around the line to the light
  float searchRadius = min(shadow.parameters.y, shadow.parameters.x * center.z / toDepth);
  float distanceSum = 0.0;
  float casterCount = 0.0;
  for (int i = 0; i < shadowSearchCount; ++i) {
    vec2 offset = searchRadius * shadowDiskPoint(i, shadowSearchCount, rotation);
    vec2 uv = center.xy + offset * toTexture;
    float depth = min(center.z + dot(offset, slope), 1.0);
    float casterDepth = textureLod(shadowDepth, vec3(uv, 0.0), 0.0).r;
    if (layers > 1)
      casterDepth = min(casterDepth, textureLod(shadowDepth, vec3(uv, 1.0), 0.0).r);
    if (casterDepth < depth) {
      distanceSum += depth - casterDepth;
      casterCount += 1.0;
    }
  }
  if (casterCount == 0.0)
    return 1.0;

  float radius = clamp(shadow.parameters.x * distanceSum / (casterCount * toDepth), shadow.parameters.z, searchRadius);
  float visibility = 0.0;
  for (int i = 0; i < shadowFilterCount; ++i) {
    vec2 offset = radius * shadowDiskPoint(i, shadowFilterCount, rotation);
    vec2 uv = center.xy + offset * toTexture;
    float depth = min(center.z + dot(offset, slope), 1.0);
    float lit = texture(shadowMap, vec4(uv, 0.0, depth));
    if (layers > 1)
      lit = min(lit, texture(shadowMap, vec4(uv, 1.0, depth)));
    visibility += lit;
  }
  return visibility / float(shadowFilterCount);
}

vec4 SRGBtoLINEAR(vec4 srgbIn) {
  vec3 bLess = step(vec3(0.04045), srgbIn.xyz);
  vec3 linOut = mix(srgbIn.xyz / vec3(12.92), pow((srgbIn.xyz + vec3(0.055)) / vec3(1.055), vec3(2.4)), bLess);
  return vec4(linOut, srgbIn.w);
}

float specularReflection(in vec3 lightDirection, in vec3 normal, in vec3 viewDirection) {
  vec3 halfwayDirection = normalize(lightDirection + viewDirection);

  return pow(max(dot(normal, halfwayDirection), 0.0), material.specularAndExponent.w);
}

void main() {
  vec3 ambientTotal = vec3(lights.ambientLight);
  vec3 diffuseTotal = vec3(0.0);
  vec3 specularTotal = vec3(0.0);

  vec3 fragmentNormal = normalize(reverseNormals ? -normalTransformed : normalTransformed);
  fragNormal = vec4(fragmentNormal, 1.0) * 0.5 + 0.5;
  vec3 viewDirection = normalize(-fragmentPosition);

  // Apply active directional lights
  for (int i = 0; i < lights.mLightCount.x; ++i) {
    DirectionalLight light = lights.directionalLights[i];

    // Direction in uniform buffer is already normalized and in view space
    vec3 directionToLight = -vec3(light.direction);

    float lambert = dot(directionToLight, fragmentNormal);

    if (lambert > 0.0) {
      float visibility = i == shadow.lightAndLayers.x ? shadowVisibility(fragmentPosition, fragmentNormal) : 1.0;
      float diffuse = visibility * lambert * light.colorAndIntensity.w;
      diffuseTotal += diffuse * light.colorAndIntensity.xyz;

      float specular = specularReflection(directionToLight, fragmentNormal, viewDirection) * light.colorAndIntensity.w;
      specularTotal += visibility * specular * light.colorAndIntensity.xyz;
    }
  }

  // Apply active point lights
  for (int i = 0; i < lights.mLightCount.y; ++i) {
    PointLight light = lights.pointLights[i];

    vec3 directionToLight = light.position.xyz - fragmentPosition;

    float distanceToLight = length(directionToLight);
    if (distanceToLight > light.attenuationAndRadius.w)
      continue;

    directionToLight = normalize(directionToLight);

    float lambert = dot(directionToLight, fragmentNormal);

    if (lambert > 0.0) {
      vec3 attenuation = light.attenuationAndRadius.xyz;
      float attenuationFactor = 1.0 / (attenuation.x + distanceToLight * (attenuation.y + attenuation.z * distanceToLight));

      float diffuse = lambert * light.colorAndIntensity.w;
      diffuseTotal += attenuationFactor * diffuse * light.colorAndIntensity.xyz;

      float specular = specularReflection(directionToLight, fragmentNormal, viewDirection) * light.colorAndIntensity.w;
      ;
      specularTotal += attenuationFactor * specular * light.colorAndIntensity.xyz;
    }
  }

  // Apply active spot lights
  for (int i = 0; i < lights.mLightCount.z; ++i) {
    SpotLight light = lights.spotLights[i];

    vec3 lightPosition = vec3(light.position);

    // Direction from surface to light position in eye space
    vec3 directionToLight = lightPosition - fragmentPosition;

    // Distance between surface and light position
    float distanceToLight = length(directionToLight);
    if (distanceToLight > light.attenuationAndRadius.w)
      continue;  // not illuminated
    directionToLight = normalize(directionToLight);

    // Inverted spotlight direction
    vec3 spotDirection = -light.direction.xyz;
    // Angle between spotlight direction and direction from light to point
    float spotAngle = acos(dot(directionToLight, spotDirection));
    // Inner angle
    float beamWidth = light.spotParams.x;
    // Outer angle
    float cutoffAngle = light.spotParams.y;

    float attenuationFactor = 1.0;
    // See if point on surface is inside cone of illumination defined by cutoff
    if (spotAngle >= cutoffAngle)    // outside
      continue;                      // light adds no contribution
    else if (spotAngle > beamWidth)  // falloff
      attenuationFactor *= (cutoffAngle - spotAngle) * light.spotParams.z;

    vec3 attenuation = light.attenuationAndRadius.xyz;
    attenuationFactor /= (attenuation.x + distanceToLight * (attenuation.y + attenuation.z * distanceToLight));

    float lambert = dot(directionToLight, fragmentNormal);
    if (lambert < 0.0)
      continue;

    float diffuse = lambert * light.colorAndIntensity.w;
    diffuseTotal += attenuationFactor * diffuse * light.colorAndIntensity.xyz;

    float specular = specularReflection(directionToLight, fragmentNormal, viewDirection) * light.colorAndIntensity.w;
    specularTotal += attenuationFactor * specular * light.colorAndIntensity.xyz;
  }

  vec4 texColor = vec4(1.0);
  ambientTotal *= material.ambient.xyz;
  if (material.textureFlags.x > 0.0 || material.textureFlags.z > 0.0) {
    texColor.w = 0.0;
    diffuseTotal *= material.diffuse.xyz;
    specularTotal = vec3(0.0);

    // Apply background texture
    if (material.textureFlags.z > 0.0) {
      texColor.rgb = SRGBtoLINEAR(texture(inputTextures[backgroundTextureIndex], texUv)).rgb;
      texColor.w = 1.0;
    }

    // Apply main texture
    if (material.textureFlags.x > 0.0) {
      vec4 mainColor = SRGBtoLINEAR(texture(inputTextures[mainTextureIndex], texUv));
      if (material.textureFlags.z == 0.0)
        texColor = mainColor;
      else
        texColor = vec4(mix(texColor.xyz, mainColor.xyz, mainColor.w), clamp(texColor.w + mainColor.w, 0.0, 1.0));
    }

    // Mix with pen texture
    if (material.textureFlags.y > 0.0) {
      vec4 penColor = texture(inputTextures[penTextureIndex], penTexUv);
      texColor = vec4(mix(texColor.xyz, penColor.xyz, penColor.w), texColor.w);
    }
  } else {
    specularTotal *= material.specularAndExponent.xyz;

    // Mix pen texture with mesh diffuse color
    if (material.textureFlags.y > 0.0) {
      vec4 penColor = texture(inputTextures[penTextureIndex], penTexUv);
      diffuseTotal *= mix(material.diffuse.xyz, penColor.xyz, penColor.w);
    } else
      diffuseTotal *= material.diffuse.xyz;
  }

  fragColor = texColor * vec4(material.emissiveAndOpacity.xyz + ambientTotal + diffuseTotal + specularTotal,
                              material.emissiveAndOpacity.w);

  if (fog.mode.x > 0.0) {
    float fogDensity = fog.params.x;
    float fogDensity2 = fog.params.y;
    float fogEnd = fog.params.z;
    float fogInverseScale = fog.params.w;

    float z;
    if (fog.mode.y == 1.0)
      // Real point distance (length)
      z = length(fragmentPosition.xyz);
    else
      // z-depth (plane distance)
      z = -fragmentPosition.z;

    float fogFactor;
    if (fog.mode.x == 1.0)  // FOG_EXP
      fogFactor = exp2(-fogDensity * z);
    else if (fog.mode.x == 2.0)  // FOG_EXP2
      fogFactor = exp2(-fogDensity2 * z * z);
    else  // FOG_LINEAR
      fogFactor = (fogEnd - z) * fogInverseScale;
    fogFactor = clamp(fogFactor, 0.0, 1.0);

    fragColor = vec4(mix(fragColor.xyz, fog.color.xyz, pow(1.0 - fogFactor, 2.2)), fragColor.w);
  }
}
