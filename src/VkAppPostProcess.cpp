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

// Post-processing (3.8): the scene is drawn into a floating-point target and a chain of full-screen passes turns it into the
// swapchain image. See PostProcess.h for the public description and VkApp::createRenderPass() for the scene pass.

#include "VkApp.h"
#include "VkAppPostProcess.h"

#include <algorithm>
#include <array>
#include <mutex>
#include <stdexcept>
#include <unordered_map>

namespace lightGraphics
{

namespace detail
{
	namespace
	{
		std::mutex& postMutex()
		{
			static std::mutex m;
			return m;
		}
		std::unordered_map<const VkApp*, PostState>& postStates()
		{
			static std::unordered_map<const VkApp*, PostState> states;
			return states;
		}
	}

	PostState& postState(const VkApp* app)
	{
		std::lock_guard<std::mutex> lock(postMutex());
		return postStates()[app];
	}

	void forgetPostState(const VkApp* app)
	{
		std::lock_guard<std::mutex> lock(postMutex());
		postStates().erase(app);
	}
}

namespace
{
	void check(VkResult result, const char* what)
	{
		if (result != VK_SUCCESS)
		{
			throw std::runtime_error(std::string(what) + " (VkResult " + std::to_string(static_cast<int>(result)) + ")");
		}
	}

	constexpr VkFormat kPostFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
}

bool VkApp::postProcessActive() const
{
	const detail::PostState& state = detail::postState(this);
	return state.requested && !state.chain.passes.empty();
}

std::uint64_t VkApp::postProcessFrame() const
{
	return detail::postState(this).frame;
}

VkRenderPass VkApp::uiRenderPass() const
{
	const detail::PostState& state = detail::postState(this);
	return postProcessActive() && state.finalPass != VK_NULL_HANDLE ? state.finalPass : renderPass_;
}

void VkApp::setPostProcess(const PostProcessChain& chain)
{
	assertOwnerThread("setPostProcess");
	const std::string error = validatePostProcessChain(chain);
	if (!error.empty())
	{
		throw std::invalid_argument(error);
	}
	if (device_ != VK_NULL_HANDLE)
	{
		const VkFormat depthFormat = findDepthFormat();
		VkFormatProperties props{};
		vkGetPhysicalDeviceFormatProperties(physicalDevice_, depthFormat, &props);
		VkFormatProperties colourProps{};
		vkGetPhysicalDeviceFormatProperties(physicalDevice_, kPostFormat, &colourProps);
		const VkFormatFeatureFlags colourNeeds = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
			VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
		if ((props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) == 0)
		{
			throw std::runtime_error("post-processing needs a depth format that can be sampled; this device's depth format cannot");
		}
		if ((colourProps.optimalTilingFeatures & colourNeeds) != colourNeeds)
		{
			throw std::runtime_error("post-processing needs a renderable, filterable RGBA16F format; this device has none");
		}
	}
	{
		detail::PostState& state = detail::postState(this);
		state.chain = chain;
		state.requested = true;
	}
	if (device_ != VK_NULL_HANDLE && swapChain_ != VK_NULL_HANDLE)
	{
		recreateSwapChain();
	}
}

void VkApp::clearPostProcess()
{
	assertOwnerThread("clearPostProcess");
	{
		detail::PostState& state = detail::postState(this);
		if (!state.requested)
		{
			return;
		}
		state.requested = false;
		state.chain = {};
	}
	if (device_ != VK_NULL_HANDLE && swapChain_ != VK_NULL_HANDLE)
	{
		recreateSwapChain();
	}
}

bool VkApp::sceneVelocityActive() const
{
	return detail::postState(this).velocityRequested && postProcessActive();
}

void VkApp::setSceneVelocity(bool enabled)
{
	assertOwnerThread("setSceneVelocity");
	if (enabled && device_ != VK_NULL_HANDLE)
	{
		if (!detail::postState(this).independentBlend)
		{
			throw std::runtime_error("scene velocity needs the independentBlend device feature; this device has none");
		}
		VkFormatProperties props{};
		vkGetPhysicalDeviceFormatProperties(physicalDevice_, VK_FORMAT_R16G16_SFLOAT, &props);
		const VkFormatFeatureFlags needs = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
		if ((props.optimalTilingFeatures & needs) != needs)
		{
			throw std::runtime_error("scene velocity needs a renderable, sampleable RG16F format; this device has none");
		}
	}
	{
		detail::PostState& state = detail::postState(this);
		if (state.velocityRequested == enabled)
		{
			return;
		}
		state.velocityRequested = enabled;
		// The previous-position copies of dynamic meshes start again (their bookkeeping assumes they were kept up to date).
		if (device_ != VK_NULL_HANDLE)
		{
			vkDeviceWaitIdle(device_);
		}
		for (auto& entry : state.previousMeshes)
		{
			destroyBuffer(device_, entry.second.buffer);
		}
		state.previousMeshes.clear();
	}
	if (postProcessActive() && device_ != VK_NULL_HANDLE && swapChain_ != VK_NULL_HANDLE)
	{
		recreateSwapChain();
	}
}

// The colour target the scene pass draws into, and what the passes need before the framebuffers are made.
void VkApp::createPostSceneTargets()
{
	if (!postProcessActive())
	{
		return;
	}
	detail::PostState& state = detail::postState(this);
	const std::uint32_t w = swapChainExtent_.width;
	const std::uint32_t h = swapChainExtent_.height;
	createImage(w, h, kPostFormat, VK_IMAGE_TILING_OPTIMAL,
		VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
		state.scene.image, state.scene.memory);
	state.scene.view = createImageView(state.scene.image, kPostFormat, VK_IMAGE_ASPECT_COLOR_BIT);
	state.scene.width = w;
	state.scene.height = h;
	if (sceneVelocityActive())
	{
		createImage(w, h, VK_FORMAT_R16G16_SFLOAT, VK_IMAGE_TILING_OPTIMAL,
			VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
			state.velocity.image, state.velocity.memory);
		state.velocity.view = createImageView(state.velocity.image, VK_FORMAT_R16G16_SFLOAT, VK_IMAGE_ASPECT_COLOR_BIT);
		state.velocity.width = w;
		state.velocity.height = h;
	}
	// The depth image is created with VK_IMAGE_USAGE_SAMPLED_BIT in this mode (createDepthResources()).
	state.depthView = createImageView(depthImage_, findDepthFormat(), VK_IMAGE_ASPECT_DEPTH_BIT);
}

void VkApp::createPostPasses()
{
	if (!postProcessActive())
	{
		return;
	}
	detail::PostState& state = detail::postState(this);
	const std::vector<PostProcessPass>& passes = state.chain.passes;
	state.frame = 0;
	state.anyHistory = std::any_of(passes.begin(), passes.end(), [](const PostProcessPass& p) { return p.keepHistory; });

	// Render passes: intermediate targets are read by later passes; the final pass presents (and takes the GUI).
	auto makePass = [&](VkFormat format, VkImageLayout finalLayout, bool toTransfer) {
		VkAttachmentDescription color{};
		color.format = format;
		color.samples = VK_SAMPLE_COUNT_1_BIT;
		color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; // every pixel is written by the full-screen triangle
		color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
		color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
		color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
		color.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		color.finalLayout = finalLayout;
		VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
		VkSubpassDescription sub{};
		sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
		sub.colorAttachmentCount = 1;
		sub.pColorAttachments = &ref;
		// Begin: wait for the previous frame's reads of this target (and, for the swapchain, for its acquisition).
		VkSubpassDependency begin{};
		begin.srcSubpass = VK_SUBPASS_EXTERNAL;
		begin.dstSubpass = 0;
		begin.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
		begin.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
		begin.srcAccessMask = 0;
		begin.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		// End: later passes sample the target; the presented image is handed to the transfer stage for frame capture.
		VkSubpassDependency end{};
		end.srcSubpass = 0;
		end.dstSubpass = VK_SUBPASS_EXTERNAL;
		end.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
		end.dstStageMask = toTransfer ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
		end.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		end.dstAccessMask = toTransfer ? VK_ACCESS_TRANSFER_READ_BIT : VK_ACCESS_SHADER_READ_BIT;
		const std::array<VkSubpassDependency, 2> deps{begin, end};
		VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
		info.attachmentCount = 1;
		info.pAttachments = &color;
		info.subpassCount = 1;
		info.pSubpasses = &sub;
		info.dependencyCount = static_cast<std::uint32_t>(deps.size());
		info.pDependencies = deps.data();
		VkRenderPass pass = VK_NULL_HANDLE;
		check(vkCreateRenderPass(device_, &info, nullptr, &pass), "post-process: vkCreateRenderPass");
		return pass;
	};
	state.intermediatePass = makePass(kPostFormat, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, false);
	state.finalPass = makePass(swapChainImageFormat_, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, true);

	for (VkImageView view : swapChainImageViews_)
	{
		VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
		info.renderPass = state.finalPass;
		info.attachmentCount = 1;
		info.pAttachments = &view;
		info.width = swapChainExtent_.width;
		info.height = swapChainExtent_.height;
		info.layers = 1;
		VkFramebuffer fb = VK_NULL_HANDLE;
		check(vkCreateFramebuffer(device_, &info, nullptr, &fb), "post-process: vkCreateFramebuffer");
		state.finalFramebuffers.push_back(fb);
	}

	// Samplers: linear clamp for colour, nearest clamp for depth.
	auto makeSampler = [&](VkFilter filter) {
		VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
		info.magFilter = filter;
		info.minFilter = filter;
		info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
		info.addressModeU = info.addressModeV = info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		info.maxLod = 0.0f;
		VkSampler sampler = VK_NULL_HANDLE;
		check(vkCreateSampler(device_, &info, nullptr, &sampler), "post-process: vkCreateSampler");
		return sampler;
	};
	state.linear = makeSampler(VK_FILTER_LINEAR);
	state.nearest = makeSampler(VK_FILTER_NEAREST);

	std::uint32_t totalInputs = 0;
	for (const PostProcessPass& pass : passes)
	{
		totalInputs += static_cast<std::uint32_t>(pass.inputs.size());
	}
	const std::uint32_t copies = state.anyHistory ? 2u : 1u; // one descriptor set per frame parity when targets swap
	VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, std::max(1u, totalInputs * copies)};
	VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
	poolInfo.maxSets = static_cast<std::uint32_t>(passes.size()) * copies;
	poolInfo.poolSizeCount = 1;
	poolInfo.pPoolSizes = &poolSize;
	check(vkCreateDescriptorPool(device_, &poolInfo, nullptr, &state.pool), "post-process: vkCreateDescriptorPool");

	const std::vector<char> vertexCode = readFile(findShaderPath("fullscreen.vert.spv"));
	state.passes.assign(passes.size(), {});
	// The targets of every pass first: a pass may read the history of a later one.
	for (std::size_t i = 0; i < passes.size(); ++i)
	{
		const PostProcessPass& pass = passes[i];
		detail::PostPassGpu& gpu = state.passes[i];
		const bool last = i + 1 == passes.size();
		if (!last)
		{
			auto makeTarget = [&](detail::PostTarget& target) {
				target.width = std::max(1u, static_cast<std::uint32_t>(static_cast<float>(swapChainExtent_.width) * pass.scale));
				target.height = std::max(1u, static_cast<std::uint32_t>(static_cast<float>(swapChainExtent_.height) * pass.scale));
				createImage(target.width, target.height, kPostFormat, VK_IMAGE_TILING_OPTIMAL,
					VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
					target.image, target.memory);
				target.view = createImageView(target.image, kPostFormat, VK_IMAGE_ASPECT_COLOR_BIT);
				VkFramebufferCreateInfo fbInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
				fbInfo.renderPass = state.intermediatePass;
				fbInfo.attachmentCount = 1;
				fbInfo.pAttachments = &target.view;
				fbInfo.width = target.width;
				fbInfo.height = target.height;
				fbInfo.layers = 1;
				check(vkCreateFramebuffer(device_, &fbInfo, nullptr, &target.framebuffer), "post-process: vkCreateFramebuffer");
			};
			makeTarget(gpu.target);
			if (pass.keepHistory)
			{
				makeTarget(gpu.historyTarget);
				// The history is read before it is ever written: both targets start as transparent black in the layout the passes expect.
				VkCommandBuffer cmd = beginSingleTimeCommands();
				for (detail::PostTarget* target : {&gpu.target, &gpu.historyTarget})
				{
					VkImageMemoryBarrier toClear{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
					toClear.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
					toClear.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
					toClear.srcQueueFamilyIndex = toClear.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
					toClear.image = target->image;
					toClear.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
					toClear.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
					vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &toClear);
					const VkClearColorValue zero{};
					vkCmdClearColorImage(cmd, target->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &toClear.subresourceRange);
					VkImageMemoryBarrier toRead = toClear;
					toRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
					toRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
					toRead.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
					toRead.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
					vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &toRead);
				}
				endSingleTimeCommands(cmd);
			}
		}
	}
	for (std::size_t i = 0; i < passes.size(); ++i)
	{
		const PostProcessPass& pass = passes[i];
		detail::PostPassGpu& gpu = state.passes[i];
		const bool last = i + 1 == passes.size();

		// Descriptor set 0: the inputs.
		std::vector<VkDescriptorSetLayoutBinding> bindings(pass.inputs.size());
		for (std::size_t b = 0; b < bindings.size(); ++b)
		{
			bindings[b].binding = static_cast<std::uint32_t>(b);
			bindings[b].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			bindings[b].descriptorCount = 1;
			bindings[b].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
		}
		VkDescriptorSetLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
		layoutInfo.bindingCount = static_cast<std::uint32_t>(bindings.size());
		layoutInfo.pBindings = bindings.data();
		check(vkCreateDescriptorSetLayout(device_, &layoutInfo, nullptr, &gpu.setLayout), "post-process: vkCreateDescriptorSetLayout");
		// One set per frame parity when targets swap: even frames write `target` and read the history from `historyTarget`, odd frames the other way.
		auto fillSet = [&](VkDescriptorSet& set, std::uint32_t parity) {
			VkDescriptorSetAllocateInfo allocInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
			allocInfo.descriptorPool = state.pool;
			allocInfo.descriptorSetCount = 1;
			allocInfo.pSetLayouts = &gpu.setLayout;
			check(vkAllocateDescriptorSets(device_, &allocInfo, &set), "post-process: vkAllocateDescriptorSets");
			// The target a pass writes in a frame of this parity, or (previous) the one it wrote the frame before.
			auto viewOf = [&](std::uint32_t index, bool previous) {
				const detail::PostPassGpu& g = state.passes[index];
				const bool second = (parity != 0) != previous;
				return second && passes[index].keepHistory ? g.historyTarget.view : g.target.view;
			};
			std::vector<VkDescriptorImageInfo> images(pass.inputs.size());
			for (std::size_t b = 0; b < images.size(); ++b)
			{
				const PostInput& input = pass.inputs[b];
				switch (input.kind)
				{
				case PostInputKind::SceneColor:
					images[b] = {state.linear, state.scene.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
					break;
				case PostInputKind::SceneDepth:
					images[b] = {state.nearest, state.depthView, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
					break;
				case PostInputKind::SceneVelocity:
					if (state.velocity.view == VK_NULL_HANDLE)
					{
						throw std::invalid_argument("a post-process pass reads the scene velocity but VkApp::setSceneVelocity(true) was not called");
					}
					images[b] = {state.nearest, state.velocity.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
					break;
				case PostInputKind::PassOutput:
					images[b] = {state.linear, viewOf(input.pass, false), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
					break;
				case PostInputKind::PassHistory:
					images[b] = {state.linear, viewOf(input.pass, true), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
					break;
				case PostInputKind::Texture:
				{
					VkImageView view = VK_NULL_HANDLE;
					VkSampler sampler = VK_NULL_HANDLE;
					if (!texture2DBinding(input.texture, view, sampler))
					{
						throw std::invalid_argument("a post-process texture input is not a live texture");
					}
					images[b] = {sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
					break;
				}
				}
			}
			std::vector<VkWriteDescriptorSet> writes(images.size());
			for (std::size_t b = 0; b < writes.size(); ++b)
			{
				writes[b] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
				writes[b].dstSet = set;
				writes[b].dstBinding = static_cast<std::uint32_t>(b);
				writes[b].descriptorCount = 1;
				writes[b].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
				writes[b].pImageInfo = &images[b];
			}
			if (!writes.empty())
			{
				vkUpdateDescriptorSets(device_, static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
			}
		};
		fillSet(gpu.set, 0);
		if (state.anyHistory)
		{
			fillSet(gpu.altSet, 1);
		}
		else
		{
			gpu.altSet = gpu.set;
		}

		VkPipelineLayoutCreateInfo plInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
		plInfo.setLayoutCount = 1;
		plInfo.pSetLayouts = &gpu.setLayout;
		check(vkCreatePipelineLayout(device_, &plInfo, nullptr, &gpu.pipelineLayout), "post-process: vkCreatePipelineLayout");

		const std::vector<char> fragmentCode = readFile(pass.fragmentShader);
		auto module = [&](const std::vector<char>& code) {
			VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
			info.codeSize = code.size();
			info.pCode = reinterpret_cast<const std::uint32_t*>(code.data());
			VkShaderModule m = VK_NULL_HANDLE;
			check(vkCreateShaderModule(device_, &info, nullptr, &m), "post-process: vkCreateShaderModule");
			return m;
		};
		VkShaderModule vert = module(vertexCode);
		VkShaderModule frag = VK_NULL_HANDLE;
		try
		{
			frag = module(fragmentCode);
		}
		catch (...)
		{
			vkDestroyShaderModule(device_, vert, nullptr);
			throw;
		}
		std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
		stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
		stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
		stages[0].module = vert;
		stages[0].pName = "main";
		stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
		stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
		stages[1].module = frag;
		stages[1].pName = "main";
		VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
		VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
		assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
		VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
		viewport.viewportCount = 1;
		viewport.scissorCount = 1;
		VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
		raster.polygonMode = VK_POLYGON_MODE_FILL;
		raster.cullMode = VK_CULL_MODE_NONE;
		raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
		raster.lineWidth = 1.0f;
		VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
		multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
		VkPipelineColorBlendAttachmentState blend{};
		blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
		VkPipelineColorBlendStateCreateInfo colorBlend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
		colorBlend.attachmentCount = 1;
		colorBlend.pAttachments = &blend;
		const std::array<VkDynamicState, 2> dynamicStates{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
		VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
		dynamic.dynamicStateCount = static_cast<std::uint32_t>(dynamicStates.size());
		dynamic.pDynamicStates = dynamicStates.data();
		VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
		info.stageCount = static_cast<std::uint32_t>(stages.size());
		info.pStages = stages.data();
		info.pVertexInputState = &vertexInput;
		info.pInputAssemblyState = &assembly;
		info.pViewportState = &viewport;
		info.pRasterizationState = &raster;
		info.pMultisampleState = &multisample;
		info.pColorBlendState = &colorBlend;
		info.pDynamicState = &dynamic;
		info.layout = gpu.pipelineLayout;
		info.renderPass = last ? state.finalPass : state.intermediatePass;
		const VkResult result = vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &info, nullptr, &gpu.pipeline);
		vkDestroyShaderModule(device_, frag, nullptr);
		vkDestroyShaderModule(device_, vert, nullptr);
		check(result, "post-process: vkCreateGraphicsPipelines");
	}
}

// Everything the chain owns. The caller has waited for the device to be idle.
void VkApp::destroyPostResources()
{
	detail::PostState& state = detail::postState(this);
	auto destroyTarget = [&](detail::PostTarget& t) {
		if (t.framebuffer != VK_NULL_HANDLE) vkDestroyFramebuffer(device_, t.framebuffer, nullptr);
		if (t.view != VK_NULL_HANDLE) vkDestroyImageView(device_, t.view, nullptr);
		if (t.image != VK_NULL_HANDLE) vkDestroyImage(device_, t.image, nullptr);
		if (t.memory != VK_NULL_HANDLE) vkFreeMemory(device_, t.memory, nullptr);
		t = {};
	};
	for (detail::PostPassGpu& pass : state.passes)
	{
		if (pass.pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device_, pass.pipeline, nullptr);
		if (pass.pipelineLayout != VK_NULL_HANDLE) vkDestroyPipelineLayout(device_, pass.pipelineLayout, nullptr);
		if (pass.setLayout != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(device_, pass.setLayout, nullptr);
		destroyTarget(pass.target);
		destroyTarget(pass.historyTarget);
	}
	state.passes.clear();
	if (state.pool != VK_NULL_HANDLE) vkDestroyDescriptorPool(device_, state.pool, nullptr);
	state.pool = VK_NULL_HANDLE;
	if (state.linear != VK_NULL_HANDLE) vkDestroySampler(device_, state.linear, nullptr);
	if (state.nearest != VK_NULL_HANDLE) vkDestroySampler(device_, state.nearest, nullptr);
	state.linear = state.nearest = VK_NULL_HANDLE;
	for (VkFramebuffer fb : state.finalFramebuffers)
	{
		vkDestroyFramebuffer(device_, fb, nullptr);
	}
	state.finalFramebuffers.clear();
	if (state.intermediatePass != VK_NULL_HANDLE) vkDestroyRenderPass(device_, state.intermediatePass, nullptr);
	if (state.finalPass != VK_NULL_HANDLE) vkDestroyRenderPass(device_, state.finalPass, nullptr);
	state.intermediatePass = state.finalPass = VK_NULL_HANDLE;
	if (state.depthView != VK_NULL_HANDLE) vkDestroyImageView(device_, state.depthView, nullptr);
	state.depthView = VK_NULL_HANDLE;
	destroyTarget(state.scene);
	destroyTarget(state.velocity);
}

// After the scene pass has ended: the passes in order, the GUI inside the last one.
void VkApp::recordPostProcess(VkCommandBuffer cmd, uint32_t imageIndex)
{
	detail::PostState& state = detail::postState(this);
	if (imageIndex >= state.finalFramebuffers.size())
	{
		throw std::runtime_error("recordPostProcess: imageIndex out of range");
	}
	for (std::size_t i = 0; i < state.passes.size(); ++i)
	{
		detail::PostPassGpu& pass = state.passes[i];
		const bool last = i + 1 == state.passes.size();
		VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
		begin.renderPass = last ? state.finalPass : state.intermediatePass;
		const bool odd = (state.frame & 1) != 0;
		const detail::PostTarget& written = (odd && state.chain.passes[i].keepHistory) ? pass.historyTarget : pass.target;
		begin.framebuffer = last ? state.finalFramebuffers[imageIndex] : written.framebuffer;
		const std::uint32_t w = last ? swapChainExtent_.width : pass.target.width;
		const std::uint32_t h = last ? swapChainExtent_.height : pass.target.height;
		begin.renderArea = {{0, 0}, {w, h}};
		vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
		const VkViewport viewport{0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f};
		const VkRect2D scissor{{0, 0}, {w, h}};
		vkCmdSetViewport(cmd, 0, 1, &viewport);
		vkCmdSetScissor(cmd, 0, 1, &scissor);
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pass.pipeline);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pass.pipelineLayout, 0, 1, odd ? &pass.altSet : &pass.set, 0, nullptr);
		vkCmdDraw(cmd, 3, 1, 0, 0);
		if (last)
		{
#ifdef LVG_WITH_UI
			recordUi(cmd);
#endif
		}
		vkCmdEndRenderPass(cmd);
	}
	++state.frame;
}

} // namespace lightGraphics
