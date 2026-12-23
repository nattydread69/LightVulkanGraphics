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

// Checks VkApp::setSceneVelocity (3.12): a custom material that writes `layout(location = 1) out vec2` into the scene's velocity target and
// reads `layout(location = 8) in vec3` (the vertex's previous position). A static mesh has no velocity; a dynamic mesh that is moved by
// updateDynamicMesh has, in the first frame drawn after the change, the screen motion of its vertices (towards where it was), proportional to
// the distance moved; the frame after that, and a mesh that was not changed, have none; several updates between two frames count from what the
// last frame drew. A post pass shows the velocity as a colour, read from a frame capture. Needs a Vulkan device and a display.

#include "VkApp.h"

#include <GLFW/glfw3.h>

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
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

	float toLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }

	// The velocity (uv units) at the middle of a capture, decoded from 0.5 + 6 v.
	glm::vec2 velocityAtCentre(const CapturedFrame& frame, bool srgb)
	{
		require(frame.ok, "capture failed: " + frame.error);
		const std::size_t i = (static_cast<std::size_t>(frame.height / 2) * frame.width + frame.width / 2) * 4;
		glm::vec2 v;
		for (int c = 0; c < 2; ++c)
		{
			float stored = frame.rgba[i + c] / 255.0f;
			v[c] = ((srgb ? toLinear(stored) : stored) - 0.5f) / 6.0f;
		}
		return v;
	}

	MeshData square(float centreX)
	{
		MeshData mesh;
		for (const glm::vec2 corner : {glm::vec2(-1.0f, -1.0f), glm::vec2(1.0f, -1.0f), glm::vec2(1.0f, 1.0f), glm::vec2(-1.0f, 1.0f)})
		{
			MeshVertex vertex;
			vertex.position = glm::vec3(corner.x + centreX, corner.y, 0.0f);
			vertex.normal = glm::vec3(0.0f, 0.0f, 1.0f);
			vertex.color = glm::vec4(1.0f);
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
		app.init(kSize, kSize, "LVG scene velocity integration test");
		app.setClearColor({0.1f, 0.15f, 0.3f, 1.0f});
		app.setCameraLookAt({0.0f, 0.0f, 4.0f}, {0.0f, 0.0f, 0.0f});
		const bool srgb = app.swapchainIsSrgb();

		MaterialHandle velocityMaterial;
		MeshHandle moving;
		// The chain and the velocity target are installed once the scene is finalised (as a running application does).
		const auto install = [&]
		{
		PostProcessChain chain;
		PostProcessPass pass;
		pass.fragmentShader = LVG_TEST_POST_VELOCITY_VIEW_SPV;
		pass.inputs.push_back({PostInputKind::SceneVelocity, 0, {}});
		chain.passes.push_back(pass);
		app.setSceneVelocity(true);
		app.setPostProcess(chain);
		require(app.sceneVelocityActive(), "the velocity target is on with a post chain");

		MaterialDescription material;
		material.shaderProgram.selection = ShaderSelection::Custom;
		material.shaderProgram.vertexShader = LVG_TEST_VELOCITY_MESH_VERT_SPV;
		material.shaderProgram.fragmentShader = LVG_TEST_VELOCITY_MESH_FRAG_SPV;
		material.cullMode = CullMode::None;
		velocityMaterial = app.createMaterial(material);

		moving = app.createDynamicMesh(4, 6);
		app.updateDynamicMesh(moving, square(0.0f));
		app.drawMesh(moving, Transform{}, velocityMaterial, {RenderLayer::Opaque, 0.0f});

		};

		struct Step
		{
			std::string name;
			std::function<void()> act; // between frames, just before the frame that is captured
			std::function<void(const glm::vec2&)> check;
		};
		float unit = 0.0f; // the velocity (uv units) of a move by 0.05
		const auto isZero = [](const glm::vec2& v) { return std::fabs(v.x) < 0.0008f && std::fabs(v.y) < 0.0008f; };
		std::vector<Step> steps{
			{"a mesh that has not moved has no velocity", [] {}, [&](const glm::vec2& v) { require(isZero(v), "velocity of a still mesh"); }},
			{"a move by 0.05 to the right", [&] { app.updateDynamicMesh(moving, square(0.05f)); },
				[&](const glm::vec2& v) {
					unit = v.x;
					std::cout << "velocity of a move by 0.05: " << v.x << ", " << v.y << "\n";
					require(unit < -0.003f && unit > -0.05f, "moving right gives a negative x velocity (towards where it was) of a sensible size");
					require(std::fabs(v.y) < 0.0008f, "no motion up or down");
				}},
			{"the frame after: nothing changed", [] {}, [&](const glm::vec2& v) { require(isZero(v), "velocity stays after the move"); }},
			{"a move by 0.1", [&] { app.updateDynamicMesh(moving, square(0.15f)); },
				[&](const glm::vec2& v) { require(std::fabs(v.x - 2.0f * unit) < std::fabs(unit) * 0.2f, "twice the distance, twice the velocity"); }},
			{"two updates between frames count from what the last frame drew",
				[&] {
					app.updateDynamicMesh(moving, square(0.175f));
					app.updateDynamicMesh(moving, square(0.225f));
				},
				[&](const glm::vec2& v) { require(std::fabs(v.x - 1.5f * unit) < std::fabs(unit) * 0.2f, "0.075 from the last drawn position"); }},
			{"and it settles again", [] {}, [&](const glm::vec2& v) { require(isZero(v), "velocity after the double update"); }}};

		std::size_t index = 0;
		int wait = 2;
		bool installed = false;
		bool requested = false, haveFrame = false, failed = false;
		std::string failure;
		CapturedFrame frame;
		app.setUpdateCallback([&](float)
		{
			try
			{
				if (wait > 0) { --wait; return; }
				if (!installed)
				{
					install();
					installed = true;
					wait = 4;
					return;
				}
				if (!requested)
				{
					// The change and the capture of the next frame come together.
					steps[index].act();
					app.requestFrameCapture([&](const CapturedFrame& f) { frame = f; haveFrame = true; });
					requested = true;
					return;
				}
				if (!haveFrame) return;
				std::cout << steps[index].name << "\n";
				const glm::vec2 seen = velocityAtCentre(frame, srgb);
				std::cout << "  centre velocity " << seen.x << ", " << seen.y << " (stored " << int(frame.rgba[(frame.height / 2 * frame.width + frame.width / 2) * 4]) << ")\n";
				steps[index].check(seen);
				if (++index == steps.size())
				{
					glfwSetWindowShouldClose(app.getWindowPointer(), GLFW_TRUE);
					wait = 1000;
					return;
				}
				requested = haveFrame = false;
				wait = 2;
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
		require(index == steps.size(), "not every step ran");
		std::cout << "scene velocity integration test passed\n";
		return EXIT_SUCCESS;
	}
	catch (const std::exception& error)
	{
		std::cerr << error.what() << "\n";
		return EXIT_FAILURE;
	}
}
