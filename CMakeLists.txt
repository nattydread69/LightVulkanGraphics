cmake_minimum_required(VERSION 3.20)
project(libLightVulkanGraphics VERSION 3.7.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Single-config generators with no build type would install "noconfig" CMake export
# files that nothing selects, and each build type writes its own Targets-<config>.cmake,
# so a stale one can pin consumers to an old library. Default to Release so a plain
# configure produces and installs the release library. Pass -DCMAKE_BUILD_TYPE=...
# explicitly for Debug or RelWithDebInfo.
if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(LVG_BUILD_EXAMPLES "Build bundled example executables" ON)
option(LVG_BUILD_VOLUME_EXAMPLES "Build volume rendering examples" ON)
option(LVG_BUILD_VULKAN_INTEGRATION_TESTS "Build Vulkan tests that require a GPU" OFF)
option(LVG_ENABLE_WARNINGS "Enable recommended compiler warnings for project targets" ON)
option(LVG_WARNINGS_AS_ERRORS "Treat warnings as errors for project targets" OFF)
option(LVG_ENABLE_SANITIZERS "Enable Address/Undefined sanitizers for supported toolchains" OFF)
option(LVG_BUILD_UI "Build the LVGUI GUI layer" ON)
# LGPL consumers can keep the library replaceable by opting into a shared build.
# Static is the default for release-oriented application bundles.
option(LVG_BUILD_SHARED "Build the core LightVulkanGraphics library as a shared library" OFF)
# By default LVGUI is a static archive in the core library's link interface, so any
# consumer that instantiates widgets statically links LGPL code. A shared LVGUI
# keeps the whole library dynamically linked, which proprietary consumers need.
option(LVG_BUILD_UI_SHARED "Build LVGUI as a shared library instead of a static archive" OFF)
option(LVG_BUILD_DOXYGEN "Build Doxygen documentation" ON)
# Assimp (FBX loader) sourcing. OFF (default, used for release artifacts): fetch a pinned
# Assimp and build it statically with a trimmed importer set, so the shipped package has
# no Assimp dependency to map or install. ON: use an Assimp already on the machine
# (ASSIMP_ROOT, /usr, vcpkg...) -- intended for distro packages (.deb/.rpm), where the
# package manager should supply libassimp and dpkg-shlibdeps can record the dependency.
option(LVG_USE_SYSTEM_ASSIMP "Use a system/pre-installed Assimp instead of building a bundled static one" OFF)
set(LVG_ASSIMP_GIT_TAG "v5.4.3" CACHE STRING "Assimp tag fetched when LVG_USE_SYSTEM_ASSIMP is OFF")

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
include(FetchContent)
include(CTest)

set(LVG_PACKAGE_NAME "LightVulkanGraphics")
set(LVG_ABI_VERSION 3)
set(LVG_VERSION_MAJOR 3)
set(LVG_VERSION_MINOR 6)
set(LVG_VERSION_PATCH 0)
set(LVG_INSTALL_INCLUDEDIR "${CMAKE_INSTALL_INCLUDEDIR}/${LVG_PACKAGE_NAME}")
set(LVG_SHADER_INSTALL_DIR "${CMAKE_INSTALL_DATAROOTDIR}/${LVG_PACKAGE_NAME}/spv")
set(LVG_SHADER_INSTALL_FULL_DIR "${CMAKE_INSTALL_FULL_DATAROOTDIR}/${LVG_PACKAGE_NAME}/spv")
set(LVG_GENERATED_INCLUDE_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated/include")

file(MAKE_DIRECTORY "${LVG_GENERATED_INCLUDE_DIR}")
configure_file(
	${CMAKE_CURRENT_SOURCE_DIR}/cmake/LightVulkanGraphicsVersion.h.in
	${LVG_GENERATED_INCLUDE_DIR}/LightVulkanGraphicsVersion.h
	@ONLY
)

if (APPLE)
	set(LVG_BUILD_TREE_ORIGIN_RPATH "@loader_path")
elseif (UNIX)
	set(LVG_BUILD_TREE_ORIGIN_RPATH "\$ORIGIN")
endif()

if (LVG_ENABLE_SANITIZERS AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
	message(WARNING "LVG_ENABLE_SANITIZERS is only supported for GCC and Clang toolchains")
endif()

set(LVG_SANITIZER_LINK_FLAG "")
if (LVG_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU" AND NOT WIN32)
	set(LVG_SANITIZER_LINK_FLAG -fsanitize=address,undefined)
endif()

function(lvg_apply_project_options target)
	if (WIN32)
		target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
	endif()

	if (LVG_ENABLE_WARNINGS)
		if (MSVC)
			target_compile_options(${target} PRIVATE /W4 /permissive-)
			if (LVG_WARNINGS_AS_ERRORS)
				target_compile_options(${target} PRIVATE /WX)
			endif()
		else()
			target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)
			if (LVG_WARNINGS_AS_ERRORS)
				target_compile_options(${target} PRIVATE -Werror)
			endif()
		endif()
	endif()

	if (LVG_SANITIZER_LINK_FLAG)
		target_compile_options(${target} PRIVATE ${LVG_SANITIZER_LINK_FLAG} -fno-omit-frame-pointer)
		target_link_options(${target} PRIVATE ${LVG_SANITIZER_LINK_FLAG})
	endif()
endfunction()

# ---------------- Vulkan (robust) ----------------
find_package(Vulkan QUIET)
if (NOT TARGET Vulkan::Vulkan)
	# Create an imported target from legacy variables if needed
	if (Vulkan_FOUND OR Vulkan_INCLUDE_DIRS OR Vulkan_LIBRARIES OR Vulkan_LIBRARY)
		set(_VULKAN_INC "${Vulkan_INCLUDE_DIRS}")
		if (NOT _VULKAN_INC)
			find_path(_VULKAN_INC vulkan/vulkan.h
				HINTS "$ENV{VULKAN_SDK}/Include" "/usr/include" "/usr/local/include")
		endif()
		set(_VULKAN_LIB "${Vulkan_LIBRARY}")
		if (NOT _VULKAN_LIB)
			if (Vulkan_LIBRARIES)
				list(GET Vulkan_LIBRARIES 0 _VULKAN_LIB)
			else()
				find_library(_VULKAN_LIB NAMES vulkan Vulkan
					HINTS "$ENV{VULKAN_SDK}/Lib" "$ENV{VULKAN_SDK}/lib"
					      "/usr/lib" "/usr/lib/x86_64-linux-gnu" "/usr/local/lib")
			endif()
		endif()
		if (NOT _VULKAN_LIB)
			message(FATAL_ERROR "Found Vulkan headers but not the lib. Install libvulkan-dev or the LunarG SDK.")
		endif()
		add_library(Vulkan::Vulkan UNKNOWN IMPORTED)
		set_target_properties(Vulkan::Vulkan PROPERTIES
			IMPORTED_LOCATION "${_VULKAN_LIB}"
			INTERFACE_INCLUDE_DIRECTORIES "${_VULKAN_INC}")
	else()
		message(FATAL_ERROR "Vulkan not found. Install libvulkan-dev / LunarG SDK.")
	endif()
endif()

# ---------------- GLM (export-safe) ----------------
find_package(glm QUIET CONFIG)

if (TARGET glm::glm)
    # Great: use the proper imported target both for build and for install.
    set(LVG_GLM_BUILD_TARGET   glm::glm)
    set(LVG_GLM_INSTALL_TARGET glm::glm)
else()
    include(FetchContent)

    # Populate sources only (no 'glm' target), avoid CMP0169 warnings.
    if (POLICY CMP0169)
        cmake_policy(SET CMP0169 OLD)
    endif()

    FetchContent_Declare(
        glm
        GIT_REPOSITORY https://github.com/g-truc/glm.git
        GIT_TAG        1.0.1
    )
    FetchContent_Populate(glm)  # gives you ${glm_SOURCE_DIR}

    # Build-only header shim (NOT exported; no '::' in the name)
    add_library(lvg_glm_headers INTERFACE)
    target_include_directories(lvg_glm_headers INTERFACE "${glm_SOURCE_DIR}")

    set(LVG_GLM_BUILD_TARGET   lvg_glm_headers)  # used while building this project
    set(LVG_GLM_INSTALL_TARGET glm::glm)         # consumer must provide via find_dependency(glm)
endif()



# ---------------- GLFW (prefer system; fallback fetch) ----------------
set(GLFW_LIB_TARGET "")
# What LightVulkanGraphicsUI's *installed* interface asks a downstream consumer to
# provide (via LightVulkanGraphicsConfig.cmake's find_dependency(glfw3 CONFIG) --
# see the $<INSTALL_INTERFACE:...> use of this below). Set alongside GLFW_LIB_TARGET
# in each branch below rather than assumed fixed: glfw3's CONFIG package has
# exported either the plain 'glfw' target or the namespaced 'glfw::glfw' target
# depending on version/distro (this system's apt package exports plain 'glfw'), so
# whichever one we actually found here is exactly what a downstream consumer's own
# find_dependency(glfw3 CONFIG) will produce too, for the first two (imported-target)
# branches below.
#
# The FetchContent fallback branch is different and needs an explicit, DIFFERENT
# guess: FetchContent_MakeAvailable(glfw) builds glfw's own CMakeLists.txt, which
# creates a real, local, non-imported target literally named 'glfw' -- and CMake's
# install(EXPORT) validator resolves any name in an exported interface against every
# target that exists ANYWHERE in this build, not just the branch that produced the
# string. So using that same bare 'glfw' string here (even wrapped in
# $<INSTALL_INTERFACE:...>, which only controls WHEN the string is used, not whether
# it's checked) still collides with that real local target and fails with "requires
# target glfw that is not in any export set" -- $<BUILD_INTERFACE:>/
# $<INSTALL_INTERFACE:> splitting alone does not dodge this, unlike for an IMPORTED
# target (which is unconditionally exempt from the check). The fix mirrors glm's own
# FetchContent fallback just above (LVG_GLM_BUILD_TARGET='lvg_glm_headers', a name
# with no '::' that deliberately avoids colliding with 'glm::glm'): guess the
# namespaced 'glfw::glfw' instead of plain 'glfw' for this branch only. Nothing in
# this build is ever named 'glfw::glfw' (only plain 'glfw' exists locally), so the
# validator finds no matching local target and passes the string through unchecked,
# exactly as intended for a name meant to be resolved later on the consumer's own
# system.
set(LVG_GLFW_INSTALL_TARGET "")
find_package(glfw3 CONFIG QUIET)            # exports glfw::glfw or plain glfw
if (TARGET glfw::glfw)
	set(GLFW_LIB_TARGET glfw::glfw)
	set(LVG_GLFW_INSTALL_TARGET glfw::glfw)
elseif (TARGET glfw)
	set(GLFW_LIB_TARGET glfw)
	set(LVG_GLFW_INSTALL_TARGET glfw)
else()
	find_package(glfw3 QUIET)               # module mode -> target 'glfw'
	if (TARGET glfw)
		set(GLFW_LIB_TARGET glfw)
		set(LVG_GLFW_INSTALL_TARGET glfw)
	else()
		message(STATUS "System glfw3 not found; fetching from source")
		FetchContent_Declare(
			glfw
			GIT_REPOSITORY https://github.com/glfw/glfw.git
			GIT_TAG        3.3.9
		)
		# Choose ONE platform backend you actually have dev packages for:
		set(GLFW_BUILD_X11     ON  CACHE BOOL "" FORCE)
		set(GLFW_BUILD_WAYLAND OFF CACHE BOOL "" FORCE)
		set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
		set(GLFW_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
		set(GLFW_BUILD_DOCS     OFF CACHE BOOL "" FORCE)
		set(GLFW_INSTALL        OFF CACHE BOOL "" FORCE)
		FetchContent_MakeAvailable(glfw)
		set(GLFW_LIB_TARGET glfw)
		# NOT 'glfw' -- see the comment above this if/else chain: that would collide
		# with this branch's own local 'glfw' target and fail install(EXPORT).
		set(LVG_GLFW_INSTALL_TARGET glfw::glfw)
	endif()
endif()

# ---------------- Assimp (FBX loader) ----------------
# Two modes, selected by LVG_USE_SYSTEM_ASSIMP (see the option's comment above).
set(ASSIMP_ROOT "" CACHE PATH "Path to local Assimp installation")
set(ASSIMP_USE_CONFIG OFF CACHE BOOL "Use assimp's CMake package config")
set(ASSIMP_USE_FETCHCONTENT OFF CACHE BOOL "Deprecated: bundled Assimp is now the default; kept so old command lines still work")
set(ASSIMP_CONTRIB_INCLUDE_DIR "")
set(LVG_ASSIMP_BUNDLED OFF)
set(LVG_ASSIMP_LINK_TARGET assimp::assimp)

if (NOT LVG_USE_SYSTEM_ASSIMP OR ASSIMP_USE_FETCHCONTENT)
	set(LVG_ASSIMP_BUNDLED ON)
endif()

if (NOT LVG_ASSIMP_BUNDLED)
	if (ASSIMP_ROOT)
		list(PREPEND CMAKE_PREFIX_PATH "${ASSIMP_ROOT}")
	endif()

	if (WIN32 AND NOT ASSIMP_ROOT)
		# Common Windows build-from-source locations (build dir alongside source dir)
		set(_assimp_win_candidates
			"C:/dev/assimp/build"
			"C:/assimp/build"
			"C:/libs/assimp/build"
			"$ENV{USERPROFILE}/source/repos/assimp/build"
		)
		# Also check vcpkg
		if (DEFINED ENV{VCPKG_ROOT})
			list(APPEND _assimp_win_candidates "$ENV{VCPKG_ROOT}/installed/x64-windows")
		endif()
		foreach(_candidate IN LISTS _assimp_win_candidates)
			# scene.h is in the source tree; config.h is generated into the build tree
			cmake_path(GET _candidate PARENT_PATH _candidate_src)
			if (EXISTS "${_candidate_src}/include/assimp/scene.h" OR
				EXISTS "${_candidate}/include/assimp/config.h")
				set(ASSIMP_ROOT "${_candidate}" CACHE PATH "Path to local Assimp installation" FORCE)
				message(STATUS "Auto-detected Assimp at: ${_candidate}")
				break()
			endif()
		endforeach()
	endif()

	# When built from source, headers are split: generated headers in the build
	# tree (include/) and original headers in the source tree (../include/).
	if (ASSIMP_ROOT)
		cmake_path(GET ASSIMP_ROOT PARENT_PATH _assimp_src_root)
		set(_assimp_include_hints "${ASSIMP_ROOT}" "${_assimp_src_root}")
	else()
		set(_assimp_include_hints "")
	endif()

	find_path(ASSIMP_INCLUDE_DIR
		NAMES assimp/scene.h
		HINTS ${_assimp_include_hints}
		PATH_SUFFIXES include
	)

	find_library(ASSIMP_LIBRARY
		NAMES assimp libassimp assimp-vc143-mt assimp-vc142-mt assimp-vc141-mt
		HINTS ${ASSIMP_ROOT}
		PATH_SUFFIXES lib lib64 lib/Release lib/Debug lib/x86_64-linux-gnu
	)

	if (ASSIMP_LIBRARY AND ASSIMP_INCLUDE_DIR)
		# For from-source builds, also include the build tree for generated headers
		# (e.g. assimp/config.h, assimp/revision.h which are not in the source tree)
		set(_assimp_all_includes "${ASSIMP_INCLUDE_DIR}")
		if (ASSIMP_ROOT AND EXISTS "${ASSIMP_ROOT}/include/assimp/config.h")
			list(APPEND _assimp_all_includes "${ASSIMP_ROOT}/include")
		endif()

		add_library(assimp::assimp UNKNOWN IMPORTED)
		set_target_properties(assimp::assimp PROPERTIES
			IMPORTED_LOCATION "${ASSIMP_LIBRARY}"
			INTERFACE_INCLUDE_DIRECTORIES "${_assimp_all_includes}"
		)
		message(STATUS "Found assimp library: ${ASSIMP_LIBRARY}")
		message(STATUS "Found assimp headers: ${_assimp_all_includes}")

		# On Windows the import lib and DLL live in different trees (lib/ vs bin/).
		# Derive the DLL path so examples can copy it as a post-build step.
		if (WIN32 AND ASSIMP_LIBRARY MATCHES "\\.lib$")
			string(REGEX REPLACE "/lib/" "/bin/" _assimp_dll_path "${ASSIMP_LIBRARY}")
			string(REGEX REPLACE "\\.lib$" ".dll" _assimp_dll_path "${_assimp_dll_path}")
			if (EXISTS "${_assimp_dll_path}")
				set(ASSIMP_DLL "${_assimp_dll_path}" CACHE FILEPATH "Path to the assimp runtime DLL (Windows only)")
				message(STATUS "Found assimp DLL: ${ASSIMP_DLL}")
			endif()
		endif()
	endif()

	if (NOT TARGET assimp::assimp AND ASSIMP_USE_CONFIG)
		find_package(assimp QUIET)
		find_package(Assimp QUIET)

		if (TARGET Assimp::Assimp AND NOT TARGET assimp::assimp)
			add_library(assimp::assimp ALIAS Assimp::Assimp)
		endif()

		if (NOT TARGET assimp::assimp)
			if (ASSIMP_LIBRARIES AND NOT ASSIMP_LIBRARY)
				list(GET ASSIMP_LIBRARIES 0 ASSIMP_LIBRARY)
			endif()
			if (ASSIMP_INCLUDE_DIRS AND NOT ASSIMP_INCLUDE_DIR)
				list(GET ASSIMP_INCLUDE_DIRS 0 ASSIMP_INCLUDE_DIR)
			endif()

			if (ASSIMP_LIBRARY AND ASSIMP_INCLUDE_DIR)
				add_library(assimp::assimp UNKNOWN IMPORTED)
				set_target_properties(assimp::assimp PROPERTIES
					IMPORTED_LOCATION "${ASSIMP_LIBRARY}"
					INTERFACE_INCLUDE_DIRECTORIES "${ASSIMP_INCLUDE_DIR}"
				)
			endif()
		endif()
	endif()

endif()

if (LVG_ASSIMP_BUNDLED)
	FetchContent_Declare(
		assimp
		GIT_REPOSITORY https://github.com/assimp/assimp.git
		GIT_TAG        ${LVG_ASSIMP_GIT_TAG}
		GIT_SHALLOW    TRUE
	)

	# Static, minimal, no tools: this is linked privately into LightVulkanGraphics.
	set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
	set(ASSIMP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
	set(ASSIMP_BUILD_ASSIMP_TOOLS OFF CACHE BOOL "" FORCE)
	set(ASSIMP_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
	set(ASSIMP_BUILD_DOCS OFF CACHE BOOL "" FORCE)
	set(ASSIMP_NO_EXPORT ON CACHE BOOL "" FORCE)
	set(ASSIMP_INSTALL OFF CACHE BOOL "" FORCE)
	set(ASSIMP_BUILD_ZLIB ON CACHE BOOL "" FORCE)
	set(ASSIMP_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
	set(ASSIMP_INJECT_DEBUG_POSTFIX OFF CACHE BOOL "" FORCE)
	# Importers the engine actually uses. Add formats here if the loaders grow.
	set(ASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT OFF CACHE BOOL "" FORCE)
	foreach(_fmt FBX GLTF OBJ COLLADA STL PLY 3DS BLEND)
		set(ASSIMP_BUILD_${_fmt}_IMPORTER ON CACHE BOOL "" FORCE)
	endforeach()

	FetchContent_MakeAvailable(assimp)
	set(LVG_ASSIMP_LINK_TARGET assimp)
	set(ASSIMP_CONTRIB_INCLUDE_DIR "${assimp_SOURCE_DIR}/contrib")
	# Silence third-party warnings so LVG_WARNINGS_AS_ERRORS only judges our code.
	foreach(_t assimp zlibstatic)
		if (TARGET ${_t})
			target_compile_options(${_t} PRIVATE
				$<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-w>
				$<$<CXX_COMPILER_ID:MSVC>:/w>)
		endif()
	endforeach()
	# Assimp's bundled zlib 1.2.13 (also in Assimp 6.x) has `#define fdopen(fd,mode) NULL`
	# for TARGET_OS_MAC unless `fdopen` is already a macro. Recent Apple SDKs (Xcode 16)
	# declare the real fdopen() in <stdio.h>, so that override mangles the declaration
	# and zutil.c fails to compile. Pre-defining fdopen as itself makes zlib's
	# `#ifndef fdopen` guard skip the override and leaves the SDK declaration intact.
	if (APPLE AND TARGET zlibstatic)
		target_compile_definitions(zlibstatic PRIVATE fdopen=fdopen)
	endif()
	message(STATUS "Assimp: bundled static ${LVG_ASSIMP_GIT_TAG}")
elseif (NOT TARGET assimp::assimp)
	message(FATAL_ERROR
		"LVG_USE_SYSTEM_ASSIMP=ON but no Assimp was found.\n"
		"Install libassimp-dev (or equivalent), set ASSIMP_ROOT, or configure with\n"
		"-DLVG_USE_SYSTEM_ASSIMP=OFF to build the bundled copy."
	)
endif()

# ---------------- Sources ----------------
# src/ui/ is excluded: it belongs exclusively to the LightVulkanGraphicsUI target below.
# Globbing it in here too would compile every src/ui/*.cpp symbol into both libraries --
# exactly the duplicate-symbol hazard docs/gui/03-text-and-fonts.md calls out.
#
# Excluded by exact-path removal (list(REMOVE_ITEM ...)) rather than a path-string
# regex: both globs below come from the same file(GLOB_RECURSE) call, so they use
# whatever separator convention CMake normalizes to on the current platform, and
# REMOVE_ITEM matches whole list entries rather than a substring. That keeps this
# correct on Windows without depending on CMake's forward-slash normalization, and
# unlike a regex such as "/src/ui/", it cannot accidentally swallow an unrelated future
# directory (e.g. src/ui_platform/) just because its name shares a prefix.
#
# Deliberately NOT CONFIGURE_DEPENDS: that flag makes Ninja re-run CMake's own
# configure step (rewriting build.ninja/.ninja_log/CMakeFiles/*) whenever it
# suspects the glob results might have changed -- including as the first step of
# a plain `sudo make install`/`sudo ninja install`/`sudo cmake --install`, since
# those depend on the build being current. Since that whole invocation runs as
# root, the regenerated files come out root-owned, silently breaking the next
# ordinary (non-sudo) build with "Permission denied" until someone chowns the
# build directory back. Without CONFIGURE_DEPENDS, adding/removing a source
# file just needs one manual reconfigure (`cmake .` in the build directory, or
# any `cmake --build`/`cmake --install` after touching CMakeLists.txt itself)
# to pick it up -- a small, occasional manual step traded for never having a
# routine sudo install corrupt build-directory ownership.
file(GLOB_RECURSE SOURCES
	"${PROJECT_SOURCE_DIR}/src/*.cpp"
	"${PROJECT_SOURCE_DIR}/src/*.cxx"
	"${PROJECT_SOURCE_DIR}/src/*.cc"
)
file(GLOB_RECURSE LVGUI_EXCLUDED_SOURCES
	"${PROJECT_SOURCE_DIR}/src/ui/*.cpp"
	"${PROJECT_SOURCE_DIR}/src/ui/*.cxx"
	"${PROJECT_SOURCE_DIR}/src/ui/*.cc"
)
list(REMOVE_ITEM SOURCES ${LVGUI_EXCLUDED_SOURCES})

if(LVG_BUILD_SHARED)
	add_library(${PROJECT_NAME} SHARED ${SOURCES})
	set_target_properties(${PROJECT_NAME} PROPERTIES
		VERSION ${PROJECT_VERSION}
		SOVERSION ${LVG_ABI_VERSION})
else()
	add_library(${PROJECT_NAME} STATIC ${SOURCES})
endif()
set_target_properties(${PROJECT_NAME} PROPERTIES
	OUTPUT_NAME "LightVulkanGraphics"
	EXPORT_NAME ${LVG_PACKAGE_NAME}
	DEBUG_POSTFIX "")
add_library(${LVG_PACKAGE_NAME} ALIAS ${PROJECT_NAME})
add_library(${LVG_PACKAGE_NAME}::${LVG_PACKAGE_NAME} ALIAS ${PROJECT_NAME})

# ---------------- Shaders (SPIR-V) ----------------
set(SHADER_DIR ${CMAKE_CURRENT_SOURCE_DIR}/shaders)
set(SPV_DIR    ${CMAKE_CURRENT_BINARY_DIR}/spv)
file(MAKE_DIRECTORY ${SPV_DIR})

# glslc detection
if (EXISTS "$ENV{VULKAN_SDK}/Bin/glslc")
	set(GLSLC "$ENV{VULKAN_SDK}/Bin/glslc")
elseif (EXISTS "$ENV{VULKAN_SDK}/bin/glslc")
	set(GLSLC "$ENV{VULKAN_SDK}/bin/glslc")
else()
	find_program(GLSLC glslc)
endif()
if (NOT GLSLC)
	message(FATAL_ERROR "glslc not found. Ensure Vulkan SDK is installed and glslc is on PATH.")
endif()

# lvg_compile_shader(<stage> <shader-basename-without-extension-or-stage-suffix> <out-var>)
# Compiles ${SHADER_DIR}/<name>.<stage> to ${SPV_DIR}/<name>.<stage>.spv and appends the
# output path to ALL_SHADER_SPVS (used to build the Shaders target's DEPENDS list).
function(lvg_compile_shader stage name)
	set(_src ${SHADER_DIR}/${name}.${stage})
	set(_spv ${SPV_DIR}/${name}.${stage}.spv)
	add_custom_command(
		OUTPUT ${_spv}
		COMMAND ${GLSLC} -fshader-stage=${stage} -o ${_spv} ${_src}
		DEPENDS ${_src}
		COMMENT "Compiling ${_src}"
	)
	set(ALL_SHADER_SPVS ${ALL_SHADER_SPVS} ${_spv} PARENT_SCOPE)
endfunction()

lvg_compile_shader(vert instanced_sphere)
lvg_compile_shader(frag instanced_sphere)
lvg_compile_shader(vert flexible_shape)
lvg_compile_shader(frag flexible_shape)
lvg_compile_shader(vert rigged_mesh)
lvg_compile_shader(frag rigged_mesh)
lvg_compile_shader(comp rigged_skin)
lvg_compile_shader(vert wireframe)
lvg_compile_shader(frag wireframe)
lvg_compile_shader(vert unlit)
lvg_compile_shader(frag unlit)
lvg_compile_shader(vert shadow_depth)
lvg_compile_shader(vert shadow_mesh)
lvg_compile_shader(vert shadow_cutout)
lvg_compile_shader(frag shadow_cutout)
lvg_compile_shader(vert custom_mesh)
lvg_compile_shader(frag custom_mesh)
lvg_compile_shader(frag custom_mesh_unlit)
lvg_compile_shader(vert textured_mesh)
lvg_compile_shader(frag textured_mesh)
lvg_compile_shader(frag textured_mesh_unlit)
lvg_compile_shader(frag splat_terrain)
lvg_compile_shader(vert scene_lit_mesh)
lvg_compile_shader(frag scene_lit_mesh)
lvg_compile_shader(vert screen_text)
lvg_compile_shader(frag screen_text)
lvg_compile_shader(vert fullscreen)
lvg_compile_shader(vert volume_raymarch)
lvg_compile_shader(frag volume_raymarch)
if(LVG_BUILD_UI)
	lvg_compile_shader(vert ui)
	lvg_compile_shader(frag ui)
	lvg_compile_shader(frag ui_image)
	lvg_compile_shader(frag ui_sdf)
endif()

# Create shader target that depends on all compiled shaders
add_custom_target(Shaders ALL DEPENDS ${ALL_SHADER_SPVS})

# Ensure shaders build whenever the lib builds (so install will have them)
add_dependencies(${PROJECT_NAME} Shaders)

# ---------------- Public includes & link ----------------
target_include_directories(${PROJECT_NAME}
	PUBLIC
		$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
		$<BUILD_INTERFACE:${LVG_GENERATED_INCLUDE_DIR}>
		$<INSTALL_INTERFACE:${LVG_INSTALL_INCLUDEDIR}>
	PRIVATE
		${PROJECT_SOURCE_DIR}/include/internal
		${PROJECT_SOURCE_DIR}/external
)

if (ASSIMP_CONTRIB_INCLUDE_DIR)
	target_include_directories(${PROJECT_NAME} PRIVATE
		$<BUILD_INTERFACE:${ASSIMP_CONTRIB_INCLUDE_DIR}>
	)
endif()

target_link_libraries(${PROJECT_NAME}
  PUBLIC
    Vulkan::Vulkan
    $<BUILD_INTERFACE:${LVG_GLM_BUILD_TARGET}>
    $<INSTALL_INTERFACE:glm::glm>
  PRIVATE
    $<BUILD_INTERFACE:${GLFW_LIB_TARGET}>
    $<INSTALL_INTERFACE:${LVG_GLFW_INSTALL_TARGET}>
    ${CMAKE_DL_LIBS}
)

target_link_libraries(${PROJECT_NAME} PRIVATE ${LVG_ASSIMP_LINK_TARGET})
# std::thread: updateAnimations()'s worker pool (src/RiggedAnimation.cpp).
find_package(Threads REQUIRED)
target_link_libraries(${PROJECT_NAME} PRIVATE Threads::Threads)
target_compile_definitions(${PROJECT_NAME} PRIVATE
	LVG_BUILD_SHADER_DIR="${SPV_DIR}"
	LVG_DEFAULT_SHADER_INSTALL_DIR="${LVG_SHADER_INSTALL_FULL_DIR}"
)
lvg_apply_project_options(${PROJECT_NAME})
if (LVG_SANITIZER_LINK_FLAG)
	# A sanitized shared library still needs downstream consumers to link the sanitizer runtimes.
	target_link_options(${PROJECT_NAME} INTERFACE ${LVG_SANITIZER_LINK_FLAG})
endif()

if (WIN32)
	target_compile_definitions(${PROJECT_NAME} PRIVATE VK_USE_PLATFORM_WIN32_KHR)
	set_target_properties(${PROJECT_NAME} PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
endif()

if(LVG_BUILD_UI)
	# LVGUI_EXCLUDED_SOURCES (computed above, in the core "Sources" section) is the
	# authoritative glob of src/ui/*.cpp -- reuse it here instead of hand-listing files,
	# so adding/removing a src/ui/*.cpp source only ever requires touching the source
	# tree, never this list.
	set(LVGUI_SOURCES ${LVGUI_EXCLUDED_SOURCES})

	if(LVG_BUILD_UI_SHARED)
		add_library(LightVulkanGraphicsUI SHARED ${LVGUI_SOURCES})
		set_target_properties(LightVulkanGraphicsUI PROPERTIES
			VERSION ${PROJECT_VERSION}
			SOVERSION ${LVG_ABI_VERSION}
			WINDOWS_EXPORT_ALL_SYMBOLS ON)
	else()
		add_library(LightVulkanGraphicsUI ${LVGUI_SOURCES})
	endif()
	add_library(LightVulkanGraphics::UI ALIAS LightVulkanGraphicsUI)

	target_compile_features(LightVulkanGraphicsUI PUBLIC cxx_std_17)

	# Linked into the core SHARED library below, so its objects must be PIC.
	set_target_properties(LightVulkanGraphicsUI PROPERTIES POSITION_INDEPENDENT_CODE ON)

	target_include_directories(LightVulkanGraphicsUI PUBLIC
		$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
		$<INSTALL_INTERFACE:include>
	)
	target_include_directories(LightVulkanGraphicsUI PRIVATE
		${PROJECT_SOURCE_DIR}/include/internal/ui
		${PROJECT_SOURCE_DIR}/external
	)

	# GuiContext's own bundled-font fallback search (GuiContext.cpp,
	# findBundledFontPath() -- used only when a caller constructs a bare GuiContext
	# directly, without VkApp) needs this too, not just the core target's identical
	# definition below: the UI library cannot call into VkApp::findFontPath() (the
	# dependency runs core -> UI, never the reverse), so its search is a self-contained
	# duplicate that needs its own copy of this same build-tree path.
	target_compile_definitions(LightVulkanGraphicsUI PRIVATE
		LVG_BUILD_FONT_DIR="${PROJECT_SOURCE_DIR}/assets/fonts"
	)

	# The dependency runs core -> UI, never the reverse. LVGUI is a self-contained
	# toolkit: layers 1-2 (Types/DrawList/Font/Utf8) are pure glm+std, and UiRenderer
	# takes explicit Vulkan handles rather than reaching into VkApp. Linking
	# LightVulkanGraphics here instead would be a cycle -- core has to call into the UI
	# to record it into the frame (and to expose VkApp::gui()) -- and CMake
	# rejects cycles unless every target in them is STATIC, which core is not.
	# It also keeps the headless UI tests free of Vulkan, assimp and glfw *headers* --
	# UiRenderer.* and UiPlatformGlfw.* still need Vulkan/GLFW PRIVATE to
	# link, but nothing in include/lightVulkanGraphics/ui/ exposes either.
	target_link_libraries(LightVulkanGraphicsUI
		PUBLIC
			$<BUILD_INTERFACE:${LVG_GLM_BUILD_TARGET}>
			$<INSTALL_INTERFACE:glm::glm>
		PRIVATE
			Vulkan::Vulkan
			$<BUILD_INTERFACE:${GLFW_LIB_TARGET}>
			$<INSTALL_INTERFACE:${LVG_GLFW_INSTALL_TARGET}>
	)
	lvg_apply_project_options(LightVulkanGraphicsUI)
	if (LVG_SANITIZER_LINK_FLAG)
		# Consumers that link ONLY LightVulkanGraphics::UI (the headless tests do) still
		# need the sanitizer runtimes on their link line. lvg_apply_project_options adds
		# them PRIVATE, which a static library does not propagate, and since the UI
		# target deliberately no longer links the core library they cannot arrive via
		# core's INTERFACE options either.
		target_link_options(LightVulkanGraphicsUI INTERFACE ${LVG_SANITIZER_LINK_FLAG})
	endif()

	# Core owns and drives the UI renderer, so it links the UI target (see above).
	# UI symbols are linked PUBLIC so external code can use the UI API
	target_link_libraries(${PROJECT_NAME} PUBLIC LightVulkanGraphicsUI)

	# The core library advertises GUI availability to its consumers.
	target_compile_definitions(${PROJECT_NAME} PUBLIC LVG_WITH_UI)

	# The atlas needs the bundled font at build time, before install rules formalise font
	# payload installation; mirrors the LVG_BUILD_SHADER_DIR convention above.
	# LightVulkanGraphicsUI gets the identical definition too, for its OWN, separate
	# fallback search (see the comment there) -- this one is what VkApp::findFontPath()
	# (VkAppUi.cpp) reads for every VkApp-based consumer.
	target_compile_definitions(${PROJECT_NAME} PRIVATE
		LVG_BUILD_FONT_DIR="${PROJECT_SOURCE_DIR}/assets/fonts"
	)
endif()

# ---------------- Install rules (enables `sudo make install`) ----------------
# 1) Library + export usage requirements
install(TARGETS ${PROJECT_NAME}
    EXPORT LightVulkanGraphicsTargets
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)

# 1a) Bundled Assimp, static core only. A static libLightVulkanGraphics.a keeps
#     unresolved references to its private deps, so the exported target lists them as
#     link-only dependencies; they must therefore live in the same export set. (A shared
#     core absorbs the static Assimp at link time and exports nothing extra.)
if (LVG_ASSIMP_BUNDLED AND NOT LVG_BUILD_SHARED)
	set(_lvg_bundled_deps assimp)
	if (TARGET zlibstatic)
		list(APPEND _lvg_bundled_deps zlibstatic)
	endif()
	install(TARGETS ${_lvg_bundled_deps}
		EXPORT LightVulkanGraphicsTargets
		ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}/${LVG_PACKAGE_NAME}/third_party
	)
endif()

# 1b) UI Library (optional)
if(LVG_BUILD_UI)
	install(TARGETS LightVulkanGraphicsUI
		EXPORT LightVulkanGraphicsTargets
		RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
		LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
		ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
	)
endif()

# 2) Public headers (everything under include/, except include/internal/ -- the
#    library's private headers, never installed -- and lightVulkanGraphics/ui/,
#    which 2b below installs separately at its own destination). Excluding it
#    here unconditionally -- not just when LVG_BUILD_UI is OFF -- means an
#    LVG_BUILD_UI=OFF install has no trace of GUI headers anywhere: with the
#    GUI target's headers, sources and shaders already all gated on that
#    option, this was the one place they still leaked into every install
#    regardless of the flag.
install(DIRECTORY ${PROJECT_SOURCE_DIR}/include/
	DESTINATION ${LVG_INSTALL_INCLUDEDIR}
	PATTERN "ui" EXCLUDE
	PATTERN "internal" EXCLUDE
)
install(FILES
	${LVG_GENERATED_INCLUDE_DIR}/LightVulkanGraphicsVersion.h
	DESTINATION ${LVG_INSTALL_INCLUDEDIR}
)

# 2b) UI public headers (if built)
if(LVG_BUILD_UI)
	install(DIRECTORY ${PROJECT_SOURCE_DIR}/include/lightVulkanGraphics/
		DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/lightVulkanGraphics
	)
endif()

# 3) SPIR-V payloads (install whatever .spv were generated)
#    Because the library depends on Shaders, running `make install` will build them first.
install(DIRECTORY ${SPV_DIR}/
	DESTINATION ${LVG_SHADER_INSTALL_DIR}
	FILES_MATCHING REGEX ".*\\.spv$"
)

# 4) Exported targets file
install(EXPORT LightVulkanGraphicsTargets
	FILE LightVulkanGraphicsTargets.cmake
	NAMESPACE ${LVG_PACKAGE_NAME}::
	DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/${LVG_PACKAGE_NAME}
)

# 5) Package config files for find_package()
write_basic_package_version_file(
	${CMAKE_CURRENT_BINARY_DIR}/${LVG_PACKAGE_NAME}ConfigVersion.cmake
	VERSION ${PROJECT_VERSION}
	COMPATIBILITY SameMajorVersion
)
configure_package_config_file(
	${CMAKE_CURRENT_SOURCE_DIR}/cmake/${LVG_PACKAGE_NAME}Config.cmake.in
	${CMAKE_CURRENT_BINARY_DIR}/${LVG_PACKAGE_NAME}Config.cmake
	INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/${LVG_PACKAGE_NAME}
)
install(FILES
	${CMAKE_CURRENT_BINARY_DIR}/${LVG_PACKAGE_NAME}Config.cmake
	${CMAKE_CURRENT_BINARY_DIR}/${LVG_PACKAGE_NAME}ConfigVersion.cmake
	DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/${LVG_PACKAGE_NAME}
)

# 6) Third-party licence texts. Bundled (statically linked) code must ship its licence.
install(FILES ${PROJECT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md
	DESTINATION ${CMAKE_INSTALL_DOCDIR})
if (LVG_ASSIMP_BUNDLED AND EXISTS "${assimp_SOURCE_DIR}/LICENSE")
	install(FILES ${assimp_SOURCE_DIR}/LICENSE
		DESTINATION ${CMAKE_INSTALL_DOCDIR}/third_party
		RENAME LICENSE.assimp)
endif()

# 7) Packaging (`cpack` / `cmake --build build --target package`)
include(cmake/LvgCPack.cmake)

# Doxygen documentation target
if(LVG_BUILD_DOXYGEN)
	find_package(Doxygen)
	if(DOXYGEN_FOUND)
		configure_file(
			${CMAKE_CURRENT_SOURCE_DIR}/Doxyfile.in
			${CMAKE_CURRENT_BINARY_DIR}/Doxyfile @ONLY
		)
		add_custom_target(doxygen
			COMMAND ${DOXYGEN_EXECUTABLE} ${CMAKE_CURRENT_BINARY_DIR}/Doxyfile
			WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
			COMMENT "Generating API documentation with Doxygen"
			VERBATIM
		)
		# Install documentation
		install(DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/docs/html/
			DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/doc/${LVG_PACKAGE_NAME}
			OPTIONAL
		)
	else()
		message(WARNING "Doxygen not found: documentation will not be built")
	endif()
endif()

# Uninstall target
if(NOT TARGET uninstall)
	configure_file(
		"${CMAKE_CURRENT_SOURCE_DIR}/cmake/cmake_uninstall.cmake.in"
		"${CMAKE_CURRENT_BINARY_DIR}/cmake_uninstall.cmake"
		IMMEDIATE @ONLY)
	add_custom_target(uninstall
		COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_BINARY_DIR}/cmake_uninstall.cmake)
	message(STATUS "Added 'uninstall' target: use 'cmake --build build --target uninstall' or 'make uninstall'")
endif()

# Add examples

function(lvg_configure_build_tree_example target)
	target_link_libraries(${target} PRIVATE ${PROJECT_NAME})
	lvg_apply_project_options(${target})

	if (LVG_BUILD_TREE_ORIGIN_RPATH)
		# Prefer the sibling build-tree library over unrelated system installs.
		set_target_properties(${target} PROPERTIES
			BUILD_RPATH "${LVG_BUILD_TREE_ORIGIN_RPATH}"
		)

		if (UNIX AND NOT APPLE)
			target_link_options(${target} PRIVATE "LINKER:--disable-new-dtags")
		endif()
	endif()
endfunction()

#add_executable(line_example line_example.cpp)
#target_link_libraries(line_example LightVulkanGraphics)

#add_executable(cylinder_connection_example cylinder_connection_example.cpp)
#target_link_libraries(cylinder_connection_example LightVulkanGraphics)

#add_executable(scaling_rotation_example scaling_rotation_example.cpp)
#target_link_libraries(scaling_rotation_example LightVulkanGraphics)

#add_executable(lattice_generation_example lattice_generation_example.cpp)
#target_link_libraries(lattice_generation_example LightVulkanGraphics)

# FBX Loader examples
if (LVG_BUILD_EXAMPLES)
	add_executable(simple_fbx_loader_example examples/simple_fbx_loader_example.cpp)
	lvg_configure_build_tree_example(simple_fbx_loader_example)

	add_executable(fbx_rigged_example examples/fbx_rigged_example.cpp)
	lvg_configure_build_tree_example(fbx_rigged_example)

	add_executable(demoVulkanGraphics examples/demo_vulkan_graphics.cpp)
	lvg_configure_build_tree_example(demoVulkanGraphics)
	target_include_directories(demoVulkanGraphics PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include/internal")
	target_link_libraries(demoVulkanGraphics PRIVATE ${GLFW_LIB_TARGET})

	add_executable(rotation_glyph_example examples/rotation_glyph_example.cpp)
	lvg_configure_build_tree_example(rotation_glyph_example)

	# The permanent, growing LVGUI demo: every widget in the library gets a home in here.
	# It links LightVulkanGraphicsUI directly (not just transitively through the core
	# library) because consumer code that instantiates Panel::add<W>() for a concrete
	# widget type is the only place those widgets' constructors/vtables get instantiated
	# -- the core library's own object code never references them, so its PRIVATE static
	# link of LightVulkanGraphicsUI does not re-export those symbols. Any real consumer
	# doing find_package() needs both targets for the same reason.
	if (LVG_BUILD_UI)
		add_executable(gui_demo examples/gui_demo.cpp)
		lvg_configure_build_tree_example(gui_demo)
		target_link_libraries(gui_demo PRIVATE LightVulkanGraphics::UI)

		# Loads FBX files (RiggedObject/FBXLoader, from the core library) and browses/
		# inspects them through LVGUI -- see the same LightVulkanGraphicsUI-linking
		# rationale on gui_demo just above.
		add_executable(fbx_model_inspector examples/fbx_model_inspector.cpp)
		lvg_configure_build_tree_example(fbx_model_inspector)
		target_link_libraries(fbx_model_inspector PRIVATE LightVulkanGraphics::UI)

		# Splash screen shown before VkApp::init() (no GUI dependency).
		add_executable(splash_demo examples/splash_demo.cpp)
		lvg_configure_build_tree_example(splash_demo)

		# Instance-count/render-mode benchmark scene with an LVGUI performance overlay --
		# see the same LightVulkanGraphicsUI-linking rationale on gui_demo just above.
		add_executable(perf_overlay_demo examples/perf_overlay_demo.cpp)
		lvg_configure_build_tree_example(perf_overlay_demo)
		# It includes GLFW itself, so it links GLFW (the system headers hide this on Linux).
		target_link_libraries(perf_overlay_demo PRIVATE LightVulkanGraphics::UI ${GLFW_LIB_TARGET})

		# 2D math-function plotter: a PlotView that resamples the curve over whatever the
		# user zooms or pans to, plus a small self-contained expression parser -- see the
		# same LightVulkanGraphicsUI-linking rationale on gui_demo just above.
		add_executable(function_plotter_demo examples/function_plotter_demo.cpp)
		lvg_configure_build_tree_example(function_plotter_demo)
		target_link_libraries(function_plotter_demo PRIVATE LightVulkanGraphics::UI)

		# OpenFileDialog/SaveFileDialog over a generated sample folder: sorting, folder
		# navigation, search, file-type filters, overwrite confirmation -- see the same
		# LightVulkanGraphicsUI-linking rationale on gui_demo just above.
		add_executable(file_dialog_demo examples/file_dialog_demo.cpp)
		lvg_configure_build_tree_example(file_dialog_demo)
		target_link_libraries(file_dialog_demo PRIVATE LightVulkanGraphics::UI)

		# Every font feature in one window (kerning, dynamic glyphs, fallback faces, SDF
		# heading, bold/mono styles, atlas-rendered ScreenText); optionally saves a
		# screenshot -- see the file header.
		add_executable(font_showcase examples/font_showcase.cpp)
		lvg_configure_build_tree_example(font_showcase)
		target_link_libraries(font_showcase PRIVATE LightVulkanGraphics::UI ${GLFW_LIB_TARGET})
	endif()

	# Copy the assimp DLL next to each example on Windows so they run in-place.
	if (WIN32 AND ASSIMP_DLL AND NOT LVG_ASSIMP_BUNDLED)
		foreach(_lvg_ex IN ITEMS simple_fbx_loader_example fbx_rigged_example demoVulkanGraphics)
			add_custom_command(TARGET ${_lvg_ex} POST_BUILD
				COMMAND ${CMAKE_COMMAND} -E copy_if_different
					"${ASSIMP_DLL}"
					"$<TARGET_FILE_DIR:${_lvg_ex}>"
				COMMENT "Copying ${ASSIMP_DLL} for ${_lvg_ex}"
			)
		endforeach()
	endif()
	if (WIN32 AND ASSIMP_DLL AND NOT LVG_ASSIMP_BUNDLED AND TARGET fbx_model_inspector)
		add_custom_command(TARGET fbx_model_inspector POST_BUILD
			COMMAND ${CMAKE_COMMAND} -E copy_if_different
				"${ASSIMP_DLL}"
				"$<TARGET_FILE_DIR:fbx_model_inspector>"
			COMMENT "Copying ${ASSIMP_DLL} for fbx_model_inspector"
		)
	endif()

	add_custom_target(LightVulkanGraphicsExamples
		DEPENDS
			simple_fbx_loader_example
			fbx_rigged_example
			demoVulkanGraphics
			rotation_glyph_example
	)
endif()

if (LVG_BUILD_VOLUME_EXAMPLES)
	add_executable(VolumeFogExample examples/VolumeFogExample/main.cpp)
	lvg_configure_build_tree_example(VolumeFogExample)
	if (TARGET LightVulkanGraphicsExamples)
		add_dependencies(LightVulkanGraphicsExamples VolumeFogExample)
	endif()
endif()

if (BUILD_TESTING)
	add_executable(present_probe_test tests/present_probe.cpp)
	target_include_directories(present_probe_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include/internal")
	target_compile_features(present_probe_test PRIVATE cxx_std_17)
	target_link_libraries(present_probe_test PRIVATE Vulkan::Vulkan)
	lvg_apply_project_options(present_probe_test)
	add_test(NAME present_probe_test COMMAND present_probe_test)
	if (TARGET LightVulkanGraphicsExamples)
		add_dependencies(LightVulkanGraphicsExamples present_probe_test)
	endif()

	add_executable(queue_selection_test tests/queue_selection.cpp)
	target_include_directories(queue_selection_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include/internal")
	target_compile_features(queue_selection_test PRIVATE cxx_std_20)
	target_link_libraries(queue_selection_test PRIVATE Vulkan::Vulkan)
	lvg_apply_project_options(queue_selection_test)
	add_test(NAME queue_selection_test COMMAND queue_selection_test)
	if (TARGET LightVulkanGraphicsExamples)
		add_dependencies(LightVulkanGraphicsExamples queue_selection_test)
	endif()

	add_executable(portability_test tests/portability.cpp)
	target_include_directories(portability_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include/internal")
	target_compile_features(portability_test PRIVATE cxx_std_20)
	target_link_libraries(portability_test PRIVATE Vulkan::Vulkan)
	lvg_apply_project_options(portability_test)
	add_test(NAME portability_test COMMAND portability_test)
	if (TARGET LightVulkanGraphicsExamples)
		add_dependencies(LightVulkanGraphicsExamples portability_test)
	endif()

	add_executable(demo_graphics_options_test tests/demo_graphics_options.cpp)
	lvg_configure_build_tree_example(demo_graphics_options_test)
	target_include_directories(demo_graphics_options_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include/internal")
	add_test(NAME demo_graphics_options_test COMMAND demo_graphics_options_test)
	if (TARGET LightVulkanGraphicsExamples)
		add_dependencies(LightVulkanGraphicsExamples demo_graphics_options_test)
	endif()

	add_executable(shadow_sync_test tests/shadow_sync.cpp)
	target_include_directories(shadow_sync_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include/internal")
	target_compile_features(shadow_sync_test PRIVATE cxx_std_17)
	target_link_libraries(shadow_sync_test PRIVATE Vulkan::Vulkan)
	lvg_apply_project_options(shadow_sync_test)
	add_test(NAME shadow_sync_test COMMAND shadow_sync_test)
	if (TARGET LightVulkanGraphicsExamples)
		add_dependencies(LightVulkanGraphicsExamples shadow_sync_test)
	endif()

	add_executable(swapchain_images_test tests/swapchain_images.cpp)
	target_include_directories(swapchain_images_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include/internal")
	target_compile_features(swapchain_images_test PRIVATE cxx_std_17)
	lvg_apply_project_options(swapchain_images_test)
	add_test(NAME swapchain_images_test COMMAND swapchain_images_test)
	if (TARGET LightVulkanGraphicsExamples)
		add_dependencies(LightVulkanGraphicsExamples swapchain_images_test)
	endif()

	add_executable(frame_sync_test tests/frame_sync.cpp)
	target_include_directories(frame_sync_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include/internal")
	target_compile_features(frame_sync_test PRIVATE cxx_std_17)
	target_link_libraries(frame_sync_test PRIVATE Vulkan::Vulkan)
	lvg_apply_project_options(frame_sync_test)
	add_test(NAME frame_sync_test COMMAND frame_sync_test)
	if (TARGET LightVulkanGraphicsExamples)
		add_dependencies(LightVulkanGraphicsExamples frame_sync_test)
	endif()

	# No display or GPU needed: verify the validation feature chain and create a
	# real instance through the Khronos layer when the SDK layer is installed.
	add_executable(validation_setup_test tests/validation_setup.cpp)
	target_include_directories(validation_setup_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include/internal")
	target_compile_features(validation_setup_test PRIVATE cxx_std_17)
	target_link_libraries(validation_setup_test PRIVATE Vulkan::Vulkan)
	add_test(NAME validation_setup_test COMMAND validation_setup_test)
	if (TARGET LightVulkanGraphicsExamples)
		add_dependencies(LightVulkanGraphicsExamples validation_setup_test)
	endif()

	add_executable(light_vulkan_graphics_unit_tests
		tests/unit/test_core_types.cpp
	)
	lvg_configure_build_tree_example(light_vulkan_graphics_unit_tests)
	target_compile_definitions(light_vulkan_graphics_unit_tests PRIVATE
		LVG_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
	)

	add_executable(worker_skinning_sanity
		tests/worker_skinning_sanity.cpp
	)
	lvg_configure_build_tree_example(worker_skinning_sanity)
	target_compile_definitions(worker_skinning_sanity PRIVATE
		LVG_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
	)

	add_executable(rigged_animation_parallel
		tests/rigged_animation_parallel.cpp
	)
	lvg_configure_build_tree_example(rigged_animation_parallel)
	target_compile_definitions(rigged_animation_parallel PRIVATE
		LVG_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
	)

	# A machine with no usable Vulkan driver must get GraphicsUnavailableError with a message for the user.
	# Needs no GPU (it hides the driver from the loader), and no display either.
	add_executable(graphics_unavailable_test
		tests/graphics_unavailable_test.cpp
	)
	lvg_configure_build_tree_example(graphics_unavailable_test)

	if (TARGET LightVulkanGraphicsExamples)
		add_dependencies(LightVulkanGraphicsExamples
			light_vulkan_graphics_unit_tests
			worker_skinning_sanity
			rigged_animation_parallel
			graphics_unavailable_test
		)
	endif()
	add_test(
		NAME graphics_unavailable_test
		COMMAND graphics_unavailable_test
	)
	add_test(
		NAME rigged_animation_parallel
		COMMAND rigged_animation_parallel
	)
	add_test(
		NAME light_vulkan_graphics_unit_tests
		COMMAND light_vulkan_graphics_unit_tests
	)
	add_test(
		NAME worker_skinning_sanity
		COMMAND worker_skinning_sanity
	)

	if (LVG_BUILD_VULKAN_INTEGRATION_TESTS)
		add_executable(volume_vulkan_integration_test
			tests/volume_vulkan_integration.cpp
		)
		lvg_configure_build_tree_example(volume_vulkan_integration_test)
		add_test(
			NAME volume_vulkan_integration_test
			COMMAND volume_vulkan_integration_test
		)
		add_executable(material_texture_compute_integration_test
			tests/material_texture_compute_integration.cpp
		)
		lvg_configure_build_tree_example(material_texture_compute_integration_test)
		target_link_libraries(material_texture_compute_integration_test PRIVATE glfw)
		set(LVG_TEST_COMPUTE_SPV "${SPV_DIR}/compute_selftest.comp.spv")
		add_custom_command(
			OUTPUT ${LVG_TEST_COMPUTE_SPV}
			COMMAND ${GLSLC} -fshader-stage=comp -o ${LVG_TEST_COMPUTE_SPV} ${PROJECT_SOURCE_DIR}/tests/shaders/compute_selftest.comp
			DEPENDS ${PROJECT_SOURCE_DIR}/tests/shaders/compute_selftest.comp
		)
		set(LVG_TEST_CUSTOM_VERT_SPV "${SPV_DIR}/custom_textured_selftest.vert.spv")
		set(LVG_TEST_CUSTOM_FRAG_SPV "${SPV_DIR}/custom_textured_selftest.frag.spv")
		add_custom_command(
			OUTPUT ${LVG_TEST_CUSTOM_VERT_SPV}
			COMMAND ${GLSLC} -fshader-stage=vert -o ${LVG_TEST_CUSTOM_VERT_SPV} ${PROJECT_SOURCE_DIR}/tests/shaders/custom_textured_selftest.vert
			DEPENDS ${PROJECT_SOURCE_DIR}/tests/shaders/custom_textured_selftest.vert
		)
		add_custom_command(
			OUTPUT ${LVG_TEST_CUSTOM_FRAG_SPV}
			COMMAND ${GLSLC} -fshader-stage=frag -o ${LVG_TEST_CUSTOM_FRAG_SPV} ${PROJECT_SOURCE_DIR}/tests/shaders/custom_textured_selftest.frag
			DEPENDS ${PROJECT_SOURCE_DIR}/tests/shaders/custom_textured_selftest.frag
		)
		add_custom_target(LvgTestShaders DEPENDS ${LVG_TEST_COMPUTE_SPV} ${LVG_TEST_CUSTOM_VERT_SPV} ${LVG_TEST_CUSTOM_FRAG_SPV})
		add_dependencies(material_texture_compute_integration_test LvgTestShaders)
		target_compile_definitions(material_texture_compute_integration_test PRIVATE LVG_TEST_COMPUTE_SPV="${LVG_TEST_COMPUTE_SPV}"
			LVG_TEST_CUSTOM_VERT_SPV="${LVG_TEST_CUSTOM_VERT_SPV}" LVG_TEST_CUSTOM_FRAG_SPV="${LVG_TEST_CUSTOM_FRAG_SPV}")
		add_test(
			NAME material_texture_compute_integration_test
			COMMAND material_texture_compute_integration_test
		)
		add_executable(volume_bricked_integration_test
			tests/volume_bricked_integration.cpp
		)
		lvg_configure_build_tree_example(volume_bricked_integration_test)
		target_link_libraries(volume_bricked_integration_test PRIVATE glfw)
		add_test(
			NAME volume_bricked_integration_test
			COMMAND volume_bricked_integration_test
		)
		add_executable(volume_transform_integration_test
			tests/volume_transform_integration.cpp
		)
		lvg_configure_build_tree_example(volume_transform_integration_test)
		target_link_libraries(volume_transform_integration_test PRIVATE glfw)
		add_test(
			NAME volume_transform_integration_test
			COMMAND volume_transform_integration_test
		)
		add_executable(volume_depth_occlusion_integration_test
			tests/volume_depth_occlusion_integration.cpp
		)
		lvg_configure_build_tree_example(volume_depth_occlusion_integration_test)
		target_link_libraries(volume_depth_occlusion_integration_test PRIVATE glfw)
		set(LVG_TEST_POST_PASSTHROUGH_SPV "${SPV_DIR}/post_passthrough.frag.spv")
		add_custom_command(
			OUTPUT ${LVG_TEST_POST_PASSTHROUGH_SPV}
			COMMAND ${GLSLC} -fshader-stage=frag -o ${LVG_TEST_POST_PASSTHROUGH_SPV} ${PROJECT_SOURCE_DIR}/tests/shaders/post_passthrough.frag
			DEPENDS ${PROJECT_SOURCE_DIR}/tests/shaders/post_passthrough.frag
		)
		add_custom_target(LvgTestPostShaders DEPENDS ${LVG_TEST_POST_PASSTHROUGH_SPV})
		add_dependencies(volume_depth_occlusion_integration_test LvgTestPostShaders)
		target_compile_definitions(volume_depth_occlusion_integration_test PRIVATE LVG_TEST_POST_PASSTHROUGH_SPV="${LVG_TEST_POST_PASSTHROUGH_SPV}")
		add_test(
			NAME volume_depth_occlusion_integration_test
			COMMAND volume_depth_occlusion_integration_test
		)
		add_executable(scene_velocity_integration_test
			tests/scene_velocity_integration.cpp
		)
		lvg_configure_build_tree_example(scene_velocity_integration_test)
		target_link_libraries(scene_velocity_integration_test PRIVATE glfw)
		set(LVG_TEST_VELOCITY_VIEW_SPV "${SPV_DIR}/post_velocity_view.frag.spv")
		set(LVG_TEST_VELOCITY_MESH_VERT_SPV "${SPV_DIR}/velocity_mesh.vert.spv")
		set(LVG_TEST_VELOCITY_MESH_FRAG_SPV "${SPV_DIR}/velocity_mesh.frag.spv")
		add_custom_command(
			OUTPUT ${LVG_TEST_VELOCITY_VIEW_SPV}
			COMMAND ${GLSLC} -fshader-stage=frag -o ${LVG_TEST_VELOCITY_VIEW_SPV} ${PROJECT_SOURCE_DIR}/tests/shaders/post_velocity_view.frag
			DEPENDS ${PROJECT_SOURCE_DIR}/tests/shaders/post_velocity_view.frag
		)
		add_custom_command(
			OUTPUT ${LVG_TEST_VELOCITY_MESH_VERT_SPV}
			COMMAND ${GLSLC} -fshader-stage=vert -o ${LVG_TEST_VELOCITY_MESH_VERT_SPV} ${PROJECT_SOURCE_DIR}/tests/shaders/velocity_mesh.vert
			DEPENDS ${PROJECT_SOURCE_DIR}/tests/shaders/velocity_mesh.vert
		)
		add_custom_command(
			OUTPUT ${LVG_TEST_VELOCITY_MESH_FRAG_SPV}
			COMMAND ${GLSLC} -fshader-stage=frag -o ${LVG_TEST_VELOCITY_MESH_FRAG_SPV} ${PROJECT_SOURCE_DIR}/tests/shaders/velocity_mesh.frag
			DEPENDS ${PROJECT_SOURCE_DIR}/tests/shaders/velocity_mesh.frag
		)
		add_custom_target(LvgTestVelocityShaders DEPENDS ${LVG_TEST_VELOCITY_VIEW_SPV} ${LVG_TEST_VELOCITY_MESH_VERT_SPV} ${LVG_TEST_VELOCITY_MESH_FRAG_SPV})
		add_dependencies(scene_velocity_integration_test LvgTestVelocityShaders)
		target_compile_definitions(scene_velocity_integration_test PRIVATE
			LVG_TEST_POST_VELOCITY_VIEW_SPV="${LVG_TEST_VELOCITY_VIEW_SPV}"
			LVG_TEST_VELOCITY_MESH_VERT_SPV="${LVG_TEST_VELOCITY_MESH_VERT_SPV}"
			LVG_TEST_VELOCITY_MESH_FRAG_SPV="${LVG_TEST_VELOCITY_MESH_FRAG_SPV}")
		add_test(
			NAME scene_velocity_integration_test
			COMMAND scene_velocity_integration_test
		)
		add_executable(scene_shadow_hook_integration_test
			tests/scene_shadow_hook_integration.cpp
		)
		lvg_configure_build_tree_example(scene_shadow_hook_integration_test)
		target_link_libraries(scene_shadow_hook_integration_test PRIVATE glfw)
		set(LVG_TEST_SHADOW_SPVS "")
		foreach(entry receiver.vert receiver.frag caster.vert caster.frag caster_shadow.vert)
			string(REGEX MATCH "[^.]+$" stage "${entry}")
			set(source "${PROJECT_SOURCE_DIR}/tests/shaders/shadow_hook_${entry}")
			set(output "${SPV_DIR}/shadow_hook_${entry}.spv")
			add_custom_command(
				OUTPUT ${output}
				COMMAND ${GLSLC} -fshader-stage=${stage} -o ${output} ${source}
				DEPENDS ${source}
			)
			list(APPEND LVG_TEST_SHADOW_SPVS ${output})
		endforeach()
		add_custom_target(LvgTestShadowShaders DEPENDS ${LVG_TEST_SHADOW_SPVS})
		add_dependencies(scene_shadow_hook_integration_test LvgTestShadowShaders)
		target_compile_definitions(scene_shadow_hook_integration_test PRIVATE
			LVG_TEST_SHADOW_RECEIVER_VERT_SPV="${SPV_DIR}/shadow_hook_receiver.vert.spv"
			LVG_TEST_SHADOW_RECEIVER_FRAG_SPV="${SPV_DIR}/shadow_hook_receiver.frag.spv"
			LVG_TEST_SHADOW_CASTER_VERT_SPV="${SPV_DIR}/shadow_hook_caster.vert.spv"
			LVG_TEST_SHADOW_CASTER_FRAG_SPV="${SPV_DIR}/shadow_hook_caster.frag.spv"
			LVG_TEST_SHADOW_HOOK_VERT_SPV="${SPV_DIR}/shadow_hook_caster_shadow.vert.spv")
		add_test(
			NAME scene_shadow_hook_integration_test
			COMMAND scene_shadow_hook_integration_test
		)
		add_executable(scene_lit_integration_test
			tests/scene_lit_integration.cpp
		)
		lvg_configure_build_tree_example(scene_lit_integration_test)
		target_link_libraries(scene_lit_integration_test PRIVATE glfw)
		add_test(
			NAME scene_lit_integration_test
			COMMAND scene_lit_integration_test
		)
		add_executable(volume_brick_levels_integration_test
			tests/volume_brick_levels_integration.cpp
		)
		lvg_configure_build_tree_example(volume_brick_levels_integration_test)
		target_link_libraries(volume_brick_levels_integration_test PRIVATE glfw)
		add_test(
			NAME volume_brick_levels_integration_test
			COMMAND volume_brick_levels_integration_test
		)
	endif()

	if (LVG_BUILD_UI)
		add_subdirectory(tests/ui)
	endif()

	if (LVG_BUILD_EXAMPLES)
		add_test(
			NAME light_vulkan_graphics_examples_build
			COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target LightVulkanGraphicsExamples
		)
	endif()

	add_test(
		NAME light_vulkan_graphics_package_smoke
		COMMAND ${CMAKE_COMMAND}
			-DLVG_PROJECT_BINARY_DIR=${CMAKE_BINARY_DIR}
			-DLVG_TEST_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/package_consumer
			-DLVG_TEST_WORK_DIR=${CMAKE_BINARY_DIR}/tests/package_smoke
			-DLVG_CXX_COMPILER=${CMAKE_CXX_COMPILER}
			-DLVG_GENERATOR=${CMAKE_GENERATOR}
			-P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunPackageConsumerSmokeTest.cmake
	)

	add_test(
		NAME light_vulkan_graphics_package_relocated_smoke
		COMMAND ${CMAKE_COMMAND}
			-DLVG_PROJECT_BINARY_DIR=${CMAKE_BINARY_DIR}
			-DLVG_TEST_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/package_consumer
			-DLVG_TEST_WORK_DIR=${CMAKE_BINARY_DIR}/tests/package_relocated_smoke
			-DLVG_CXX_COMPILER=${CMAKE_CXX_COMPILER}
			-DLVG_GENERATOR=${CMAKE_GENERATOR}
			-DLVG_RELOCATE_INSTALL=ON
			-P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunPackageConsumerSmokeTest.cmake
	)

	# Point every test at the sanitizer suppression file when sanitizers are on, so
	# `ctest` needs no manual ASAN_OPTIONS. See sanitizers.supp for what is suppressed
	# and why (an AMD driver over-read, not ours). detect_leaks is disabled because the
	# Vulkan loader and driver retain process-lifetime allocations.
	if (LVG_ENABLE_SANITIZERS)
		get_property(_lvg_all_tests DIRECTORY PROPERTY TESTS)
		if (_lvg_all_tests)
			set_tests_properties(${_lvg_all_tests} PROPERTIES
				ENVIRONMENT
					"ASAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/sanitizers.supp:detect_leaks=0"
			)
		endif()
	endif()
endif()
