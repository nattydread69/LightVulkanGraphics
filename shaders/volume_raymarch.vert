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
// For volumes that stop at solid surfaces: the view-space position and the projection's depth
// and w rows, to find where along the eye ray a depth-buffer value lies.
layout(location = 1) out vec3 viewPosition;
layout(location = 2) flat out vec4 projectionDepthRow;
layout(location = 3) flat out vec4 projectionWRow;

void main()
{
	vec3 worldPosition = mix(
		volume.volumeMinimum.xyz,
		volume.volumeMaximum.xyz,
		inPosition);
	vec4 view = camera.view * vec4(worldPosition, 1.0);
	gl_Position = camera.projection * view;
	texturePosition = inTexturePosition;
	viewPosition = view.xyz / view.w;
	mat4 p = camera.projection;
	projectionDepthRow = vec4(p[0][2], p[1][2], p[2][2], p[3][2]);
	projectionWRow = vec4(p[0][3], p[1][3], p[2][3], p[3][3]);
}
