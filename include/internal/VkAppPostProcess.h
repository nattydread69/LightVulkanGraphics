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
#include "VkApp.h"

#include <vulkan/vulkan.h>

#include <array>
#include <unordered_map>
#include <unordered_set>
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

// 3.12: the previous-frame vertex positions of a custom mesh (side table keyed by the mesh's index; see VkAppVolume.cpp).
struct PreviousMesh
{
	Buffer buffer;           // dynamic meshes only; a static mesh's previous positions are its own vertex buffer
	VkDeviceSize bytes = 0;
	bool updatedSinceFrame = false; // updateDynamicMesh ran since the last frame was recorded (the buffer then holds the pre-update vertices)
	bool matches = false;           // the buffer holds exactly the current vertices (no change since it was copied)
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
	// 3.12 velocity: asked for by setSceneVelocity, the second colour target of the scene pass, the previous-position side table.
	bool independentBlend = false; // the device has (and was created with) the independentBlend feature
	bool velocityRequested = false;
	PostTarget velocity;
	std::unordered_map<std::uint32_t, PreviousMesh> previousMeshes;
	std::unordered_set<VkPipeline> previousStreamPipelines; // material pipelines whose vertex input has the previous-position stream
	bool anyHistory = false;
	std::uint64_t frame = 0; // frames recorded since the resources were made
};

// The blend state of the scene pass's colour targets: the given one for the colour, and (velocity on) a second with no blending that writes
// nothing unless `velocityMask` says so (materials whose shader writes the velocity).
struct SceneBlend
{
	std::array<VkPipelineColorBlendAttachmentState, 2> attachments{};
	std::uint32_t count = 1;
};
inline SceneBlend sceneBlend(const VkPipelineColorBlendAttachmentState& colour, bool velocity, VkColorComponentFlags velocityMask = 0)
{
	SceneBlend result;
	result.attachments[0] = colour;
	if (velocity)
	{
		result.attachments[1] = {};
		result.attachments[1].colorWriteMask = velocityMask;
		result.count = 2;
	}
	return result;
}

// The velocity target as a scene-pass attachment: RG16F, cleared, kept, handed to the post passes for sampling.
inline VkAttachmentDescription velocityAttachment()
{
	VkAttachmentDescription a{};
	a.format = VK_FORMAT_R16G16_SFLOAT;
	a.samples = VK_SAMPLE_COUNT_1_BIT;
	a.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	a.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	a.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	return a;
}

PostState& postState(const VkApp* app);
void forgetPostState(const VkApp* app);

} // namespace detail
} // namespace lightGraphics
