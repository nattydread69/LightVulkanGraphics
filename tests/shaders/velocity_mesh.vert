#version 450

// scene_velocity_integration_test: a custom mesh material that writes its screen-space velocity (3.12). The previous position of each vertex
// arrives as location 8 (the previous-frame stream of VkApp::setSceneVelocity).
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
layout(location = 8) in vec3 inPreviousPosition;

layout(location = 0) out vec4 currentClip;
layout(location = 1) out vec4 previousClip;

void main()
{
	mat4 viewProjection = camera.projection * camera.view;
	currentClip = viewProjection * pushConstants.model * vec4(inPosition, 1.0);
	previousClip = viewProjection * pushConstants.model * vec4(inPreviousPosition, 1.0);
	gl_Position = currentClip;
}
