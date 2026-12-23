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

// Checks VkApp::setVolumeDepthOcclusion against the closed form of a uniform fog: an opaque
// square in the middle of a white fog cube, seen face on, is covered by 1 - exp(-k L) of fog
// with L the fog in front of it (half the cube) when the volume stops at solid surfaces, and L
// the whole cube when it does not. Where there is no solid the fog is the whole cube either way,
// a stretched volume (setVolumeTransform) stops at the same place, and so does a volume drawn
// through a post-process chain. Needs a Vulkan device and a display.

#include "VkApp.h"

#include <GLFW/glfw3.h>
#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace lightGraphics;

namespace
{
	constexpr std::uint32_t kSize = 256; // not below ~200: some window managers enforce a minimum width and resize a smaller window after the first frame
	constexpr float kExtinction = 0.7f; // per unit of the cube's own space

	void require(bool condition, const std::string& message)
	{
		if (!condition) throw std::runtime_error(message);
	}

	glm::vec3 pixel(const CapturedFrame& frame, std::uint32_t x, std::uint32_t y)
	{
		require(frame.ok && x < frame.width && y < frame.height, "capture failed: " + frame.error);
		const std::size_t i = (static_cast<std::size_t>(y) * frame.width + x) * 4;
		return glm::vec3(frame.rgba[i], frame.rgba[i + 1], frame.rgba[i + 2]) / 255.0f;
	}

	float toLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
	float toStored(float c) { return c <= 0.0031308f ? 12.92f * c : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f; }

	// White fog of opacity alpha over `behind`, blended as the swapchain blends.
	glm::vec3 fogOver(const glm::vec3& behind, float alpha, bool srgb)
	{
		glm::vec3 out;
		for (int c = 0; c < 3; ++c)
		{
			out[c] = srgb ? toStored(alpha + (1.0f - alpha) * toLinear(behind[c])) : alpha + (1.0f - alpha) * behind[c];
		}
		return out;
	}

	void expect(const glm::vec3& seen, const glm::vec3& wanted, const std::string& what)
	{
		const glm::vec3 d = glm::abs(seen - wanted) * 255.0f;
		std::cout << what << ": (" << seen.r * 255.0f << ", " << seen.g * 255.0f << ", " << seen.b * 255.0f << ") expected ("
			<< wanted.r * 255.0f << ", " << wanted.g * 255.0f << ", " << wanted.b * 255.0f << ")\n";
		require(d.r <= 4.0f && d.g <= 4.0f && d.b <= 4.0f, what + " is not the fog of the closed form");
	}
}

int main()
{
	try
	{
		VkApp app;
		app.init(kSize, kSize, "LVG volume depth occlusion integration test");
		app.setClearColor({0.1f, 0.15f, 0.3f, 1.0f});
		app.setCameraLookAt({0.0f, 0.0f, 4.0f}, {0.0f, 0.0f, 0.0f});

		// A white fog of density 1 everywhere in the cube [-1, 1]^3.
		Texture3DDescription texture;
		texture.width = texture.height = texture.depth = 8;
		texture.format = TextureFormat::RGBA8_UNORM;
		const std::vector<std::uint8_t> voxels(8 * 8 * 8 * 4, 255);
		VolumeRenderDescription description;
		description.volumeTexture = app.createTexture3D(texture, voxels.data(), voxels.size());
		description.transferFunction = app.createTransferFunction({{0.0f, glm::vec4(1.0f, 1.0f, 1.0f, 0.0f)}, {1.0f, glm::vec4(1.0f)}});
		description.volumeMin = glm::vec3(-1.0f);
		description.volumeMax = glm::vec3(1.0f);
		description.opacityScale = kExtinction;
		description.raymarchSteps = 256;
		description.enableJitter = false;
		description.enableEarlyTermination = false;
		description.opacityModel = VolumeOpacityModel::ExponentialExtinction;
		description.colorSource = VolumeColorSource::TextureRgba;
		description.referenceStepLength = 1.0f;
		description.normalizeOpacityByStepLength = true;
		const VolumeHandle volume = app.createVolume(description);

		// An opaque red square through the middle of the cube, facing the camera.
		MeshData square;
		for (const glm::vec2 corner : {glm::vec2(-0.4f, -0.4f), glm::vec2(0.4f, -0.4f), glm::vec2(0.4f, 0.4f), glm::vec2(-0.4f, 0.4f)})
		{
			MeshVertex vertex;
			vertex.position = glm::vec3(corner, 0.0f);
			vertex.normal = glm::vec3(0.0f, 0.0f, 1.0f);
			vertex.color = glm::vec4(0.9f, 0.1f, 0.1f, 1.0f);
			square.vertices.push_back(vertex);
		}
		square.indices = {0, 1, 2, 0, 2, 3};
		MaterialDescription material;
		material.shaderProgram.selection = ShaderSelection::VertexColorUnlit;
		material.cullMode = CullMode::None;
		app.drawMesh(app.createStaticMesh(square), Transform{}, app.createMaterial(material), {RenderLayer::Opaque, 0.0f});

		require(app.volumeDepthOcclusion(volume), "volumes stop at solid surfaces by default");
		const bool supported = app.volumeDepthOcclusionSupported();
		const bool srgb = app.swapchainIsSrgb();
		const float half = 1.0f - std::exp(-kExtinction * 1.0f), whole = 1.0f - std::exp(-kExtinction * 2.0f);
		// On the square, and beside it on the fog only (the window may not be square: from the capture's size).
		const auto onSquare = [](const CapturedFrame& f) { return pixel(f, f.width / 2, f.height / 2); };
		// Beside it: off the square (half a side 0.4 at distance 4) but inside the cube's back face (1 at distance 5), so the ray
		// crosses the whole depth of the cube (2 units, 1% more for its slant).
		const auto beside = [](const CapturedFrame& f) { return pixel(f, f.width / 2 + f.height / 8, f.height / 2); };

		CapturedFrame bare;
		struct Case
		{
			const char* name;
			std::function<void()> set;
			std::function<void(const CapturedFrame&)> check;
		};
		const std::vector<Case> cases{
			{"the square alone", [&] { app.hideVolume(volume); },
				[&](const CapturedFrame& f)
				{
					bare = f;
					const glm::vec3 square = onSquare(f), background = beside(f);
					std::cout << "square (" << square.r * 255.0f << ", " << square.g * 255.0f << ", " << square.b * 255.0f << "), background ("
						<< background.r * 255.0f << ", " << background.g * 255.0f << ", " << background.b * 255.0f << ")\n";
					require(square.r > square.g + 0.3f && background.b > square.b, "the red square must show in front of the background");
				}},
			{"stopping at the square",
				[&] { app.drawVolume(volume, {RenderLayer::Volume, 0.0f}); },
				[&](const CapturedFrame& f)
				{
					expect(onSquare(f), fogOver(onSquare(bare), supported ? half : whole, srgb), "the square under half the fog");
					expect(beside(f), fogOver(beside(bare), whole, srgb), "the background under all of it");
				}},
			{"not stopping",
				[&] { app.setVolumeDepthOcclusion(volume, false); },
				[&](const CapturedFrame& f)
				{
					require(!app.volumeDepthOcclusion(volume), "the setting reads back");
					expect(onSquare(f), fogOver(onSquare(bare), whole, srgb), "the square under all the fog");
				}},
			{"stretched and stopping",
				[&]
				{
					// Twice as deep along the view and moved aside a little: the square is still at the cube's middle, so half of
					// the cube's own depth is in front of it (the extinction is per unit of the cube's space).
					app.setVolumeDepthOcclusion(volume, true);
					app.setVolumeTransform(volume, glm::translate(glm::mat4(1.0f), {0.05f, 0.0f, 0.0f}) *
						glm::scale(glm::mat4(1.0f), {1.0f, 1.0f, 2.0f}));
				},
				[&](const CapturedFrame& f)
				{
					expect(onSquare(f), fogOver(onSquare(bare), supported ? half : whole, srgb), "the square under half the stretched fog");
				}},
			// With a post-process chain the scene is drawn into an RGBA16F target (other passes, other final layouts) and blended in
			// linear light; a pass-through chain stores those values, which an sRGB swapchain encodes.
			{"through a post-process chain, the square alone",
				[&]
				{
					app.hideVolume(volume);
					app.setVolumeTransform(volume, glm::mat4(1.0f));
					PostProcessChain chain;
					PostProcessPass pass;
					pass.fragmentShader = LVG_TEST_POST_PASSTHROUGH_SPV;
					pass.inputs.push_back({PostInputKind::SceneColor, 0, {}});
					chain.passes.push_back(pass);
					app.setPostProcess(chain);
				},
				[&](const CapturedFrame& f) { bare = f; }},
			{"through a post-process chain, stopping",
				[&] { app.drawVolume(volume, {RenderLayer::Volume, 0.0f}); },
				[&](const CapturedFrame& f)
				{
					expect(onSquare(f), fogOver(onSquare(bare), supported ? half : whole, srgb), "the square under half the fog, post-processed");
					expect(beside(f), fogOver(beside(bare), whole, srgb), "the background under all of it, post-processed");
				}}};

		std::size_t index = 0;
		int wait = 2;
		bool requested = false, haveFrame = false, failed = false;
		std::string failure;
		CapturedFrame frame;
		cases[0].set();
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
				std::cout << cases[index].name << "\n";
				if (const char* dump = std::getenv("LVG_TEST_DUMP"))
				{
					std::ofstream out(std::string(dump) + "-" + std::to_string(index) + ".ppm", std::ios::binary);
					out << "P6 " << frame.width << " " << frame.height << " 255\n";
					for (std::size_t i = 0; i + 3 < frame.rgba.size(); i += 4) out.write(reinterpret_cast<const char*>(&frame.rgba[i]), 3);
				}
				cases[index].check(frame);
				if (++index == cases.size())
				{
					glfwSetWindowShouldClose(app.getWindowPointer(), GLFW_TRUE);
					wait = 1000;
					return;
				}
				cases[index].set();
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
		require(index == cases.size(), "not every case ran");
		std::cout << "volume depth occlusion integration test passed" << (supported ? "" : " (no depth copy on this device)") << "\n";
		return EXIT_SUCCESS;
	}
	catch (const std::exception& error)
	{
		std::cerr << error.what() << "\n";
		return EXIT_FAILURE;
	}
}
