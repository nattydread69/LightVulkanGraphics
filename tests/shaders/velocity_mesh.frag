#version 450

layout(location = 0) in vec4 currentClip;
layout(location = 1) in vec4 previousClip;
layout(location = 0) out vec4 outColor;
layout(location = 1) out vec2 outVelocity;

void main()
{
	outColor = vec4(0.8, 0.2, 0.2, 1.0);
	// Where the surface was, in uv units (the uv of the post passes is 0..1 over the screen, so half the NDC distance).
	outVelocity = (previousClip.xy / previousClip.w - currentClip.xy / currentClip.w) * 0.5;
}
