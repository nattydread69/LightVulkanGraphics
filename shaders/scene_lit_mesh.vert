#version 450

// ShaderSelection::SceneLit: textured_mesh.vert plus the camera position, which the fragment stage needs for the highlight.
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

layout(location = 0) out vec3 worldNormal;
layout(location = 1) out vec4 vertexColor;
layout(location = 2) out vec2 uv;
layout(location = 3) out vec3 worldPosition;
layout(location = 4) out vec3 eyePosition;

void main()
{
	vec4 world = pushConstants.model * vec4(inPosition, 1.0);
	gl_Position = camera.projection * camera.view * world;
	worldNormal = normalize(mat3(transpose(inverse(pushConstants.model))) * inNormal);
	vertexColor = inColor;
	uv = inUv;
	worldPosition = world.xyz;
	eyePosition = inverse(camera.view)[3].xyz;
}
