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

#include "Camera.h"
#include "FBXLoader.h"
#include "Frustum.h"
#include "RiggedObject.h"
#include "RotationGlyph.h"
#include "SceneGraph.h"
#include "VolumeRendering.h"
#include "VkApp.h"
#include "pObject.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
	bool nearlyEqual(float lhs, float rhs, float tolerance = 1.0e-4f)
	{
		return std::fabs(lhs - rhs) <= tolerance;
	}

	bool nearlyEqual(const glm::vec3& lhs, const glm::vec3& rhs, float tolerance = 1.0e-4f)
	{
		return nearlyEqual(lhs.x, rhs.x, tolerance) &&
		       nearlyEqual(lhs.y, rhs.y, tolerance) &&
		       nearlyEqual(lhs.z, rhs.z, tolerance);
	}

	bool nearlyEqual(const glm::vec4& lhs, const glm::vec4& rhs, float tolerance = 1.0e-4f)
	{
		return nearlyEqual(lhs.x, rhs.x, tolerance) &&
		       nearlyEqual(lhs.y, rhs.y, tolerance) &&
		       nearlyEqual(lhs.z, rhs.z, tolerance) &&
		       nearlyEqual(lhs.w, rhs.w, tolerance);
	}

	bool nearlyEqual(const glm::mat4& lhs, const glm::mat4& rhs, float tolerance = 1.0e-4f)
	{
		for (int column = 0; column < 4; ++column)
		{
			for (int row = 0; row < 4; ++row)
			{
				if (!nearlyEqual(lhs[column][row], rhs[column][row], tolerance))
				{
					return false;
				}
			}
		}
		return true;
	}

	void require(bool condition, const std::string& message)
	{
		if (!condition)
		{
			throw std::runtime_error(message);
		}
	}

	template <typename Function>
	void requireOutOfRange(Function&& function, const std::string& message)
	{
		try
		{
			function();
		}
		catch (const std::out_of_range&)
		{
			return;
		}
		catch (const std::exception& error)
		{
			throw std::runtime_error(message + ": expected std::out_of_range, got " + error.what());
		}

		throw std::runtime_error(message + ": expected std::out_of_range");
	}

	template <typename Exception, typename Function>
	void requireThrows(Function&& function, const std::string& message)
	{
		try
		{
			function();
		}
		catch (const Exception&)
		{
			return;
		}
		catch (const std::exception& error)
		{
			throw std::runtime_error(message + ": unexpected exception: " + error.what());
		}
		throw std::runtime_error(message + ": expected exception was not thrown");
	}

	void testTransformIdentity()
	{
		const lightGraphics::Transform transform;
		require(nearlyEqual(transform.matrix(), glm::mat4(1.0f)),
		        "default Transform should produce identity matrix");
	}

	void testTransformRoundTrip()
	{
		lightGraphics::Transform transform;
		transform.position = glm::vec3(1.25f, -2.0f, 3.5f);
		transform.rotation = glm::angleAxis(glm::radians(35.0f),
		                                    glm::normalize(glm::vec3(1.0f, 2.0f, 3.0f)));
		transform.scale = glm::vec3(2.0f, 0.5f, 3.0f);

		const glm::mat4 matrix = transform.matrix();
		const lightGraphics::Transform decomposed = lightGraphics::Transform::fromMatrix(matrix);
		require(nearlyEqual(decomposed.matrix(), matrix),
		        "Transform::fromMatrix should round-trip translation, rotation, and scale");
	}

	void testViewFrustumCulling()
	{
		// The exact matrix construction VkApp::recordCommandBuffer() uses for culling and
		// VkApp::updateUniformBuffer() uses for rendering -- a real Camera, not a
		// hand-built projection, so this exercises the same Vulkan clip-space convention
		// (see Frustum.h's fromViewProj() comment) the renderer actually gets.
		Camera camera;
		camera.position = glm::vec3(0.0f, 0.0f, 0.0f);
		camera.yaw = -90.0f; // faces -Z, matching Camera::view()'s own default derivation
		camera.pitch = 0.0f;
		camera.fov = 60.0f;
		camera.zNear = 1.0f;
		camera.zFar = 100.0f;
		const glm::mat4 viewProj = camera.proj(1.0f) * camera.view();
		const lightGraphics::ViewFrustum frustum = lightGraphics::ViewFrustum::fromViewProj(viewProj);

		require(frustum.sphereIntersects({ 0.0f, 0.0f, -10.0f }, 0.1f),
		        "a small sphere directly ahead, well within range, should be inside the frustum");
		require(frustum.sphereIntersects({ 0.0f, 0.0f, -50.0f }, 0.1f),
		        "a small sphere directly ahead, mid-range, should be inside the frustum");

		require(!frustum.sphereIntersects({ -20.0f, 0.0f, -10.0f }, 0.1f),
		        "a small sphere far to the left of a 60 degree FOV should be culled");
		require(!frustum.sphereIntersects({ 20.0f, 0.0f, -10.0f }, 0.1f),
		        "a small sphere far to the right of a 60 degree FOV should be culled");
		require(!frustum.sphereIntersects({ 0.0f, 20.0f, -10.0f }, 0.1f),
		        "a small sphere far above a 60 degree FOV should be culled");
		require(!frustum.sphereIntersects({ 0.0f, -20.0f, -10.0f }, 0.1f),
		        "a small sphere far below a 60 degree FOV should be culled");

		require(!frustum.sphereIntersects({ 0.0f, 0.0f, -0.1f }, 0.05f),
		        "a small sphere nearer than zNear should be culled");
		require(!frustum.sphereIntersects({ 0.0f, 0.0f, -500.0f }, 0.1f),
		        "a small sphere far beyond zFar should be culled");
		require(!frustum.sphereIntersects({ 0.0f, 0.0f, 10.0f }, 0.1f),
		        "a small sphere behind the camera should be culled");

		// A sphere whose CENTER is outside a side plane, but whose radius reaches back
		// into the frustum, must still be kept -- this is what makes bounding-sphere
		// culling conservative (never culls something actually visible) rather than an
		// exact point test.
		require(frustum.sphereIntersects({ -12.0f, 0.0f, -10.0f }, 8.0f),
		        "a large sphere straddling the left plane should not be culled");

		// A point just inside the near plane (not pinned to the exact boundary -- floating
		// point there is one rounding error away from either answer, which is a fragile
		// thing to assert and not the point of this check) should count as inside.
		require(frustum.sphereIntersects({ 0.0f, 0.0f, -1.01f }, 0.0f),
		        "a point just past the near plane should count as inside");
	}

	void testSceneNodeHandleBasics()
	{
		const lightGraphics::SceneNodeHandle invalid;
		require(!invalid.isValid(), "default SceneNodeHandle should be invalid");

		const lightGraphics::SceneNodeHandle first{2, 7};
		const lightGraphics::SceneNodeHandle same{2, 7};
		const lightGraphics::SceneNodeHandle differentGeneration{2, 8};

		require(first.isValid(), "non-empty SceneNodeHandle should be valid");
		require(first == same, "matching SceneNodeHandle values should compare equal");
		require(first != differentGeneration,
		        "SceneNodeHandle generation should participate in comparisons");
	}

	void testPObjectProperties()
	{
		const glm::quat initialRotation =
		    glm::angleAxis(glm::radians(10.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		lightGraphics::pObject object(lightGraphics::ShapeType::CUBE,
		                              glm::vec3(1.0f, 2.0f, 3.0f),
		                              glm::vec3(4.0f, 5.0f, 6.0f),
		                              glm::vec4(0.1f, 0.2f, 0.3f, 0.4f),
		                              initialRotation,
		                              "Test Cube",
		                              12.0f);

		require(object._type == lightGraphics::ShapeType::CUBE, "pObject should preserve shape type");
		require(nearlyEqual(object.getPosition(), glm::vec3(1.0f, 2.0f, 3.0f)),
		        "pObject should preserve initial position");
		require(nearlyEqual(object.getSize(), glm::vec3(4.0f, 5.0f, 6.0f)),
		        "pObject should preserve initial size");
		require(nearlyEqual(object.getColour(), glm::vec4(0.1f, 0.2f, 0.3f, 0.4f)),
		        "pObject should preserve initial color");
		require(object.getName() == "Test Cube", "pObject should preserve name");
		require(nearlyEqual(object.getMass(), 12.0f), "pObject should preserve mass");
		require(!object.isImmovable(), "pObject should default to movable");

		object.setPosition(glm::vec3(-1.0f, -2.0f, -3.0f));
		object.setSize(glm::vec3(0.5f, 0.75f, 1.25f));
		object.setColour(glm::vec4(0.9f, 0.8f, 0.7f, 0.6f));
		object.setMass(3.0f);
		object.setTexturePath("diffuse.png");
		object.setImmovable();

		require(nearlyEqual(object.getPosition(), glm::vec3(-1.0f, -2.0f, -3.0f)),
		        "pObject setPosition should update position");
		require(nearlyEqual(object.getSize(), glm::vec3(0.5f, 0.75f, 1.25f)),
		        "pObject setSize should update size");
		require(nearlyEqual(object.getColour(), glm::vec4(0.9f, 0.8f, 0.7f, 0.6f)),
		        "pObject setColour should update color");
		require(nearlyEqual(object.getMass(), 3.0f), "pObject setMass should update mass");
		require(object.getTexturePath() == "diffuse.png",
		        "pObject setTexturePath should update texture path");
		require(object.isImmovable(), "pObject setImmovable should mark object immovable");
	}

	lightGraphics::pObject makeCubeObject(const std::string& name = "Cube")
	{
		return lightGraphics::pObject(lightGraphics::ShapeType::CUBE,
		                              glm::vec3(0.0f),
		                              glm::vec3(1.0f),
		                              glm::vec4(1.0f),
		                              glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
		                              name,
		                              1.0f);
	}

	bool nearVec(const glm::vec3& a, const glm::vec3& b, float eps = 1e-4f)
	{
		return glm::length(a - b) < eps;
	}

	void testVkAppOrbitSettersMoveCameraImmediately()
	{
		lightGraphics::VkApp app;
		app.setCameraLookAt(glm::vec3(5.0f, 5.0f, 5.0f), glm::vec3(0.0f));

		// Orbit off: setters only store values.
		app.setOrbitTarget(glm::vec3(1.0f, 2.0f, 3.0f));
		app.setOrbitRadius(4.0f);
		app.setOrbitAngles(30.0f, -20.0f);
		require(nearVec(app.getCameraPosition(), glm::vec3(5.0f)), "orbit setters must not move the camera while orbit is off");

		// Turning orbit on snaps the camera onto the stored orbit, facing the target.
		app.setOrbitEnabled(true);
		const float az = glm::radians(30.0f);
		const float el = glm::radians(-20.0f);
		const glm::vec3 dir(std::cos(az) * std::cos(el), std::sin(el), std::sin(az) * std::cos(el));
		const glm::vec3 target(1.0f, 2.0f, 3.0f);
		require(nearVec(app.getCameraPosition(), target - dir * 4.0f), "enabling orbit should place the camera on the orbit");
		require(nearVec(app.getCameraForward(), glm::normalize(target - app.getCameraPosition())),
		    "the orbit camera should look at its target");

		// Every setter takes effect at once and keeps the target in view.
		app.addOrbitAngles(90.0f, 10.0f);
		require(std::fabs(app.getOrbitAzimuth() - 120.0f) < 1e-4f && std::fabs(app.getOrbitElevation() + 10.0f) < 1e-4f,
		    "addOrbitAngles should accumulate");
		require(nearVec(app.getCameraForward(), glm::normalize(target - app.getCameraPosition())),
		    "camera should face the target after addOrbitAngles");
		app.setOrbitRadius(10.0f);
		require(std::fabs(glm::length(target - app.getCameraPosition()) - 10.0f) < 1e-3f, "radius should apply immediately");
		app.setOrbitTarget(glm::vec3(0.0f));
		require(nearVec(app.getCameraForward(), glm::normalize(-app.getCameraPosition())),
		    "camera should follow a moved target");
		app.setOrbitAngles(0.0f, 120.0f);
		require(std::fabs(app.getOrbitElevation() - 89.0f) < 1e-4f, "elevation is clamped to +-89 degrees");
	}

	std::uint32_t readBe32(const std::vector<std::uint8_t>& b, std::size_t at)
	{
		return (std::uint32_t(b[at]) << 24) | (std::uint32_t(b[at + 1]) << 16) | (std::uint32_t(b[at + 2]) << 8) | b[at + 3];
	}

	void testWritePngRoundTrip()
	{
		lightGraphics::CapturedFrame frame;
		frame.ok = true;
		frame.width = 300;   // > 65535 bytes of scanlines, so several stored blocks
		frame.height = 70;
		frame.rgba.resize(std::size_t(frame.width) * frame.height * 4);
		for (std::size_t i = 0; i < frame.rgba.size(); ++i)
		{
			frame.rgba[i] = static_cast<std::uint8_t>((i * 7) & 0xFF);
		}
		const auto path = std::filesystem::temp_directory_path() / "lvg_write_png_test.png";
		std::string error;
		require(lightGraphics::VkApp::writePng(path.string(), frame, &error), "writePng failed: " + error);

		std::ifstream in(path, std::ios::binary);
		std::vector<std::uint8_t> png((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		std::filesystem::remove(path);
		require(png.size() > 33 && png[0] == 0x89 && png[1] == 'P' && png[2] == 'N' && png[3] == 'G', "PNG signature");
		require(readBe32(png, 16) == frame.width && readBe32(png, 20) == frame.height, "IHDR size");

		// Walk the chunks and inflate the stored blocks by hand.
		std::vector<std::uint8_t> idat;
		std::size_t p = 8;
		bool sawEnd = false;
		while (p + 12 <= png.size())
		{
			const std::uint32_t len = readBe32(png, p);
			const std::string type(png.begin() + static_cast<std::ptrdiff_t>(p + 4), png.begin() + static_cast<std::ptrdiff_t>(p + 8));
			if (type == "IDAT")
			{
				idat.insert(idat.end(), png.begin() + static_cast<std::ptrdiff_t>(p + 8),
				    png.begin() + static_cast<std::ptrdiff_t>(p + 8 + len));
			}
			sawEnd = sawEnd || type == "IEND";
			p += 12 + len;
		}
		require(sawEnd && p == png.size(), "PNG chunks should be well formed");
		std::vector<std::uint8_t> raw;
		std::size_t q = 2;   // zlib header
		while (true)
		{
			const bool last = idat[q] & 1;
			const std::size_t n = idat[q + 1] | (std::size_t(idat[q + 2]) << 8);
			require(static_cast<std::size_t>((idat[q + 3] | (idat[q + 4] << 8)) ^ 0xFFFF) == n, "stored block length check");
			raw.insert(raw.end(), idat.begin() + static_cast<std::ptrdiff_t>(q + 5),
			    idat.begin() + static_cast<std::ptrdiff_t>(q + 5 + n));
			q += 5 + n;
			if (last)
			{
				break;
			}
		}
		const std::size_t row = std::size_t(frame.width) * 4;
		require(raw.size() == (row + 1) * frame.height, "decoded scanline size");
		for (std::uint32_t y = 0; y < frame.height; ++y)
		{
			require(raw[y * (row + 1)] == 0, "filter byte");
			require(std::equal(frame.rgba.begin() + static_cast<std::ptrdiff_t>(y * row),
			    frame.rgba.begin() + static_cast<std::ptrdiff_t>((y + 1) * row),
			    raw.begin() + static_cast<std::ptrdiff_t>(y * (row + 1) + 1)), "pixel row round trip");
		}

		lightGraphics::CapturedFrame failed;
		failed.error = "no surface";
		require(!lightGraphics::VkApp::writePng(path.string(), failed, &error) && error == "no surface",
		    "writePng should refuse a failed capture and pass on its error");
	}

	void testVkAppObjectIndexValidation()
	{
		lightGraphics::VkApp app;
		const lightGraphics::pObject cube = makeCubeObject();
		app.addObject(cube);
		require(app.getObjectCount() == 1, "VkApp addObject should add one object");

		app.updateObject(0, makeCubeObject("Updated Cube"));
		app.updateObjectPositions({{0, glm::vec3(2.0f, 0.0f, 0.0f)}});
		app.updateObjectProperties({
		    {0, glm::vec3(3.0f, 0.0f, 0.0f), glm::vec3(2.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)}
		});
		app.removeObject(0);
		require(app.getObjectCount() == 0, "VkApp removeObject should remove the object");

		requireOutOfRange([&app]() { app.removeObject(0); },
		                  "VkApp removeObject should reject invalid indices");
		requireOutOfRange([&app, &cube]() { app.updateObject(0, cube); },
		                  "VkApp updateObject should reject invalid indices");
		requireOutOfRange([&app]() { app.updateObjectPositions({{0, glm::vec3(0.0f)}}); },
		                  "VkApp updateObjectPositions should reject invalid indices");
		requireOutOfRange(
		    [&app]() {
			    app.updateObjectProperties({
			        {0, glm::vec3(0.0f), glm::vec3(1.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)}
			    });
		    },
		    "VkApp updateObjectProperties should reject invalid indices");

		app.addObject(cube);
		requireOutOfRange(
		    [&app]() {
			    app.updateObjectPositions({
			        {0, glm::vec3(9.0f, 0.0f, 0.0f)},
			        {1, glm::vec3(0.0f)}
			    });
		    },
		    "VkApp updateObjectPositions should validate a full batch before applying it");
		require(nearlyEqual(app.getObject(0).getPosition(), glm::vec3(0.0f)),
		        "VkApp updateObjectPositions should not partially apply invalid batches");

		requireOutOfRange(
		    [&app]() {
			    app.updateObjectProperties({
			        {0, glm::vec3(9.0f, 0.0f, 0.0f), glm::vec3(2.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)},
			        {1, glm::vec3(0.0f), glm::vec3(1.0f), glm::quat(1.0f, 0.0f, 0.0f, 0.0f)}
			    });
		    },
		    "VkApp updateObjectProperties should validate a full batch before applying it");
		require(nearlyEqual(app.getObject(0).getPosition(), glm::vec3(0.0f)),
		        "VkApp updateObjectProperties should not partially apply invalid batches");
		require(nearlyEqual(app.getObject(0).getSize(), glm::vec3(1.0f)),
		        "VkApp updateObjectProperties should leave size untouched for invalid batches");
	}

	void testCameraOrthographicProjection()
	{
		Camera camera;
		camera.position = glm::vec3(0.0f, 10.0f, 0.0f);
		camera.pitch = -45.0f;
		camera.zNear = 0.1f;
		camera.zFar = 100.0f;
		const glm::mat4 projection = camera.projection(2.0f, Camera::Projection::Orthographic, 8.0f);
		// Parallel projection: no perspective divide term.
		require(std::abs(projection[2][3]) < 1e-6f && std::abs(projection[3][3] - 1.0f) < 1e-6f,
		        "Camera: orthographic proj() must be affine (w = 1)");
		// Half height 4 maps to NDC 1 (Y flipped for Vulkan); half width is 4 * aspect.
		const glm::vec4 top = projection * glm::vec4(0.0f, 4.0f, -5.0f, 1.0f);
		const glm::vec4 right = projection * glm::vec4(8.0f, 0.0f, -5.0f, 1.0f);
		require(std::abs(top.y + 1.0f) < 1e-5f, "Camera: orthographic height must map to the screen edge");
		require(std::abs(right.x - 1.0f) < 1e-5f, "Camera: orthographic width must be height * aspect");
		// Sizes do not depend on distance.
		const glm::vec4 nearPoint = projection * glm::vec4(1.0f, 0.0f, -2.0f, 1.0f);
		const glm::vec4 farPoint = projection * glm::vec4(1.0f, 0.0f, -50.0f, 1.0f);
		require(std::abs(nearPoint.x - farPoint.x) < 1e-6f, "Camera: orthographic projection must not foreshorten");
		// Vulkan depth range: near maps to 0, far to 1 (an OpenGL-style mapping would put
		// the near half of the volume at negative depth, where Vulkan clips it).
		const glm::vec4 atNear = projection * glm::vec4(0.0f, 0.0f, -0.1f, 1.0f);
		const glm::vec4 atFar = projection * glm::vec4(0.0f, 0.0f, -100.0f, 1.0f);
		require(std::abs(atNear.z) < 1e-5f && std::abs(atFar.z - 1.0f) < 1e-5f, "Camera: orthographic depth must map [near, far] to [0, 1]");
		require(camera.projection(2.0f, Camera::Projection::Perspective, 8.0f) == camera.proj(2.0f),
		        "Camera: perspective projection() must match proj()");
		// ABI guard: Camera is a VkApp member, so its layout must stay as in 3.0/3.1.
		static_assert(sizeof(Camera) == sizeof(glm::vec3) + 6 * sizeof(float), "Camera layout is part of the .so.3 ABI");
		// Frustum culling works with the parallel projection too.
		Camera down;
		down.position = glm::vec3(0.0f, 20.0f, 0.0f);
		down.pitch = -90.0f;
		down.zNear = 0.5f;
		down.zFar = 50.0f;
		const lightGraphics::ViewFrustum frustum = lightGraphics::ViewFrustum::fromViewProj(
			down.projection(1.0f, Camera::Projection::Orthographic, 10.0f) * down.view());
		require(frustum.sphereIntersects(glm::vec3(4.0f, 0.0f, 4.0f), 0.1f), "Camera: point inside the ortho volume must not be culled");
		require(!frustum.sphereIntersects(glm::vec3(9.0f, 0.0f, 0.0f), 0.5f), "Camera: point outside the ortho volume must be culled");
	}

	// Vulkan clips clip-space depth to [0, w]. Camera::proj() and Camera::projection()
	// must map zNear to depth 0 and zFar to depth 1 for both projections; with OpenGL's
	// [-1, 1] mapping the nearer half of the range was clipped (in orthographic views,
	// everything nearer than (zNear + zFar) / 2 vanished). The projection mode is not a
	// Camera member (ABI: it lives in VkApp's side table), so it is passed explicitly.
	void testCameraDepthRange()
	{
		auto const projectionFor = [](const Camera& camera, Camera::Projection mode, float aspect)
		{
			return camera.projection(aspect, mode, 10.0f);
		};
		auto const depthAt = [&](const Camera& camera, Camera::Projection mode, float distance)
		{
			const glm::vec4 clip = projectionFor(camera, mode, 1.5f) * camera.view() *
				glm::vec4(camera.position + camera.front() * distance, 1.0f);
			return clip.z / clip.w;
		};
		for (Camera::Projection projection : {Camera::Projection::Perspective, Camera::Projection::Orthographic})
		{
			Camera camera;
			camera.position = glm::vec3(1.0f, 20.0f, -3.0f);
			camera.pitch = -90.0f;
			camera.zNear = 1.0f;
			camera.zFar = 41.0f;
			const std::string kind = projection == Camera::Projection::Perspective ? "perspective" : "orthographic";
			require(nearlyEqual(depthAt(camera, projection, camera.zNear), 0.0f), "Camera: " + kind + " zNear must map to depth 0");
			require(nearlyEqual(depthAt(camera, projection, camera.zFar), 1.0f), "Camera: " + kind + " zFar must map to depth 1");
			const float nearHalf = depthAt(camera, projection, 5.0f);
			require(nearHalf > 0.0f && nearHalf < 1.0f, "Camera: " + kind + " points in the nearer half of the range must not be clipped");
		}

		Camera ortho;
		ortho.zNear = 1.0f;
		ortho.zFar = 41.0f;
		require(nearlyEqual(depthAt(ortho, Camera::Projection::Orthographic, 21.0f), 0.5f), "Camera: orthographic depth must be linear over zNear..zFar");

		// proj() is the perspective case of projection().
		Camera perspective;
		require(perspective.proj(1.5f) == perspective.projection(1.5f, Camera::Projection::Perspective, 10.0f), "Camera: proj() must equal the perspective projection()");

		// The frustum's near plane must agree with the 0..1 range for both projections.
		for (Camera::Projection projection : {Camera::Projection::Perspective, Camera::Projection::Orthographic})
		{
			Camera camera;
			camera.position = glm::vec3(0.0f);
			camera.yaw = -90.0f;
			camera.zNear = 2.0f;
			camera.zFar = 40.0f;
			const lightGraphics::ViewFrustum frustum = lightGraphics::ViewFrustum::fromViewProj(projectionFor(camera, projection, 1.0f) * camera.view());
			require(frustum.sphereIntersects({0.0f, 0.0f, -2.05f}, 0.0f), "Frustum: a point just past zNear is inside");
			require(!frustum.sphereIntersects({0.0f, 0.0f, -1.95f}, 0.0f), "Frustum: a point just before zNear is outside");
			require(frustum.sphereIntersects({0.0f, 0.0f, -39.9f}, 0.0f), "Frustum: a point just before zFar is inside");
			require(!frustum.sphereIntersects({0.0f, 0.0f, -40.1f}, 0.0f), "Frustum: a point just past zFar is outside");
		}

		lightGraphics::VkApp app;
		require(app.getSwapchainExtent() == glm::uvec2(0u), "VkApp: swapchain extent is zero before init()");
	}

	void testCameraStraightDown()
	{
		// Looking exactly down used to produce NaN (world up parallel to the view).
		lightGraphics::VkApp app;
		app.setCameraLookAt(glm::vec3(5.0f, 20.0f, 5.0f), glm::vec3(5.0f, 0.0f, 5.0f), glm::vec3(0.0f, 0.0f, -1.0f));
		const glm::vec3 right = app.getCameraRight();
		const glm::vec3 up = app.getCameraUp();
		require(std::isfinite(right.x) && std::isfinite(up.z), "Camera: straight-down basis must be finite");
		require(nearlyEqual(up, glm::vec3(0.0f, 0.0f, -1.0f)), "Camera: straight-down view must honour the up argument");
		require(nearlyEqual(right, glm::vec3(1.0f, 0.0f, 0.0f)), "Camera: screen right must be +X with up = -Z");
		// Without a usable hint the yaw direction becomes screen-up.
		Camera camera;
		camera.position = glm::vec3(0.0f, 10.0f, 0.0f);
		camera.yaw = 90.0f;
		camera.pitch = -90.0f;
		const glm::mat4 view = camera.view();
		require(std::isfinite(view[0][0]) && std::isfinite(view[2][2]), "Camera: vertical view without hint must be finite");
		require(nearlyEqual(camera.up(), glm::vec3(0.0f, 0.0f, 1.0f)), "Camera: vertical view without hint must use the yaw direction");
		// A normal view ignores the vertical hint entirely (no accidental roll).
		app.setCameraLookAt(glm::vec3(0.0f, 2.0f, 10.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
		require(app.getCameraUp().y > 0.9f, "Camera: non-vertical views must keep world up");
		app.setCameraProjection(Camera::Projection::Orthographic);
		app.setCameraOrthoHeight(12.0f);
		require(app.getCameraProjection() == Camera::Projection::Orthographic && app.getCameraOrthoHeight() == 12.0f,
		        "VkApp: projection setters must round-trip");
		requireThrows<std::invalid_argument>([&] { app.setCameraOrthoHeight(0.0f); }, "VkApp: setCameraOrthoHeight must reject 0");
		app.setMouseCameraEnabled(false);
		require(!app.getMouseCameraEnabled(), "VkApp: mouse camera switch must round-trip");
		// Pinned directional shadow centres follow the light through index shifts.
		app.clearLights();
		app.addDirectionalLight(glm::vec3(0.0f, -1.0f, 0.0f));
		app.addDirectionalLight(glm::vec3(0.0f, -1.0f, 0.0f));
		require(!app.getLightShadowCenter(1).has_value(), "Shadow centre: unset by default");
		app.setLightShadowCenter(1, glm::vec3(4.0f, 0.0f, 5.0f));
		app.removeLight(static_cast<size_t>(0));
		require(app.getLightShadowCenter(0).has_value() && nearlyEqual(*app.getLightShadowCenter(0), glm::vec3(4.0f, 0.0f, 5.0f)),
		        "Shadow centre: must stay with its light when indices shift");
		app.setLightShadowCenter(0, std::nullopt);
		require(!app.getLightShadowCenter(0).has_value(), "Shadow centre: nullopt must restore the default");
	}

	void testVkAppObjectVisibilityAndEmissive()
	{
		lightGraphics::VkApp app;
		for (int i = 0; i < 3; ++i)
		{
			app.addObject(lightGraphics::ShapeType::CUBE, glm::vec3(static_cast<float>(i)), glm::vec3(1.0f), glm::vec4(1.0f));
		}
		require(app.isObjectVisible(0) && app.isObjectVisible(2), "Visibility: objects start visible");
		require(app.getObjectEmissive(1) == 0.0f, "Emissive: objects start unlit-free (0)");
		app.setObjectVisible(1, false);
		app.setObjectEmissive(2, 2.0f);
		require(!app.isObjectVisible(1), "Visibility: setObjectVisible(false) must stick");
		require(app.getObjectEmissive(2) == 1.0f, "Emissive: values clamp to [0, 1]");
		// Objects added later default correctly even though flags grow lazily.
		app.addObject(lightGraphics::ShapeType::SPHERE, glm::vec3(0.0f), glm::vec3(1.0f), glm::vec4(1.0f));
		require(app.isObjectVisible(3) && app.getObjectEmissive(3) == 0.0f, "Visibility: new objects use default flags");
		// Removal keeps flags aligned with the shifted objects.
		app.removeObject(static_cast<size_t>(0));
		require(!app.isObjectVisible(0), "Visibility: flags must shift with removeObject");
		require(app.getObjectEmissive(1) == 1.0f, "Emissive: flags must shift with removeObject");
		requireOutOfRange([&] { app.setObjectVisible(10, true); }, "Visibility: out-of-range index must throw");
		requireThrows<std::invalid_argument>([&] { app.setObjectEmissive(0, std::nanf("")); }, "Emissive: NaN must be rejected");
		app.clearObjects();
		app.addObject(lightGraphics::ShapeType::CUBE, glm::vec3(0.0f), glm::vec3(1.0f), glm::vec4(1.0f));
		require(app.isObjectVisible(0), "Visibility: clearObjects must reset flags");
	}

	void testVkAppObjectDescription()
	{
		lightGraphics::VkApp app;

		lightGraphics::ObjectDescription description;
		description.type = lightGraphics::ShapeType::CAPSULE;
		description.position = glm::vec3(1.0f, 2.0f, 3.0f);
		description.size = glm::vec3(0.5f, 1.5f, 0.5f);
		description.color = glm::vec4(0.25f, 0.5f, 0.75f, 1.0f);
		description.rotation = glm::angleAxis(glm::radians(45.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		description.name = "DescribedCapsule";
		description.mass = 2.5f;
		description.immovable = true;
		description.texturePath = "capsule.png";

		const lightGraphics::ObjectHandle handle = app.addObject(description);
		require(app.isObjectHandleValid(handle),
		        "ObjectDescription: addObject(description) should return a valid handle");
		require(app.getObjectCount() == 1,
		        "ObjectDescription: addObject(description) should add exactly one object");

		const size_t index = app.resolveObjectHandle(handle);
		const lightGraphics::ObjectDescription roundTrip = app.getObjectDescription(index);
		require(roundTrip.type == description.type,
		        "ObjectDescription: getObjectDescription should preserve type");
		require(nearlyEqual(roundTrip.position, description.position),
		        "ObjectDescription: getObjectDescription should preserve position");
		require(nearlyEqual(roundTrip.size, description.size),
		        "ObjectDescription: getObjectDescription should preserve size");
		require(nearlyEqual(roundTrip.color, description.color),
		        "ObjectDescription: getObjectDescription should preserve color");
		require(roundTrip.name == description.name,
		        "ObjectDescription: getObjectDescription should preserve name");
		require(nearlyEqual(roundTrip.mass, description.mass),
		        "ObjectDescription: getObjectDescription should preserve mass");
		require(roundTrip.immovable == description.immovable,
		        "ObjectDescription: getObjectDescription should preserve immovable");
		require(roundTrip.texturePath == description.texturePath,
		        "ObjectDescription: getObjectDescription should preserve texturePath");

		lightGraphics::ObjectDescription updated = description;
		updated.position = glm::vec3(9.0f, 9.0f, 9.0f);
		updated.name = "UpdatedCapsule";
		app.updateObject(index, updated);
		require(nearlyEqual(app.getObjectDescription(index).position, updated.position),
		        "ObjectDescription: updateObject(description) should apply the new position");
		require(app.getObjectDescription(index).name == "UpdatedCapsule",
		        "ObjectDescription: updateObject(description) should apply the new name");

		requireOutOfRange([&app]() { app.getObjectDescription(app.getObjectCount()); },
		                  "ObjectDescription: getObjectDescription should reject invalid indices");
	}

	void testVkAppObjectHandleValidity()
	{
		lightGraphics::VkApp app;
		const lightGraphics::ObjectHandle handleA = app.addObject(makeCubeObject("A"));
		const lightGraphics::ObjectHandle handleB = app.addObject(makeCubeObject("B"));
		const lightGraphics::ObjectHandle handleC = app.addObject(makeCubeObject("C"));

		require(app.isObjectHandleValid(handleA) && app.isObjectHandleValid(handleB) &&
		            app.isObjectHandleValid(handleC),
		        "ObjectHandle: freshly added handles should be valid");
		require(app.resolveObjectHandle(handleA) == 0 &&
		            app.resolveObjectHandle(handleB) == 1 &&
		            app.resolveObjectHandle(handleC) == 2,
		        "ObjectHandle: handles should resolve to their insertion order initially");

		// Removing an earlier object shifts the dense storage; the surviving
		// handles must keep tracking their own objects rather than becoming
		// stale or aliasing a shifted-in neighbor.
		app.removeObject(0);
		require(!app.isObjectHandleValid(handleA),
		        "ObjectHandle: handle to a removed object should become invalid");
		require(app.isObjectHandleValid(handleB) && app.resolveObjectHandle(handleB) == 0,
		        "ObjectHandle: unrelated handle should follow its object after a shift");
		require(app.isObjectHandleValid(handleC) && app.resolveObjectHandle(handleC) == 1,
		        "ObjectHandle: unrelated handle should follow its object after a shift");

		requireOutOfRange([&app, handleA]() { app.resolveObjectHandle(handleA); },
		                  "ObjectHandle: resolving a stale handle should throw");
		requireOutOfRange([&app, handleA]() { app.removeObject(handleA); },
		                  "ObjectHandle: removing via a stale handle should throw");

		app.removeObject(handleB);
		require(app.getObjectCount() == 1, "ObjectHandle: removeObject(handle) should remove the object");
		require(app.isObjectHandleValid(handleC) && app.resolveObjectHandle(handleC) == 0,
		        "ObjectHandle: surviving handle should track its object through repeated shifts");

		const lightGraphics::ObjectHandle handleD = app.addObject(makeCubeObject("D"));
		require(app.isObjectHandleValid(handleD), "ObjectHandle: newly added handle should be valid");
		require(!app.isObjectHandleValid(handleA) && !app.isObjectHandleValid(handleB),
		        "ObjectHandle: reused slots must not resurrect old handles");

		const lightGraphics::ObjectHandle handleAtZero = app.objectHandleAt(0);
		require(app.resolveObjectHandle(handleAtZero) == app.resolveObjectHandle(handleC),
		        "ObjectHandle: objectHandleAt should resolve to the same object as the surviving handle");
	}

	void testVkAppLightHandleValidity()
	{
		lightGraphics::VkApp app;
		app.clearLights(); // VkApp seeds a default light; start from a clean slate
		lightGraphics::LightSource light;
		light.color = glm::vec3(1.0f);
		light.intensity = 1.0f;

		const lightGraphics::LightHandle handleA = app.addLightHandle(light);
		const lightGraphics::LightHandle handleB = app.addLightHandle(light);
		const lightGraphics::LightHandle handleC = app.addLightHandle(light);

		require(app.isLightHandleValid(handleA) && app.isLightHandleValid(handleB) &&
		            app.isLightHandleValid(handleC),
		        "LightHandle: freshly added handles should be valid");

		app.removeLight(0);
		require(!app.isLightHandleValid(handleA),
		        "LightHandle: handle to a removed light should become invalid");
		require(app.isLightHandleValid(handleB) && app.resolveLightHandle(handleB) == 0,
		        "LightHandle: unrelated handle should follow its light after a shift");
		require(app.isLightHandleValid(handleC) && app.resolveLightHandle(handleC) == 1,
		        "LightHandle: unrelated handle should follow its light after a shift");

		requireOutOfRange([&app, handleA]() { app.resolveLightHandle(handleA); },
		                  "LightHandle: resolving a stale handle should throw");
		requireOutOfRange([&app, handleA]() { app.removeLight(handleA); },
		                  "LightHandle: removing via a stale handle should throw");

		app.removeLight(handleB);
		require(app.getLightCount() == 1, "LightHandle: removeLight(handle) should remove the light");
		require(app.isLightHandleValid(handleC) && app.resolveLightHandle(handleC) == 0,
		        "LightHandle: surviving handle should track its light through repeated shifts");

		const lightGraphics::LightHandle handleD = app.addLightHandle(light);
		require(app.isLightHandleValid(handleD), "LightHandle: newly added handle should be valid");
		require(!app.isLightHandleValid(handleA) && !app.isLightHandleValid(handleB),
		        "LightHandle: reused slots must not resurrect old handles");
	}

	void testVkAppHeadlessRiggedObject()
	{
		lightGraphics::VkApp app;
		require(!app.isDeviceInitialized(),
		        "VkApp should report no device before init() is called");

#ifdef LVG_SOURCE_DIR
		const std::filesystem::path modelPath =
		    std::filesystem::path(LVG_SOURCE_DIR) / "assets" / "Worker.fbx";
#else
		const std::filesystem::path modelPath =
		    std::filesystem::path("assets") / "Worker.fbx";
#endif

		lightGraphics::FBXLoader loader;
		auto model = loader.loadModel(modelPath.string());
		require(model != nullptr, "failed to load Worker.fbx: " + loader.getLastError());

		auto riggedObject = std::make_shared<lightGraphics::RiggedObject>(
		    glm::vec3(0.0f),
		    glm::vec3(1.0f),
		    glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
		    "HeadlessWorker",
		    1.0f,
		    model);

		// Timeline scrubbing (3.2): setAnimationTime poses the skeleton while paused and
		// wraps a looping clip.
		riggedObject->playAnimation(0, true);
		riggedObject->pauseAnimation();
		const float duration = riggedObject->getAnimationDuration();
		require(duration > 0.0f, "Worker clip 0 should have a duration");
		riggedObject->setAnimationTime(0.0f);
		const std::vector<glm::mat4> start = riggedObject->getBoneTransforms();
		riggedObject->setAnimationTime(0.5f * duration);
		require(std::fabs(riggedObject->getAnimationTime() - 0.5f * duration) < 1e-5f,
		        "setAnimationTime should move the clock while paused");
		bool moved = false;
		for (std::size_t i = 0; i < start.size() && i < riggedObject->getBoneTransforms().size(); ++i)
		{
			moved = moved || start[i] != riggedObject->getBoneTransforms()[i];
		}
		require(moved, "setAnimationTime should re-pose the skeleton");
		riggedObject->setAnimationTime(duration + 0.25f * duration);
		require(std::fabs(riggedObject->getAnimationTime() - 0.25f * duration) < 1e-4f,
		        "setAnimationTime should wrap a looping clip");
		riggedObject->stopAnimation();

		// The whole point: registering a rigged object (mesh validation,
		// skinning-mode selection, handle bookkeeping) must not require a
		// GLFW window or Vulkan device.
		const lightGraphics::RiggedObjectHandle handle = app.addRiggedObjectHandle(riggedObject);
		require(app.isRiggedObjectHandleValid(handle),
		        "addRiggedObjectHandle should succeed without a Vulkan device");
		require(app.getRiggedObjectCount() == 1,
		        "addRiggedObjectHandle should register the rigged object without a device");
		require(app.resolveRiggedObjectHandle(handle) == 0,
		        "RiggedObjectHandle should resolve to its insertion index");

		app.removeRiggedObject(handle);
		require(app.getRiggedObjectCount() == 0,
		        "removeRiggedObject(handle) should work without a device");
		require(!app.isRiggedObjectHandleValid(handle),
		        "RiggedObjectHandle should become invalid after removal");
	}

	lightGraphics::MeshData makeTriangle()
	{
		lightGraphics::MeshData mesh;
		mesh.vertices.resize(3);
		mesh.vertices[0].position = {0.0f, 0.0f, 0.0f};
		mesh.vertices[1].position = {1.0f, 0.0f, 0.0f};
		mesh.vertices[2].position = {0.0f, 1.0f, 0.0f};
		mesh.indices = {0, 1, 2};
		return mesh;
	}

	void testMeshValidation()
	{
		const lightGraphics::MeshData triangle = makeTriangle();
		lightGraphics::validateMeshData(triangle);
		lightGraphics::validateDynamicMeshCapacity(32, 96);
		lightGraphics::validateDynamicMeshUpdate(3, 3, triangle);
		auto invalidIndex = triangle;
		invalidIndex.indices[2] = 3;
		requireThrows<std::out_of_range>(
			[&invalidIndex]() { lightGraphics::validateMeshData(invalidIndex); },
			"mesh validation should reject out-of-range indices");
		requireThrows<std::length_error>(
			[&triangle]() { lightGraphics::validateDynamicMeshUpdate(2, 3, triangle); },
			"dynamic mesh validation should enforce vertex capacity");
	}

	void testScreenTextMesh()
	{
		lightGraphics::ScreenTextDescription description;
		description.text = "Kamae\nready";
		description.positionPixels = {20.0f, 30.0f};
		description.scale = 2.0f;
		description.color = {1.0f, 0.8f, 0.2f, 0.75f};
		description.maximumCharacters = 32;
		lightGraphics::validateScreenTextDescription(description);

		const lightGraphics::MeshData mesh =
			lightGraphics::buildScreenTextMesh(description, 800, 600);
		lightGraphics::validateMeshData(mesh);
		require(mesh.vertices.size() % 4 == 0 &&
			mesh.indices.size() % 6 == 0,
			"screen text should contain indexed quads");
		// The shadow pass (enabled by default) is emitted first so the real
		// glyphs composite on top of it -- see buildScreenTextMesh -- so the
		// first vertex belongs to the shadow copy and the last belongs to
		// the real-colored pass.
		require(nearlyEqual(mesh.vertices.front().color, description.shadowColor),
			"screen text shadow pass should use its shadow color");
		require(nearlyEqual(mesh.vertices.back().color, description.color),
			"screen text should preserve its requested color");
		for (const lightGraphics::MeshVertex& vertex : mesh.vertices)
		{
			require(vertex.position.x >= -1.0f &&
				vertex.position.x <= 1.0f &&
				vertex.position.y >= -1.0f &&
				vertex.position.y <= 1.0f,
				"on-screen text vertices should use normalized device coordinates");
		}

		description.visible = false;
		const lightGraphics::MeshData hidden =
			lightGraphics::buildScreenTextMesh(description, 800, 600);
		require(hidden.indices.size() == 3 &&
			hidden.vertices.front().color.a == 0.0f,
			"hidden screen text should produce an invisible placeholder");

		description.visible = true;
		description.maximumCharacters = 2;
		requireThrows<std::length_error>(
			[&description]()
			{
				lightGraphics::validateScreenTextDescription(description);
			},
			"screen text should enforce its declared character capacity");
		requireThrows<std::invalid_argument>(
			[]()
			{
				lightGraphics::ScreenTextDescription invalid;
				invalid.text = "text";
				(void)lightGraphics::buildScreenTextMesh(invalid, 0, 600);
			},
			"screen text should reject zero framebuffer dimensions");
	}

	void testTexture3DValidation()
	{
		lightGraphics::Texture3DDescription description;
		description.width = 4;
		description.height = 8;
		description.depth = 16;
		description.format = lightGraphics::TextureFormat::R32_SFLOAT;
		require(lightGraphics::texture3DByteSize(description) == 4u * 8u * 16u * 4u,
			"R32 Texture3D byte size should include all voxels");
		description.format = lightGraphics::TextureFormat::R8_UNORM;
		require(lightGraphics::texture3DByteSize(description) == 4u * 8u * 16u,
			"R8 Texture3D byte size should use one byte per voxel");
		description.width = 0;
		requireThrows<std::invalid_argument>(
			[&description]() { lightGraphics::validateTexture3DDescription(description); },
			"Texture3D validation should reject zero dimensions");
	}

	void testBrickPool()
	{
		using lightGraphics::BrickPool;
		BrickPool pool({4, 3, 2}, {2, 1, 1}); // 24 bricks, 2 slots
		require(pool.capacity() == 2 && pool.residentCount() == 0, "BrickPool: starts empty");
		const auto a = pool.acquire({0, 0, 0}, false);
		const auto b = pool.acquire({3, 2, 1}, false);
		require(a && b && a->slot != b->slot && !a->evicted && !b->evicted, "BrickPool: free slots are handed out first");
		require(pool.residentCount() == 2 && pool.resident({3, 2, 1}), "BrickPool: bricks become resident");
		require(!pool.acquire({1, 1, 1}, false), "BrickPool: a full pool refuses without eviction");
		// Re-acquiring keeps the slot and refreshes recency, so {3,2,1} is now the oldest.
		const auto again = pool.acquire({0, 0, 0}, false);
		require(again && again->slot == a->slot && !again->evicted, "BrickPool: same brick keeps its slot");
		const auto c = pool.acquire({1, 1, 1}, true);
		require(c && c->evicted && c->evictedBrick == glm::uvec3(3, 2, 1) && c->slot == b->slot,
			"BrickPool: the least recently used brick is evicted");
		require(!pool.resident({3, 2, 1}) && pool.resident({1, 1, 1}) && pool.residentCount() == 2,
			"BrickPool: eviction updates residency");
		pool.touch({1, 1, 1});
		const auto d = pool.acquire({2, 0, 0}, true);
		require(d && d->evictedBrick == glm::uvec3(0, 0, 0), "BrickPool: touch protects a brick from eviction");
		require(pool.release({2, 0, 0}) && !pool.release({2, 0, 0}) && pool.residentCount() == 1,
			"BrickPool: release frees once");
		require(!pool.slotOf({2, 0, 0}).has_value() && pool.slotOf({1, 1, 1}).has_value(), "BrickPool: slotOf");
		const auto enc = BrickPool::encode(glm::uvec3(3, 4, 5));
		require(enc[0] == 3 && enc[1] == 4 && enc[2] == 5 && enc[3] == 255, "BrickPool: resident texel encoding");
		require(BrickPool::encode(std::nullopt) == std::array<std::uint8_t, 4>{0, 0, 0, 0}, "BrickPool: empty texel encoding");
		requireThrows<std::out_of_range>([&] { (void)pool.resident({4, 0, 0}); }, "BrickPool: out-of-grid brick");
		requireThrows<std::invalid_argument>([] { BrickPool({0, 1, 1}, {1, 1, 1}); }, "BrickPool: zero grid");

		lightGraphics::BrickedTextureDescription description;
		description.voxels = {130, 64, 1};
		description.brickSize = 64;
		require(lightGraphics::brickGridSize(description) == glm::uvec3(3, 1, 1), "brickGridSize rounds up");
		lightGraphics::validateBrickedTextureDescription(description);
		description.brickSize = 4;
		requireThrows<std::invalid_argument>([&] { lightGraphics::validateBrickedTextureDescription(description); },
			"BrickedTexture: tiny bricks are rejected");
		description.brickSize = 64;
		description.atlasBricks = {256, 1, 1};
		requireThrows<std::invalid_argument>([&] { lightGraphics::validateBrickedTextureDescription(description); },
			"BrickedTexture: slot coordinates must fit a byte");
	}

	void testTransferFunctionSampling()
	{
		const std::vector<lightGraphics::TransferFunctionPoint> points{
			{1.0f, {1.0f, 0.0f, 0.0f, 1.0f}},
			{0.0f, {0.0f, 0.0f, 0.0f, 0.0f}}};
		const auto sorted = lightGraphics::normalizeTransferFunctionPoints(points);
		require(sorted.front().scalar == 0.0f && sorted.back().scalar == 1.0f,
			"transfer points should be sorted by scalar");
		const auto pixels = lightGraphics::sampleTransferFunctionRgba8(points, 3);
		require(pixels.size() == 12 && pixels[4] == 128 && pixels[7] == 128,
			"transfer sampling should linearly interpolate color and opacity");
		for (int preset = 0; preset < 4; ++preset)
		{
			require(lightGraphics::transferFunctionPreset(
				static_cast<lightGraphics::TransferFunctionPreset>(preset)).size() >= 2,
				"every transfer-function preset should contain a usable ramp");
		}
	}

	void testMaterialClippingAndVolumeValidation()
	{
		lightGraphics::MaterialDescription material;
		material.alphaBlendingEnabled = true;
		material.depthTestEnabled = true;
		material.depthWriteEnabled = false;
		material.cullMode = lightGraphics::CullMode::Back;
		lightGraphics::validateMaterialDescription(material);
		require(material.alphaBlendingEnabled && !material.depthWriteEnabled,
			"transparent material state should preserve independent depth-write control");

		// 3.4: textured and splat materials need textures[0].
		for (const auto selection : {lightGraphics::ShaderSelection::Textured, lightGraphics::ShaderSelection::TexturedUnlit, lightGraphics::ShaderSelection::TerrainSplat})
		{
			lightGraphics::MaterialDescription textured;
			textured.shaderProgram.selection = selection;
			bool rejected = false;
			try { lightGraphics::validateMaterialDescription(textured); }
			catch (const std::invalid_argument&) { rejected = true; }
			require(rejected, "a textured material without textures[0] should be rejected");
			textured.textures[0] = {0, 1};
			lightGraphics::validateMaterialDescription(textured);
		}

		// 3.6: CustomTextured needs both shader modules but no texture; float formats have their own texel sizes.
		{
			lightGraphics::MaterialDescription custom;
			custom.shaderProgram.selection = lightGraphics::ShaderSelection::CustomTextured;
			bool rejected = false;
			try { lightGraphics::validateMaterialDescription(custom); }
			catch (const std::invalid_argument&) { rejected = true; }
			require(rejected, "a CustomTextured material without shader modules should be rejected");
			custom.shaderProgram.vertexShader = "a.vert.spv";
			custom.shaderProgram.fragmentShader = "a.frag.spv";
			lightGraphics::validateMaterialDescription(custom);
			require(static_cast<int>(lightGraphics::Texture2DFormat::RGBA16_SFLOAT) > static_cast<int>(lightGraphics::Texture2DFormat::RGBA8_UNORM),
				"the 3.6 texture formats are appended, so existing values are unchanged");
		}

		// 3.5: the texture filter defaults to the 3.4 behaviour (linear), so existing textures are unchanged.
		require(lightGraphics::Texture2DDescription{}.filter == lightGraphics::Texture2DFilter::Linear,
			"Texture2DDescription should default to linear filtering");

		// 3.6: mip chains can be built without a VkApp (and so on a worker thread).
		{
			lightGraphics::Texture2DDescription d;
			d.width = 5;
			d.height = 3;
			d.format = lightGraphics::Texture2DFormat::RGBA8_UNORM;
			std::vector<std::uint8_t> pixels(5 * 3 * 4, 100);
			const auto chain = lightGraphics::buildTexture2DMipChain(d, pixels.data(), pixels.size());
			require(chain.levels.size() == 3 && lightGraphics::texture2DMipLevelCount(d) == 3, "a 5x3 texture has levels 5x3, 2x1, 1x1");
			require(chain.levels[0] == pixels, "level 0 is the source image");
			require(chain.levels[1].size() == 2 * 1 * 4 && chain.levels[2].size() == 4, "levels halve, rounding down, to 1x1");
			require(chain.levels[2][0] == 100 && chain.levels[2][3] == 100, "a flat image stays flat down the chain");
			bool rejected = false;
			try { (void)lightGraphics::buildTexture2DMipChain(d, pixels.data(), pixels.size() - 4); }
			catch (const std::invalid_argument&) { rejected = true; }
			require(rejected, "a chain from wrongly sized data is rejected");
			d.generateMipmaps = false;
			require(lightGraphics::buildTexture2DMipChain(d, pixels.data(), pixels.size()).levels.size() == 1, "generateMipmaps = false gives one level");
			d.generateMipmaps = true;
			d.format = lightGraphics::Texture2DFormat::RGBA32_SFLOAT;
			std::vector<float> floats(5 * 3 * 4, 0.5f);
			require(lightGraphics::buildTexture2DMipChain(d, floats.data(), floats.size() * sizeof(float)).levels.size() == 1, "float formats give one level");
			// sRGB colour is averaged in linear light: black and white average to sRGB 188, not 128.
			lightGraphics::Texture2DDescription s;
			s.width = 2;
			s.height = 1;
			s.format = lightGraphics::Texture2DFormat::RGBA8_SRGB;
			const std::vector<std::uint8_t> bw = {0, 0, 0, 255, 255, 255, 255, 255};
			const auto sc = lightGraphics::buildTexture2DMipChain(s, bw.data(), bw.size());
			require(sc.levels.size() == 2 && sc.levels[1][0] >= 187 && sc.levels[1][0] <= 189, "sRGB mips average in linear light");
		}

		lightGraphics::ClippingDescription clipping;
		clipping.clipPlaneEnabled = true;
		clipping.clipPlaneNormal = {0.0f, 1.0f, 0.0f};
		clipping.clipBoxEnabled = true;
		clipping.clipBoxMinimum = {0.1f, 0.2f, 0.3f};
		clipping.clipBoxMaximum = {0.9f, 0.8f, 0.7f};
		lightGraphics::validateClippingDescription(clipping);

		lightGraphics::VolumeRenderDescription volume;
		volume.volumeTexture = {0, 1};
		volume.transferFunction = {0, 1};
		volume.clipping = clipping;
		lightGraphics::validateVolumeRenderDescription(volume);
		require(volume.opacityModel ==
			lightGraphics::VolumeOpacityModel::ExponentialExtinction,
			"new volumes should default to exponential extinction");
		require(volume.normalizeOpacityByStepLength,
			"new volumes should normalize opacity by physical step length");
		require(volume.colorSource ==
			lightGraphics::VolumeColorSource::TransferFunction,
			"new volumes should take colour from the transfer function");
		volume.referenceStepLength = 0.0f;
		requireThrows<std::invalid_argument>(
			[&volume]() { lightGraphics::validateVolumeRenderDescription(volume); },
			"volume validation should reject a zero reference step length");
		volume.referenceStepLength = 1.0f;
		volume.raymarchSteps = 1;
		requireThrows<std::invalid_argument>(
			[&volume]() { lightGraphics::validateVolumeRenderDescription(volume); },
			"volume validation should reject unusable raymarch step counts");
	}

	void testVolumeOpacityAndRenderOrdering()
	{
		require(std::string(lightGraphics::volumeOpacityModelName(
			lightGraphics::VolumeOpacityModel::LinearAlpha)) == "linearAlpha",
			"linear opacity model should have a stable public name");
		require(lightGraphics::parseVolumeOpacityModel("Exponential Extinction") ==
			lightGraphics::VolumeOpacityModel::ExponentialExtinction,
			"opacity model parser should ignore case and separators");
		require(std::string(lightGraphics::volumeColorSourceName(
			lightGraphics::VolumeColorSource::TextureRgba)) == "textureRgba",
			"texture colour source should have a stable public name");
		require(lightGraphics::parseVolumeColorSource("Texture RGBA") ==
			lightGraphics::VolumeColorSource::TextureRgba,
			"colour source parser should ignore case and separators");
		require(std::string(lightGraphics::volumeRenderStyleName(
			lightGraphics::VolumeRenderStyle::MaximumIntensity)) == "maximumIntensity",
			"render styles should have stable public names");
		require(lightGraphics::VolumeStyleDescription{}.style == lightGraphics::VolumeRenderStyle::Composite &&
			!lightGraphics::VolumeStyleDescription{}.shading,
			"volumes should default to unshaded composite rendering");
		requireThrows<std::invalid_argument>(
			[]() { (void)lightGraphics::parseVolumeColorSource("vertex"); },
			"colour source parser should reject unknown names");
		require(lightGraphics::parseRenderLayer("transparent") ==
			lightGraphics::RenderLayer::Transparent,
			"render layer parser should map public names");

		std::vector<lightGraphics::DrawOrderEntry> entries{
			{lightGraphics::RenderLayer::Transparent, 2.0f, 4},
			{lightGraphics::RenderLayer::Volume, 10.0f, 3},
			{lightGraphics::RenderLayer::Volume, -2.0f, 2},
			{lightGraphics::RenderLayer::Volume, -2.0f, 1},
			{lightGraphics::RenderLayer::Opaque, 8.0f, 9}};
		entries = lightGraphics::sortDrawOrder(std::move(entries));
		require(entries[0].layer == lightGraphics::RenderLayer::Opaque,
			"render layers should sort before their sort keys");
		require(entries[1].sortKey == -2.0f && entries[1].submissionIndex == 1 &&
			entries[2].sortKey == -2.0f && entries[2].submissionIndex == 2 &&
			entries[3].sortKey == 10.0f,
			"multiple volumes should sort by key then submission index");
		require(entries.back().layer == lightGraphics::RenderLayer::Transparent,
			"transparent layer should follow the volume layer");
		requireThrows<std::invalid_argument>(
			[]()
			{
				lightGraphics::validateDrawOptions(
					{lightGraphics::RenderLayer::Volume,
						std::numeric_limits<float>::infinity()});
			},
			"draw options should reject non-finite sort keys");
		// 3.7: meshes do not cast shadows unless asked to, and asking is a valid option.
		const lightGraphics::DrawOptions defaults;
		require(!defaults.castsShadow, "static meshes should not cast shadows by default");
		lightGraphics::DrawOptions casting;
		casting.castsShadow = true;
		lightGraphics::validateDrawOptions(casting);
#ifndef LVG_HAS_MESH_SHADOW_CASTERS
		require(false, "LVG_HAS_MESH_SHADOW_CASTERS should be defined");
#endif
	}

	void testVolumeTwoReportsAndDocumentation()
	{
		const std::filesystem::path sourceDirectory = LVG_SOURCE_DIR;
		for (const std::filesystem::path& relativePath : {
			std::filesystem::path("docs/frame_capture.md"),
			std::filesystem::path("docs/volume_rendering.md"),
			std::filesystem::path("runs/lvg_vol_2_feature_status.csv"),
			std::filesystem::path("runs/lvg_vol_2_opacity_model_audit.csv"),
			std::filesystem::path("runs/lvg_vol_2_render_order_audit.csv"),
			std::filesystem::path("runs/lvg_vol_2_frame_capture_status.csv"),
			std::filesystem::path("runs/lvg_vol_2_known_limitations.csv")})
		{
			require(std::filesystem::is_regular_file(sourceDirectory / relativePath),
				"LVG-VOL-2 documentation/report is missing: " +
				relativePath.string());
		}
	}

	// FBXLoader::loadModel's documented contract is "return nullptr + set lastError
	// on failure, never throw" (see its own doc comment in FBXLoader.cpp, above the
	// try/catch wrapping most of its body). These three cover the
	// negative paths: a nonexistent file, a file that isn't FBX/any known format at
	// all, and a real FBX file truncated mid-stream. All three currently fail via
	// Assimp's own import-failure early return rather than the try/catch added around
	// the rest of loadModel, but the observable contract under test — never throw,
	// always leave a populated lastError — is the same either way.
	void testFBXLoaderRejectsMissingFile()
	{
		lightGraphics::FBXLoader loader;
		auto model = loader.loadModel("/nonexistent/path/does_not_exist.fbx");
		require(model == nullptr, "loadModel should return nullptr for a missing file");
		require(!loader.getLastError().empty(),
		        "loadModel should set lastError for a missing file");
	}

	void testFBXLoaderRejectsMalformedFile()
	{
		const std::filesystem::path scratchPath =
		    std::filesystem::temp_directory_path() / "lvg_malformed_test.fbx";
		{
			std::ofstream out(scratchPath, std::ios::binary);
			out << "this is not an FBX file, just garbage bytes 0123456789";
		}

		lightGraphics::FBXLoader loader;
		auto model = loader.loadModel(scratchPath.string());
		require(model == nullptr, "loadModel should return nullptr for a malformed file");
		require(!loader.getLastError().empty(),
		        "loadModel should set lastError for a malformed file");

		std::filesystem::remove(scratchPath);
	}

	void testFBXLoaderRejectsTruncatedFile()
	{
#ifdef LVG_SOURCE_DIR
		const std::filesystem::path modelPath =
		    std::filesystem::path(LVG_SOURCE_DIR) / "assets" / "Worker.fbx";
#else
		const std::filesystem::path modelPath =
		    std::filesystem::path("assets") / "Worker.fbx";
#endif
		const std::filesystem::path scratchPath =
		    std::filesystem::temp_directory_path() / "lvg_truncated_test.fbx";
		{
			std::ifstream in(modelPath, std::ios::binary);
			std::vector<char> prefix(512);
			in.read(prefix.data(), static_cast<std::streamsize>(prefix.size()));
			const std::streamsize bytesRead = in.gcount();

			std::ofstream out(scratchPath, std::ios::binary);
			out.write(prefix.data(), bytesRead);
		}

		lightGraphics::FBXLoader loader;
		auto model = loader.loadModel(scratchPath.string());
		require(model == nullptr, "loadModel should return nullptr for a truncated file");
		require(!loader.getLastError().empty(),
		        "loadModel should set lastError for a truncated file");

		std::filesystem::remove(scratchPath);
	}

	float polarAngle(const glm::vec3& position)
	{
		return std::atan2(position.y, position.x);
	}

	float radialDistance(const glm::vec3& position)
	{
		return std::sqrt(position.x * position.x + position.y * position.y);
	}

	// Wraps `to - from` into (-pi, pi].
	float signedAngleDelta(float from, float to)
	{
		float delta = std::fmod(to - from, glm::two_pi<float>());
		if (delta > glm::pi<float>())
		{
			delta -= glm::two_pi<float>();
		}
		if (delta <= -glm::pi<float>())
		{
			delta += glm::two_pi<float>();
		}
		return delta;
	}

	void testRotationGlyphDefaultMesh()
	{
		lightGraphics::RotationRingDescription description;
		lightGraphics::validateRotationRingDescription(description);

		const lightGraphics::MeshData mesh = lightGraphics::buildRotationRingMesh(description);
		require(!mesh.vertices.empty(), "rotation ring mesh should be non-empty");
		lightGraphics::validateMeshData(mesh);
		require(mesh.indices.size() % 3 == 0,
		        "rotation ring indices should form complete triangles");

		bool sawPositiveZ = false;
		bool sawNegativeZ = false;
		for (const lightGraphics::MeshVertex& vertex : mesh.vertices)
		{
			require(std::isfinite(vertex.position.x) && std::isfinite(vertex.position.y) &&
			            std::isfinite(vertex.position.z),
			        "rotation ring vertex position should be finite");
			require(std::isfinite(vertex.normal.x) && std::isfinite(vertex.normal.y) &&
			            std::isfinite(vertex.normal.z),
			        "rotation ring vertex normal should be finite");
			require(std::isfinite(vertex.color.r) && std::isfinite(vertex.color.g) &&
			            std::isfinite(vertex.color.b) && std::isfinite(vertex.color.a),
			        "rotation ring vertex color should be finite");
			require(std::isfinite(vertex.uv.x) && std::isfinite(vertex.uv.y),
			        "rotation ring vertex uv should be finite");

			require(nearlyEqual(glm::length(vertex.normal), 1.0f, 1.0e-3f),
			        "rotation ring vertex normal should have unit length");
			require(std::fabs(vertex.position.z) <= description.thickness * 0.5f + 1.0e-4f,
			        "rotation ring vertices should stay within +/- thickness/2");

			if (nearlyEqual(vertex.position.z, description.thickness * 0.5f, 1.0e-3f))
			{
				sawPositiveZ = true;
			}
			if (nearlyEqual(vertex.position.z, -description.thickness * 0.5f, 1.0e-3f))
			{
				sawNegativeZ = true;
			}
		}
		require(sawPositiveZ && sawNegativeZ,
		        "rotation ring mesh should have both a front (+Z) and back (-Z) surface");

		for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
		{
			const glm::vec3& a = mesh.vertices[mesh.indices[i]].position;
			const glm::vec3& b = mesh.vertices[mesh.indices[i + 1]].position;
			const glm::vec3& c = mesh.vertices[mesh.indices[i + 2]].position;
			const float area = glm::length(glm::cross(b - a, c - a)) * 0.5f;
			require(area > 1.0e-8f, "rotation ring mesh should not contain zero-area triangles");
		}
	}

	void testRotationGlyphRadialDimensions()
	{
		lightGraphics::RotationRingDescription description;
		description.radius = 2.0f;
		description.bandWidth = 0.3f;
		description.arrowHeadWidthScale = 2.5f;
		lightGraphics::validateRotationRingDescription(description);

		const lightGraphics::MeshData mesh = lightGraphics::buildRotationRingMesh(description);

		const float innerRadius = description.radius - 0.5f * description.bandWidth;
		const float outerRadius = description.radius + 0.5f * description.bandWidth;
		const float headWidth = description.bandWidth * description.arrowHeadWidthScale;
		const float headInnerRadius = description.radius - 0.5f * headWidth;
		const float headOuterRadius = description.radius + 0.5f * headWidth;

		float minRadius = std::numeric_limits<float>::infinity();
		float maxRadius = 0.0f;
		bool sawBodyInner = false;
		bool sawBodyOuter = false;
		for (const lightGraphics::MeshVertex& vertex : mesh.vertices)
		{
			const float radius = radialDistance(vertex.position);
			minRadius = std::min(minRadius, radius);
			maxRadius = std::max(maxRadius, radius);
			if (nearlyEqual(radius, innerRadius, 1.0e-3f))
			{
				sawBodyInner = true;
			}
			if (nearlyEqual(radius, outerRadius, 1.0e-3f))
			{
				sawBodyOuter = true;
			}
		}

		require(sawBodyInner, "rotation ring body should reach its inner radius");
		require(sawBodyOuter, "rotation ring body should reach its outer radius");
		require(nearlyEqual(minRadius, headInnerRadius, 1.0e-2f),
		        "rotation ring global minimum radius should be the arrowhead's inner radius");
		require(nearlyEqual(maxRadius, headOuterRadius, 1.0e-2f),
		        "rotation ring global maximum radius should be the arrowhead's outer radius");

		const float bodyWidth = outerRadius - innerRadius;
		const float measuredHeadWidth = maxRadius - minRadius;
		require(measuredHeadWidth > bodyWidth,
		        "arrowhead width should exceed body width when arrowHeadWidthScale > 1");
	}

	void testRotationGlyphDirection()
	{
		lightGraphics::RotationRingDescription description;
		description.gapCentreAngleRadians = 0.0f;

		description.sense = lightGraphics::RotationSense::CounterClockwise;
		const lightGraphics::MeshData ccwMesh = lightGraphics::buildRotationRingMesh(description);
		description.sense = lightGraphics::RotationSense::Clockwise;
		const lightGraphics::MeshData cwMesh = lightGraphics::buildRotationRingMesh(description);

		// The tip is the unique point (front+back pair) where inner and outer
		// radius have converged back to description.radius exactly -- every
		// other vertex sits at a strictly different radius (innerRadius,
		// outerRadius, or somewhere on the flare/taper ramp).
		auto findTipAngle = [&](const lightGraphics::MeshData& mesh) -> float
		{
			float bestDelta = std::numeric_limits<float>::infinity();
			float bestAngle = 0.0f;
			for (const lightGraphics::MeshVertex& vertex : mesh.vertices)
			{
				const float delta = std::fabs(radialDistance(vertex.position) - description.radius);
				if (delta < bestDelta)
				{
					bestDelta = delta;
					bestAngle = polarAngle(vertex.position);
				}
			}
			require(bestDelta < 1.0e-3f,
			        "rotation ring mesh should contain a vertex at the tip radius");
			return bestAngle;
		};

		const float ccwTipAngle = findTipAngle(ccwMesh);
		const float cwTipAngle = findTipAngle(cwMesh);

		const float ccwOffset = signedAngleDelta(description.gapCentreAngleRadians, ccwTipAngle);
		const float cwOffset = signedAngleDelta(description.gapCentreAngleRadians, cwTipAngle);

		require(ccwOffset < 0.0f,
		        "counterclockwise arrow tip should land on the negative-angle side of the gap");
		require(cwOffset > 0.0f,
		        "clockwise arrow tip should land on the positive-angle side of the gap");
		require(nearlyEqual(std::fabs(ccwOffset), description.gapAngleRadians * 0.5f, 0.05f),
		        "counterclockwise tip should sit just outside the gap's edge");
		require(nearlyEqual(std::fabs(cwOffset), description.gapAngleRadians * 0.5f, 0.05f),
		        "clockwise tip should sit just outside the gap's edge");
	}

	void testRotationGlyphTransform()
	{
		using lightGraphics::makeRotationRingTransform;

		{
			const glm::vec3 centre(1.0f, 2.0f, 3.0f);
			const glm::vec3 normal(0.0f, 0.0f, 1.0f);
			const glm::vec3 reference(1.0f, 0.0f, 0.0f);
			const lightGraphics::Transform transform =
			    makeRotationRingTransform(centre, normal, reference);
			require(nearlyEqual(transform.position, centre),
			        "transform should store the requested centre");

			const glm::mat4 matrix = transform.matrix();
			const glm::vec3 worldZ = glm::vec3(matrix * glm::vec4(0.0f, 0.0f, 1.0f, 0.0f));
			const glm::vec3 worldX = glm::vec3(matrix * glm::vec4(1.0f, 0.0f, 0.0f, 0.0f));
			require(nearlyEqual(glm::normalize(worldZ), normal, 1.0e-3f),
			        "local +Z should align with planeNormal");
			require(nearlyEqual(glm::normalize(worldX), reference, 1.0e-3f),
			        "local +X should align with the projected in-plane reference");
		}

		{
			// Oblique plane, non-axis-aligned reference.
			const glm::vec3 normal = glm::normalize(glm::vec3(1.0f, 1.0f, 1.0f));
			const glm::vec3 reference(0.0f, 1.0f, 0.0f);
			const lightGraphics::Transform transform =
			    makeRotationRingTransform(glm::vec3(0.0f), normal, reference);
			const glm::mat4 matrix = transform.matrix();
			const glm::vec3 worldZ =
			    glm::normalize(glm::vec3(matrix * glm::vec4(0.0f, 0.0f, 1.0f, 0.0f)));
			const glm::vec3 worldX =
			    glm::normalize(glm::vec3(matrix * glm::vec4(1.0f, 0.0f, 0.0f, 0.0f)));
			require(nearlyEqual(worldZ, normal, 1.0e-3f),
			        "oblique plane: local +Z should align with planeNormal");
			require(nearlyEqual(glm::dot(worldX, normal), 0.0f, 1.0e-3f),
			        "oblique plane: local +X should stay in the plane");
			const glm::vec3 expectedX =
			    glm::normalize(reference - glm::dot(reference, normal) * normal);
			require(nearlyEqual(worldX, expectedX, 1.0e-3f),
			        "oblique plane: local +X should align with the projected reference");
		}

		{
			// Reference (near-)parallel to the normal: deterministic fallback axis.
			const glm::vec3 normal(0.0f, 1.0f, 0.0f);
			const lightGraphics::Transform transform = makeRotationRingTransform(
			    glm::vec3(0.0f), normal, glm::vec3(0.0f, 5.0f, 0.0f));
			const glm::mat4 matrix = transform.matrix();
			const glm::vec3 worldZ =
			    glm::normalize(glm::vec3(matrix * glm::vec4(0.0f, 0.0f, 1.0f, 0.0f)));
			const glm::vec3 worldX =
			    glm::normalize(glm::vec3(matrix * glm::vec4(1.0f, 0.0f, 0.0f, 0.0f)));
			require(nearlyEqual(worldZ, normal, 1.0e-3f),
			        "parallel reference: local +Z should still align with planeNormal");
			require(nearlyEqual(glm::dot(worldX, normal), 0.0f, 1.0e-3f),
			        "parallel reference: fallback local +X should stay in the plane");
			require(nearlyEqual(glm::length(worldX), 1.0f, 1.0e-3f),
			        "parallel reference: fallback local +X should be a valid unit direction");

			const lightGraphics::Transform transformAgain = makeRotationRingTransform(
			    glm::vec3(0.0f), normal, glm::vec3(0.0f, 5.0f, 0.0f));
			require(nearlyEqual(transform.rotation.x, transformAgain.rotation.x) &&
			            nearlyEqual(transform.rotation.y, transformAgain.rotation.y) &&
			            nearlyEqual(transform.rotation.z, transformAgain.rotation.z) &&
			            nearlyEqual(transform.rotation.w, transformAgain.rotation.w),
			        "the fallback axis choice should be deterministic");
		}

		{
			// Zero in-plane reference: also falls back, and must not throw.
			const lightGraphics::Transform transform = makeRotationRingTransform(
			    glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(0.0f));
			require(nearlyEqual(glm::length(transform.rotation), 1.0f, 1.0e-3f),
			        "zero in-plane reference should still produce a valid rotation");
		}

		requireThrows<std::invalid_argument>(
		    []() {
			    (void)makeRotationRingTransform(
			        glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f, 0.0f, 0.0f));
		    },
		    "makeRotationRingTransform should reject a zero-length planeNormal");
		requireThrows<std::invalid_argument>(
		    []() {
			    (void)makeRotationRingTransform(
			        glm::vec3(0.0f),
			        glm::vec3(std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f),
			        glm::vec3(1.0f, 0.0f, 0.0f));
		    },
		    "makeRotationRingTransform should reject a non-finite planeNormal");
	}

	void testRotationGlyphInvalidDescriptions()
	{
		auto base = []() { return lightGraphics::RotationRingDescription{}; };

		{
			auto d = base();
			d.radius = 0.0f;
			requireThrows<std::invalid_argument>(
			    [&d]() { lightGraphics::validateRotationRingDescription(d); },
			    "rotation ring should reject zero radius");
		}
		{
			auto d = base();
			d.bandWidth = d.radius * 3.0f;
			requireThrows<std::invalid_argument>(
			    [&d]() { lightGraphics::validateRotationRingDescription(d); },
			    "rotation ring should reject bandWidth that drives the inner radius non-positive");
		}
		{
			auto d = base();
			d.thickness = 0.0f;
			requireThrows<std::invalid_argument>(
			    [&d]() { lightGraphics::validateRotationRingDescription(d); },
			    "rotation ring should reject zero thickness");
		}
		{
			auto d = base();
			d.arcSegments = 3;
			requireThrows<std::invalid_argument>(
			    [&d]() { lightGraphics::validateRotationRingDescription(d); },
			    "rotation ring should reject too few arc segments");
		}
		{
			auto d = base();
			d.gapAngleRadians = 0.0f;
			requireThrows<std::invalid_argument>(
			    [&d]() { lightGraphics::validateRotationRingDescription(d); },
			    "rotation ring should reject a zero gap angle");
		}
		{
			auto d = base();
			d.gapAngleRadians = glm::two_pi<float>();
			requireThrows<std::invalid_argument>(
			    [&d]() { lightGraphics::validateRotationRingDescription(d); },
			    "rotation ring should reject a gap angle that consumes the circle");
		}
		{
			auto d = base();
			d.arrowHeadAngleRadians = 0.0f;
			requireThrows<std::invalid_argument>(
			    [&d]() { lightGraphics::validateRotationRingDescription(d); },
			    "rotation ring should reject a non-positive arrowhead angle");
		}
		{
			auto d = base();
			d.arrowHeadAngleRadians = glm::two_pi<float>() - d.gapAngleRadians;
			requireThrows<std::invalid_argument>(
			    [&d]() { lightGraphics::validateRotationRingDescription(d); },
			    "rotation ring should reject an arrowhead angle that doesn't fit the visible arc");
		}
		{
			auto d = base();
			d.arrowHeadWidthScale = 1.0f;
			requireThrows<std::invalid_argument>(
			    [&d]() { lightGraphics::validateRotationRingDescription(d); },
			    "rotation ring should reject arrowHeadWidthScale <= 1");
		}
		{
			auto d = base();
			d.radius = std::numeric_limits<float>::quiet_NaN();
			requireThrows<std::invalid_argument>(
			    [&d]() { lightGraphics::validateRotationRingDescription(d); },
			    "rotation ring should reject a non-finite radius");
		}
		{
			auto d = base();
			d.color.r = std::numeric_limits<float>::infinity();
			requireThrows<std::invalid_argument>(
			    [&d]() { lightGraphics::validateRotationRingDescription(d); },
			    "rotation ring should reject a non-finite color");
		}
	}

	// Pins today's observed load-time invariants for assets/Worker.fbx so a future
	// change to the FBX loading/skinning pipeline (exporter update, dependency bump,
	// or a regression in FBXLoader.cpp) is caught even if it stays within the looser
	// plausibility bounds checked by tests/worker_skinning_sanity.cpp. Two things this
	// doubles as regression coverage for, using the real asset rather than a synthetic
	// fixture (none of Worker.fbx's meshes have >4 raw bone influences per vertex or
	// zero bones, so those specific edge cases aren't exercised here — see the note
	// at the end of this function):
	//  - Duplicate node names (Worker.fbx's RootNode->RootNode case, see
	//    FBXLoader::buildBoneHierarchy) must not introduce a self-parenting cycle.
	//  - Per-vertex bone weight normalization (FBXLoader::processBones) must keep
	//    every weighted vertex's four weights summing to ~1.0.
	// 3.8: the rules a post-process chain must meet, checked without a device.
	void testPostProcessChainValidation()
	{
		using namespace lightGraphics;
		PostProcessChain chain;
		require(!validatePostProcessChain(chain).empty(), "an empty chain is refused");
		PostProcessPass blur;
		blur.fragmentShader = "blur.frag.spv";
		blur.scale = 0.5f;
		blur.inputs = {{PostInputKind::SceneColor, 0, {}}};
		PostProcessPass last;
		last.fragmentShader = "last.frag.spv";
		last.inputs = {{PostInputKind::SceneColor, 0, {}}, {PostInputKind::SceneDepth, 0, {}}, {PostInputKind::PassOutput, 0, {}}};
		chain.passes = {blur, last};
		require(validatePostProcessChain(chain).empty(), "a scene pass followed by a pass reading it is accepted");

		PostProcessChain bad = chain;
		bad.passes[1].inputs[2].pass = 1; // reads itself
		require(!validatePostProcessChain(bad).empty(), "a pass cannot read its own output or a later one");
		bad = chain;
		bad.passes[0].scale = 0.01f;
		require(!validatePostProcessChain(bad).empty(), "a scale below 1/16 is refused");
		bad = chain;
		bad.passes[1].scale = 7.0f; // ignored for the last pass
		require(validatePostProcessChain(bad).empty(), "the last pass's scale is ignored");
		bad = chain;
		bad.passes[0].fragmentShader.clear();
		require(!validatePostProcessChain(bad).empty(), "a pass needs a shader");
		bad = chain;
		bad.passes[0].inputs.push_back({PostInputKind::Texture, 0, {}});
		require(!validatePostProcessChain(bad).empty(), "a texture input needs a texture");
		bad = chain;
		bad.passes[0].inputs.assign(kMaxPostInputs + 1, {PostInputKind::SceneColor, 0, {}});
		require(!validatePostProcessChain(bad).empty(), "too many inputs are refused");
		bad = chain;
		bad.passes.assign(kMaxPostProcessPasses + 1, blur);
		require(!validatePostProcessChain(bad).empty(), "too many passes are refused");

		// 3.10: history. A pass that keeps it may be read back as PassHistory by any pass (itself, earlier or later); others may not.
		PostProcessChain temporal = chain;
		temporal.passes[0].keepHistory = true;
		temporal.passes[0].inputs.push_back({PostInputKind::PassHistory, 0, {}}); // reads its own previous frame
		require(validatePostProcessChain(temporal).empty(), "a pass may read its own history");
		temporal.passes[1].inputs.push_back({PostInputKind::PassHistory, 0, {}});
		require(validatePostProcessChain(temporal).empty(), "a later pass may read the history of an earlier one");
		bad = temporal;
		bad.passes[0].keepHistory = false;
		require(!validatePostProcessChain(bad).empty(), "history of a pass that does not keep it is refused");
		bad = temporal;
		bad.passes[1].keepHistory = true;
		require(!validatePostProcessChain(bad).empty(), "the last pass writes the swapchain and cannot keep history");
		bad = temporal;
		bad.passes[1].inputs.push_back({PostInputKind::PassHistory, 5, {}});
		require(!validatePostProcessChain(bad).empty(), "history of a pass that does not exist is refused");
	}

	void testFBXLoaderWorkerAssetInvariants()
	{
#ifdef LVG_SOURCE_DIR
		const std::filesystem::path modelPath =
		    std::filesystem::path(LVG_SOURCE_DIR) / "assets" / "Worker.fbx";
#else
		const std::filesystem::path modelPath =
		    std::filesystem::path("assets") / "Worker.fbx";
#endif
		lightGraphics::FBXLoader loader;
		auto model = loader.loadModel(modelPath.string());
		require(model != nullptr, "failed to load Worker.fbx: " + loader.getLastError());

		require(model->bones.size() == 85,
		        "Worker.fbx global bone count changed from the pinned value of 85");
		require(model->meshes.size() == 12,
		        "Worker.fbx mesh count changed from the pinned value of 12");
		require(model->animations.size() == 24,
		        "Worker.fbx animation count changed from the pinned value of 24");

		int skinBindCount = 0;
		for (const auto& bone : model->bones)
		{
			if (bone.hasSkinBindTransform)
			{
				++skinBindCount;
			}
		}
		require(skinBindCount == 62,
		        "count of bones with an authoritative skin-cluster bind pose changed "
		        "from the pinned value of 62 — this drives which per-bone skinning "
		        "formula RiggedSkinning.h::buildRiggedFinalBoneMatrix uses");

		for (size_t i = 0; i < model->bones.size(); ++i)
		{
			require(model->bones[i].parentIndex != static_cast<int>(i),
			        "bone " + model->bones[i].name +
			            " is its own parent (duplicate-node-name handling regressed "
			            "into a self-cycle)");
		}

		for (const auto& mesh : model->meshes)
		{
			require(!mesh.bones.empty(), "Worker.fbx mesh unexpectedly has zero bones");
			for (const auto& vertex : mesh.vertices)
			{
				const float weightSum = vertex.boneWeights.x + vertex.boneWeights.y +
				                         vertex.boneWeights.z + vertex.boneWeights.w;
				if (weightSum > 1.0e-6f)
				{
					require(nearlyEqual(weightSum, 1.0f, 1.0e-3f),
					        "skinned vertex bone weights should sum to ~1.0 after "
					        "top-4 truncation and renormalization");
				}
			}
		}
	}
}

int main()
{
	try
	{
		testTransformIdentity();
		testTransformRoundTrip();
		testViewFrustumCulling();
		testSceneNodeHandleBasics();
		testPObjectProperties();
		testVkAppObjectIndexValidation();
		testVkAppObjectDescription();
		testCameraOrthographicProjection();
		testCameraDepthRange();
		testCameraStraightDown();
		testVkAppObjectVisibilityAndEmissive();
		testVkAppObjectHandleValidity();
		testVkAppLightHandleValidity();
		testVkAppHeadlessRiggedObject();
		testVkAppOrbitSettersMoveCameraImmediately();
		testWritePngRoundTrip();
		testMeshValidation();
		testScreenTextMesh();
		testTexture3DValidation();
		testBrickPool();
		testTransferFunctionSampling();
		testMaterialClippingAndVolumeValidation();
		testVolumeOpacityAndRenderOrdering();
		testVolumeTwoReportsAndDocumentation();
		testRotationGlyphDefaultMesh();
		testRotationGlyphRadialDimensions();
		testRotationGlyphDirection();
		testRotationGlyphTransform();
		testRotationGlyphInvalidDescriptions();
		testFBXLoaderRejectsMissingFile();
		testFBXLoaderRejectsMalformedFile();
		testFBXLoaderRejectsTruncatedFile();
		testFBXLoaderWorkerAssetInvariants();
		testPostProcessChainValidation();
	}
	catch (const std::exception& error)
	{
		std::cerr << "Unit test failed: " << error.what() << '\n';
		return 1;
	}

	std::cout << "Core type unit tests passed\n";
	return 0;
}
