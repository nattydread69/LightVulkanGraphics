#version 450

// Reads one float parameter table (slot 1, nearest, texelFetch) and one filtered HDR texture (slot 0).
layout(set = 1, binding = 0) uniform sampler2D hdrTexture;
layout(set = 1, binding = 1) uniform sampler2D parameterTable;

layout(push_constant) uniform MaterialConstants
{
	layout(offset = 64) vec4 parameters;
	layout(offset = 80) vec4 parameters2;
} material;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;

void main()
{
	vec4 table = texelFetch(parameterTable, ivec2(0, 0), 0);
	outColor = vec4(texture(hdrTexture, uv).rgb * table.rgb * material.parameters.x, 1.0);
}
