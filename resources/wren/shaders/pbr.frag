#version 330 core

precision highp float;

// These constants must be kept in sync with the values in Constants.hpp
const int maxDirectionalLights = 48;
const int maxPointLights = 48;
const int maxSpotLights = 48;

in vec3 fragmentPosition;
in vec3 fragmentNormal;
in vec2 texUv;
in vec2 penTexUv;
in mat3 inverseViewMatrix;

layout(location = 0) out vec4 fragColor;
layout(location = 1) out vec4 fragNormal;

uniform sampler2D inputTextures[13];
uniform samplerCube cubeTextures[1];
uniform bool reverseNormals;

struct PBRInfo {
  float NdotL;                // cos angle between normal and light direction
  float NdotV;                // cos angle between normal and view direction
  float NdotH;                // cos angle between normal and half vector
  float LdotH;                // cos angle between light direction and half vector
  float VdotH;                // cos angle between view direction and half vector
  float perceptualRoughness;  // roughness value, as authored by the model creator
  float metalness;            // metallic value at the surface
  vec3 reflectance0;          // full reflectance color (normal incidence angle)
  vec3 reflectance90;         // reflectance color at grazing angle
  float alphaRoughness;       // roughness mapped to a more linear change in the roughness
  vec3 diffuseColor;          // color contribution from diffuse lighting
  vec3 specularColor;         // color contribution from specular lighting
};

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
layout(std140) uniform PbrMaterial {
  vec4 baseColorAndTransparency;
  vec4 roughnessMetalnessNormalMapFactorOcclusion;
  vec4 backgroundColorAndIblStrength;
  vec4 emissiveColorAndIntensity;
  vec4 baseColorRoughnessMetalnessOcclusionMapFlags;
  vec4 normalBrdfEmissiveBackgroundFlags;
  vec4 penFlags;
  vec4 cubeTextureFlags;
}
uniformMaterial;

struct Material {
  vec4 baseColorAndTransparency;
  vec4 roughnessMetalnessNormalMapFactorOcclusion;
  vec4 backgroundColorAndIblStrength;
  vec4 emissiveColorAndIntensity;
  vec4 baseColorRoughnessMetalnessOcclusionMapFlags;
  vec4 normalBrdfEmissiveBackgroundFlags;
  vec4 penFlags;
  vec4 cubeTextureFlags;
}
material;  // set at the beginning of main

#ifndef GL_ES
// Material buffer of the RenderList, used instead of the uniforms if the index is not 0xFFFFFFFF
uniform samplerBuffer materials;
flat in uint materialIndex;  // the highest bit reverses the normals
#endif

// Returns whether the normals are reversed
bool loadMaterial() {
#ifndef GL_ES
  if (materialIndex != 0xFFFFFFFFu) {
    int i = 12 * int(materialIndex & 0x7FFFFFFFu);
    material = Material(texelFetch(materials, i), texelFetch(materials, i + 1), texelFetch(materials, i + 2),
                        texelFetch(materials, i + 3), texelFetch(materials, i + 4), texelFetch(materials, i + 5),
                        texelFetch(materials, i + 6), texelFetch(materials, i + 7));
    return (materialIndex & 0x80000000u) != 0u;
  }
#endif
  material = Material(uniformMaterial.baseColorAndTransparency, uniformMaterial.roughnessMetalnessNormalMapFactorOcclusion,
                      uniformMaterial.backgroundColorAndIblStrength, uniformMaterial.emissiveColorAndIntensity,
                      uniformMaterial.baseColorRoughnessMetalnessOcclusionMapFlags,
                      uniformMaterial.normalBrdfEmissiveBackgroundFlags, uniformMaterial.penFlags,
                      uniformMaterial.cubeTextureFlags);
  return reverseNormals;
}

layout(std140) uniform Fog {
  vec2 mode;    // x: fogType, y: depthType
  vec4 params;  // x: density, y: density2, z: fog end, w: inverse range
  vec4 color;
}
fog;

// Camera transforms for this frame
layout(std140) uniform CameraTransforms {
  mat4 view;
  mat4 projection;
  mat4 infiniteProjection;
  vec4 floorPlane;  // in view space
  vec4 reflection;  // x: 0: none, 1: drawing the mirrored scene, 2: floor reflects, y: focal length in pixels of the reflection,
                    // zw: 1 / size of the viewport
}
cameraTransforms;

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

// The scene mirrored at the floor (FloorReflection.hpp), alpha 0: nothing there. And the height of what is seen there.
uniform sampler2D floorReflection;
uniform sampler2D floorReflectionHeight;
const int reflectionFilterCount = 12;

// Color mirrored by the floor (alpha: part covered by objects), more blurred the farther the object is from the floor
vec4 mirroredColor(vec3 v, vec3 n, float alphaRoughness) {
  vec2 center = gl_FragCoord.xy * cameraTransforms.reflection.zw;
  vec2 texel = 1.0 / vec2(textureSize(floorReflection, 0));
  float cosine = max(dot(n, v), 0.05);
  float toFloor = length(fragmentPosition);
  float rotation = 6.2831853 * fract(52.9829189 * fract(dot(floor(gl_FragCoord.xy), vec2(0.06711056, 0.00583715))));

  // mean height of the objects around the mirrored ray, for the widest possible blur first
  float widest = alphaRoughness * cameraTransforms.reflection.y;
  float coverage = textureLod(floorReflection, center, log2(max(0.5 * widest, 1.0))).a;
  if (coverage < 0.001)
    return vec4(0.0);
  float height = textureLod(floorReflectionHeight, center, log2(max(0.5 * widest, 1.0))).r / coverage;
  float toObject = height / cosine;
  float radius = widest * toObject / (toFloor + toObject);

  // a flat view stretches the reflection towards the viewer
  vec2 along = length(n.xy) > 0.001 ? normalize(n.xy) : vec2(0.0, 1.0);
  mat2 axes = mat2(along * min(1.0 / cosine, 4.0), vec2(-along.y, along.x));
  float lod = log2(max(1.2 * radius / sqrt(float(reflectionFilterCount)), 1.0));
  vec4 color = vec4(0.0);
  for (int i = 0; i < reflectionFilterCount; ++i)
    color += textureLod(floorReflection, center + axes * shadowDiskPoint(i, reflectionFilterCount, rotation) * radius * texel, lod);
  return color / float(reflectionFilterCount);
}

const float M_PI = 3.141592653589793;
const float minRoughness = 0.04;

vec4 SRGBtoLINEAR(vec4 srgbIn) {
  vec3 bLess = step(vec3(0.04045), srgbIn.xyz);
  vec3 linOut = mix(srgbIn.xyz / vec3(12.92), pow((srgbIn.xyz + vec3(0.055)) / vec3(1.055), vec3(2.4)), bLess);
  return vec4(linOut, srgbIn.w);
}

mat3 cotangentFrame(vec3 N, vec3 p, vec2 uv) {
  // get edge vectors of the pixel triangle
  vec3 dp1 = dFdx(p);
  vec3 dp2 = dFdy(p);
  vec2 duv1 = dFdx(uv);
  vec2 duv2 = dFdy(uv);

  if (duv1 == vec2(0.0) && duv2 == vec2(0.0))
    return mat3(vec3(0.0), vec3(0.0), N);

  // solve the linear system
  vec3 dp2perp = cross(dp2, N);
  vec3 dp1perp = cross(N, dp1);
  vec3 T = dp2perp * duv1.x + dp1perp * duv2.x;
  vec3 B = dp2perp * duv1.y + dp1perp * duv2.y;

  // construct a scale-invariant frame
  float scale = max(dot(T, T), dot(B, B));
  if (scale <= 0.0)  // inversesqrt result is undefined for value <= 0
    return mat3(T, B, N);
  float invmax = inversesqrt(scale);
  return mat3(T * invmax, B * invmax, N);
}

vec3 perturbNormal(vec3 N, vec3 V) {
  vec3 map = texture(inputTextures[4], texUv).rgb * 2.0 - 1.0;
  map.xy = vec2(material.roughnessMetalnessNormalMapFactorOcclusion.z) * map.xy;
  mat3 TBN = cotangentFrame(N, -V, texUv);
  return normalize(TBN * map);
}

// Basic Lambertian diffuse
// Implementation from Lambert's Photometria https://archive.org/details/lambertsphotome00lambgoog
vec3 diffuse(PBRInfo pbrInputs) {
  return pbrInputs.diffuseColor / M_PI;
}

// The following equation models the Fresnel reflectance term of the spec equation (aka F())
vec3 specularReflection(PBRInfo pbrInputs) {
  return pbrInputs.reflectance0 +
         (pbrInputs.reflectance90 - pbrInputs.reflectance0) * pow(clamp(1.0 - pbrInputs.VdotH, 0.0, 1.0), 5.0);
}

// This calculates the specular geometric attenuation (aka G()),
// where rougher material will reflect less light back to the viewer.
float geometricOcclusion(PBRInfo pbrInputs) {
  float NdotL = pbrInputs.NdotL;
  float NdotV = pbrInputs.NdotV;
  float r = pbrInputs.alphaRoughness;

  float attenuationL = 2.0 * NdotL / (NdotL + sqrt(r * r + (1.0 - r * r) * (NdotL * NdotL)));
  float attenuationV = 2.0 * NdotV / (NdotV + sqrt(r * r + (1.0 - r * r) * (NdotV * NdotV)));
  return attenuationL * attenuationV;
}

// The following equation(s) model the distribution of microfacet normals across the area being drawn (aka D())
// Implementation from "Average Irregularity Representation of a Roughened Surface for Ray Reflection" by T. S. Trowbridge, and
// K. P. Reitz Follows the distribution function recommended in the SIGGRAPH 2013 course notes from EPIC Games [1], Equation 3.
float microfacetDistribution(PBRInfo pbrInputs) {
  float roughnessSq = pbrInputs.alphaRoughness * pbrInputs.alphaRoughness;
  float f = (pbrInputs.NdotH * roughnessSq - pbrInputs.NdotH) * pbrInputs.NdotH + 1.0;
  return roughnessSq / (M_PI * f * f);
}

vec3 getIBLContribution(PBRInfo pbrInputs, vec3 n, vec3 reflection, vec4 mirrored) {
  vec3 diffuseLight = vec3(0.0);
  vec3 specularLight = vec3(0.0);
  vec2 brdf = texture(inputTextures[5], vec2(pbrInputs.NdotV, pbrInputs.perceptualRoughness)).xy;
  if (material.cubeTextureFlags.x > 0.0) {
    float mipCount = 7.0;
    float lod = (pbrInputs.perceptualRoughness * mipCount);
    // A single irradiance map is used for the diffuse and specular reflections:
    // Thanks to the following fact: the diffuse map is close to the specular map at the 6th LOD.
    // invert z components of sample vectors due to VRML default camera orientation looking towards -z
    diffuseLight = textureLod(cubeTextures[0], vec3(n.xy, -n.z), 6.0).rgb;
    specularLight = textureLod(cubeTextures[0], vec3(reflection.xy, -reflection.z), lod).rgb;
  } else {
    diffuseLight = material.backgroundColorAndIblStrength.rgb;
    specularLight = material.backgroundColorAndIblStrength.rgb;
  }

  vec3 diffuse = diffuseLight * pbrInputs.diffuseColor;
  vec3 specular = specularLight * (pbrInputs.specularColor * brdf.x + brdf.y);

  // scale ambient light contribution
  diffuse *= material.backgroundColorAndIblStrength.w;
  specular *= material.backgroundColorAndIblStrength.w;
  specular = specular * (1.0 - mirrored.a) + mirrored.rgb * (pbrInputs.specularColor * brdf.x + brdf.y);

  return diffuse + specular;
}

vec3 PBRpass(vec3 l, vec3 n, vec3 v, vec3 h, vec4 lightColorAndIntensity, float roughness, float metalness,
             vec3 specularEnvironmentR0, vec3 specularEnvironmentR90, float alphaRoughness, vec3 diffuseColor,
             vec3 specularColor) {
  float NdotL = clamp(dot(n, l), 0.0001, 1.0);
  float NdotV = abs(dot(n, v)) + 0.0001;
  float NdotH = clamp(dot(n, h), 0.0, 1.0);
  float LdotH = clamp(dot(l, h), 0.0, 1.0);
  float VdotH = clamp(dot(v, h), 0.0, 1.0);
  vec3 color = vec3(0.0);

  PBRInfo pbrInputs = PBRInfo(NdotL, NdotV, NdotH, LdotH, VdotH, roughness, metalness, specularEnvironmentR0,
                              specularEnvironmentR90, alphaRoughness, diffuseColor, specularColor);

  vec3 F = specularReflection(pbrInputs);
  float G = geometricOcclusion(pbrInputs);
  float D = microfacetDistribution(pbrInputs);

  vec3 diffuseContrib = (1.0 - F) * diffuse(pbrInputs);
  vec3 specContrib = F * G * D / (4.0 * NdotL * NdotV);
  // Obtain final intensity as reflectance (BRDF) scaled by the energy of the light (cosine law)
  color = NdotL * lightColorAndIntensity.xyz * (diffuseContrib + specContrib) * lightColorAndIntensity.w;

  return color;
}

void main() {
  float height = dot(cameraTransforms.floorPlane, vec4(fragmentPosition, 1.0));  // above the floor
  if (cameraTransforms.reflection.x == 1.0 && height < 0.012)
    discard;

  vec3 viewFragmentNormal = normalize(loadMaterial() ? -fragmentNormal : fragmentNormal);
  fragNormal = vec4(normalize(viewFragmentNormal), 1.0) * 0.5 + 0.5;

  vec3 surfaceNormal = viewFragmentNormal;

  // sample from normal map if one exists
  if (material.normalBrdfEmissiveBackgroundFlags.x > 0.0)
    viewFragmentNormal = perturbNormal(viewFragmentNormal, normalize(-fragmentPosition));

  vec3 worldFragmentNormal = inverseViewMatrix * viewFragmentNormal;

  // read roughness and metalness values
  float perceptualRoughness = material.roughnessMetalnessNormalMapFactorOcclusion.x;
  float metalness = material.roughnessMetalnessNormalMapFactorOcclusion.y;

  // sample roughness map if one exists
  if (material.baseColorRoughnessMetalnessOcclusionMapFlags.y > 0.0) {
    vec4 roughnessSample = texture(inputTextures[1], texUv);
    perceptualRoughness = roughnessSample.r;
  }

  // sample metalness map if one exists
  if (material.baseColorRoughnessMetalnessOcclusionMapFlags.z > 0.0) {
    vec4 metalnessSample = texture(inputTextures[2], texUv);
    metalness = metalnessSample.r;
  }

  perceptualRoughness = clamp(perceptualRoughness, minRoughness, 1.0);
  metalness = clamp(metalness, 0.0, 1.0);
  float alphaRoughness = perceptualRoughness * perceptualRoughness;

  vec4 baseColor = material.baseColorAndTransparency;
  baseColor.w = 1.0 - baseColor.w;

  // apply base color map if it exists, composite background texture if necessary
  if (material.baseColorRoughnessMetalnessOcclusionMapFlags.x > 0.0) {
    vec4 baseColorMapColor = SRGBtoLINEAR(texture(inputTextures[0], texUv));

    if (material.normalBrdfEmissiveBackgroundFlags.w > 0.0) {
      vec3 backgroundTextureColor = SRGBtoLINEAR(texture(inputTextures[7], texUv)).rgb;
      baseColor.rgb = mix(backgroundTextureColor, baseColorMapColor.xyz, baseColorMapColor.w);
    } else {
      // take base color
      baseColor = baseColorMapColor;
      // re-apply transparency from base material
      baseColor.w *= (1.0 - material.baseColorAndTransparency.w);
    }

    baseColor = vec4(baseColor.rgb * material.baseColorAndTransparency.rgb, baseColor.w);
  }

  // Mix with pen texture
  if (material.penFlags.x > 0.0) {
    vec4 penColor = texture(inputTextures[8], penTexUv);
    baseColor = vec4(mix(baseColor.xyz, penColor.xyz, penColor.w), baseColor.w);
  }

  vec3 f0 = vec3(0.04);
  vec3 diffuseColor = baseColor.rgb * (vec3(1.0) - f0);
  diffuseColor *= 1.0 - metalness;
  vec3 specularColor = mix(f0, baseColor.rgb, metalness);

  // Compute reflectance.
  float reflectance = max(max(specularColor.r, specularColor.g), specularColor.b);

  // For typical incident reflectance range (between 4% to 100%) set the grazing reflectance to 100% for typical fresnel effect.
  // For very low reflectance range on highly diffuse objects (below 4%), incrementally reduce grazing reflecance to 0%.
  float reflectance90 = clamp(reflectance * 25.0, 0.0, 1.0);
  vec3 specularEnvironmentR0 = specularColor.rgb;
  vec3 specularEnvironmentR90 = vec3(1.0, 1.0, 1.0) * reflectance90;

  vec3 v = normalize(-fragmentPosition);
  vec3 l = vec3(0.0, 1.0, 0.0);
  vec3 h = vec3(0.0, 1.0, 0.0);
  vec3 reflection = -normalize(reflect(inverseViewMatrix * v, worldFragmentNormal));

  float NdotL = 0.0;
  float NdotV = 0.0;
  float NdotH = 0.0;
  float LdotH = 0.0;
  float VdotH = 0.0;

  vec3 color = vec3(0.0);

  // Apply active directional lights
  for (int i = 0; i < lights.mLightCount.x; ++i) {
    DirectionalLight light = lights.directionalLights[i];

    // Direction in uniform buffer is already normalized and in view space
    l = -vec3(light.direction);
    h = normalize(l + v);

    float visibility = i == shadow.lightAndLayers.x ? shadowVisibility(fragmentPosition, surfaceNormal) : 1.0;
    color += visibility * PBRpass(l, viewFragmentNormal, v, h, light.colorAndIntensity, perceptualRoughness, metalness,
                                  specularEnvironmentR0, specularEnvironmentR90, alphaRoughness, diffuseColor, specularColor);
  }

  // Apply active point lights
  for (int i = 0; i < lights.mLightCount.y; ++i) {
    PointLight light = lights.pointLights[i];

    l = light.position.xyz - fragmentPosition;

    float distanceToLight = length(l);
    if (distanceToLight > light.attenuationAndRadius.w)
      continue;

    vec3 attenuation = light.attenuationAndRadius.xyz;
    float attenuationFactor = 1.0 / (attenuation.x + distanceToLight * (attenuation.y + attenuation.z * distanceToLight));
    l = normalize(l);
    h = normalize(l + v);

    color +=
      attenuationFactor * PBRpass(l, viewFragmentNormal, v, h, light.colorAndIntensity, perceptualRoughness, metalness,
                                  specularEnvironmentR0, specularEnvironmentR90, alphaRoughness, diffuseColor, specularColor);
  }

  // Apply active spot lights
  for (int i = 0; i < lights.mLightCount.z; ++i) {
    SpotLight light = lights.spotLights[i];

    vec3 lightPosition = vec3(light.position);

    // Direction from surface to light position in eye space
    vec3 l = lightPosition - fragmentPosition;

    // Distance between surface and light position
    float distanceToLight = length(l);
    if (distanceToLight > light.attenuationAndRadius.w)
      continue;  // not illuminated

    l = normalize(l);

    // Inverted spotlight direction
    vec3 spotDirection = -light.direction.xyz;
    // Angle between spotlight direction and direction from light to point
    float spotAngle = acos(dot(l, spotDirection));
    // Inner angle
    float beamWidth = light.spotParams.x;
    // Outer angle
    float cutoffAngle = light.spotParams.y;

    float attenuationFactor = 1.0;

    // See if point on surface is inside cone of illumination defined by cutoff
    if (spotAngle >= cutoffAngle)  // outside
      continue;                    // light adds no contribution

    else if (spotAngle > beamWidth)  // falloff
      attenuationFactor *= (cutoffAngle - spotAngle) * light.spotParams.z;

    vec3 attenuation = light.attenuationAndRadius.xyz;
    attenuationFactor /= (attenuation.x + distanceToLight * (attenuation.y + attenuation.z * distanceToLight));

    l = normalize(l);
    h = normalize(l + v);

    color +=
      attenuationFactor * PBRpass(l, viewFragmentNormal, v, h, light.colorAndIntensity, perceptualRoughness, metalness,
                                  specularEnvironmentR0, specularEnvironmentR90, alphaRoughness, diffuseColor, specularColor);
  }

  PBRInfo pbrInputs = PBRInfo(0.0, dot(viewFragmentNormal, v) - 0.001, 0.0, 0.0, 0.0, perceptualRoughness, metalness,
                              specularEnvironmentR0, specularEnvironmentR90, alphaRoughness, diffuseColor, specularColor);

  vec4 mirrored = vec4(0.0);
  if (cameraTransforms.reflection.x == 2.0 && abs(height) < 0.012 && dot(surfaceNormal, cameraTransforms.floorPlane.xyz) > 0.99)
    mirrored = mirroredColor(v, viewFragmentNormal, alphaRoughness);
  vec3 ambientColor = getIBLContribution(pbrInputs, worldFragmentNormal, reflection, mirrored);

  if (material.baseColorRoughnessMetalnessOcclusionMapFlags.w > 0.0) {
    float ao = texture(inputTextures[3], texUv).r;
    ambientColor = mix(ambientColor, ambientColor * ao, material.roughnessMetalnessNormalMapFactorOcclusion.w);
  }

  color += ambientColor;

  vec3 emissive = material.emissiveColorAndIntensity.rgb;

  if (material.normalBrdfEmissiveBackgroundFlags.z > 0.0)
    emissive = texture(inputTextures[6], texUv).rgb;

  emissive *= material.emissiveColorAndIntensity.w;
  color += emissive;

  fragColor = vec4(color.rgb, baseColor.a);
  if (cameraTransforms.reflection.x == 1.0) {
    fragColor.a = 1.0;
    fragNormal = vec4(height);
  }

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
