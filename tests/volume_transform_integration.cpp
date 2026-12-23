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

// Checks VkApp::setVolumeTransform against what the same picture looks like when the camera
// moves instead: rotating (or shifting) volume, clip plane and camera together changes
// nothing, and mirroring all three mirrors the image. Needs a Vulkan device and a display.

#include "VkApp.h"

#include <GLFW/glfw3.h>
#include <glm/gtc/matrix_transform.hpp>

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
	constexpr std::uint32_t kSide = 48;

	void require(bool condition, const std::string& message)
	{
		if (!condition) throw std::runtime_error(message);
	}

	// Mean absolute difference of the colour channels; b optionally read right to left.
	double difference(const CapturedFrame& a, const CapturedFrame& b, bool mirrored)
	{
		require(a.ok && b.ok && a.width == b.width && a.height == b.height, "captures must match in size");
		double sum = 0.0;
		for (std::uint32_t y = 0; y < a.height; ++y)
			for (std::uint32_t x = 0; x < a.width; ++x)
				for (std::uint32_t c = 0; c < 3; ++c)
				{
					const std::uint32_t bx = mirrored ? a.width - 1 - x : x;
					sum += std::abs(static_cast<int>(a.rgba[(y * a.width + x) * 4 + c]) -
						static_cast<int>(b.rgba[(y * a.width + bx) * 4 + c]));
				}
		return sum / (static_cast<double>(a.width) * a.height * 3.0);
	}
}

int main()
{
	try
	{
		VkApp app;
		app.init(256, 256, "LVG volume transform integration test");

		// Three blobs of different sizes: no symmetry to hide a wrong transform behind.
		std::vector<std::uint16_t> data(kSide * kSide * kSide);
		for (std::uint32_t z = 0; z < kSide; ++z)
			for (std::uint32_t y = 0; y < kSide; ++y)
				for (std::uint32_t x = 0; x < kSide; ++x)
				{
					const glm::vec3 p = (glm::vec3(x, y, z) + 0.5f) / static_cast<float>(kSide);
					const bool inside = glm::length(p - glm::vec3(0.25f, 0.3f, 0.3f)) < 0.2f ||
						glm::length(p - glm::vec3(0.75f, 0.6f, 0.4f)) < 0.15f ||
						glm::length(p - glm::vec3(0.4f, 0.75f, 0.75f)) < 0.1f;
					data[(z * kSide + y) * kSide + x] = inside ? 50000 : 0;
				}
		Texture3DDescription texture;
		texture.width = texture.height = texture.depth = kSide;
		texture.format = TextureFormat::R16_UNORM;

		VolumeRenderDescription description;
		description.volumeTexture = app.createTexture3D(texture, data.data(), data.size() * sizeof(std::uint16_t));
		description.transferFunction = app.createTransferFunction(TransferFunctionPreset::SoftNeutralFog);
		description.volumeMin = {-1.0f, -0.8f, -0.6f};
		description.volumeMax = {1.0f, 0.8f, 0.6f};
		description.raymarchSteps = 200;
		description.opacityScale = 4.0f;
		description.clipping.clipPlaneEnabled = true;
		description.clipping.clipPlaneNormal = glm::normalize(glm::vec3(1.0f, 0.2f, 0.4f));
		description.clipping.clipPlaneOffset = 0.3f;
		const VolumeHandle volume = app.createVolume(description);
		app.drawVolume(volume, {RenderLayer::Volume, 0.0f});

		// Misuse is rejected.
		for (const glm::mat4& bad : {glm::mat4(0.0f), glm::scale(glm::mat4(1.0f), {1.0f, 0.0f, 1.0f}),
			glm::perspective(1.0f, 1.0f, 0.1f, 10.0f)})
		{
			bool threw = false;
			try { app.setVolumeTransform(volume, bad); } catch (const std::invalid_argument&) { threw = true; }
			require(threw, "a non-affine or singular transform must be rejected");
		}

		struct Case { const char* name; glm::mat4 transform; bool mirrored; };
		const std::vector<Case> cases{
			{"identity", glm::mat4(1.0f), false},
			{"quarter turn", glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), {0.0f, 1.0f, 0.0f}), false},
			{"oblique turn", glm::rotate(glm::mat4(1.0f), glm::radians(37.0f), {0.0f, 1.0f, 0.0f}), false},
			{"translation", glm::translate(glm::mat4(1.0f), {0.4f, -0.3f, 0.2f}), false},
			{"mirror", glm::scale(glm::mat4(1.0f), {-1.0f, 1.0f, 1.0f}), true},
			{"identity again", glm::mat4(1.0f), false}};

		const glm::vec3 eye(1.3f, 0.9f, 3.0f);
		const auto place = [&](const glm::mat4& t)
		{
			const glm::mat3 linear(t);
			const glm::vec3 shift(t[3]);
			VolumeRenderDescription moved = description;
			// World-space clip plane carried along (the transforms here are rigid or mirrors).
			moved.clipping.clipPlaneNormal = linear * description.clipping.clipPlaneNormal;
			moved.clipping.clipPlaneOffset += glm::dot(moved.clipping.clipPlaneNormal, shift);
			app.updateVolume(volume, moved);
			app.setVolumeTransform(volume, t);
			app.setCameraLookAt(linear * eye + shift, shift);
		};

		std::size_t index = 0;
		int wait = 2;
		bool requested = false, haveFrame = false, failed = false;
		std::string failure;
		CapturedFrame reference, frame;
		place(cases[0].transform);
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
				if (index == 0)
				{
					reference = frame;
				}
				else
				{
					const double d = difference(reference, frame, cases[index].mirrored);
					std::cout << cases[index].name << ": mean |diff| " << d << "\n";
					require(d < 1.0, std::string("transformed render differs: ") + cases[index].name);
					if (cases[index].mirrored)
					{
						const double unmirrored = difference(reference, frame, false);
						std::cout << "  (unmirrored " << unmirrored << ")\n";
						require(unmirrored > 0.2, "the test scene must be visible and not symmetric");
					}
				}
				if (++index == cases.size())
				{
					glfwSetWindowShouldClose(app.getWindowPointer(), GLFW_TRUE);
					wait = 1000;
					return;
				}
				place(cases[index].transform);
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
		std::cout << "volume transform integration test passed\n";
		return EXIT_SUCCESS;
	}
	catch (const std::exception& error)
	{
		std::cerr << error.what() << "\n";
		return EXIT_FAILURE;
	}
}
