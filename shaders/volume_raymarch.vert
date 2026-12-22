#version 450

layout(set = 0, binding = 0) uniform CameraUniform
{
	mat4 model;
	mat4 view;
	mat4 projection;
} camera;

layout(push_constant) uniform VolumePushConstants
{
	vec4 cameraWorld;
	vec4 volumeMinimum;
	vec4 volumeMaximum;
	vec4 clipPlane;
	vec4 clipBoxMinimum;
	vec4 clipBoxMaximum;
	vec4 settings;
	ivec4 flags;
} volume;

// The proxy cube: where each corner is drawn (in the volume box's 0..1 space; outside it
// when the volume has a transform) and, in the normal attribute, which texture corner it is.
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inTexturePosition;
layout(location = 0) out vec3 texturePosition;

void main()
{
	vec3 worldPosition = mix(
		volume.volumeMinimum.xyz,
		volume.volumeMaximum.xyz,
		inPosition);
	gl_Position = camera.projection * camera.view * vec4(worldPosition, 1.0);
	texturePosition = inTexturePosition;
}
