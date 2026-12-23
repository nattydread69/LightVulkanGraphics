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

// Checks ShaderProgramDescription::shadowVertexShader (3.13). Two quads cast shadows (DrawOptions::castsShadow) onto a wall that writes the
// light's visibility as a grey; the camera never sees the quads (their main vertex shader clips them away). The left quad's material has
// no shadow shader, so its shadow is where the quad is. The right-hand quad is at the middle, but its material's shadow shader moves it 1.5
// to the right: its shadow must fall there and the middle must stay lit. Needs a Vulkan device and a display.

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
	constexpr std::uint32_t kSize = 256; // not below ~200: some window managers enforce a minimum width and resize a smaller window after the first frame

	void require(bool condition, const std::string& message)
	{
		if (!condition) throw std::runtime_error(message);
	}

	MeshData quad(glm::vec3 centre, float half)
	{
		MeshData mesh;
		for (const glm::vec2 corner : {glm::vec2(-1.0f, -1.0f), glm::vec2(1.0f, -1.0f), glm::vec2(1.0f, 1.0f), glm::vec2(-1.0f, 1.0f)})
		{
			MeshVertex vertex;
			vertex.position = centre + glm::vec3(corner.x * half, corner.y * half, 0.0f);
			vertex.normal = glm::vec3(0.0f, 0.0f, 1.0f);
			mesh.vertices.push_back(vertex);
		}
		mesh.indices = {0, 1, 2, 0, 2, 3};
		return mesh;
	}
}

int main()
{
	try
	{
		VkApp app;
		app.init(kSize, kSize, "LVG shadow hook integration test");
		app.setClearColor({0.0f, 0.0f, 0.5f, 1.0f});
		app.setCameraLookAt({0.0f, 0.0f, 6.0f}, {0.0f, 0.0f, -2.0f});
		app.setCameraFov(60.0f);

		LightSource light;
		light.type = LightType::Directional;
		light.direction = glm::vec3(0.0f, 0.0f, -1.0f);
		light.castsShadow = true;
		light.shadowStrength = 1.0f;
		light.shadowOrthoSize = 6.0f;
		light.shadowNear = 0.1f;
		light.shadowFar = 20.0f;
		light.shadowMapSize = 1024;
		const size_t lightIndex = app.addLight(light);
		app.setLightShadowCenter(lightIndex, glm::vec3(0.0f, 0.0f, -1.0f));

		MaterialDescription receiverDescription;
		receiverDescription.shaderProgram.selection = ShaderSelection::CustomTextured;
		receiverDescription.shaderProgram.vertexShader = LVG_TEST_SHADOW_RECEIVER_VERT_SPV;
		receiverDescription.shaderProgram.fragmentShader = LVG_TEST_SHADOW_RECEIVER_FRAG_SPV;
		receiverDescription.cullMode = CullMode::None;
		const MaterialHandle receiver = app.createMaterial(receiverDescription);

		MaterialDescription plainDescription = receiverDescription;
		plainDescription.shaderProgram.vertexShader = LVG_TEST_SHADOW_CASTER_VERT_SPV;
		plainDescription.shaderProgram.fragmentShader = LVG_TEST_SHADOW_CASTER_FRAG_SPV;
		const MaterialHandle plain = app.createMaterial(plainDescription);

		MaterialDescription hookedDescription = plainDescription;
		hookedDescription.shaderProgram.shadowVertexShader = LVG_TEST_SHADOW_HOOK_VERT_SPV;
		const MaterialHandle hooked = app.createMaterial(hookedDescription);

		// A hook on a material that cannot have textures is refused.
		bool refused = false;
		try
		{
			MaterialDescription bad;
			bad.shaderProgram.selection = ShaderSelection::Custom;
			bad.shaderProgram.vertexShader = LVG_TEST_SHADOW_CASTER_VERT_SPV;
			bad.shaderProgram.fragmentShader = LVG_TEST_SHADOW_CASTER_FRAG_SPV;
			bad.shaderProgram.shadowVertexShader = LVG_TEST_SHADOW_HOOK_VERT_SPV;
			app.createMaterial(bad);
		}
		catch (const std::invalid_argument&)
		{
			refused = true;
		}
		require(refused, "a shadowVertexShader needs CustomTextured");

		DrawOptions casting{RenderLayer::Opaque, 0.0f};
		casting.castsShadow = true;
		app.drawMesh(app.createStaticMesh(quad({0.0f, 0.0f, -2.0f}, 12.0f)), Transform{}, receiver, {RenderLayer::Opaque, 1.0f});
		app.drawMesh(app.createStaticMesh(quad({-1.5f, 0.0f, 0.0f}, 0.5f)), Transform{}, plain, casting);
		app.drawMesh(app.createStaticMesh(quad({0.0f, 0.0f, 0.0f}, 0.5f)), Transform{}, hooked, casting);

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
				// The centre row, as lit (grey above 0.5 in the red channel) or shadowed. The wall's colour is red = visibility.
				std::string row;
				std::vector<std::pair<int, int>> dark; // runs of shadow
				int start = -1;
				const int y = static_cast<int>(frame.height / 2);
				for (int x = 0; x < static_cast<int>(frame.width); ++x)
				{
					const std::size_t i = (static_cast<std::size_t>(y) * frame.width + x) * 4;
					const bool lit = frame.rgba[i] > 128;
					row += lit ? '.' : '#';
					if (!lit && start < 0) start = x;
					if ((lit || x + 1 == static_cast<int>(frame.width)) && start >= 0)
					{
						dark.emplace_back(start, x - 1);
						start = -1;
					}
				}
				std::cout << row << "\n";
				require(dark.size() == 2, "two shadows: found " + std::to_string(dark.size()));
				const int middle = static_cast<int>(frame.width) / 2;
				const int firstCentre = (dark[0].first + dark[0].second) / 2;
				const int secondCentre = (dark[1].first + dark[1].second) / 2;
				require(firstCentre < middle - 8, "the plain caster's shadow is on the left");
				require(secondCentre > middle + 8, "the shadow of the caster with the hook moved to the right");
				require(frame.rgba[(static_cast<std::size_t>(y) * frame.width + middle) * 4] > 128, "the place the hooked quad is at stays lit");
				const int plainWidth = dark[0].second - dark[0].first;
				const int hookedWidth = dark[1].second - dark[1].first;
				require(std::abs(plainWidth - hookedWidth) <= 2, "both shadows are as wide as the quads");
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
		std::cout << "shadow hook integration test passed\n";
		return EXIT_SUCCESS;
	}
	catch (const std::exception& error)
	{
		std::cerr << error.what() << "\n";
		return EXIT_FAILURE;
	}
}
