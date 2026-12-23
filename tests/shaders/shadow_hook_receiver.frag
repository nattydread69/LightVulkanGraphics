#version 450

// scene_shadow_hook_integration_test: writes the key light's visibility at the surface (1 lit, 0 in shadow) as a grey.
struct ShaderLight
{
	vec4 positionRange;
	vec4 directionType;
	vec4 colorIntensity;
	vec4 spotAngles;
	vec4 shadowInfo;
};

layout(set = 0, binding = 1) uniform Lighting
{
	vec4 ambientAndCount;
	ShaderLight lights[16];
	mat4 shadowMatrices[16];
} lighting;

layout(set = 0, binding = 2) uniform sampler2DArrayShadow shadowMaps;

layout(location = 0) in vec3 worldPosition;
layout(location = 0) out vec4 outColor;

void main()
{
	float visibility = 1.0;
	// The first light that has a shadow map (the application may have other lights).
	for (int i = 0; i < 16; ++i)
	{
		ShaderLight light = lighting.lights[i];
		if (light.shadowInfo.x >= 0.0)
		{
			vec4 sp = lighting.shadowMatrices[i] * vec4(worldPosition, 1.0);
			vec3 proj = sp.xyz / sp.w;
			proj.xy = proj.xy * 0.5 + 0.5;
			visibility = texture(shadowMaps, vec4(proj.xy, light.shadowInfo.x, proj.z - light.shadowInfo.y));
			break;
		}
	}
	outColor = vec4(vec3(visibility), 1.0);
}
