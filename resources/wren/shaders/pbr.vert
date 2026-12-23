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
#ifndef GL_ES
layout(location = 5) in uvec2 instance;  // index of the transform and of the material, 0xFFFFFFFF: use the uniforms
uniform samplerBuffer transforms;
uniform samplerBuffer materials;
flat out uint materialIndex;

mat4 fetchMatrix(samplerBuffer matrices, int i) {
  return mat4(texelFetch(matrices, i), texelFetch(matrices, i + 1), texelFetch(matrices, i + 2), texelFetch(matrices, i + 3));
}

mat4 objectTransform() {
  return instance.x == 0xFFFFFFFFu ? modelTransform : fetchMatrix(transforms, 4 * int(instance.x));
}

mat4 uvTransform() {
  materialIndex = instance.y;
  return instance.y == 0xFFFFFFFFu ? textureTransform : fetchMatrix(materials, 12 * int(instance.y & 0x7FFFFFFFu) + 8);
}
#else
mat4 objectTransform() {
  return modelTransform;
}

mat4 uvTransform() {
  return textureTransform;
}
#endif

invariant gl_Position;  // same depth as in the depth pre-pass of the RenderList

// Camera transforms for this frame
layout(std140) uniform CameraTransforms {
  mat4 view;
  mat4 projection;
  mat4 infiniteProjection;
  vec4 floorPlane;
  vec4 reflection;
}
cameraTransforms;

void main() {
  inverseViewMatrix = mat3(inverse(cameraTransforms.view));
  mat4 modelView = cameraTransforms.view * objectTransform();

  vec4 vCoordTransformed = modelView * vec4(vCoord, 1.0);
  fragmentPosition = vec3(vCoordTransformed);
  gl_Position = cameraTransforms.infiniteProjection * vCoordTransformed;

  fragmentNormal = normalize(mat3(transpose(inverse(modelView))) * vNormal);

  texUv = vec2(uvTransform() * vec4(vTexCoord, 0.0, 1.0));
  penTexUv = vUnwrappedTexCoord;
}
