#version 330 core

layout(location = 0) in vec3 vCoord;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec2 vTexCoord;
layout(location = 4) in vec2 vUnwrappedTexCoord;

out vec3 fragmentPosition;
out vec3 fragmentNormal;
out vec2 texUv;
out vec2 penTexUv;
out mat3 inverseViewMatrix;

uniform mat4 modelTransform;
uniform mat4 textureTransform;

// Drawing with the buffers of the RenderList: the transforms of all the objects and the materials
#ifdef GL_ES  // no buffer textures: the vectors are in the rows of a texture, see RenderList::uploadObjectData
#define samplerBuffer sampler2D
#define fetchVector(vectors, i) texelFetch(vectors, ivec2((i) % 1536, (i) / 1536), 0)
#else
#define fetchVector(vectors, i) texelFetch(vectors, i)
#endif
layout(location = 5) in uvec2 instance;  // index of the transform and of the material, 0xFFFFFFFF: use the uniforms
uniform samplerBuffer transforms;
uniform samplerBuffer materials;
#ifdef GL_ES
// Reading the material here instead of in the fragment shader saves one of the 16 textures it may use
flat out vec4 materialParameters[8];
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
#else
flat out uint materialIndex;
#endif

mat4 fetchMatrix(samplerBuffer matrices, int i) {
  return mat4(fetchVector(matrices, i), fetchVector(matrices, i + 1), fetchVector(matrices, i + 2),
              fetchVector(matrices, i + 3));
}

mat4 objectTransform() {
  return instance.x == 0xFFFFFFFFu ? modelTransform : fetchMatrix(transforms, 4 * int(instance.x));
}

mat4 uvTransform() {
  return instance.y == 0xFFFFFFFFu ? textureTransform : fetchMatrix(materials, 12 * int(instance.y & 0x7FFFFFFFu) + 8);
}

// Returns whether the normals are reversed here
bool writeMaterial() {
#ifdef GL_ES
  if (instance.y != 0xFFFFFFFFu) {
    for (int i = 0; i < 8; ++i)
      materialParameters[i] = fetchVector(materials, 12 * int(instance.y & 0x7FFFFFFFu) + i);
    return (instance.y & 0x80000000u) != 0u;
  }
  materialParameters[0] = uniformMaterial.baseColorAndTransparency;
  materialParameters[1] = uniformMaterial.roughnessMetalnessNormalMapFactorOcclusion;
  materialParameters[2] = uniformMaterial.backgroundColorAndIblStrength;
  materialParameters[3] = uniformMaterial.emissiveColorAndIntensity;
  materialParameters[4] = uniformMaterial.baseColorRoughnessMetalnessOcclusionMapFlags;
  materialParameters[5] = uniformMaterial.normalBrdfEmissiveBackgroundFlags;
  materialParameters[6] = uniformMaterial.penFlags;
  materialParameters[7] = uniformMaterial.cubeTextureFlags;
#else
  materialIndex = instance.y;
#endif
  return false;
}

invariant gl_Position;  // same depth as in the depth pre-pass of the RenderList

// Camera transforms for this frame
layout(std140) uniform CameraTransforms {
  mat4 view;
  mat4 projection;
  mat4 infiniteProjection;
}
cameraTransforms;

void main() {
  inverseViewMatrix = mat3(inverse(cameraTransforms.view));
  mat4 modelView = cameraTransforms.view * objectTransform();

  vec4 vCoordTransformed = modelView * vec4(vCoord, 1.0);
  fragmentPosition = vec3(vCoordTransformed);
  gl_Position = cameraTransforms.infiniteProjection * vCoordTransformed;

  fragmentNormal = normalize(mat3(transpose(inverse(modelView))) * vNormal);
  if (writeMaterial())
    fragmentNormal = -fragmentNormal;

  texUv = vec2(uvTransform() * vec4(vTexCoord, 0.0, 1.0));
  penTexUv = vUnwrappedTexCoord;
}
