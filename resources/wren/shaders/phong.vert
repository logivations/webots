#version 330 core

layout(location = 0) in vec3 vCoord;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec2 vTexCoord;
layout(location = 4) in vec2 vUnwrappedTexCoord;

out vec3 fragmentPosition;
out vec3 normalTransformed;
out vec2 texUv;
out vec2 penTexUv;

uniform mat4 modelTransform;

// Drawing with the buffers of the RenderList: the transforms of all the objects
#ifdef GL_ES  // no buffer textures: the vectors are in the rows of a texture, see RenderList::uploadObjectData
#define samplerBuffer sampler2D
#define fetchVector(vectors, i) texelFetch(vectors, ivec2((i) % 1536, (i) / 1536), 0)
#else
#define fetchVector(vectors, i) texelFetch(vectors, i)
#endif
layout(location = 5) in uvec2 instance;  // index of the transform, 0xFFFFFFFF: use the uniforms
uniform samplerBuffer transforms;

mat4 fetchMatrix(samplerBuffer matrices, int i) {
  return mat4(fetchVector(matrices, i), fetchVector(matrices, i + 1), fetchVector(matrices, i + 2),
              fetchVector(matrices, i + 3));
}

mat4 objectTransform() {
  return instance.x == 0xFFFFFFFFu ? modelTransform : fetchMatrix(transforms, 4 * int(instance.x));
}
uniform mat4 textureTransform;

invariant gl_Position;  // same depth as in the depth pre-pass of the RenderList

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
  fragmentPosition = vec3(vCoordTransformed);
  gl_Position = cameraTransforms.infiniteProjection * vCoordTransformed;

  normalTransformed = mat3(transpose(inverse(modelView))) * vNormal;

  texUv = vec2(textureTransform * vec4(vTexCoord, 0.0, 1.0));
  penTexUv = vUnwrappedTexCoord;
}
