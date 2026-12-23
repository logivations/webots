#version 330 core

layout(location = 0) in vec3 vCoord;

uniform mat4 modelTransform;

// Drawing with the buffers of the RenderList: the transforms of all the objects
#ifndef GL_ES
layout(location = 5) in uvec2 instance;  // index of the transform, 0xFFFFFFFF: use the uniforms
uniform samplerBuffer transforms;

mat4 fetchMatrix(samplerBuffer matrices, int i) {
  return mat4(texelFetch(matrices, i), texelFetch(matrices, i + 1), texelFetch(matrices, i + 2), texelFetch(matrices, i + 3));
}

mat4 objectTransform() {
  return instance.x == 0xFFFFFFFFu ? modelTransform : fetchMatrix(transforms, 4 * int(instance.x));
}
#else
mat4 objectTransform() {
  return modelTransform;
}
#endif

out float distToCamera;

// Camera transforms for this frame
layout(std140) uniform CameraTransforms {
  mat4 view;
  mat4 projection;
  mat4 infiniteProjection;
}
cameraTransforms;

void main() {
  mat4 modelView = cameraTransforms.view * objectTransform();

  vec4 vCoordTransformed = modelView * vec4(vCoord, 1.0);

  distToCamera = -vCoordTransformed.z;

  gl_Position = cameraTransforms.projection * vCoordTransformed;
}
