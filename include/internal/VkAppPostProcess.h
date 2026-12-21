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

#include "PostProcess.h"

#include <vulkan/vulkan.h>

#include <vector>

namespace lightGraphics
{
class VkApp;

namespace detail
{

// One colour target of the post-process chain (the scene target and the intermediate passes use the same layout).
struct PostTarget
{
	VkImage image = VK_NULL_HANDLE;
	VkDeviceMemory memory = VK_NULL_HANDLE;
	VkImageView view = VK_NULL_HANDLE;
	VkFramebuffer framebuffer = VK_NULL_HANDLE;
	std::uint32_t width = 0;
	std::uint32_t height = 0;
};

struct PostPassGpu
{
	VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
	VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
	VkPipeline pipeline = VK_NULL_HANDLE;
	VkDescriptorSet set = VK_NULL_HANDLE;    // for even frames
	VkDescriptorSet altSet = VK_NULL_HANDLE; // for odd frames (the same as `set` unless the chain keeps history)
	PostTarget target; // unused for the last pass, which draws into the swapchain
	PostTarget historyTarget; // the other of the two targets of a keepHistory pass (even frames write `target`, odd ones this)
};

// Per-VkApp post-processing state (a side table, like the frame capture state, so VkApp.h stays small).
struct PostState
{
	bool requested = false;
	PostProcessChain chain;

	VkRenderPass intermediatePass = VK_NULL_HANDLE; // RGBA16F colour, read afterwards by later passes
	VkRenderPass finalPass = VK_NULL_HANDLE;        // swapchain colour, the GUI draws in it
	PostTarget scene;                               // the scene's colour target (its framebuffer is the swapchain-image framebuffer)
	VkImageView depthView = VK_NULL_HANDLE;         // depth aspect only, for sampling
	std::vector<VkFramebuffer> finalFramebuffers;   // one per swapchain image
	std::vector<PostPassGpu> passes;
	VkDescriptorPool pool = VK_NULL_HANDLE;
	VkSampler linear = VK_NULL_HANDLE;
	VkSampler nearest = VK_NULL_HANDLE;
	bool anyHistory = false;
	std::uint64_t frame = 0; // frames recorded since the resources were made
};

PostState& postState(const VkApp* app);
void forgetPostState(const VkApp* app);

} // namespace detail
} // namespace lightGraphics
