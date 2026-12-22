#version 450

// scene_velocity_integration_test: the scene velocity as a colour, 0.5 + 6 * velocity (uv units), so the test can read it from a frame capture.
layout(set = 0, binding = 0) uniform sampler2D sceneVelocity;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;

void main()
{
	vec2 v = texture(sceneVelocity, uv).rg;
	outColor = vec4(0.5 + 6.0 * v, 0.0, 1.0);
}
