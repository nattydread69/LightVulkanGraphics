// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Light Vulkan Graphics (3.4): 2D textures, textured/splat materials and the compute API on a real device.

#include "VkApp.h"

#include <GLFW/glfw3.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <vector>

namespace
{
int failures = 0;
void expect(bool ok, const char* what)
{
	if (!ok)
	{
		std::fprintf(stderr, "FAIL: %s\n", what);
		++failures;
	}
}
}

int main()
{
	try
	{
		lightGraphics::VkApp app;
		app.init(64, 64, "LVG material texture and compute test");

		// ---- compute: out = in * 2 + 1, two dispatches chained through a barrier (second doubles the first result again)
		const std::uint32_t count = 1000;
		std::vector<float> input(count);
		for (std::uint32_t i = 0; i < count; ++i) input[i] = static_cast<float>(i);
		const auto a = app.createGpuBuffer(count * sizeof(float));
		const auto b = app.createGpuBuffer(count * sizeof(float));
		const auto c = app.createGpuBuffer(count * sizeof(float));
		app.uploadGpuBuffer(a, input.data(), count * sizeof(float));
		lightGraphics::ComputeKernelDescription kernelDescription;
		kernelDescription.spirv = LVG_TEST_COMPUTE_SPV;
		kernelDescription.storageBufferCount = 2;
		kernelDescription.pushConstantBytes = 12;
		const auto kernel = app.createComputeKernel(kernelDescription);
		struct Push { float scale; float offset; std::uint32_t count; };
		const Push first {2.0f, 1.0f, count};
		const Push second {3.0f, 0.0f, count};
		app.runCompute([&](lightGraphics::ComputeRecorder& r)
		{
			r.dispatch(kernel, {a, b}, &first, sizeof first, (count + 63) / 64);
			r.dispatch(kernel, {b, c}, &second, sizeof second, (count + 63) / 64);
		});
		std::vector<float> result(count);
		app.downloadGpuBuffer(c, result.data(), count * sizeof(float));
		bool exact = true;
		for (std::uint32_t i = 0; i < count; ++i)
		{
			exact = exact && result[i] == (input[i] * 2.0f + 1.0f) * 3.0f;
		}
		expect(exact, "chained compute dispatches produce the expected values");
		bool threw = false;
		try { app.uploadGpuBuffer(a, input.data(), count * sizeof(float) + 4); } catch (const std::invalid_argument&) { threw = true; }
		expect(threw, "an out-of-range upload is rejected");
		app.destroyComputeKernel(kernel);
		app.destroyGpuBuffer(a);
		app.destroyGpuBuffer(b);
		app.destroyGpuBuffer(c);

		// ---- textures and materials
		lightGraphics::Texture2DDescription description;
		description.width = 4;
		description.height = 4;
		description.format = lightGraphics::Texture2DFormat::RGBA8_UNORM;
		std::vector<std::uint8_t> pixels(4 * 4 * 4, 200);
		const auto weights = app.createTexture2D(description, pixels.data(), pixels.size());
		const auto layer = app.createTexture2D(description, pixels.data(), pixels.size());
		expect(weights.isValid() && layer.isValid(), "textures are created");
		app.updateTexture2D(layer, pixels.data(), pixels.size());
		lightGraphics::MaterialDescription textured;
		textured.shaderProgram.selection = lightGraphics::ShaderSelection::Textured;
		textured.textures[0] = layer;
		const auto texturedMaterial = app.createMaterial(textured);
		lightGraphics::MaterialDescription splat;
		splat.shaderProgram.selection = lightGraphics::ShaderSelection::TerrainSplat;
		splat.textures = {weights, weights, layer, layer, layer, layer, layer, layer, layer, layer};
		splat.parameters = {4.0f, 4.0f, 8.0f, 8.0f};
		const auto splatMaterial = app.createMaterial(splat);
		expect(texturedMaterial.isValid() && splatMaterial.isValid(), "textured and splat materials are created");

		// 3.5: an unlit textured material over a nearest-filtered texture, decoded-image overload included.
		lightGraphics::Texture2DDescription crisp = description;
		crisp.filter = lightGraphics::Texture2DFilter::Nearest;
		crisp.generateMipmaps = false;
		const auto pixelArt = app.createTexture2D(crisp, pixels.data(), pixels.size());
		lightGraphics::MaterialDescription unlit;
		unlit.shaderProgram.selection = lightGraphics::ShaderSelection::TexturedUnlit;
		unlit.textures[0] = pixelArt;
		unlit.alphaBlendingEnabled = true;
		unlit.depthWriteEnabled = false;
		unlit.cullMode = lightGraphics::CullMode::None;
		const auto unlitMaterial = app.createMaterial(unlit);
		expect(pixelArt.isValid() && unlitMaterial.isValid(), "a nearest-filtered texture and an unlit textured material are created");
		const std::uint8_t notAnImage[] = {1, 2, 3, 4};
		expect(!app.createTexture2DFromImage(notAnImage, sizeof notAnImage, crisp).isValid(), "the options overload rejects undecodable data");
		bool missing = false;
		try { lightGraphics::MaterialDescription bad; bad.shaderProgram.selection = lightGraphics::ShaderSelection::Textured; (void)app.createMaterial(bad); }
		catch (const std::invalid_argument&) { missing = true; }
		expect(missing, "a textured material without a texture is rejected");

		// 3.6: floating-point textures and a CustomTextured material (application SPIR-V + the texture set).
		lightGraphics::Texture2DDescription hdrDescription;
		hdrDescription.width = 2;
		hdrDescription.height = 2;
		hdrDescription.format = lightGraphics::Texture2DFormat::RGBA16_SFLOAT;
		const std::uint16_t half1 = 0x3c00; // 1.0
		std::vector<std::uint16_t> hdrPixels(2 * 2 * 4, half1);
		const auto hdr = app.createTexture2D(hdrDescription, hdrPixels.data(), hdrPixels.size() * sizeof(std::uint16_t));
		app.updateTexture2D(hdr, hdrPixels.data(), hdrPixels.size() * sizeof(std::uint16_t));
		lightGraphics::Texture2DDescription tableDescription;
		tableDescription.width = 4;
		tableDescription.height = 1;
		tableDescription.format = lightGraphics::Texture2DFormat::RGBA32_SFLOAT;
		tableDescription.filter = lightGraphics::Texture2DFilter::Nearest;
		std::vector<float> table(4 * 4, 0.5f);
		const auto parameterTable = app.createTexture2D(tableDescription, table.data(), table.size() * sizeof(float));
		expect(hdr.isValid() && parameterTable.isValid(), "16-bit and 32-bit float textures are created");
		table[0] = 0.25f;
		app.updateTexture2D(parameterTable, table.data(), table.size() * sizeof(float));
		// 3.6: a chain built off the VkApp thread uploads without any CPU mip work in the call.
		{
			lightGraphics::Texture2DDescription mipped;
			mipped.width = 8;
			mipped.height = 4;
			mipped.format = lightGraphics::Texture2DFormat::RGBA8_SRGB;
			std::vector<std::uint8_t> big(8 * 4 * 4, 90);
			const auto chain = lightGraphics::buildTexture2DMipChain(mipped, big.data(), big.size());
			expect(chain.levels.size() == lightGraphics::texture2DMipLevelCount(mipped) && chain.levels.size() == 4, "an 8x4 texture has four levels");
			const auto fromChain = app.createTexture2D(mipped, chain);
			expect(fromChain.isValid(), "a texture is created from a prebuilt mip chain");
			app.updateTexture2D(fromChain, chain);
			lightGraphics::Texture2DMipChain truncated = chain;
			truncated.levels.pop_back();
			bool chainRejected = false;
			try { (void)app.createTexture2D(mipped, truncated); } catch (const std::invalid_argument&) { chainRejected = true; }
			expect(chainRejected, "a chain with too few levels is rejected");
			chainRejected = false;
			truncated = chain;
			truncated.levels[1].pop_back();
			try { app.updateTexture2D(fromChain, truncated); } catch (const std::invalid_argument&) { chainRejected = true; }
			expect(chainRejected, "a chain with a wrongly sized level is rejected");
			const auto floatChain = lightGraphics::buildTexture2DMipChain(tableDescription, table.data(), table.size() * sizeof(float));
			expect(floatChain.levels.size() == 1 && app.createTexture2D(tableDescription, floatChain).isValid(), "a float texture's chain has one level");
		}
		bool wrongSize = false;
		try { app.updateTexture2D(hdr, hdrPixels.data(), 2 * 2 * 4); } catch (const std::invalid_argument&) { wrongSize = true; }
		expect(wrongSize, "a float texture update with 8-bit sized data is rejected");
		wrongSize = false;
		try { (void)app.createTexture2D(hdrDescription, pixels.data(), 2 * 2 * 4); } catch (const std::invalid_argument&) { wrongSize = true; }
		expect(wrongSize, "a float texture created from 8-bit sized data is rejected");
		lightGraphics::MaterialDescription custom;
		custom.shaderProgram.selection = lightGraphics::ShaderSelection::CustomTextured;
		custom.shaderProgram.vertexShader = LVG_TEST_CUSTOM_VERT_SPV;
		custom.shaderProgram.fragmentShader = LVG_TEST_CUSTOM_FRAG_SPV;
		custom.textures[0] = hdr;
		custom.textures[1] = parameterTable;
		custom.parameters = {2.0f, 0.0f, 0.0f, 0.0f};
		const auto customMaterial = app.createMaterial(custom);
		expect(customMaterial.isValid(), "a CustomTextured material is created");

		lightGraphics::MeshData quad;
		quad.vertices = {{{-1, 0, -1}, {0, 1, 0}, {1, 1, 1, 1}, {0, 0}}, {{1, 0, -1}, {0, 1, 0}, {1, 1, 1, 1}, {1, 0}},
			{{1, 0, 1}, {0, 1, 0}, {1, 1, 1, 1}, {1, 1}}, {{-1, 0, 1}, {0, 1, 0}, {1, 1, 1, 1}, {0, 1}}};
		quad.indices = {0, 2, 1, 0, 3, 2};
		const auto mesh = app.createStaticMesh(quad);
		app.drawMesh(mesh, lightGraphics::Transform {}, texturedMaterial);
		app.drawMesh(mesh, lightGraphics::Transform {}, splatMaterial);
		app.drawMesh(mesh, lightGraphics::Transform {}, unlitMaterial);
		app.drawMesh(mesh, lightGraphics::Transform {}, customMaterial);
		app.finalizeScene();
		// Frames draw both materials without a validation or device error; the window closes itself after a few.
		int frames = 0;
		app.setUpdateCallback([&](float)
		{
			if (++frames == 5)
			{
				glfwSetWindowShouldClose(app.getWindowPointer(), GLFW_TRUE);
			}
		});
		app.run();
		expect(frames >= 5, "five frames rendered with the textured materials");

		app.destroyMaterial(texturedMaterial);
		app.destroyMaterial(splatMaterial);
		app.destroyMaterial(unlitMaterial);
		app.destroyMaterial(customMaterial);
		app.destroyTexture2D(hdr);
		app.destroyTexture2D(parameterTable);
		app.destroyTexture2D(pixelArt);
		app.destroyTexture2D(weights);
		app.destroyTexture2D(layer);
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "exception: %s\n", error.what());
		return 1;
	}
	std::puts(failures == 0 ? "material_texture_compute_integration passed" : "material_texture_compute_integration FAILED");
	return failures == 0 ? 0 : 1;
}
