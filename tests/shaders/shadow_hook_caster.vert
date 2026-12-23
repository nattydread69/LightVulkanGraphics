#version 450

// scene_shadow_hook_integration_test: a caster that is never seen by the camera (clipped away), so only its shadow shows.
layout(push_constant) uniform MeshPushConstants
{
	mat4 model;
} pushConstants;

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec4 inColor;
layout(location = 3) in vec2 inUv;

void main()
{
	gl_Position = vec4(3.0, 3.0, 0.5, 1.0) + 0.0 * pushConstants.model[0] + vec4(inPosition * 0.0, 0.0);
}
