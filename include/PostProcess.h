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

#pragma once

#include "VolumeRendering.h"

#include <cstdint>
#include <string>
#include <vector>

namespace lightGraphics
{

// 3.8: post-processing. By default the scene is drawn straight into the swapchain image. With a post-process chain installed
// (VkApp::setPostProcess) the scene is drawn into a floating-point colour target (RGBA16F, linear, not clamped) with its depth
// kept readable, then every pass of the chain draws a full-screen triangle with an application fragment shader that samples the
// scene and the earlier passes. The last pass writes the swapchain image and the GUI is drawn on top of it, so tone mapping,
// colour grading, bloom, ambient occlusion from the depth buffer and the like are ordinary fragment shaders.
//
// A pass's inputs are combined image samplers in descriptor set 0, input i at binding i. Its vertex shader is built in
// (shaders/fullscreen.vert; `layout(location = 0) in vec2 uv`, (0, 0) at the top left). The fragment shader has one colour output.

enum class PostInputKind
{
	// The scene's colour target: linear RGBA16F. Linear filtering.
	SceneColor,
	// The scene's depth buffer: the depth value in .r, 0 at the near plane and 1 at the far plane (Vulkan depth, not linear). Nearest
	// filtering, as depth formats do not promise linear filtering.
	SceneDepth,
	// The output of an earlier pass of the chain (`pass`, which must be smaller than this pass's index): RGBA16F, linear filtering.
	PassOutput,
	// 3.10: the output of pass `pass` as it was the previous frame (history for temporal anti-aliasing and other accumulation). That pass
	// must have `keepHistory`; it may be this pass, a later one or an earlier one. Before the first frame, after the swapchain is
	// recreated and after the chain is replaced, the history is transparent black (RGBA 0, so alpha 0 marks "no history").
	PassHistory,
	// 3.12: the scene's velocity target (VkApp::setSceneVelocity): RG16F, nearest filtering. The motion of each pixel's surface since the previous
	// frame beyond the camera's: (previous position - current position) in the units of the pass's uv (so `uv + velocity` is where the surface was),
	// written by materials whose fragment shader has `layout(location = 1) out vec2` (see docs/materials_and_compute.md); 0 where nothing writes.
	SceneVelocity,
	// An application texture from createTexture2D (sampled with that texture's own filter and addressing). It must stay alive while
	// the chain is installed. Use RGBA32_SFLOAT textures with Nearest filtering for tables read with texelFetch.
	Texture
};

struct PostInput
{
	PostInputKind kind = PostInputKind::SceneColor;
	std::uint32_t pass = 0;
	Texture2DHandle texture {};
};

struct PostProcessPass
{
	// Path of the compiled SPIR-V fragment shader (the same kind of file CustomTextured materials use).
	std::string fragmentShader;
	// Size of this pass's output target relative to the swapchain (0.0625..1, for example 0.5 for a half-resolution blur). Ignored for
	// the last pass, which always writes the swapchain image.
	float scale = 1.0f;
	// 3.10: keep this pass's output of the previous frame readable as PostInputKind::PassHistory (the pass gets two targets that swap every
	// frame). Not allowed on the last pass, which writes the swapchain.
	bool keepHistory = false;
	// At most kMaxPostInputs inputs.
	std::vector<PostInput> inputs;
};

struct PostProcessChain
{
	std::vector<PostProcessPass> passes;
};

constexpr std::size_t kMaxPostProcessPasses = 16;
constexpr std::size_t kMaxPostInputs = 8;

// The reason a chain cannot be installed, or an empty string if it can: no passes, too many passes or inputs, an empty shader path, a
// scale outside range, a PassOutput that is not an earlier pass, a Texture input without a handle. Needs no device.
inline std::string validatePostProcessChain(const PostProcessChain& chain)
{
	if (chain.passes.empty())
	{
		return "a post-process chain needs at least one pass";
	}
	if (chain.passes.size() > kMaxPostProcessPasses)
	{
		return "a post-process chain has at most " + std::to_string(kMaxPostProcessPasses) + " passes";
	}
	for (std::size_t i = 0; i < chain.passes.size(); ++i)
	{
		const PostProcessPass& pass = chain.passes[i];
		const std::string name = "post-process pass " + std::to_string(i);
		if (pass.fragmentShader.empty())
		{
			return name + " has no fragment shader";
		}
		if (pass.inputs.size() > kMaxPostInputs)
		{
			return name + " has more than " + std::to_string(kMaxPostInputs) + " inputs";
		}
		if (pass.keepHistory && i + 1 == chain.passes.size())
		{
			return name + " keeps history but is the last pass, which writes the swapchain";
		}
		if (i + 1 < chain.passes.size() && !(pass.scale >= 0.0625f && pass.scale <= 1.0f))
		{
			return name + " has a scale outside 0.0625..1";
		}
		for (const PostInput& input : pass.inputs)
		{
			if (input.kind == PostInputKind::PassOutput && input.pass >= i)
			{
				return name + " reads the output of a pass that does not come before it";
			}
			if (input.kind == PostInputKind::PassHistory && (input.pass >= chain.passes.size() || !chain.passes[input.pass].keepHistory))
			{
				return name + " reads the history of a pass that does not keep it";
			}
			if (input.kind == PostInputKind::Texture && !input.texture.isValid())
			{
				return name + " has a texture input without a texture";
			}
		}
	}
	return {};
}

} // namespace lightGraphics
