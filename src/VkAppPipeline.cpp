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

#include "VkApp.h"
#include "VkAppPostProcess.h"
#include "LightVulkanGraphicsLogging.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <dlfcn.h>
#include <mach-o/dyld.h>
#elif defined(__linux__)
#include <dlfcn.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <unordered_set>
#include <vector>

namespace lightGraphics
{
	using detail::Instance;
	using detail::Vertex;

	namespace
	{
		void checkVkResult(VkResult result, const char* expression, const char* file, int line)
		{
			if (result == VK_SUCCESS)
			{
				return;
			}

			std::ostringstream message;
			message << "Vulkan call failed (" << static_cast<int>(result) << "): "
			        << expression << " at " << file << ":" << line;
			throw std::runtime_error(message.str());
		}

		void shaderSearchModuleAnchor()
		{
		}

		std::optional<std::filesystem::path> weaklyCanonicalPath(const std::filesystem::path& path)
		{
			std::error_code error;
			const auto canonicalPath = std::filesystem::weakly_canonical(path, error);
			if (error)
			{
				return path.lexically_normal();
			}
			return canonicalPath;
		}

		std::optional<std::string> getEnvironmentVariable(const char* name)
		{
#if defined(_WIN32)
			char* value = nullptr;
			size_t length = 0;
			if (_dupenv_s(&value, &length, name) != 0 || value == nullptr)
			{
				return std::nullopt;
			}

			std::string result(value);
			free(value);
			return result;
#else
			if (const char* value = std::getenv(name))
			{
				return std::string(value);
			}
			return std::nullopt;
#endif
		}

#if defined(_WIN32)
		std::optional<std::filesystem::path> getWindowsModulePath(HMODULE module)
		{
			if (module == nullptr)
			{
				return std::nullopt;
			}

			std::wstring buffer(512, L'\0');
			for (;;)
			{
				const DWORD length = GetModuleFileNameW(module, buffer.data(),
				                                        static_cast<DWORD>(buffer.size()));
				if (length == 0)
				{
					return std::nullopt;
				}

				if (length < buffer.size())
				{
					buffer.resize(length);
					return std::filesystem::path(buffer);
				}

				buffer.resize(buffer.size() * 2);
			}
		}
#endif

		std::optional<std::filesystem::path> getExecutablePath()
		{
#if defined(_WIN32)
			return getWindowsModulePath(nullptr);
#elif defined(__APPLE__)
			uint32_t size = 0;
			_NSGetExecutablePath(nullptr, &size);
			if (size == 0)
			{
				return std::nullopt;
			}

			std::string buffer(size, '\0');
			if (_NSGetExecutablePath(buffer.data(), &size) != 0)
			{
				return std::nullopt;
			}

			return weaklyCanonicalPath(std::filesystem::path(buffer.c_str()));
#elif defined(__linux__)
			std::array<char, 4096> buffer{};
			const ssize_t length = readlink("/proc/self/exe", buffer.data(), buffer.size() - 1);
			if (length <= 0)
			{
				return std::nullopt;
			}

			buffer[static_cast<size_t>(length)] = '\0';
			return weaklyCanonicalPath(std::filesystem::path(buffer.data()));
#else
			return std::nullopt;
#endif
		}

		std::optional<std::filesystem::path> getLibraryPath()
		{
#if defined(_WIN32)
			HMODULE module = nullptr;
			const BOOL loaded = GetModuleHandleExA(
			    GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			    reinterpret_cast<LPCSTR>(reinterpret_cast<void*>(&shaderSearchModuleAnchor)),
			    &module);
			if (!loaded)
			{
				return std::nullopt;
			}
			return getWindowsModulePath(module);
#elif defined(__APPLE__) || defined(__linux__)
			Dl_info info{};
			if (dladdr(reinterpret_cast<void*>(&shaderSearchModuleAnchor), &info) == 0 ||
			    info.dli_fname == nullptr || info.dli_fname[0] == '\0')
			{
				return std::nullopt;
			}
			return weaklyCanonicalPath(std::filesystem::path(info.dli_fname));
#else
			return std::nullopt;
#endif
		}

		void appendShaderSearchRoots(std::vector<std::filesystem::path>& roots,
		                             const std::filesystem::path& baseDir)
		{
			if (baseDir.empty())
			{
				return;
			}

			roots.push_back(baseDir / "spv");
			roots.push_back(baseDir / "../spv");
			roots.push_back(baseDir / "../../spv");
			roots.push_back(baseDir / "../share/LightVulkanGraphics/spv");
			roots.push_back(baseDir / "../../share/LightVulkanGraphics/spv");
#if defined(__APPLE__)
			roots.push_back(baseDir / "../Resources/LightVulkanGraphics/spv");
			roots.push_back(baseDir / "../../Resources/LightVulkanGraphics/spv");
#endif
		}
	}

#define LVG_VK_CHECK(expr) checkVkResult((expr), #expr, __FILE__, __LINE__)
#define VK_CHECK(expr) LVG_VK_CHECK(expr)

	void VkApp::createDescriptorSetLayout()
	{
		VkDescriptorSetLayoutBinding uboB{};
		uboB.binding = 0;
		uboB.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
		uboB.descriptorCount = 1;
		uboB.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

		VkDescriptorSetLayoutBinding lightingB{};
		lightingB.binding = 1;
		lightingB.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
		lightingB.descriptorCount = 1;
		lightingB.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

		VkDescriptorSetLayoutBinding shadowB{};
		shadowB.binding = 2;
		shadowB.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		shadowB.descriptorCount = 1;
		shadowB.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

		std::array<VkDescriptorSetLayoutBinding, 3> bindings{uboB, lightingB, shadowB};
		VkDescriptorSetLayoutCreateInfo dsli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
		dsli.bindingCount = static_cast<uint32_t>(bindings.size());
		dsli.pBindings = bindings.data();
		VK_CHECK(vkCreateDescriptorSetLayout(device_, &dsli, nullptr, &descriptorSetLayout_));

		VkDescriptorSetLayoutBinding samplerBinding{};
		samplerBinding.binding = 0;
		samplerBinding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		samplerBinding.descriptorCount = 1;
		samplerBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

		VkDescriptorSetLayoutCreateInfo samplerLayoutInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
		samplerLayoutInfo.bindingCount = 1;
		samplerLayoutInfo.pBindings = &samplerBinding;
		VK_CHECK(vkCreateDescriptorSetLayout(device_, &samplerLayoutInfo, nullptr, &textureSetLayout_));

		std::array<VkDescriptorSetLayoutBinding, 3> volumeBindings{}; // atlas/volume, transfer, brick index
		for (std::uint32_t index = 0; index < volumeBindings.size(); ++index)
		{
			volumeBindings[index].binding = index;
			volumeBindings[index].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			volumeBindings[index].descriptorCount = 1;
			volumeBindings[index].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
		}
		VkDescriptorSetLayoutCreateInfo volumeLayoutInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
		volumeLayoutInfo.bindingCount = static_cast<std::uint32_t>(volumeBindings.size());
		volumeLayoutInfo.pBindings = volumeBindings.data();
		VK_CHECK(vkCreateDescriptorSetLayout(device_, &volumeLayoutInfo, nullptr, &volumeSetLayout_));
	}

	void VkApp::createGraphicsPipeline()
	{
		VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
		if (descriptorSetLayout_ != VK_NULL_HANDLE)
		{
			plci.setLayoutCount = 1;
			plci.pSetLayouts = &descriptorSetLayout_;
		}
		VK_CHECK(vkCreatePipelineLayout(device_, &plci, nullptr, &pipelineLayout_));

		// Create all pipeline variants
		createShadowPipeline();
		createFlexibleShapePipeline();
		createWireframePipeline();
		createUnlitPipeline();
		createLinePipeline();

		// Keep the original sphere pipeline for backward compatibility
		createOriginalSpherePipeline();

		// Create rigged rendering pipeline (needs sampler descriptor set)
		createRiggedPipeline();

		createVolumePipeline();
		rebuildCustomPipelines();
	}

	void VkApp::createShadowPipeline()
	{
		if (shadowPipeline_ != VK_NULL_HANDLE)
		{
			vkDestroyPipeline(device_, shadowPipeline_, nullptr);
			shadowPipeline_ = VK_NULL_HANDLE;
		}
		if (shadowPipelineLayout_ != VK_NULL_HANDLE)
		{
			vkDestroyPipelineLayout(device_, shadowPipelineLayout_, nullptr);
			shadowPipelineLayout_ = VK_NULL_HANDLE;
		}
		if (shadowCutoutPipeline_ != VK_NULL_HANDLE)
		{
			vkDestroyPipeline(device_, shadowCutoutPipeline_, nullptr);
			shadowCutoutPipeline_ = VK_NULL_HANDLE;
		}
		if (shadowCutoutPipelineLayout_ != VK_NULL_HANDLE)
		{
			vkDestroyPipelineLayout(device_, shadowCutoutPipelineLayout_, nullptr);
			shadowCutoutPipelineLayout_ = VK_NULL_HANDLE;
		}
		if (shadowMeshPipeline_ != VK_NULL_HANDLE)
		{
			vkDestroyPipeline(device_, shadowMeshPipeline_, nullptr);
			shadowMeshPipeline_ = VK_NULL_HANDLE;
		}
		if (shadowMeshPipelineLayout_ != VK_NULL_HANDLE)
		{
			vkDestroyPipelineLayout(device_, shadowMeshPipelineLayout_, nullptr);
			shadowMeshPipelineLayout_ = VK_NULL_HANDLE;
		}
		if (shadowRenderPass_ == VK_NULL_HANDLE)
		{
			return;
		}

		auto vsCode = readFile(findShaderPath("shadow_depth.vert.spv"));
		VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
		smi.codeSize = vsCode.size();
		smi.pCode = reinterpret_cast<const uint32_t*>(vsCode.data());
		VkShaderModule vs{};
		VK_CHECK(vkCreateShaderModule(device_, &smi, nullptr, &vs));

		VkPushConstantRange pushRange{};
		pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
		pushRange.offset = 0;
		pushRange.size = sizeof(detail::ShadowPushConstants);

		VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
		plci.pushConstantRangeCount = 1;
		plci.pPushConstantRanges = &pushRange;
		VK_CHECK(vkCreatePipelineLayout(device_, &plci, nullptr, &shadowPipelineLayout_));

		VkVertexInputBindingDescription binds[2]{};
		binds[0].binding = 0;
		binds[0].stride = sizeof(Vertex);
		binds[0].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
		binds[1].binding = 1;
		binds[1].stride = sizeof(Instance);
		binds[1].inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;

		std::array<VkVertexInputAttributeDescription, 5> attrs{};
		attrs[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, pos)};
		attrs[1] = {3, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4) * 0};
		attrs[2] = {4, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4) * 1};
		attrs[3] = {5, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4) * 2};
		attrs[4] = {6, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4) * 3};

		VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
		vi.vertexBindingDescriptionCount = 2;
		vi.pVertexBindingDescriptions = binds;
		vi.vertexAttributeDescriptionCount = static_cast<uint32_t>(attrs.size());
		vi.pVertexAttributeDescriptions = attrs.data();

		VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
		ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

		VkViewport viewport{};
		viewport.width = static_cast<float>(shadowMapSize_);
		viewport.height = static_cast<float>(shadowMapSize_);
		viewport.minDepth = 0.0f;
		viewport.maxDepth = 1.0f;
		VkRect2D scissor{{0, 0}, {shadowMapSize_, shadowMapSize_}};
		VkPipelineViewportStateCreateInfo vpci{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
		vpci.viewportCount = 1;
		vpci.pViewports = &viewport;
		vpci.scissorCount = 1;
		vpci.pScissors = &scissor;

		VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
		rs.polygonMode = VK_POLYGON_MODE_FILL;
		rs.cullMode = VK_CULL_MODE_NONE;
		rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
		rs.depthBiasEnable = VK_TRUE;
		rs.depthBiasConstantFactor = 1.25f;
		rs.depthBiasSlopeFactor = 1.75f;
		rs.lineWidth = 1.0f;

		VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
		ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

		VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
		ds.depthTestEnable = VK_TRUE;
		ds.depthWriteEnable = VK_TRUE;
		ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;

		VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
		cb.attachmentCount = 0;

		VkPipelineShaderStageCreateInfo sVS{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
		sVS.stage = VK_SHADER_STAGE_VERTEX_BIT;
		sVS.module = vs;
		sVS.pName = "main";

		VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
		gp.stageCount = 1;
		gp.pStages = &sVS;
		gp.pVertexInputState = &vi;
		gp.pInputAssemblyState = &ia;
		gp.pViewportState = &vpci;
		gp.pRasterizationState = &rs;
		gp.pMultisampleState = &ms;
		gp.pDepthStencilState = &ds;
		gp.pColorBlendState = &cb;
		gp.layout = shadowPipelineLayout_;
		gp.renderPass = shadowRenderPass_;
		gp.subpass = 0;
		VK_CHECK(vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gp, nullptr, &shadowPipeline_));
		vkDestroyShaderModule(device_, vs, nullptr);

		// 3.7: the same state for drawMesh meshes with DrawOptions::castsShadow: one vertex binding (MeshVertex, position only is read) and the model
		// matrix as a push constant after the light's view-projection.
		{
			auto meshVsCode = readFile(findShaderPath("shadow_mesh.vert.spv"));
			VkShaderModuleCreateInfo meshSmi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
			meshSmi.codeSize = meshVsCode.size();
			meshSmi.pCode = reinterpret_cast<const uint32_t*>(meshVsCode.data());
			VkShaderModule meshVs{};
			VK_CHECK(vkCreateShaderModule(device_, &meshSmi, nullptr, &meshVs));

			VkPushConstantRange meshPush{};
			meshPush.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
			meshPush.size = sizeof(glm::mat4) * 2;
			VkPipelineLayoutCreateInfo meshPlci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
			meshPlci.pushConstantRangeCount = 1;
			meshPlci.pPushConstantRanges = &meshPush;
			VK_CHECK(vkCreatePipelineLayout(device_, &meshPlci, nullptr, &shadowMeshPipelineLayout_));

			VkVertexInputBindingDescription meshBind{};
			meshBind.binding = 0;
			meshBind.stride = sizeof(MeshVertex);
			meshBind.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
			VkVertexInputAttributeDescription meshAttr{0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(MeshVertex, position)};
			VkPipelineVertexInputStateCreateInfo meshVi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
			meshVi.vertexBindingDescriptionCount = 1;
			meshVi.pVertexBindingDescriptions = &meshBind;
			meshVi.vertexAttributeDescriptionCount = 1;
			meshVi.pVertexAttributeDescriptions = &meshAttr;

			VkPipelineShaderStageCreateInfo meshStage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
			meshStage.stage = VK_SHADER_STAGE_VERTEX_BIT;
			meshStage.module = meshVs;
			meshStage.pName = "main";
			VkGraphicsPipelineCreateInfo meshGp = gp;
			meshGp.stageCount = 1;
			meshGp.pStages = &meshStage;
			meshGp.pVertexInputState = &meshVi;
			meshGp.layout = shadowMeshPipelineLayout_;
			VK_CHECK(vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &meshGp, nullptr, &shadowMeshPipeline_));
			vkDestroyShaderModule(device_, meshVs, nullptr);
		}

		// Cutout variant (see shadowCutoutPipeline_'s comment, VkApp.h): same
		// state plus the texture coordinate and a fragment stage that discards
		// transparent texels.
		if (textureSetLayout_ == VK_NULL_HANDLE)
		{
			return;
		}

		VkPipelineLayoutCreateInfo cutoutPlci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
		cutoutPlci.setLayoutCount = 1;
		cutoutPlci.pSetLayouts = &textureSetLayout_;
		cutoutPlci.pushConstantRangeCount = 1;
		cutoutPlci.pPushConstantRanges = &pushRange;
		VK_CHECK(vkCreatePipelineLayout(device_, &cutoutPlci, nullptr, &shadowCutoutPipelineLayout_));

		std::array<VkVertexInputAttributeDescription, 6> cutoutAttrs{};
		std::copy(attrs.begin(), attrs.end(), cutoutAttrs.begin());
		cutoutAttrs[5] = {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, uv)};
		VkPipelineVertexInputStateCreateInfo cutoutVi = vi;
		cutoutVi.vertexAttributeDescriptionCount = static_cast<uint32_t>(cutoutAttrs.size());
		cutoutVi.pVertexAttributeDescriptions = cutoutAttrs.data();

		auto mkModule = [&](const std::vector<char>& code) -> VkShaderModule {
			VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
			info.codeSize = code.size();
			info.pCode = reinterpret_cast<const uint32_t*>(code.data());
			VkShaderModule module{};
			VK_CHECK(vkCreateShaderModule(device_, &info, nullptr, &module));
			return module;
		};
		VkShaderModule cutoutVs = mkModule(readFile(findShaderPath("shadow_cutout.vert.spv")));
		VkShaderModule cutoutFs = mkModule(readFile(findShaderPath("shadow_cutout.frag.spv")));

		VkPipelineShaderStageCreateInfo cutoutStages[2]{};
		cutoutStages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		cutoutStages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
		cutoutStages[0].module = cutoutVs;
		cutoutStages[0].pName = "main";
		cutoutStages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		cutoutStages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
		cutoutStages[1].module = cutoutFs;
		cutoutStages[1].pName = "main";

		gp.stageCount = 2;
		gp.pStages = cutoutStages;
		gp.pVertexInputState = &cutoutVi;
		gp.layout = shadowCutoutPipelineLayout_;
		VK_CHECK(vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gp, nullptr, &shadowCutoutPipeline_));
		vkDestroyShaderModule(device_, cutoutVs, nullptr);
		vkDestroyShaderModule(device_, cutoutFs, nullptr);
	}

	void VkApp::createOriginalSpherePipeline()
	{
		if (graphicsPipeline_ != VK_NULL_HANDLE)
		{
			vkDestroyPipeline(device_, graphicsPipeline_, nullptr);
			graphicsPipeline_ = VK_NULL_HANDLE;
		}

		// --- Shaders
		auto vsCode = readFile(findShaderPath("instanced_sphere.vert.spv"));
		auto fsCode = readFile(findShaderPath("instanced_sphere.frag.spv"));
		auto mkModule = [&](const std::vector<char>& code)->VkShaderModule{
			VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
			smi.codeSize = code.size();
			smi.pCode = reinterpret_cast<const uint32_t*>(code.data());
			VkShaderModule m{}; VK_CHECK(vkCreateShaderModule(device_, &smi, nullptr, &m)); return m;
		};
		VkShaderModule vs = mkModule(vsCode), fs = mkModule(fsCode);

		// --- Vertex input: binding 0 = sphere verts, binding 1 = instance data
		VkVertexInputBindingDescription binds[2]{};
		binds[0].binding = 0; binds[0].stride = sizeof(Vertex);   binds[0].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
		binds[1].binding = 1; binds[1].stride = sizeof(Instance); binds[1].inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;

		std::array<VkVertexInputAttributeDescription, 7> attrs{};
		// pos (0) + nrm(1)
		attrs[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, pos)};
		attrs[1] = {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, nrm)};
		// model matrix columns (2..5) from binding 1
		attrs[2] = {2, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*0};
		attrs[3] = {3, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*1};
		attrs[4] = {4, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*2};
		attrs[5] = {5, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*3};
		// color (6)
		attrs[6] = {6, 1, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Instance, color)};

		VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
		vi.vertexBindingDescriptionCount = 2; vi.pVertexBindingDescriptions = binds;
		vi.vertexAttributeDescriptionCount = (uint32_t)attrs.size(); vi.pVertexAttributeDescriptions = attrs.data();

		// Input assembly
		VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
		ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

		// Viewport/scissor (fixed; no resize handling for brevity)
		VkViewport vp{0,0,(float)swapChainExtent_.width,(float)swapChainExtent_.height, 0.0f, 1.0f};
		VkRect2D sc{{0,0}, swapChainExtent_};
		VkPipelineViewportStateCreateInfo vpci{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
		vpci.viewportCount=1; vpci.pViewports=&vp; vpci.scissorCount=1; vpci.pScissors=&sc;

		// Rasterization
		VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
		rs.polygonMode = VK_POLYGON_MODE_FILL;
		rs.cullMode = VK_CULL_MODE_BACK_BIT;
		rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
		rs.lineWidth = 1.0f;

		// Multisample
		VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
		ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

		// Colour blend
		VkPipelineColorBlendAttachmentState cba{};
		cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT|VK_COLOR_COMPONENT_G_BIT|VK_COLOR_COMPONENT_B_BIT|VK_COLOR_COMPONENT_A_BIT;
		VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
		const detail::SceneBlend sceneBlendState = detail::sceneBlend(cba, sceneVelocityActive()); cb.attachmentCount = sceneBlendState.count; cb.pAttachments = sceneBlendState.attachments.data();

		// Depth testing
		VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
		ds.depthTestEnable = VK_TRUE;
		ds.depthWriteEnable = VK_TRUE;
		ds.depthCompareOp = VK_COMPARE_OP_LESS;

		// Shaders stages
		VkPipelineShaderStageCreateInfo sVS{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
		sVS.stage = VK_SHADER_STAGE_VERTEX_BIT; sVS.module=vs; sVS.pName="main";
		VkPipelineShaderStageCreateInfo sFS{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
		sFS.stage = VK_SHADER_STAGE_FRAGMENT_BIT; sFS.module=fs; sFS.pName="main";
		VkPipelineShaderStageCreateInfo stages[2]={sVS,sFS};

		// Pipeline
		VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
		gp.stageCount=2; gp.pStages=stages;
		gp.pVertexInputState=&vi;
		gp.pInputAssemblyState=&ia;
		gp.pViewportState=&vpci;
		gp.pRasterizationState=&rs;
		gp.pMultisampleState=&ms;
		gp.pColorBlendState=&cb;
		gp.pDepthStencilState = &ds;
		gp.layout=pipelineLayout_;
		gp.renderPass=renderPass_; gp.subpass=0;
		VK_CHECK(vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gp, nullptr, &graphicsPipeline_));
		vkDestroyShaderModule(device_, vs, nullptr);
		vkDestroyShaderModule(device_, fs, nullptr);
	}

	void VkApp::createFlexibleShapePipeline()
	{
		if (flexibleShapePipeline_ != VK_NULL_HANDLE)
		{
			vkDestroyPipeline(device_, flexibleShapePipeline_, nullptr);
			flexibleShapePipeline_ = VK_NULL_HANDLE;
		}
		if (flexibleShapeOverlayPipeline_ != VK_NULL_HANDLE)
		{
			vkDestroyPipeline(device_, flexibleShapeOverlayPipeline_, nullptr);
			flexibleShapeOverlayPipeline_ = VK_NULL_HANDLE;
		}
		if (flexibleShapeTransparentPipeline_ != VK_NULL_HANDLE)
		{
			vkDestroyPipeline(device_, flexibleShapeTransparentPipeline_, nullptr);
			flexibleShapeTransparentPipeline_ = VK_NULL_HANDLE;
		}
		if (flexibleShapePipelineLayout_ != VK_NULL_HANDLE)
		{
			vkDestroyPipelineLayout(device_, flexibleShapePipelineLayout_, nullptr);
			flexibleShapePipelineLayout_ = VK_NULL_HANDLE;
		}

		if (descriptorSetLayout_ == VK_NULL_HANDLE || textureSetLayout_ == VK_NULL_HANDLE)
		{
			return;
		}

		// Its own layout (set 0 = UBO/lighting/shadow, set 1 = the per-batch
		// shape texture) rather than sharing pipelineLayout_ with
		// wireframe/unlit/line/sphere -- those never sample a texture, so
		// there's no reason to force a set 1 bind on every draw they do.
		VkDescriptorSetLayout flexibleShapeSetLayouts[2] = { descriptorSetLayout_, textureSetLayout_ };
		VkPushConstantRange texturePushRange{};
		texturePushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
		texturePushRange.offset = 0;
		texturePushRange.size = sizeof(detail::FlexibleShapeTexturePushConstants);
		VkPipelineLayoutCreateInfo flexibleShapeLayoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
		flexibleShapeLayoutInfo.setLayoutCount = 2;
		flexibleShapeLayoutInfo.pSetLayouts = flexibleShapeSetLayouts;
		flexibleShapeLayoutInfo.pushConstantRangeCount = 1;
		flexibleShapeLayoutInfo.pPushConstantRanges = &texturePushRange;
		VK_CHECK(vkCreatePipelineLayout(device_, &flexibleShapeLayoutInfo, nullptr, &flexibleShapePipelineLayout_));

		// --- Shaders
		auto vsCode = readFile(findShaderPath("flexible_shape.vert.spv"));
		auto fsCode = readFile(findShaderPath("flexible_shape.frag.spv"));
		auto mkModule = [&](const std::vector<char>& code)->VkShaderModule{
			VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
			smi.codeSize = code.size();
			smi.pCode = reinterpret_cast<const uint32_t*>(code.data());
			VkShaderModule m{}; VK_CHECK(vkCreateShaderModule(device_, &smi, nullptr, &m)); return m;
		};
		VkShaderModule vs = mkModule(vsCode), fs = mkModule(fsCode);

		// --- Vertex input: binding 0 = verts, binding 1 = instance data (with shape type)
		VkVertexInputBindingDescription binds[2]{};
		binds[0].binding = 0; binds[0].stride = sizeof(Vertex);   binds[0].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
		binds[1].binding = 1; binds[1].stride = sizeof(Instance); binds[1].inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;

		std::array<VkVertexInputAttributeDescription, 9> attrs{};
		// pos (0) + nrm(1) + uv(2)
		attrs[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, pos)};
		attrs[1] = {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, nrm)};
		attrs[2] = {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, uv)};
		// model matrix columns (3..6) from binding 1
		attrs[3] = {3, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*0};
		attrs[4] = {4, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*1};
		attrs[5] = {5, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*2};
		attrs[6] = {6, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*3};
		// color (7) + shapeType (8)
		attrs[7] = {7, 1, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Instance, color)};
		attrs[8] = {8, 1, VK_FORMAT_R32_SFLOAT, offsetof(Instance, shapeType)};

		VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
		vi.vertexBindingDescriptionCount = 2; vi.pVertexBindingDescriptions = binds;
		vi.vertexAttributeDescriptionCount = (uint32_t)attrs.size(); vi.pVertexAttributeDescriptions = attrs.data();

		// Input assembly
		VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
		ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

		// Viewport/scissor
		VkViewport vp{0,0,(float)swapChainExtent_.width,(float)swapChainExtent_.height, 0.0f, 1.0f};
		VkRect2D sc{{0,0}, swapChainExtent_};
		VkPipelineViewportStateCreateInfo vpci{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
		vpci.viewportCount=1; vpci.pViewports=&vp; vpci.scissorCount=1; vpci.pScissors=&sc;

		// Rasterization
		VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
		rs.polygonMode = VK_POLYGON_MODE_FILL;
		rs.cullMode = VK_CULL_MODE_BACK_BIT;
		rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
		rs.lineWidth = 1.0f;

		// Multisample
		VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
		ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

		// Colour blend
		VkPipelineColorBlendAttachmentState cba{};
		cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT|VK_COLOR_COMPONENT_G_BIT|VK_COLOR_COMPONENT_B_BIT|VK_COLOR_COMPONENT_A_BIT;
		VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
		const detail::SceneBlend sceneBlendState = detail::sceneBlend(cba, sceneVelocityActive()); cb.attachmentCount = sceneBlendState.count; cb.pAttachments = sceneBlendState.attachments.data();

		// Depth testing
		VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
		ds.depthTestEnable = VK_TRUE;
		ds.depthWriteEnable = VK_TRUE;
		ds.depthCompareOp = VK_COMPARE_OP_LESS;

		// Shaders stages
		VkPipelineShaderStageCreateInfo sVS{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
		sVS.stage = VK_SHADER_STAGE_VERTEX_BIT; sVS.module=vs; sVS.pName="main";
		VkPipelineShaderStageCreateInfo sFS{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
		sFS.stage = VK_SHADER_STAGE_FRAGMENT_BIT; sFS.module=fs; sFS.pName="main";
		VkPipelineShaderStageCreateInfo stages[2]={sVS,sFS};

		// Pipeline
		VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
		gp.stageCount=2; gp.pStages=stages;
		gp.pVertexInputState=&vi;
		gp.pInputAssemblyState=&ia;
		gp.pViewportState=&vpci;
		gp.pRasterizationState=&rs;
		gp.pMultisampleState=&ms;
		gp.pColorBlendState=&cb;
		gp.pDepthStencilState = &ds;
		gp.layout=flexibleShapePipelineLayout_;
		gp.renderPass=renderPass_; gp.subpass=0;
		VK_CHECK(vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gp, nullptr, &flexibleShapePipeline_));

		// Overlay debug drawing (e.g. collision capsules, mass shapes) must
		// always be visible on top of the scene mesh, but also needs to
		// self-occlude correctly between overlapping overlay shapes (e.g. a
		// ragdoll's near leg correctly hiding its far leg) -- depth testing
		// alone can't give both at once (test-off draws in submission order
		// regardless of depth; test-on would let the scene mesh's own depth
		// occlude the overlay). recordCommandBuffer() resolves this instead
		// by clearing the depth attachment (vkCmdClearAttachments) right
		// before this pass, so this pipeline can use the same depth
		// test-and-write state as the main pass -- overlay shapes then
		// self-occlude against each other correctly, while never being
		// occluded by the mesh, since the mesh's own depth values were just
		// wiped from the buffer this pass reads/writes.
		gp.pDepthStencilState = &ds;
		VK_CHECK(vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gp, nullptr, &flexibleShapeOverlayPipeline_));

		// Transparent variant: any object whose own colour alpha is below 1.0
		// draws through this pipeline instead (see recordCommandBuffer's
		// transparent-object pass). Standard alpha blend (src_alpha,
		// 1-src_alpha); depth-tested against the already-drawn opaque scene
		// so it's properly hidden behind real geometry, but does not write
		// depth (so it never occludes -- itself or anything drawn after it --
		// the way an opaque object would), and does not cull back faces, so a
		// single flat plane stays visible from either side instead of
		// vanishing when viewed from "behind".
		VkPipelineColorBlendAttachmentState cbaTransparent = cba;
		cbaTransparent.blendEnable = VK_TRUE;
		cbaTransparent.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
		cbaTransparent.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		cbaTransparent.colorBlendOp = VK_BLEND_OP_ADD;
		cbaTransparent.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
		cbaTransparent.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		cbaTransparent.alphaBlendOp = VK_BLEND_OP_ADD;
		VkPipelineColorBlendStateCreateInfo cbTransparent = cb;
		const detail::SceneBlend transparentBlend = detail::sceneBlend(cbaTransparent, sceneVelocityActive());
		cbTransparent.attachmentCount = transparentBlend.count;
		cbTransparent.pAttachments = transparentBlend.attachments.data();

		VkPipelineRasterizationStateCreateInfo rsTransparent = rs;
		rsTransparent.cullMode = VK_CULL_MODE_NONE;

		VkPipelineDepthStencilStateCreateInfo dsTransparent = ds;
		dsTransparent.depthWriteEnable = VK_FALSE;

		gp.pColorBlendState = &cbTransparent;
		gp.pRasterizationState = &rsTransparent;
		gp.pDepthStencilState = &dsTransparent;
		VK_CHECK(vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gp, nullptr, &flexibleShapeTransparentPipeline_));

		vkDestroyShaderModule(device_, vs, nullptr);
		vkDestroyShaderModule(device_, fs, nullptr);
	}

	void VkApp::createRiggedPipeline()
	{
		if (riggedPipeline_ != VK_NULL_HANDLE)
		{
			vkDestroyPipeline(device_, riggedPipeline_, nullptr);
			riggedPipeline_ = VK_NULL_HANDLE;
		}
		if (riggedTransparentPipeline_ != VK_NULL_HANDLE)
		{
			vkDestroyPipeline(device_, riggedTransparentPipeline_, nullptr);
			riggedTransparentPipeline_ = VK_NULL_HANDLE;
		}
		if (riggedFringePipeline_ != VK_NULL_HANDLE)
		{
			vkDestroyPipeline(device_, riggedFringePipeline_, nullptr);
			riggedFringePipeline_ = VK_NULL_HANDLE;
		}
		if (riggedPipelineLayout_ != VK_NULL_HANDLE)
		{
			vkDestroyPipelineLayout(device_, riggedPipelineLayout_, nullptr);
			riggedPipelineLayout_ = VK_NULL_HANDLE;
		}

		if (descriptorSetLayout_ == VK_NULL_HANDLE || textureSetLayout_ == VK_NULL_HANDLE)
		{
			return;
		}

		auto vsCode = readFile(findShaderPath("rigged_mesh.vert.spv"));
		auto fsCode = readFile(findShaderPath("rigged_mesh.frag.spv"));
		auto mkModule = [&](const std::vector<char>& code)->VkShaderModule{
			VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
			smi.codeSize = code.size();
			smi.pCode = reinterpret_cast<const uint32_t*>(code.data());
			VkShaderModule m{}; VK_CHECK(vkCreateShaderModule(device_, &smi, nullptr, &m)); return m;
		};
		VkShaderModule vs = mkModule(vsCode), fs = mkModule(fsCode);

		VkDescriptorSetLayout setLayouts[2] = { descriptorSetLayout_, textureSetLayout_ };
		VkPushConstantRange opacityPushRange{};
		opacityPushRange.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
		opacityPushRange.offset = 0;
		opacityPushRange.size = sizeof(detail::RiggedMeshPush);
		VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
		plci.setLayoutCount = 2;
		plci.pSetLayouts = setLayouts;
		plci.pushConstantRangeCount = 1;
		plci.pPushConstantRanges = &opacityPushRange;
		VK_CHECK(vkCreatePipelineLayout(device_, &plci, nullptr, &riggedPipelineLayout_));

		VkVertexInputBindingDescription binds[2]{};
		binds[0].binding = 0; binds[0].stride = sizeof(Vertex);   binds[0].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
		binds[1].binding = 1; binds[1].stride = sizeof(Instance); binds[1].inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;

		std::array<VkVertexInputAttributeDescription, 8> attrs{};
		attrs[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, pos)};
		attrs[1] = {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, nrm)};
		attrs[2] = {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, uv)};
		attrs[3] = {3, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*0};
		attrs[4] = {4, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*1};
		attrs[5] = {5, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*2};
		attrs[6] = {6, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*3};
		attrs[7] = {7, 1, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Instance, color)};

		VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
		vi.vertexBindingDescriptionCount = 2;
		vi.pVertexBindingDescriptions = binds;
		vi.vertexAttributeDescriptionCount = static_cast<uint32_t>(attrs.size());
		vi.pVertexAttributeDescriptions = attrs.data();

		VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
		ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

		VkViewport vp{0,0,(float)swapChainExtent_.width,(float)swapChainExtent_.height, 0.0f, 1.0f};
		VkRect2D sc{{0,0}, swapChainExtent_};
		VkPipelineViewportStateCreateInfo vpci{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
		vpci.viewportCount = 1; vpci.pViewports = &vp;
		vpci.scissorCount = 1; vpci.pScissors = &sc;

		VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
		rs.polygonMode = VK_POLYGON_MODE_FILL;
		rs.cullMode = VK_CULL_MODE_NONE;
		rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
		rs.lineWidth = 1.0f;

		VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
		ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

		VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
		ds.depthTestEnable = VK_TRUE;
		ds.depthWriteEnable = VK_TRUE;
		ds.depthCompareOp = VK_COMPARE_OP_LESS;

		VkPipelineColorBlendAttachmentState cba{};
		cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT|VK_COLOR_COMPONENT_G_BIT|VK_COLOR_COMPONENT_B_BIT|VK_COLOR_COMPONENT_A_BIT;
		// Always enabled (not just for the "stability display" transparent case): with
		// opacity 1.0 (the default for every rigged object outside that feature) this
		// blends as a pure overwrite, identical to blending disabled -- see the opacity
		// push constant below and CharacterModel's stability-display feature, which is
		// the only thing that ever sets alpha < 1 on a rigged object today.
		cba.blendEnable = VK_TRUE;
		cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
		cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		cba.colorBlendOp = VK_BLEND_OP_ADD;
		cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
		cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
		cba.alphaBlendOp = VK_BLEND_OP_ADD;
		VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
		const detail::SceneBlend sceneBlendState = detail::sceneBlend(cba, sceneVelocityActive());
		cb.attachmentCount = sceneBlendState.count;
		cb.pAttachments = sceneBlendState.attachments.data();

		VkPipelineShaderStageCreateInfo sVS{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
		sVS.stage = VK_SHADER_STAGE_VERTEX_BIT; sVS.module = vs; sVS.pName = "main";
		VkPipelineShaderStageCreateInfo sFS{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
		sFS.stage = VK_SHADER_STAGE_FRAGMENT_BIT; sFS.module = fs; sFS.pName = "main";
		VkPipelineShaderStageCreateInfo stages[2]{sVS, sFS};

		VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
		gp.stageCount = 2; gp.pStages = stages;
		gp.pVertexInputState = &vi;
		gp.pInputAssemblyState = &ia;
		gp.pViewportState = &vpci;
		gp.pRasterizationState = &rs;
		gp.pMultisampleState = &ms;
		gp.pDepthStencilState = &ds;
		gp.pColorBlendState = &cb;
		gp.layout = riggedPipelineLayout_;
		gp.renderPass = renderPass_;

		if (vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gp, nullptr, &riggedPipeline_) != VK_SUCCESS)
		{
			throw std::runtime_error("Failed to create rigged graphics pipeline");
		}

		// Identical pipeline except back-face culling, for any rigged instance
		// whose current opacity is < 1.0 -- see riggedTransparentPipeline_'s own
		// comment (VkApp.h) for why. Depth test/write stay exactly the same as
		// the opaque pipeline (ds, unmodified): that's what keeps a genuinely
		// separate mesh at a different depth -- e.g. a dogi mesh layered over the
		// body mesh underneath it -- correctly ordered relative to each other
		// while translucent, the same as while opaque. Shares
		// riggedPipelineLayout_ (same descriptor sets and push constant range),
		// so switching between the two pipelines mid-command-buffer doesn't
		// require rebinding descriptor sets.
		VkPipelineRasterizationStateCreateInfo rsTransparent = rs;
		rsTransparent.cullMode = VK_CULL_MODE_BACK_BIT;
		gp.pRasterizationState = &rsTransparent;
		if (vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gp, nullptr, &riggedTransparentPipeline_) != VK_SUCCESS)
		{
			throw std::runtime_error("Failed to create rigged transparent graphics pipeline");
		}

		// Fringe pipeline: blended, cull none, depth-tested but not depth-written,
		// so the faint edge texels of hair cards layer over whatever is already
		// drawn (scalp, the cards' own solid cores) without hiding anything
		// drawn after them.
		VkPipelineDepthStencilStateCreateInfo dsFringe = ds;
		dsFringe.depthWriteEnable = VK_FALSE;
		gp.pRasterizationState = &rs;
		gp.pDepthStencilState = &dsFringe;
		if (vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gp, nullptr, &riggedFringePipeline_) != VK_SUCCESS)
		{
			throw std::runtime_error("Failed to create rigged fringe graphics pipeline");
		}

		vkDestroyShaderModule(device_, vs, nullptr);
		vkDestroyShaderModule(device_, fs, nullptr);
	}

	void VkApp::createWireframePipeline()
	{
		if (wireframePipeline_ != VK_NULL_HANDLE)
		{
			vkDestroyPipeline(device_, wireframePipeline_, nullptr);
			wireframePipeline_ = VK_NULL_HANDLE;
		}

		if (!supportsNonSolidFill_)
		{
			return;
		}

		// --- Shaders
		auto vsCode = readFile(findShaderPath("wireframe.vert.spv"));
		auto fsCode = readFile(findShaderPath("wireframe.frag.spv"));
		auto mkModule = [&](const std::vector<char>& code)->VkShaderModule{
			VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
			smi.codeSize = code.size();
			smi.pCode = reinterpret_cast<const uint32_t*>(code.data());
			VkShaderModule m{}; VK_CHECK(vkCreateShaderModule(device_, &smi, nullptr, &m)); return m;
		};
		VkShaderModule vs = mkModule(vsCode), fs = mkModule(fsCode);

		// --- Vertex input: binding 0 = verts, binding 1 = instance data
		VkVertexInputBindingDescription binds[2]{};
		binds[0].binding = 0; binds[0].stride = sizeof(Vertex);   binds[0].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
		binds[1].binding = 1; binds[1].stride = sizeof(Instance); binds[1].inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;

		std::array<VkVertexInputAttributeDescription, 7> attrs{};
		// pos (0) + nrm(1)
		attrs[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, pos)};
		attrs[1] = {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, nrm)};
		// model matrix columns (2..5) from binding 1
		attrs[2] = {2, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*0};
		attrs[3] = {3, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*1};
		attrs[4] = {4, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*2};
		attrs[5] = {5, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*3};
		// color (6)
		attrs[6] = {6, 1, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Instance, color)};

		VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
		vi.vertexBindingDescriptionCount = 2; vi.pVertexBindingDescriptions = binds;
		vi.vertexAttributeDescriptionCount = (uint32_t)attrs.size(); vi.pVertexAttributeDescriptions = attrs.data();

		// Input assembly - use triangle list for wireframe (edges will be drawn as lines)
		VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
		ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

		// Viewport/scissor
		VkViewport vp{0,0,(float)swapChainExtent_.width,(float)swapChainExtent_.height, 0.0f, 1.0f};
		VkRect2D sc{{0,0}, swapChainExtent_};
		VkPipelineViewportStateCreateInfo vpci{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
		vpci.viewportCount=1; vpci.pViewports=&vp; vpci.scissorCount=1; vpci.pScissors=&sc;

		// Rasterization - wireframe mode
		VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
		rs.polygonMode = VK_POLYGON_MODE_LINE;
		rs.cullMode = VK_CULL_MODE_NONE;  // Don't cull for wireframe
		rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
		rs.lineWidth = supportsWideLines_ ? 2.0f : 1.0f;

		// Multisample
		VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
		ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

		// Colour blend
		VkPipelineColorBlendAttachmentState cba{};
		cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT|VK_COLOR_COMPONENT_G_BIT|VK_COLOR_COMPONENT_B_BIT|VK_COLOR_COMPONENT_A_BIT;
		VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
		const detail::SceneBlend sceneBlendState = detail::sceneBlend(cba, sceneVelocityActive()); cb.attachmentCount = sceneBlendState.count; cb.pAttachments = sceneBlendState.attachments.data();

		// Depth testing
		VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
		ds.depthTestEnable = VK_TRUE;
		ds.depthWriteEnable = VK_TRUE;
		ds.depthCompareOp = VK_COMPARE_OP_LESS;

		// Shaders stages
		VkPipelineShaderStageCreateInfo sVS{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
		sVS.stage = VK_SHADER_STAGE_VERTEX_BIT; sVS.module=vs; sVS.pName="main";
		VkPipelineShaderStageCreateInfo sFS{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
		sFS.stage = VK_SHADER_STAGE_FRAGMENT_BIT; sFS.module=fs; sFS.pName="main";
		VkPipelineShaderStageCreateInfo stages[2]={sVS,sFS};

		// Pipeline
		VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
		gp.stageCount=2; gp.pStages=stages;
		gp.pVertexInputState=&vi;
		gp.pInputAssemblyState=&ia;
		gp.pViewportState=&vpci;
		gp.pRasterizationState=&rs;
		gp.pMultisampleState=&ms;
		gp.pColorBlendState=&cb;
		gp.pDepthStencilState = &ds;
		gp.layout=pipelineLayout_;
		gp.renderPass=renderPass_; gp.subpass=0;
		VK_CHECK(vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gp, nullptr, &wireframePipeline_));
		vkDestroyShaderModule(device_, vs, nullptr);
		vkDestroyShaderModule(device_, fs, nullptr);
	}

	void VkApp::createUnlitPipeline()
	{
		if (unlitPipeline_ != VK_NULL_HANDLE)
		{
			vkDestroyPipeline(device_, unlitPipeline_, nullptr);
			unlitPipeline_ = VK_NULL_HANDLE;
		}

		// --- Shaders
		auto vsCode = readFile(findShaderPath("unlit.vert.spv"));
		auto fsCode = readFile(findShaderPath("unlit.frag.spv"));
		auto mkModule = [&](const std::vector<char>& code)->VkShaderModule{
			VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
			smi.codeSize = code.size();
			smi.pCode = reinterpret_cast<const uint32_t*>(code.data());
			VkShaderModule m{}; VK_CHECK(vkCreateShaderModule(device_, &smi, nullptr, &m)); return m;
		};
		VkShaderModule vs = mkModule(vsCode), fs = mkModule(fsCode);

		// --- Vertex input: binding 0 = verts, binding 1 = instance data
		VkVertexInputBindingDescription binds[2]{};
		binds[0].binding = 0; binds[0].stride = sizeof(Vertex);   binds[0].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
		binds[1].binding = 1; binds[1].stride = sizeof(Instance); binds[1].inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;

		std::array<VkVertexInputAttributeDescription, 7> attrs{};
		// pos (0) + nrm(1)
		attrs[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, pos)};
		attrs[1] = {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, nrm)};
		// model matrix columns (2..5) from binding 1
		attrs[2] = {2, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*0};
		attrs[3] = {3, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*1};
		attrs[4] = {4, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*2};
		attrs[5] = {5, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*3};
		// color (6)
		attrs[6] = {6, 1, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Instance, color)};

		VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
		vi.vertexBindingDescriptionCount = 2; vi.pVertexBindingDescriptions = binds;
		vi.vertexAttributeDescriptionCount = (uint32_t)attrs.size(); vi.pVertexAttributeDescriptions = attrs.data();

		// Input assembly
		VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
		ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

		// Viewport/scissor
		VkViewport vp{0,0,(float)swapChainExtent_.width,(float)swapChainExtent_.height, 0.0f, 1.0f};
		VkRect2D sc{{0,0}, swapChainExtent_};
		VkPipelineViewportStateCreateInfo vpci{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
		vpci.viewportCount=1; vpci.pViewports=&vp; vpci.scissorCount=1; vpci.pScissors=&sc;

		// Rasterization
		VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
		rs.polygonMode = VK_POLYGON_MODE_FILL;
		rs.cullMode = VK_CULL_MODE_BACK_BIT;
		rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
		rs.lineWidth = 1.0f;

		// Multisample
		VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
		ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

		// Colour blend
		VkPipelineColorBlendAttachmentState cba{};
		cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT|VK_COLOR_COMPONENT_G_BIT|VK_COLOR_COMPONENT_B_BIT|VK_COLOR_COMPONENT_A_BIT;
		VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
		const detail::SceneBlend sceneBlendState = detail::sceneBlend(cba, sceneVelocityActive()); cb.attachmentCount = sceneBlendState.count; cb.pAttachments = sceneBlendState.attachments.data();

		// Depth testing
		VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
		ds.depthTestEnable = VK_TRUE;
		ds.depthWriteEnable = VK_TRUE;
		ds.depthCompareOp = VK_COMPARE_OP_LESS;

		// Shaders stages
		VkPipelineShaderStageCreateInfo sVS{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
		sVS.stage = VK_SHADER_STAGE_VERTEX_BIT; sVS.module=vs; sVS.pName="main";
		VkPipelineShaderStageCreateInfo sFS{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
		sFS.stage = VK_SHADER_STAGE_FRAGMENT_BIT; sFS.module=fs; sFS.pName="main";
		VkPipelineShaderStageCreateInfo stages[2]={sVS,sFS};

		// Pipeline
		VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
		gp.stageCount=2; gp.pStages=stages;
		gp.pVertexInputState=&vi;
		gp.pInputAssemblyState=&ia;
		gp.pViewportState=&vpci;
		gp.pRasterizationState=&rs;
		gp.pMultisampleState=&ms;
		gp.pColorBlendState=&cb;
		gp.pDepthStencilState = &ds;
		gp.layout=pipelineLayout_;
		gp.renderPass=renderPass_; gp.subpass=0;
		VK_CHECK(vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gp, nullptr, &unlitPipeline_));
		vkDestroyShaderModule(device_, vs, nullptr);
		vkDestroyShaderModule(device_, fs, nullptr);
	}

	void VkApp::createLinePipeline()
	{
		if (linePipeline_ != VK_NULL_HANDLE)
		{
			vkDestroyPipeline(device_, linePipeline_, nullptr);
			linePipeline_ = VK_NULL_HANDLE;
		}

		// --- Shaders
		auto vsCode = readFile(findShaderPath("unlit.vert.spv"));  // Use unlit shader for lines
		auto fsCode = readFile(findShaderPath("unlit.frag.spv"));
		auto mkModule = [&](const std::vector<char>& code)->VkShaderModule{
			VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
			smi.codeSize = code.size();
			smi.pCode = reinterpret_cast<const uint32_t*>(code.data());
			VkShaderModule m{}; VK_CHECK(vkCreateShaderModule(device_, &smi, nullptr, &m)); return m;
		};
		VkShaderModule vs = mkModule(vsCode), fs = mkModule(fsCode);

		// --- Vertex input: binding 0 = verts, binding 1 = instance data
		VkVertexInputBindingDescription binds[2]{};
		binds[0].binding = 0; binds[0].stride = sizeof(Vertex);   binds[0].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
		binds[1].binding = 1; binds[1].stride = sizeof(Instance); binds[1].inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;

		std::array<VkVertexInputAttributeDescription, 7> attrs{};
		// pos (0) + nrm(1)
		attrs[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, pos)};
		attrs[1] = {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, nrm)};
		// model matrix columns (2..5) from binding 1
		attrs[2] = {2, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*0};
		attrs[3] = {3, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*1};
		attrs[4] = {4, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*2};
		attrs[5] = {5, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Instance, model) + sizeof(glm::vec4)*3};
		// color (6)
		attrs[6] = {6, 1, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Instance, color)};

		VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
		vi.vertexBindingDescriptionCount = 2; vi.pVertexBindingDescriptions = binds;
		vi.vertexAttributeDescriptionCount = (uint32_t)attrs.size(); vi.pVertexAttributeDescriptions = attrs.data();

		// Input assembly - use line list for proper line rendering
		VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
		ia.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;

		// Viewport/scissor
		VkViewport vp{0,0,(float)swapChainExtent_.width,(float)swapChainExtent_.height, 0.0f, 1.0f};
		VkRect2D sc{{0,0}, swapChainExtent_};
		VkPipelineViewportStateCreateInfo vpci{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
		vpci.viewportCount=1; vpci.pViewports=&vp; vpci.scissorCount=1; vpci.pScissors=&sc;

		// Rasterization - line mode
		VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
		rs.polygonMode = VK_POLYGON_MODE_LINE;
		rs.cullMode = VK_CULL_MODE_NONE;  // Don't cull for lines
		rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
		rs.lineWidth = supportsWideLines_ ? 5.0f : 1.0f;

		// Multisample
		VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
		ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

		// Colour blend
		VkPipelineColorBlendAttachmentState cba{};
		cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT|VK_COLOR_COMPONENT_G_BIT|VK_COLOR_COMPONENT_B_BIT|VK_COLOR_COMPONENT_A_BIT;
		VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
		const detail::SceneBlend sceneBlendState = detail::sceneBlend(cba, sceneVelocityActive()); cb.attachmentCount = sceneBlendState.count; cb.pAttachments = sceneBlendState.attachments.data();

		// Depth testing
		VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
		ds.depthTestEnable = VK_TRUE;
		ds.depthWriteEnable = VK_TRUE;
		ds.depthCompareOp = VK_COMPARE_OP_LESS;

		// Dynamic state
		VkDynamicState dynStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
		VkPipelineDynamicStateCreateInfo dsi{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
		dsi.dynamicStateCount = 2; dsi.pDynamicStates = dynStates;

		// Shader stages
		VkPipelineShaderStageCreateInfo stages[2]{};
		stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
		stages[0].module = vs; stages[0].pName = "main";
		stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
		stages[1].module = fs; stages[1].pName = "main";

		VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
		gp.stageCount = 2; gp.pStages = stages;
		gp.pVertexInputState = &vi;
		gp.pInputAssemblyState = &ia;
		gp.pViewportState = &vpci;
		gp.pRasterizationState = &rs;
		gp.pMultisampleState=&ms;
		gp.pColorBlendState=&cb;
		gp.pDepthStencilState = &ds;
		gp.pDynamicState = &dsi;
		gp.layout=pipelineLayout_;
		gp.renderPass=renderPass_; gp.subpass=0;
		VK_CHECK(vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gp, nullptr, &linePipeline_));
		vkDestroyShaderModule(device_, vs, nullptr);
		vkDestroyShaderModule(device_, fs, nullptr);
	}

	// Old signature preserved for compatibility with existing call sites
	void VkApp::setRenderMode(RenderMode mode)
	{
		currentRenderMode_ = mode;
	}

	VkPipeline VkApp::getCurrentPipeline()
	{
		switch (currentRenderMode_)
		{
			case RenderMode::FLEXIBLE_SHAPES:
				return (flexibleShapePipeline_ != VK_NULL_HANDLE) ? flexibleShapePipeline_ : graphicsPipeline_;
			case RenderMode::WIREFRAME:
				return (wireframePipeline_ != VK_NULL_HANDLE) ? wireframePipeline_ : flexibleShapePipeline_;
			case RenderMode::UNLIT:
				return (unlitPipeline_ != VK_NULL_HANDLE) ? unlitPipeline_ : flexibleShapePipeline_;
			case RenderMode::LINE:
				return (linePipeline_ != VK_NULL_HANDLE) ? linePipeline_ : unlitPipeline_;
			case RenderMode::ORIGINAL_SPHERES:
			default:
				return graphicsPipeline_;
		}
	}

	void VkApp::setShaderPath(const std::string& path)
	{
		customShaderPath_ = path;
	}

	std::vector<char> VkApp::readFile(const std::string& path)
	{
		std::ifstream f(path, std::ios::binary);
		if (!f)
			throw std::runtime_error("Failed to open file: " + path);
		return std::vector<char>(std::istreambuf_iterator<char>(f), {});
	}

	std::string VkApp::findShaderPath(const std::string& shaderName)
	{
		std::vector<std::filesystem::path> searchRoots;
		searchRoots.reserve(16);

		auto addRoot = [&](const std::filesystem::path& root)
		{
			if (!root.empty())
			{
				searchRoots.push_back(root);
			}
		};

		if (!customShaderPath_.empty())
		{
			addRoot(customShaderPath_);
		}

		if (const auto envPath = getEnvironmentVariable("LIGHT_VULKAN_GRAPHICS_SHADER_PATH"))
		{
			addRoot(*envPath);
		}

		if (const auto libraryPath = getLibraryPath())
		{
			appendShaderSearchRoots(searchRoots, libraryPath->parent_path());
		}

		// The build-tree directory comes after the library-relative roots: an installed
		// or relocated library must use the shaders shipped next to it, not whatever is
		// (or was) in the tree it was built in. A library still in its build tree finds
		// <build>/spv through the library-relative roots anyway.
#ifdef LVG_BUILD_SHADER_DIR
		addRoot(LVG_BUILD_SHADER_DIR);
#endif

		if (const auto executablePath = getExecutablePath())
		{
			appendShaderSearchRoots(searchRoots, executablePath->parent_path());
		}

		std::error_code currentPathError;
		const auto currentPath = std::filesystem::current_path(currentPathError);
		if (!currentPathError)
		{
			appendShaderSearchRoots(searchRoots, currentPath);
		}

#ifdef LVG_DEFAULT_SHADER_INSTALL_DIR
		addRoot(LVG_DEFAULT_SHADER_INSTALL_DIR);
#endif

		std::vector<std::string> searchedPaths;
		searchedPaths.reserve(searchRoots.size());
		std::unordered_set<std::string> visitedPaths;

		for (const auto& root : searchRoots)
		{
			const auto candidatePath = weaklyCanonicalPath(root / shaderName).value_or((root / shaderName).lexically_normal());
			const std::string canonicalKey = candidatePath.generic_string();
			if (!visitedPaths.insert(canonicalKey).second)
			{
				continue;
			}

			searchedPaths.push_back(candidatePath.string());
			if (std::ifstream(candidatePath, std::ios::binary).good())
			{
				if (debugOutput)
				{
					logMessage(LogLevel::Debug, "Found shader: " + candidatePath.string());
				}
				if (shaderName.find("rigged_mesh.") == 0)
				{
					const std::string message =
					    "Using rigged shader '" + shaderName + "': " + candidatePath.string();
					if (logCallback_ || debugOutput)
					{
						logMessage(LogLevel::Info, message);
					}
				}
				return candidatePath.string();
			}
		}

		std::ostringstream message;
		message << "Failed to locate shader '" << shaderName << "'. Searched:";
		for (const auto& path : searchedPaths)
		{
			message << "\n  - " << path;
		}

		throw std::runtime_error(message.str());
	}
}
