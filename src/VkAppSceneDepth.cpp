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

// Volumes that stop at solid surfaces: the scene depth copied for the ray marcher in the
// middle of the scene pass. See include/internal/VkAppSceneDepth.h for the scheme.

#include "VkApp.h"
#include "VkAppSceneDepth.h"
#include "VkAppPostProcess.h"

#include <array>
#include <map>
#include <mutex>
#include <stdexcept>

namespace lightGraphics
{
namespace detail
{
namespace
{
	std::mutex& sceneDepthMutex()
	{
		static std::mutex mutex;
		return mutex;
	}

	std::map<const VkApp*, SceneDepthState>& sceneDepthStates()
	{
		static std::map<const VkApp*, SceneDepthState> states;
		return states;
	}
} // namespace

SceneDepthState& sceneDepthState(const VkApp* app)
{
	// std::map never moves its elements, so the reference outlives the lock; one VkApp is used
	// from one thread.
	std::lock_guard<std::mutex> lock(sceneDepthMutex());
	return sceneDepthStates()[app];
}

// The scene pass's subpass dependencies (createRenderPass()). Render passes are compatible only
// with identical dependencies, so the split passes use these too.
std::array<VkSubpassDependency, 2> scenePassDependencies(bool post)
{
	// Order the attachments' load-op clears and layout transitions after what came
	// before them. Without this the implicit external dependency starts at
	// TOP_OF_PIPE, so:
	//  - the swapchain image's transition did not wait for the image-acquired
	//    semaphore, which drawFrame() waits on at COLOR_ATTACHMENT_OUTPUT (validation:
	//    SYNC-HAZARD-WRITE-AFTER-READ against vkAcquireNextImageKHR);
	//  - the depth image, shared by every frame in flight, could be cleared while the
	//    previous frame's depth tests still ran.
	VkSubpassDependency dependency{};
	dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
	dependency.dstSubpass = 0;
	dependency.srcStageMask =
		VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
		(post ? static_cast<VkPipelineStageFlags>(VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT) : 0u); // the previous frame's post-process passes still read the targets
	dependency.dstStageMask =
		VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
	dependency.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	dependency.dstAccessMask =
		VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

	// And at the end: the colour writes and the final transition to PRESENT_SRC are made
	// available to the transfer stage, so a frame capture recorded after the pass
	// (recordFrameCapture()) can chain on them. (The implicit end dependency stops at
	// BOTTOM_OF_PIPE, which nothing later can chain on.) Presentation itself is ordered
	// by the render-finished semaphore, whose signal covers the whole command buffer.
	VkSubpassDependency endDependency{};
	endDependency.srcSubpass = 0;
	endDependency.dstSubpass = VK_SUBPASS_EXTERNAL;
	endDependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	endDependency.dstStageMask = post ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT;
	endDependency.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	endDependency.dstAccessMask = post ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_TRANSFER_READ_BIT;
	if (post)
	{
		// The chain samples the colour target and the depth buffer.
		endDependency.srcStageMask |= VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
		endDependency.srcAccessMask |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	}
	return {dependency, endDependency};
}

void forgetSceneDepth(const VkApp* app)
{
	std::lock_guard<std::mutex> lock(sceneDepthMutex());
	sceneDepthStates().erase(app);
}
} // namespace detail

namespace
{
	void check(VkResult result, const char* what)
	{
		if (result != VK_SUCCESS)
		{
			throw std::runtime_error(what);
		}
	}

	// Every aspect of a depth image, as its layout transitions need.
	VkImageAspectFlags imageAspects(bool stencil)
	{
		VkImageAspectFlags aspects = VK_IMAGE_ASPECT_DEPTH_BIT;
		if (stencil)
		{
			aspects |= VK_IMAGE_ASPECT_STENCIL_BIT;
		}
		return aspects;
	}

	void imageBarrier(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect,
		VkImageLayout from, VkImageLayout to, VkAccessFlags srcAccess, VkAccessFlags dstAccess,
		VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage)
	{
		VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
		barrier.oldLayout = from;
		barrier.newLayout = to;
		barrier.srcAccessMask = srcAccess;
		barrier.dstAccessMask = dstAccess;
		barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.image = image;
		barrier.subresourceRange = {aspect, 0, 1, 0, 1};
		vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
	}
} // namespace

bool VkApp::sceneDepthFormatSupported()
{
	detail::SceneDepthState& state = detail::sceneDepthState(this);
	const VkFormat format = findDepthFormat();
	if (!state.checked || state.format != format)
	{
		VkFormatProperties properties{};
		vkGetPhysicalDeviceFormatProperties(physicalDevice_, format, &properties);
		const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
			VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
			VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
		state.supported = (properties.optimalTilingFeatures & needed) == needed;
		state.format = format;
		state.checked = true;
	}
	return state.supported;
}

bool VkApp::volumeDepthOcclusionSupported() const
{
	const detail::SceneDepthState& state = detail::sceneDepthState(this);
	return state.supported && state.firstPass != VK_NULL_HANDLE;
}

void VkApp::setVolumeDepthOcclusion(VolumeHandle handle, bool enabled)
{
	if (handle.index >= volumes_.size() || !volumes_[handle.index].alive ||
		volumes_[handle.index].generation != handle.generation)
	{
		throw std::invalid_argument("Volume handle is invalid or stale");
	}
	detail::SceneDepthState& state = detail::sceneDepthState(this);
	if (enabled)
	{
		state.ignoring.erase(handle.index);
	}
	else
	{
		state.ignoring.insert(handle.index);
	}
}

bool VkApp::volumeDepthOcclusion(VolumeHandle handle) const
{
	if (handle.index >= volumes_.size() || !volumes_[handle.index].alive ||
		volumes_[handle.index].generation != handle.generation)
	{
		throw std::invalid_argument("Volume handle is invalid or stale");
	}
	return detail::sceneDepthState(this).ignoring.count(handle.index) == 0;
}

// Called at the end of createDepthResources(), so after createRenderPass(), whenever the
// swapchain-sized resources are (re)made: the two passes and the depth copy.
void VkApp::createSceneDepthResources()
{
	destroySceneDepthResources(false);
	if (!sceneDepthFormatSupported())
	{
		return;
	}
	detail::SceneDepthState& state = detail::sceneDepthState(this);
	const bool post = postProcessActive();
	const VkFormat depthFormat = state.format;
	const VkImageLayout colourFinal = post ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	const VkImageLayout depthFinal = post ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

	// The attachments of createRenderPass(), which these passes must stay compatible with (same
	// formats and sample counts; load/store operations and layouts may differ).
	VkAttachmentDescription colour{};
	colour.format = post ? VK_FORMAT_R16G16B16A16_SFLOAT : swapChainImageFormat_;
	colour.samples = VK_SAMPLE_COUNT_1_BIT;
	colour.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	colour.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	VkAttachmentDescription depth{};
	depth.format = depthFormat;
	depth.samples = VK_SAMPLE_COUNT_1_BIT;
	depth.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	depth.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	VkAttachmentReference colourRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
	VkAttachmentReference depthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
	// 3.12: with the velocity target the scene pass has a second colour output (attachment 2); these passes keep it the same.
	const bool velocity = sceneVelocityActive();
	const std::array<VkAttachmentReference, 2> colourRefs{colourRef, VkAttachmentReference{2, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}};
	VkSubpassDescription subpass{};
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = velocity ? 2u : 1u;
	subpass.pColorAttachments = colourRefs.data();
	subpass.pDepthStencilAttachment = &depthRef;

	const std::array<VkSubpassDependency, 2> dependencies = detail::scenePassDependencies(post);
	const auto makePass = [&](const VkAttachmentDescription& c, const VkAttachmentDescription& d, VkAttachmentDescription v, VkRenderPass& pass)
	{
		const std::array<VkAttachmentDescription, 3> attachments{c, d, v};
		VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
		info.attachmentCount = velocity ? 3u : 2u;
		info.pAttachments = attachments.data();
		info.subpassCount = 1;
		info.pSubpasses = &subpass;
		info.dependencyCount = static_cast<std::uint32_t>(dependencies.size());
		info.pDependencies = dependencies.data();
		check(vkCreateRenderPass(device_, &info, nullptr, &pass), "Failed to create a scene depth render pass");
	};

	// The first part clears like the scene pass and leaves both targets in their attachment layouts
	// (no transition at its end; splitForSceneDepth() synchronises with barriers of its own).
	{
		VkAttachmentDescription c = colour;
		c.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
		c.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		c.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		c.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		VkAttachmentDescription d = depth;
		d.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
		d.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		d.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		d.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
		VkAttachmentDescription v = detail::velocityAttachment();
		v.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		makePass(c, d, v, state.firstPass);
	}
	// The second part loads both and ends as the scene pass does.
	{
		VkAttachmentDescription c = colour;
		c.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
		c.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		c.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		c.finalLayout = colourFinal;
		VkAttachmentDescription d = depth;
		d.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
		d.storeOp = post ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
		d.initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
		d.finalLayout = depthFinal;
		VkAttachmentDescription v = detail::velocityAttachment();
		v.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
		v.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		makePass(c, d, v, state.resumePass);
	}

	// The copy: depth only, sampled with nearest filtering at whole pixels.
	createImage(swapChainExtent_.width, swapChainExtent_.height, depthFormat, VK_IMAGE_TILING_OPTIMAL,
		VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
		state.image, state.memory, VK_SAMPLE_COUNT_1_BIT);
	state.view = createImageView(state.image, depthFormat, VK_IMAGE_ASPECT_DEPTH_BIT);
	VkCommandBuffer cmd = beginSingleTimeCommands();
	imageBarrier(cmd, state.image, imageAspects(hasStencilComponent(depthFormat)),
		VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, VK_ACCESS_SHADER_READ_BIT,
		VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
	endSingleTimeCommands(cmd);
	state.setStale = true;
}

void VkApp::destroySceneDepthResources(bool everything)
{
	detail::SceneDepthState& state = detail::sceneDepthState(this);
	if (device_ != VK_NULL_HANDLE)
	{
		if (state.firstPass != VK_NULL_HANDLE) vkDestroyRenderPass(device_, state.firstPass, nullptr);
		if (state.resumePass != VK_NULL_HANDLE) vkDestroyRenderPass(device_, state.resumePass, nullptr);
		if (state.view != VK_NULL_HANDLE) vkDestroyImageView(device_, state.view, nullptr);
		if (state.image != VK_NULL_HANDLE) vkDestroyImage(device_, state.image, nullptr);
		if (state.memory != VK_NULL_HANDLE) vkFreeMemory(device_, state.memory, nullptr);
	}
	state.firstPass = state.resumePass = VK_NULL_HANDLE;
	state.view = VK_NULL_HANDLE;
	state.image = VK_NULL_HANDLE;
	state.memory = VK_NULL_HANDLE;
	state.setStale = true;
	state.splitPending = state.copied = false;
	if (!everything)
	{
		return;
	}
	if (device_ != VK_NULL_HANDLE)
	{
		if (state.set != VK_NULL_HANDLE && textureDescriptorPool_ != VK_NULL_HANDLE)
			vkFreeDescriptorSets(device_, textureDescriptorPool_, 1, &state.set);
		if (state.sampler != VK_NULL_HANDLE) vkDestroySampler(device_, state.sampler, nullptr);
		if (state.setLayout != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(device_, state.setLayout, nullptr);
	}
	detail::forgetSceneDepth(this);
}

VkDescriptorSetLayout VkApp::sceneDepthSetLayout()
{
	detail::SceneDepthState& state = detail::sceneDepthState(this);
	if (state.setLayout == VK_NULL_HANDLE)
	{
		VkDescriptorSetLayoutBinding binding{};
		binding.binding = 0;
		binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		binding.descriptorCount = 1;
		binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
		VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
		info.bindingCount = 1;
		info.pBindings = &binding;
		check(vkCreateDescriptorSetLayout(device_, &info, nullptr, &state.setLayout),
			"Failed to create the scene depth descriptor set layout");
	}
	return state.setLayout;
}

// Set 2 of the volume pipeline: the depth copy, or (no copy on this device) the white default
// texture, which reads as depth 1 -- nothing in the way. The shader reads it only in frames that
// made a copy (flag bit 8), but the set must always be valid.
VkDescriptorSet VkApp::sceneDepthDescriptor()
{
	detail::SceneDepthState& state = detail::sceneDepthState(this);
	if (state.set == VK_NULL_HANDLE)
	{
		const VkDescriptorSetLayout layout = sceneDepthSetLayout();
		VkDescriptorSetAllocateInfo allocation{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
		allocation.descriptorPool = textureDescriptorPool_;
		allocation.descriptorSetCount = 1;
		allocation.pSetLayouts = &layout;
		check(vkAllocateDescriptorSets(device_, &allocation, &state.set), "Failed to allocate the scene depth descriptor set");
		state.setStale = true;
	}
	if (state.setStale)
	{
		if (state.sampler == VK_NULL_HANDLE)
		{
			VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
			sampler.magFilter = sampler.minFilter = VK_FILTER_NEAREST;
			sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
			sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
			sampler.maxLod = 0.0f;
			check(vkCreateSampler(device_, &sampler, nullptr, &state.sampler), "Failed to create the scene depth sampler");
		}
		VkDescriptorImageInfo image{};
		if (state.view != VK_NULL_HANDLE)
		{
			image = {state.sampler, state.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
		}
		else if (defaultTexture_)
		{
			image = {defaultTexture_->sampler, defaultTexture_->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
		}
		else
		{
			throw std::runtime_error("sceneDepthDescriptor: no image to bind");
		}
		VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
		write.dstSet = state.set;
		write.dstBinding = 0;
		write.descriptorCount = 1;
		write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		write.pImageInfo = &image;
		vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
		state.setStale = false;
	}
	return state.set;
}

bool VkApp::volumeStopsAtSceneDepth(const VolumeResource& volume) const
{
	return volume.alive && volume.visible &&
		renderLayerOrdinal(volume.drawOptions.layer) < renderLayerOrdinal(RenderLayer::Overlay) &&
		detail::sceneDepthState(this).ignoring.count(static_cast<std::uint32_t>(&volume - volumes_.data())) == 0;
}

// The render pass a frame's scene pass begins with: the first part when a volume will stop at
// solid surfaces (the frame is then split before it), otherwise the scene pass.
VkRenderPass VkApp::beginSceneDepthFrame()
{
	detail::SceneDepthState& state = detail::sceneDepthState(this);
	state.splitPending = false;
	state.copied = false;
	if (state.firstPass == VK_NULL_HANDLE || state.resumePass == VK_NULL_HANDLE || volumePipeline_ == VK_NULL_HANDLE)
	{
		return renderPass_;
	}
	for (const VolumeResource& volume : volumes_)
	{
		if (volumeStopsAtSceneDepth(volume) && volume.proxyMesh.index < customMeshes_.size())
		{
			state.splitPending = true;
			return state.firstPass;
		}
	}
	return renderPass_;
}

// Ends the first part, copies the depth and begins the second part, once per frame.
void VkApp::splitForSceneDepth(VkCommandBuffer cmd, std::uint32_t imageIndex)
{
	detail::SceneDepthState& state = detail::sceneDepthState(this);
	if (!state.splitPending)
	{
		return;
	}
	state.splitPending = false;
	vkCmdEndRenderPass(cmd);

	// The depth: from its attachment layout to the copy, once the depth tests have written it.
	const VkImageAspectFlags depthAspects = imageAspects(hasStencilComponent(state.format));
	imageBarrier(cmd, depthImage_, depthAspects,
		VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
		VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
	// The copy was last read by the previous frame's volumes.
	imageBarrier(cmd, state.image, depthAspects,
		VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
		VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
	VkImageCopy region{};
	region.srcSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
	region.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
	region.extent = {swapChainExtent_.width, swapChainExtent_.height, 1};
	vkCmdCopyImage(cmd, depthImage_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		state.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
	imageBarrier(cmd, state.image, depthAspects,
		VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
		VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
	// The depth back to its attachment layout for the second part, after the copy has read it;
	// and the first part's colour writes before the second part's blending reads them.
	imageBarrier(cmd, depthImage_, depthAspects,
		VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
		0, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
		VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT);
	VkMemoryBarrier colourWrites{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
	colourWrites.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	colourWrites.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
		0, 1, &colourWrites, 0, nullptr, 0, nullptr);

	VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
	begin.renderPass = state.resumePass;
	begin.framebuffer = swapChainFramebuffers_[imageIndex];
	begin.renderArea.offset = {0, 0};
	begin.renderArea.extent = swapChainExtent_;
	vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
	VkViewport viewport{0.0f, 0.0f, static_cast<float>(swapChainExtent_.width),
		static_cast<float>(swapChainExtent_.height), 0.0f, 1.0f};
	vkCmdSetViewport(cmd, 0, 1, &viewport);
	VkRect2D scissor{{0, 0}, swapChainExtent_};
	vkCmdSetScissor(cmd, 0, 1, &scissor);
	state.copied = true;
}

// A frame that began with the first part is always split, so it ends in the scene pass's
// layouts even if no volume was drawn after all.
void VkApp::finishSceneDepthFrame(VkCommandBuffer cmd, std::uint32_t imageIndex)
{
	splitForSceneDepth(cmd, imageIndex);
}

} // namespace lightGraphics
