// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Light Vulkan Graphics
// Copyright (C) 2026 Dr. Nathanael John Inkson
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU Lesser General Public License as published
// by the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU Lesser General Public License for more details.
//
// You should have received a copy of the GNU Lesser General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

// Checks ShaderSelection::SceneLit against the closed form of its lighting. A wall faces the camera and a directional light shines straight
// at it: the wall's left half is untextured and its right half has a texture. A small mesh, also SceneLit, casts a shadow onto the left half.
// Lit pixels must be (ambient + light) * colour, shadowed ones ambient * colour. Needs a Vulkan device and a display.

#include "VkApp.h"

#include <GLFW/glfw3.h>

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace lightGraphics;

namespace
{
	constexpr std::uint32_t kSize = 256; // not below ~200: some window managers enforce a minimum width

	void require(bool condition, const std::string& message)
	{
		if (!condition) throw std::runtime_error(message);
	}

	MeshData quad(glm::vec3 centre, float halfWidth, float halfHeight, glm::vec3 colour)
	{
		MeshData mesh;
		for (const glm::vec2 corner : {glm::vec2(-1.0f, -1.0f), glm::vec2(1.0f, -1.0f), glm::vec2(1.0f, 1.0f), glm::vec2(-1.0f, 1.0f)})
		{
			MeshVertex vertex;
			vertex.position = centre + glm::vec3(corner.x * halfWidth, corner.y * halfHeight, 0.0f);
			vertex.normal = glm::vec3(0.0f, 0.0f, 1.0f);
			vertex.color = glm::vec4(colour, 1.0f);
			vertex.uv = corner * 0.5f + 0.5f;
			mesh.vertices.push_back(vertex);
		}
		mesh.indices = {0, 1, 2, 0, 2, 3};
		return mesh;
	}

	float srgbEncode(float c)
	{
		return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
	}
}

int main()
{
	try
	{
		VkApp app;
		app.init(kSize, kSize, "LVG scene lit integration test");
		app.setClearColor({0.0f, 0.0f, 0.0f, 1.0f});
		app.setCameraLookAt({0.0f, 0.0f, 6.0f}, {0.0f, 0.0f, 0.0f});
		app.setCameraFov(60.0f);
		app.clearLights(); // only the light below
		app.setAmbientLight(glm::vec3(0.2f));

		LightSource light;
		light.type = LightType::Directional;
		light.direction = glm::vec3(0.0f, 0.0f, -1.0f);
		light.color = glm::vec3(1.0f);
		light.intensity = 0.5f;
		light.castsShadow = true;
		light.shadowStrength = 1.0f;
		light.shadowOrthoSize = 6.0f;
		light.shadowNear = 0.1f;
		light.shadowFar = 20.0f;
		light.shadowMapSize = 1024;
		const size_t lightIndex = app.addLight(light);
		app.setLightShadowCenter(lightIndex, glm::vec3(0.0f));

		MaterialDescription description;
		description.shaderProgram.selection = ShaderSelection::SceneLit;
		description.cullMode = CullMode::None;
		const MaterialHandle plain = app.createMaterial(description);

		Texture2DDescription textureDescription;
		textureDescription.width = textureDescription.height = 1;
		textureDescription.format = Texture2DFormat::RGBA8_UNORM;
		textureDescription.generateMipmaps = false;
		const std::uint8_t green[4] = {0, 255, 0, 255};
		description.textures[0] = app.createTexture2D(textureDescription, green, sizeof(green));
		const MaterialHandle textured = app.createMaterial(description);

		const glm::vec3 colour(0.8f, 0.4f, 0.2f);
		app.drawMesh(app.createStaticMesh(quad({-4.0f, 0.0f, 0.0f}, 4.0f, 6.0f, colour)), Transform{}, plain);
		app.drawMesh(app.createStaticMesh(quad({4.0f, 0.0f, 0.0f}, 4.0f, 6.0f, colour)), Transform{}, textured);
		// The caster stands in front of the left half, high enough that the camera looks past it at its shadow (which is straight behind it).
		DrawOptions casting;
		casting.castsShadow = true;
		app.drawMesh(app.createStaticMesh(quad({-1.5f, 0.0f, 3.0f}, 0.4f, 0.4f, colour)), Transform{}, plain, casting);

		int wait = 6;
		bool requested = false, haveFrame = false, failed = false;
		std::string failure;
		CapturedFrame frame;
		app.setUpdateCallback([&](float)
		{
			try
			{
				if (wait > 0) { --wait; return; }
				if (!requested)
				{
					app.requestFrameCapture([&](const CapturedFrame& f) { frame = f; haveFrame = true; });
					requested = true;
					return;
				}
				if (!haveFrame) return;
				require(frame.ok, "capture failed: " + frame.error);
				// Pixel of a point of the wall (z = 0, camera 6 away).
				const float halfExtent = 6.0f * std::tan(glm::radians(30.0f));
				const float aspect = static_cast<float>(frame.width) / static_cast<float>(frame.height);
				auto expectAt = [&](float x, float y, glm::vec3 linear, const std::string& what)
				{
					const auto px = static_cast<std::size_t>((x / (halfExtent * aspect) * 0.5f + 0.5f) * static_cast<float>(frame.width));
					const auto py = static_cast<std::size_t>((0.5f - y / halfExtent * 0.5f) * static_cast<float>(frame.height));
					const std::size_t i = (py * frame.width + px) * 4;
					for (int c = 0; c < 3; ++c)
					{
						const float value = app.swapchainIsSrgb() ? srgbEncode(linear[c]) : linear[c];
						const int expected = static_cast<int>(std::lround(value * 255.0f));
						require(std::abs(expected - static_cast<int>(frame.rgba[i + c])) <= 2, what + ", channel " + std::to_string(c) +
							": expected " + std::to_string(expected) + ", found " + std::to_string(static_cast<int>(frame.rgba[i + c])));
					}
				};
				expectAt(-2.6f, 1.5f, 0.7f * colour, "lit wall");
				// The shadow covers x in [-1.9, -1.1]; seen from the camera the caster itself covers twice those coordinates.
				expectAt(-1.5f, 0.0f, 0.2f * colour, "shadowed wall");
				expectAt(2.0f, 1.0f, 0.7f * colour * glm::vec3(0.0f, 1.0f, 0.0f), "textured wall");
				glfwSetWindowShouldClose(app.getWindowPointer(), GLFW_TRUE);
				wait = 1000;
			}
			catch (const std::exception& error)
			{
				failed = true;
				failure = error.what();
				glfwSetWindowShouldClose(app.getWindowPointer(), GLFW_TRUE);
				wait = 1000;
			}
		});
		app.finalizeScene();
		app.run();
		if (failed) { std::cerr << failure << "\n"; return EXIT_FAILURE; }
		require(haveFrame, "no frame was captured");
		std::cout << "scene lit integration test passed\n";
		return EXIT_SUCCESS;
	}
	catch (const std::exception& error)
	{
		std::cerr << error.what() << "\n";
		return EXIT_FAILURE;
	}
}
