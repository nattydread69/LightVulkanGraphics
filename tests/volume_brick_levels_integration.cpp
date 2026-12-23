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

// Two levels of detail in one bricked texture: level 1 alone must look like the halved
// volume, level 0 on top like the full one, and evicting level 0 falls back again.
// Needs a Vulkan device and a display.

#include "VkApp.h"

#include <GLFW/glfw3.h>

#include <algorithm>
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
	constexpr std::uint32_t kBrick = 16;

	struct Grid
	{
		glm::uvec3 size{0u};
		std::vector<std::uint16_t> data;
		std::uint16_t at(std::int64_t x, std::int64_t y, std::int64_t z) const
		{
			x = std::clamp<std::int64_t>(x, 0, size.x - 1);
			y = std::clamp<std::int64_t>(y, 0, size.y - 1);
			z = std::clamp<std::int64_t>(z, 0, size.z - 1);
			return data[(static_cast<std::size_t>(z) * size.y + y) * size.x + x];
		}
	};

	// Fine stripes on a shell, so the two levels look different.
	Grid fullVolume()
	{
		Grid g{{96, 80, 64}, {}};
		for (std::uint32_t z = 0; z < g.size.z; ++z)
			for (std::uint32_t y = 0; y < g.size.y; ++y)
				for (std::uint32_t x = 0; x < g.size.x; ++x)
				{
					const glm::vec3 p = (glm::vec3(x, y, z) + 0.5f) / glm::vec3(g.size) * 2.0f - 1.0f;
					const float r = glm::length(p);
					const float stripe = (x + y) % 4 < 2 ? 1.0f : 0.2f;
					g.data.push_back(r > 0.45f && r < 0.8f ? static_cast<std::uint16_t>(60000.0f * stripe) : 0);
				}
		return g;
	}

	Grid halved(const Grid& from)
	{
		Grid g{(from.size + glm::uvec3(1u)) / 2u, {}};
		for (std::uint32_t z = 0; z < g.size.z; ++z)
			for (std::uint32_t y = 0; y < g.size.y; ++y)
				for (std::uint32_t x = 0; x < g.size.x; ++x)
				{
					std::uint32_t sum = 0;
					for (std::uint32_t i = 0; i < 8; ++i) sum += from.at(2 * x + (i & 1), 2 * y + ((i >> 1) & 1), 2 * z + (i >> 2));
					g.data.push_back(static_cast<std::uint16_t>(sum / 8));
				}
		return g;
	}

	void require(bool condition, const std::string& message)
	{
		if (!condition) throw std::runtime_error(message);
	}

	double difference(const CapturedFrame& a, const CapturedFrame& b)
	{
		require(a.ok && b.ok && a.rgba.size() == b.rgba.size(), "captures must match in size");
		double sum = 0.0;
		for (std::size_t i = 0; i < a.rgba.size(); ++i) sum += std::abs(static_cast<int>(a.rgba[i]) - static_cast<int>(b.rgba[i]));
		return sum / static_cast<double>(a.rgba.size());
	}

	// Uploads every brick of `level` (the volume at that level is `g`); returns how many.
	std::size_t uploadLevel(VkApp& app, BrickedTextureHandle bricks, std::uint32_t level, const Grid& g)
	{
		const glm::uvec3 n = app.brickGrid(bricks, level);
		const std::uint32_t p = kBrick + 2;
		std::vector<std::vector<std::uint16_t>> storage;
		std::vector<BrickUpload> uploads;
		for (std::uint32_t z = 0; z < n.z; ++z)
			for (std::uint32_t y = 0; y < n.y; ++y)
				for (std::uint32_t x = 0; x < n.x; ++x)
				{
					std::vector<std::uint16_t> brick;
					for (std::uint32_t k = 0; k < p; ++k)
						for (std::uint32_t j = 0; j < p; ++j)
							for (std::uint32_t i = 0; i < p; ++i)
								brick.push_back(g.at(static_cast<std::int64_t>(x * kBrick + i) - 1,
									static_cast<std::int64_t>(y * kBrick + j) - 1, static_cast<std::int64_t>(z * kBrick + k) - 1));
					storage.push_back(std::move(brick));
					uploads.push_back({{x, y, z}, nullptr, static_cast<std::size_t>(p) * p * p * 2});
				}
		for (std::size_t i = 0; i < uploads.size(); ++i) uploads[i].data = storage[i].data();
		require(app.uploadBricks(bricks, level, uploads) == uploads.size(), "every brick of a level should be placed");
		return uploads.size();
	}
}

int main()
{
	try
	{
		VkApp app;
		app.init(256, 256, "LVG brick level integration test");
		app.setCameraLookAt({1.3f, 0.9f, 3.0f}, {0.0f, 0.0f, 0.0f});

		const Grid full = fullVolume();
		const Grid coarse = halved(full);
		auto texture = [&](const Grid& g) {
			Texture3DDescription d;
			d.width = g.size.x; d.height = g.size.y; d.depth = g.size.z;
			d.format = TextureFormat::R16_UNORM;
			return app.createTexture3D(d, g.data.data(), g.data.size() * 2);
		};

		BrickedTextureDescription description;
		description.voxels = full.size;
		description.brickSize = kBrick;
		description.atlasBricks = {8, 8, 4};
		const BrickedTextureHandle pyramid = app.createBrickedTexture(description, 2);
		require(app.brickGrid(pyramid) == glm::uvec3(6, 5, 4) && app.brickGrid(pyramid, 1) == glm::uvec3(3, 3, 2), "level grids");
		bool rejected = false;
		try { (void)app.isBrickResident(pyramid, 2, {0, 0, 0}); } catch (const std::invalid_argument&) { rejected = true; }
		require(rejected, "a level that does not exist is rejected");

		const TransferFunctionHandle transfer = app.createTransferFunction(TransferFunctionPreset::SoftNeutralFog);
		VolumeRenderDescription volume;
		volume.volumeTexture = texture(full);
		volume.transferFunction = transfer;
		volume.raymarchSteps = 200;
		volume.opacityScale = 3.0f;
		const VolumeHandle plainFull = app.createVolume(volume);
		volume.volumeTexture = texture(coarse);
		const VolumeHandle plainCoarse = app.createVolume(volume);
		volume.volumeTexture = app.brickedAtlas(pyramid);
		const VolumeHandle bricked = app.createVolume(volume);
		app.setVolumeBricks(bricked, pyramid);
		auto show = [&](VolumeHandle which) {
			for (VolumeHandle v : {plainFull, plainCoarse, bricked}) app.hideVolume(v);
			app.drawVolume(which, {RenderLayer::Volume, 0.0f});
		};

		std::vector<glm::uvec3> half;
		for (std::uint32_t z = 0; z < 4; ++z)
			for (std::uint32_t y = 0; y < 5; ++y)
				for (std::uint32_t x = 0; x < 3; ++x) half.push_back({x, y, z});

		// Each stage sets something up; its frame is stored under the same index.
		const std::vector<std::function<void()>> stages{
			[&] { show(plainFull); },
			[&] { show(plainCoarse); },
			[&] { uploadLevel(app, pyramid, 1, coarse); show(bricked); },
			[&] { uploadLevel(app, pyramid, 0, full); },
			[&] { app.evictBricks(pyramid, 0, half); },
			[&] { app.evictAllBricks(pyramid); uploadLevel(app, pyramid, 1, coarse); }};
		std::vector<CapturedFrame> frames(stages.size());
		std::size_t stage = 0;
		int wait = 2;
		bool requested = false, haveFrame = false, failed = false;
		std::string failure;
		stages[0]();
		app.setUpdateCallback([&](float)
		{
			try
			{
				if (wait > 0) { --wait; return; }
				if (!requested)
				{
					app.requestFrameCapture([&](const CapturedFrame& f) { frames[stage] = f; haveFrame = true; });
					requested = true;
					return;
				}
				if (!haveFrame) return;
				if (++stage == stages.size())
				{
					glfwSetWindowShouldClose(app.getWindowPointer(), GLFW_TRUE);
					wait = 1000;
					return;
				}
				stages[stage]();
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
		require(stage == stages.size(), "not every stage ran");

		const double levels = difference(frames[0], frames[1]);
		std::cout << "full vs halved " << levels << "; level 1 only vs halved " << difference(frames[2], frames[1])
			<< "; level 0 vs full " << difference(frames[3], frames[0]) << "; mixed vs full " << difference(frames[4], frames[0])
			<< ", vs halved " << difference(frames[4], frames[1]) << "; fallback vs halved " << difference(frames[5], frames[1]) << "\n";
		require(levels > 0.3, "the test scene must tell the levels apart");
		require(difference(frames[2], frames[1]) < levels * 0.15, "level 1 alone must look like the halved volume");
		require(difference(frames[3], frames[0]) < levels * 0.15, "level 0 must take over from level 1");
		require(difference(frames[4], frames[0]) > levels * 0.1 && difference(frames[4], frames[1]) > levels * 0.1,
			"half of level 0 evicted gives a mixture");
		require(difference(frames[5], frames[1]) < levels * 0.15, "level 1 again");
		std::cout << "brick level integration test passed\n";
		return EXIT_SUCCESS;
	}
	catch (const std::exception& error)
	{
		std::cerr << error.what() << "\n";
		return EXIT_FAILURE;
	}
}
