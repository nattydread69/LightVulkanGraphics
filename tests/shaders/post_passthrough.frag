#version 450

// The scene colour as it is: volume_depth_occlusion_integration_test draws through a post-process chain with it. Linear values,
// which an sRGB swapchain encodes and a UNORM one stores as they are; the test expects either.
layout(set = 0, binding = 0) uniform sampler2D sceneColor;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;

void main()
{
	outColor = vec4(texture(sceneColor, uv).rgb, 1.0);
}
