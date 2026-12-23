#version 450

// scene_shadow_hook_integration_test: the shadow-pass vertex shader (ShaderProgramDescription::shadowVertexShader). It moves the caster 1.5 to
// the right, as a displacement or a pose would, and the shadow follows. The material's textures would be at set 1 (none are used here).
layout(push_constant) uniform ShadowPush
{
	mat4 lightViewProj;
	mat4 model;
} S;

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec4 inColor;
layout(location = 3) in vec2 inUv;

void main()
{
	gl_Position = S.lightViewProj * S.model * vec4(inPosition + vec3(1.5, 0.0, 0.0), 1.0);
}
