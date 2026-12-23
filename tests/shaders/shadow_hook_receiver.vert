#version 450

// scene_shadow_hook_integration_test: the wall that receives the shadows.
layout(set = 0, binding = 0) uniform CameraUniform
{
	mat4 model;
	mat4 view;
	mat4 projection;
} camera;

layout(push_constant) uniform MeshPushConstants
{
	mat4 model;
} pushConstants;

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec4 inColor;
layout(location = 3) in vec2 inUv;

layout(location = 0) out vec3 worldPosition;

void main()
{
	vec4 world = pushConstants.model * vec4(inPosition, 1.0);
	worldPosition = world.xyz;
	gl_Position = camera.projection * camera.view * world;
}
