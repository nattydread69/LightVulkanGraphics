add_executable(lvgui_tests
	test_drawlist.cpp
)

target_link_libraries(lvgui_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_tests COMMAND lvgui_tests)

# test_utf8.cpp calls the internal Utf8.h helpers directly; it links the compiled
# Utf8.cpp from LightVulkanGraphicsUI rather than recompiling it, so it only needs the
# header on its include path.
add_executable(lvgui_utf8_tests
	test_utf8.cpp
)
target_include_directories(lvgui_utf8_tests PRIVATE ${PROJECT_SOURCE_DIR}/include/internal/ui)
target_link_libraries(lvgui_utf8_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_utf8_tests PRIVATE cxx_std_17)

add_test(NAME lvgui_utf8_tests COMMAND lvgui_utf8_tests)

add_executable(lvgui_font_tests
	test_font.cpp
)
target_include_directories(lvgui_font_tests PRIVATE ${PROJECT_SOURCE_DIR}/include/internal/ui)
target_link_libraries(lvgui_font_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_font_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_font_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_font_tests COMMAND lvgui_font_tests)

# Kerning, dynamic glyphs, fallback faces, SDF mode, font styles, file helpers.
add_executable(lvgui_font_feature_tests
	test_font_features.cpp
)
target_link_libraries(lvgui_font_feature_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_font_feature_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_font_feature_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
	LVG_UI_TEST_MONO_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/DejaVuSansMono.ttf"
)

add_test(NAME lvgui_font_feature_tests COMMAND lvgui_font_feature_tests)

# Exercises UiRenderer's scissor clamping headlessly -- no device, no window. It needs
# the Vulkan headers for VkRect2D/VkExtent2D, but creates no Vulkan objects.
add_executable(lvgui_uirenderer_tests
	test_uirenderer.cpp
)
target_include_directories(lvgui_uirenderer_tests PRIVATE ${PROJECT_SOURCE_DIR}/include/internal/ui)
target_link_libraries(lvgui_uirenderer_tests PRIVATE LightVulkanGraphics::UI Vulkan::Vulkan)
target_compile_features(lvgui_uirenderer_tests PRIVATE cxx_std_17)

add_test(NAME lvgui_uirenderer_tests COMMAND lvgui_uirenderer_tests)

# Exercises UiPlatformGlfw's inject*/beginFrame/endFrame bookkeeping headlessly -- no
# GLFWwindow is ever created; only the pure input-state plumbing is under test.
add_executable(lvgui_input_tests
	test_input.cpp
)
target_include_directories(lvgui_input_tests PRIVATE ${PROJECT_SOURCE_DIR}/include/internal/ui)
target_link_libraries(lvgui_input_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_input_tests PRIVATE cxx_std_17)

add_test(NAME lvgui_input_tests COMMAND lvgui_input_tests)

# GuiContext/Panel/Widget layout and interaction, headless -- no Vulkan device,
# no window, no GLFW. Constructs a real Font from the bundled test font.
add_executable(lvgui_layout_tests
	test_layout.cpp
)
target_link_libraries(lvgui_layout_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_layout_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_layout_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_layout_tests COMMAND lvgui_layout_tests)

add_executable(lvgui_hittest_tests
	test_hittest.cpp
)
target_link_libraries(lvgui_hittest_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_hittest_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_hittest_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_hittest_tests COMMAND lvgui_hittest_tests)

# Checkbox, RadioGroup/RadioButton, SliderT<float|int>, DragValueT -- headless,
# same pattern as test_layout.cpp/test_hittest.cpp.
add_executable(lvgui_slider_tests
	test_slider.cpp
)
target_link_libraries(lvgui_slider_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_slider_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_slider_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_slider_tests COMMAND lvgui_slider_tests)

# Two-handle numeric ranges: capture, coincident endpoints, keyboard, callbacks,
# double precision, snapping and disabled states. No Vulkan device or window.
add_executable(lvgui_rangeslider_tests test_rangeslider.cpp)
target_link_libraries(lvgui_rangeslider_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_rangeslider_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_rangeslider_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)
add_test(NAME lvgui_rangeslider_tests COMMAND lvgui_rangeslider_tests)

# TextBox's editing state machine, headless -- same pattern as
# test_slider.cpp/test_hittest.cpp. Includes the random-operation caret/anchor
# boundary-validity property test from docs/gui/08-testing.md.
add_executable(lvgui_textedit_tests
	test_textedit.cpp
)
target_link_libraries(lvgui_textedit_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_textedit_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_textedit_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_textedit_tests COMMAND lvgui_textedit_tests)

# TextArea (multi-line editor): editing operations headless, wrap/scroll/keyboard via a
# real GuiContext -- same pattern as the TextBox tests above.
add_executable(lvgui_textarea_tests
	test_textarea.cpp
)
target_link_libraries(lvgui_textarea_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_textarea_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_textarea_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_textarea_tests COMMAND lvgui_textarea_tests)

# CompositeWidget (covered inline in test_layout.cpp, since it's a
# layout-mechanics concern) and DropDown's popup, headless -- same pattern as the tests
# above.
add_executable(lvgui_dropdown_tests
	test_dropdown.cpp
)
target_link_libraries(lvgui_dropdown_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_dropdown_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_dropdown_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_dropdown_tests COMMAND lvgui_dropdown_tests)

# CompositeWidget-derived widgets (Row, Vec3Field, CollapsingSection)
# and simple value widgets (ProgressBar, PlotLine), headless -- same pattern as tests above.
add_executable(lvgui_composites_tests
	test_composites.cpp
)
target_link_libraries(lvgui_composites_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_composites_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_composites_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_composites_tests COMMAND lvgui_composites_tests)

add_executable(lvgui_progressbar_tests
	test_progressbar.cpp
)
target_link_libraries(lvgui_progressbar_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_progressbar_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_progressbar_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_progressbar_tests COMMAND lvgui_progressbar_tests)

# Panel scrolling, resize grip, anchoring, tooltips, and title-bar buttons -- headless, same
# pattern as tests above.
add_executable(lvgui_panel_tests
	test_panel.cpp
)
target_link_libraries(lvgui_panel_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_panel_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_panel_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_panel_tests COMMAND lvgui_panel_tests)

# ColorEdit3/ColorEdit4 -- headless, same pattern as tests above.
add_executable(lvgui_coloredit_tests
	test_coloredit.cpp
)
target_link_libraries(lvgui_coloredit_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_coloredit_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_coloredit_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_coloredit_tests COMMAND lvgui_coloredit_tests)

# ListBox -- headless, same pattern as tests above.
add_executable(lvgui_listbox_tests
	test_listbox.cpp
)
target_link_libraries(lvgui_listbox_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_listbox_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_listbox_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_listbox_tests COMMAND lvgui_listbox_tests)

# ContextMenu -- headless, same pattern as tests above.
add_executable(lvgui_contextmenu_tests
	test_contextmenu.cpp
)
target_link_libraries(lvgui_contextmenu_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_contextmenu_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_contextmenu_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_contextmenu_tests COMMAND lvgui_contextmenu_tests)

# LogView -- headless, same pattern as tests above.
add_executable(lvgui_logview_tests
	test_logview.cpp
)
target_link_libraries(lvgui_logview_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_logview_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_logview_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_logview_tests COMMAND lvgui_logview_tests)

# Modal panels (PanelFlags::Modal) -- headless, same pattern as tests above.
add_executable(lvgui_modal_tests
	test_modal.cpp
)
target_link_libraries(lvgui_modal_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_modal_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_modal_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_modal_tests COMMAND lvgui_modal_tests)

# SaveFileDialog (TextBox/ListBox/Button composed inside a Modal panel) -- headless,
# same pattern as tests above. Exercises real directory scanning against a temp
# directory it creates/removes itself, so it needs <filesystem> but no Vulkan device.
add_executable(lvgui_savefiledialog_tests
	test_savefiledialog.cpp
)
target_link_libraries(lvgui_savefiledialog_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_savefiledialog_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_savefiledialog_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_savefiledialog_tests COMMAND lvgui_savefiledialog_tests)

# AboutBox -- headless, same pattern as the dialog tests above: no Vulkan device.
add_executable(lvgui_aboutbox_tests
	test_aboutbox.cpp
)
target_link_libraries(lvgui_aboutbox_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_aboutbox_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_aboutbox_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_aboutbox_tests COMMAND lvgui_aboutbox_tests)

# OpenFileDialog -- headless, same pattern as tests above. SaveFileDialog's
# counterpart; exercises real directory scanning against a temp directory it
# creates/removes itself.
add_executable(lvgui_openfiledialog_tests
	test_openfiledialog.cpp
)
target_link_libraries(lvgui_openfiledialog_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_openfiledialog_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_openfiledialog_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_openfiledialog_tests COMMAND lvgui_openfiledialog_tests)

# OpenFolderDialog -- headless, same pattern as OpenFileDialog above (real temp directory).
add_executable(lvgui_openfolderdialog_tests
	test_openfolderdialog.cpp
)
target_link_libraries(lvgui_openfolderdialog_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_openfolderdialog_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_openfolderdialog_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_openfolderdialog_tests COMMAND lvgui_openfolderdialog_tests)

# FileListView -- headless, same pattern as tests above. Entries are made up in
# memory (the widget never touches the filesystem itself), so no temp directory.
add_executable(lvgui_filelistview_tests
	test_filelistview.cpp
)
target_link_libraries(lvgui_filelistview_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_filelistview_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_filelistview_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_filelistview_tests COMMAND lvgui_filelistview_tests)

# PlotView -- headless, same pattern as tests above: tick maths, auto-fit and every
# mouse interaction driven through injected input.
add_executable(lvgui_plotview_tests
	test_plotview.cpp
)
target_link_libraries(lvgui_plotview_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_plotview_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_plotview_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_plotview_tests COMMAND lvgui_plotview_tests)

# TreeView -- headless, same pattern as tests above.
add_executable(lvgui_treeview_tests
	test_treeview.cpp
)
target_link_libraries(lvgui_treeview_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_treeview_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_treeview_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_treeview_tests COMMAND lvgui_treeview_tests)

# MenuBar -- headless, same pattern as tests above.
add_executable(lvgui_menubar_tests
	test_menubar.cpp
)
target_link_libraries(lvgui_menubar_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_menubar_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_menubar_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_menubar_tests COMMAND lvgui_menubar_tests)

# Text selection (Label/LogView/ListBox/TextBox, Ctrl+C, middle-click paste) -- headless.
add_executable(lvgui_textselect_tests
	test_textselect.cpp
)
target_link_libraries(lvgui_textselect_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_textselect_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_textselect_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_textselect_tests COMMAND lvgui_textselect_tests)

# X11 PRIMARY selection round trip -- needs an X display; skips itself without one.
add_executable(lvgui_x11primary_tests
	test_x11primary.cpp
	${PROJECT_SOURCE_DIR}/src/ui/X11Primary.cpp
)
target_include_directories(lvgui_x11primary_tests PRIVATE ${PROJECT_SOURCE_DIR}/include/internal/ui)
target_link_libraries(lvgui_x11primary_tests PRIVATE ${CMAKE_DL_LIBS} Threads::Threads)
target_compile_features(lvgui_x11primary_tests PRIVATE cxx_std_17)

add_test(NAME lvgui_x11primary_tests COMMAND lvgui_x11primary_tests)

# Wayland PRIMARY selection against a live compositor -- skips itself without a Wayland session.
# Linux only: it loads libwayland-client with dlopen (<dlfcn.h>).
if (UNIX AND NOT APPLE)
	add_executable(lvgui_waylandprimary_tests
		test_waylandprimary.cpp
		${PROJECT_SOURCE_DIR}/src/ui/WaylandPrimary.cpp
	)
	target_include_directories(lvgui_waylandprimary_tests PRIVATE ${PROJECT_SOURCE_DIR}/include/internal/ui)
	target_link_libraries(lvgui_waylandprimary_tests PRIVATE ${CMAKE_DL_LIBS} Threads::Threads)
	target_compile_features(lvgui_waylandprimary_tests PRIVATE cxx_std_17)

	add_test(NAME lvgui_waylandprimary_tests COMMAND lvgui_waylandprimary_tests)
endif()

# Newlines in Label text and wrapText(): hard line breaks, sizing, selection copy.
add_executable(lvgui_label_multiline_tests
	test_label_multiline.cpp
)
target_include_directories(lvgui_label_multiline_tests PRIVATE ${PROJECT_SOURCE_DIR}/include/internal/ui)
target_link_libraries(lvgui_label_multiline_tests PRIVATE LightVulkanGraphics::UI)
target_compile_features(lvgui_label_multiline_tests PRIVATE cxx_std_17)
target_compile_definitions(lvgui_label_multiline_tests PRIVATE
	LVG_UI_TEST_FONT_PATH="${PROJECT_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf"
)

add_test(NAME lvgui_label_multiline_tests COMMAND lvgui_label_multiline_tests)

# Every add_test() above names its test after the executable target it runs, so this
# directory's TESTS property doubles as the executable target list. CI's "Build
# Examples" step only builds the LightVulkanGraphicsExamples target before running
# ctest (it doesn't build "all"), and light_vulkan_graphics_unit_tests/
# worker_skinning_sanity already get wired into that target the same way (see the
# root CMakeLists.txt, right after they're added) -- these were missing the same
# wiring, so ctest ran them without ever building them ("Not Run").
if (TARGET LightVulkanGraphicsExamples)
	get_property(_lvgui_test_targets DIRECTORY PROPERTY TESTS)
	if (_lvgui_test_targets)
		add_dependencies(LightVulkanGraphicsExamples ${_lvgui_test_targets})
	endif()
endif()

# These tests live in their own directory scope, so the top-level CMakeLists' pass over
# DIRECTORY PROPERTY TESTS does not reach them; apply the same suppression wiring here.
if (LVG_ENABLE_SANITIZERS)
	get_property(_lvgui_tests DIRECTORY PROPERTY TESTS)
	if (_lvgui_tests)
		set_tests_properties(${_lvgui_tests} PROPERTIES
			ENVIRONMENT
				"ASAN_OPTIONS=suppressions=${PROJECT_SOURCE_DIR}/sanitizers.supp:detect_leaks=0"
		)
	endif()
endif()


# Keep assert() live in every suite here, whatever the build type. These tests check
# with assert(), and NDEBUG -- which RelWithDebInfo and Release both define -- compiles
# those checks out entirely: the binaries still run, and still report success, without
# evaluating a single one. That is not hypothetical. A genuinely failing assertion in
# test_savefiledialog.cpp sailed through CI's own sanitizer job (RelWithDebInfo) and was
# caught only by the one job that happens to configure with no build type at all.
get_property(lvgui_test_targets DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" PROPERTY BUILDSYSTEM_TARGETS)
foreach(lvgui_test_target IN LISTS lvgui_test_targets)
	if (MSVC)
		target_compile_options(${lvgui_test_target} PRIVATE /UNDEBUG)
	else()
		target_compile_options(${lvgui_test_target} PRIVATE -UNDEBUG)
	endif()
endforeach()
