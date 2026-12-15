#version 450

// Depth-only pass for drawMesh meshes with DrawOptions::castsShadow (3.7): the light's view-projection and the mesh's model matrix.
layout(location = 0) in vec3 inPosition;

layout(push_constant) uniform ShadowMeshPush
{
	mat4 lightViewProj;
	mat4 model;
} S;

void main()
{
	gl_Position = S.lightViewProj * S.model * vec4(inPosition, 1.0);
}
