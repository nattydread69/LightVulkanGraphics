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

#include <lightVulkanGraphics/ui/GuiContext.h>
#include <lightVulkanGraphics/ui/widgets/TextBox.h>
#include "UiPlatformGlfw.h"
#include "TextWrap.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace lightGraphics::ui {

namespace {
	// std::getenv is a hard MSVC error under this project's /WX (C4996, "may be
	// unsafe") -- mirrors the identical _dupenv_s/getenv split already used for
	// this in VkAppRigged.cpp/VkAppUi.cpp (this library cannot call into those,
	// core -> UI only, so it needs its own copy).
	std::optional<std::string> getEnvironmentVariable(const char* name) {
#if defined(_WIN32)
		char* value = nullptr;
		std::size_t length = 0;
		if (_dupenv_s(&value, &length, name) != 0 || value == nullptr) {
			return std::nullopt;
		}
		std::string result(value);
		free(value);
		return result;
#else
		if (const char* value = std::getenv(name)) {
			return std::string(value);
		}
		return std::nullopt;
#endif
	}

	struct RequiredGlyph {
		std::uint32_t codepoint;
		const char* usedFor;
	};

	// Codepoints LVGUI itself draws with, independent of whatever a consumer's own
	// labels happen to contain. These must resolve to a real glyph, not Font's fallback
	// glyph -- the fallback is deliberately never zero-size (docs/gui/03-text-and-fonts.md,
	// "no zero-size quad"), which means an unbaked internal codepoint doesn't fail loudly
	// or disappear, it silently renders as visible mojibake (a password box full of "?"
	// was exactly this bug -- see TextBox::kPasswordMaskCodepoint's comment for why
	// U+00B7 was chosen over U+2022 once it was found). Checked once, right after every
	// bake, rather than trusting each call site to have picked a baked codepoint.
	//
	// addTextClipped's ellipsis is deliberately three ASCII periods, not U+2026 HORIZONTAL
	// ELLIPSIS (see DrawList.cpp, kEllipsis) -- chosen specifically so truncated labels
	// don't need an entry here at all, unlike the password mask, which has no plain-ASCII
	// equivalent that still reads as "obscured".
	constexpr RequiredGlyph kRequiredInternalGlyphs[] = {
		{ TextBox::kPasswordMaskCodepoint, "TextBox password-mode masking" },
	};

	// docs/gui/04-input-and-events.md, "Internal glyph verification".
	void verifyInternalGlyphsBaked(const Font& font) {
		for (const RequiredGlyph& g : kRequiredInternalGlyphs) {
			if (!font.hasGlyph(g.codepoint)) {
				char buf[256];
				std::snprintf(buf, sizeof(buf),
					"GuiContext: the baked font is missing U+%04X, which LVGUI requires "
					"internally for %s. Add it to Font::kDefaultGlyphRanges (Font.cpp) or "
					"pick a different codepoint that IS covered by those ranges.",
					g.codepoint, g.usedFor);
				throw std::runtime_error(buf);
			}
		}
	}

	std::vector<std::uint8_t> readFontFileOrThrow(const std::string& path, const char* what) {
		std::ifstream file(path, std::ios::binary | std::ios::ate);
		if (!file) {
			throw std::runtime_error(std::string("GuiContext: could not open ") + what + " file: " + path);
		}
		std::streamsize size = file.tellg();
		file.seekg(0, std::ios::beg);
		std::vector<std::uint8_t> data(static_cast<std::size_t>(size));
		if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
			throw std::runtime_error(std::string("GuiContext: could not read ") + what + " file: " + path);
		}
		return data;
	}

	// Fallback search for the bundled Inter font when GuiCreateInfo::fontPath is left
	// empty -- only ever exercised by a caller constructing a bare GuiContext directly,
	// without VkApp. Every VkApp-based consumer already gets a resolved path from
	// VkApp::initUi() (VkAppUi.cpp) before GuiContext is ever constructed, so for them
	// this function is never even called.
	//
	// Deliberately duplicates VkApp::findFontPath()'s search order (env var, build-tree
	// compile define, relative paths, install prefixes) rather than calling it: the
	// dependency here runs core -> LightVulkanGraphicsUI, never the reverse
	// (docs/gui/00-overview.md), so this library cannot call into VkApp's code no matter
	// how identical the logic would otherwise be. LVG_BUILD_FONT_DIR is defined for
	// BOTH targets in CMakeLists.txt for exactly this reason -- see the comment there.
	// Returns an empty string, not a thrown exception, if nothing is found; the
	// constructor decides what that means. `tried` accumulates every candidate path
	// checked, success or not -- docs/gui/03-text-and-fonts.md, "Font asset resolution":
	// "a GUI that silently renders nothing is worse than one that refuses to start, so
	// name every path that was tried" (the same requirement VkApp::findFontPath()
	// already meets for its own, separate copy of this search).
	std::string findBundledFontPath(std::ostringstream& tried, const char* fileName = "Inter-Regular.ttf") {
		std::vector<std::filesystem::path> searchRoots;

		if (auto envPath = getEnvironmentVariable("LIGHT_VULKAN_GRAPHICS_FONT_PATH")) {
			if (!envPath->empty()) {
				searchRoots.emplace_back(*envPath);
			}
		}

#ifdef LVG_BUILD_FONT_DIR
		searchRoots.emplace_back(LVG_BUILD_FONT_DIR);
#endif

		searchRoots.emplace_back("assets/fonts");
		searchRoots.emplace_back("../assets/fonts");
		searchRoots.emplace_back("../share/LightVulkanGraphics/fonts");
		searchRoots.emplace_back("/usr/local/share/LightVulkanGraphics/fonts");
		searchRoots.emplace_back("/usr/share/LightVulkanGraphics/fonts");

		for (const auto& root : searchRoots) {
			std::filesystem::path candidate = root / fileName;
			tried << "\n  " << candidate.string();
			if (std::ifstream(candidate, std::ios::binary).good()) {
				return candidate.string();
			}
		}
		return {};
	}
}

GuiContext::GuiContext(const GuiCreateInfo& info, PlatformHooks hooks)
	: m_theme(info.theme)
	, m_fontSizeLogical(info.fontSize)
	, m_atlasWidth(info.atlasWidth)
	, m_atlasHeight(info.atlasHeight)
	, m_hooks(std::move(hooks))
	, m_platform(std::make_unique<UiPlatformGlfw>()) {
	// GuiCreateInfo::fontSize is authoritative over theme.fontSize (see its comment,
	// GuiContext.h): m_theme was just copy-constructed from info.theme, which may carry
	// its own, independently-set fontSize (a caller who passed a custom Theme along with
	// a custom fontSize could otherwise end up with the atlas baked at one size while
	// every widget's row height and label metrics are computed from another). Overwriting
	// here, once, up front, is what keeps m_fontSizeLogical and m_theme.fontSize
	// impossible to observe as disagreeing anywhere else in this class.
	m_theme.fontSize = m_fontSizeLogical;

	// An empty fontPath falls back to the standard search order (findBundledFontPath(),
	// above) rather than throwing outright -- this is what makes a bare GuiContext,
	// constructed without VkApp, usable at all without a caller having to know where
	// the bundled font landed on disk. VkApp-based consumers never observe this path:
	// VkApp::initUi() (VkAppUi.cpp) already resolves a concrete fontPath via its own
	// findFontPath() before constructing GuiContext.
	std::string fontPath = info.fontPath;
	std::ostringstream triedPaths;
	if (fontPath.empty()) {
		fontPath = findBundledFontPath(triedPaths);
	}
	if (fontPath.empty()) {
		throw std::runtime_error(
			"GuiContext: GuiCreateInfo::fontPath was empty and no bundled font could be "
			"found. Searched:" + triedPaths.str());
	}

	m_fontData = readFontFileOrThrow(fontPath, "font");

	// Faces shared by every style as codepoint fallbacks (symbols, CJK...). Loaded once;
	// each Font keeps its own copy because it parses them at bake time.
	std::vector<std::vector<std::uint8_t>> fallbackFaces;
	for (const std::string& path : info.fallbackFontPaths) {
		fallbackFaces.push_back(readFontFileOrThrow(path, "fallback font"));
	}
	FontOptions baseOptions;
	baseOptions.kerning = info.kerning;
	baseOptions.dynamicGlyphs = info.dynamicGlyphs;
	auto configure = [&](Font& font, FontOptions options) {
		font.setOptions(options);
		for (const auto& face : fallbackFaces) font.addFallbackFace(face);
	};

	configure(m_font, baseOptions);
	m_font.bake(m_fontData, m_fontSizeLogical, m_atlasWidth, m_atlasHeight, 1.0f);
	verifyInternalGlyphsBaked(m_font);

	m_drawList.setWhitePixelUV(m_font.whitePixelUV());
	m_overlayList.setWhitePixelUV(m_font.whitePixelUV());

	// Heading face: an independent second bake from the SAME font bytes, at a second
	// (larger) logical size -- see GuiCreateInfo::headingFontSize's comment. Left
	// disabled when the consumer never opted in; nothing downstream (Label, VkApp's
	// texture registration) touches the slot unless hasStyleFont() is true first.
	if (info.headingFontSize > 0.0f) {
		StyleSlot& slot = m_styles[static_cast<std::size_t>(FontStyle::Heading)];
		slot.data = m_fontData;
		slot.sizeLogical = info.headingFontSize;
		slot.sdf = info.headingFontSdf;
		FontOptions options = baseOptions;
		if (slot.sdf) {
			options.mode = FontRenderMode::Sdf;
		}
		configure(slot.font, options);
		slot.enabled = true;
		bakeStyle(slot, 1.0f);
	}

	// Bold: an explicit companion file, same logical size as the body text.
	if (!info.boldFontPath.empty()) {
		StyleSlot& slot = m_styles[static_cast<std::size_t>(FontStyle::Bold)];
		slot.data = readFontFileOrThrow(info.boldFontPath, "bold font");
		slot.sizeLogical = m_fontSizeLogical;
		configure(slot.font, baseOptions);
		slot.enabled = true;
		bakeStyle(slot, 1.0f);
	}

	// Monospace: explicit path (must load), or the bundled DejaVu Sans Mono if present.
	if (info.enableMonoFont) {
		std::string monoPath = info.monoFontPath;
		bool explicitPath = !monoPath.empty();
		if (!explicitPath) {
			std::ostringstream ignored;
			monoPath = findBundledFontPath(ignored, "DejaVuSansMono.ttf");
		}
		if (!monoPath.empty()) {
			StyleSlot& slot = m_styles[static_cast<std::size_t>(FontStyle::Monospace)];
			slot.data = readFontFileOrThrow(monoPath, "monospace font");
			slot.sizeLogical = m_fontSizeLogical;
			configure(slot.font, baseOptions);
			slot.enabled = true;
			bakeStyle(slot, 1.0f);
		}
	}
}

void GuiContext::bakeStyle(StyleSlot& slot, float contentScale) {
	float bakeHeight = slot.sizeLogical * contentScale;
	int w = m_atlasWidth, h = m_atlasHeight;
	if (slot.sdf) {
		// An SDF is baked once at a generous height and scaled at draw time; give it the
		// room that needs rather than relying on the 512 -> 1024 retry.
		bakeHeight = std::max(bakeHeight, kMinSdfBakeHeight);
		w = std::max(w, 1024);
		h = std::max(h, 1024);
	}
	slot.font.bake(slot.data, bakeHeight, w, h, contentScale);
}

bool GuiContext::hasStyleFont(FontStyle style) const {
	return style == FontStyle::Regular || m_styles[static_cast<std::size_t>(style)].enabled;
}

StyledFont GuiContext::styledFont(FontStyle style) const {
	if (style != FontStyle::Regular) {
		const StyleSlot& slot = m_styles[static_cast<std::size_t>(style)];
		if (slot.enabled) {
			return { slot.font, slot.sizeLogical, slot.textureId };
		}
	}
	return { m_font, m_theme.fontSize, kAtlasTextureId };
}

bool GuiContext::styleFontIsSdf(FontStyle style) const {
	return style != FontStyle::Regular && m_styles[static_cast<std::size_t>(style)].enabled &&
	       m_styles[static_cast<std::size_t>(style)].sdf;
}

TextureId GuiContext::styleFontTextureId(FontStyle style) const {
	return style == FontStyle::Regular ? kAtlasTextureId : m_styles[static_cast<std::size_t>(style)].textureId;
}

void GuiContext::setStyleFontTextureId(FontStyle style, TextureId id) {
	if (style != FontStyle::Regular) {
		m_styles[static_cast<std::size_t>(style)].textureId = id;
	}
}

bool GuiContext::fontNeedsUpload(FontStyle style) const {
	const Font& font = (style == FontStyle::Regular) ? m_font : m_styles[static_cast<std::size_t>(style)].font;
	if (style != FontStyle::Regular && !m_styles[static_cast<std::size_t>(style)].enabled) {
		return false;
	}
	return font.atlasRevision() != m_styles[static_cast<std::size_t>(style)].uploadedRevision;
}

void GuiContext::markFontUploaded(FontStyle style) {
	const Font& font = (style == FontStyle::Regular) ? m_font : m_styles[static_cast<std::size_t>(style)].font;
	m_styles[static_cast<std::size_t>(style)].uploadedRevision = font.atlasRevision();
}

GuiContext::~GuiContext() = default;

Panel* GuiContext::createPanel(std::string title, Rect bounds, PanelFlags flags) {
	auto panel = std::make_unique<Panel>(*this, std::move(title), bounds, flags);
	Panel* ptr = panel.get();
	m_panels.insert(m_panels.begin(), std::move(panel));   // newest panel starts frontmost
	return ptr;
}

void GuiContext::destroyPanel(Panel* panel) {
	if (m_hoveredPanel == panel) {
		m_hoveredPanel = nullptr;
	}
	m_panels.erase(
		std::remove_if(m_panels.begin(), m_panels.end(),
			[panel](const std::unique_ptr<Panel>& p) { return p.get() == panel; }),
		m_panels.end());
}

void GuiContext::destroyAllPanels() {
	m_panels.clear();
	m_hoveredPanel = nullptr;
}

Panel* GuiContext::activeModalPanel() const {
	for (const auto& panelPtr : m_panels) {
		if (panelPtr->visible() && hasFlag(panelPtr->flags(), PanelFlags::Modal)) {
			return panelPtr.get();
		}
	}
	return nullptr;
}

Panel* GuiContext::panelAt(std::size_t index) const {
	// Programmer error, not a runtime condition (docs/gui/07-public-api.md, "Error
	// handling policy") -- an out-of-range index means the caller mismatched panelCount().
	assert(index < m_panels.size());
	return m_panels[index].get();
}

void GuiContext::bringPanelToFront(Panel* panel) {
	auto it = std::find_if(m_panels.begin(), m_panels.end(),
		[panel](const std::unique_ptr<Panel>& p) { return p.get() == panel; });
	if (it == m_panels.end() || it == m_panels.begin()) {
		return;
	}
	std::unique_ptr<Panel> moved = std::move(*it);
	m_panels.erase(it);
	m_panels.insert(m_panels.begin(), std::move(moved));
}

void GuiContext::rebakeFont(float contentScale) {
	m_font.bake(m_fontData, m_fontSizeLogical * contentScale, m_atlasWidth, m_atlasHeight, contentScale);
	verifyInternalGlyphsBaked(m_font);
	m_drawList.setWhitePixelUV(m_font.whitePixelUV());
	m_overlayList.setWhitePixelUV(m_font.whitePixelUV());

	// Re-bake every secondary face too, at the SAME new contentScale -- otherwise a monitor
	// switch would leave headings blurry/undersized relative to the now-correctly-rebaked
	// primary font. VkApp's per-frame atlasNeedsRebuild() check (VkApp.cpp) is what
	// notices this flag and re-uploads their GPU textures from the freshly baked pixels --
	// this function only redoes the CPU-side bake.
	for (std::size_t i = 1; i < kFontStyleCount; ++i) {
		if (m_styles[i].enabled) {
			bakeStyle(m_styles[i], contentScale);
		}
	}

	m_atlasNeedsRebuild = true;
}

void GuiContext::beginFrame(Vec2 displaySize, float contentScale, float deltaTime) {
	// docs/gui/01-architecture.md step 2. Draining the cross-thread queue happens first
	// so any state a background thread just handed over is visible to this frame's
	// widgets and layout.
	{
		std::vector<std::function<void()>> jobs;
		{
			std::lock_guard<std::mutex> lock(m_mainThreadMutex);
			jobs.swap(m_mainThreadQueue);
		}
		for (auto& job : jobs) {
			job();
		}
	}

	m_lastDisplaySize = displaySize;
	m_platform->beginFrame(displaySize, contentScale, deltaTime);
	m_drawList.setPixelScale(contentScale);
	m_overlayList.setPixelScale(contentScale);

	// Rebake past ~1% content-scale drift (docs/gui/06, "DPI and content scale").
	float baked = m_font.contentScaleAtBake();
	if (baked <= 0.0f || std::abs(contentScale - baked) > 0.01f * std::max(1.0f, baked)) {
		rebakeFont(contentScale);
	}
}

Widget* GuiContext::hitTestWidgets(Panel& panel, Vec2 p) const {
	// docs/gui/04-input-and-events.md, "Hit testing": "intersect with the clip rect,
	// always" -- a widget (or part of one) scrolled out of the content region must not be
	// hittable even though its stored Rect might still geometrically contain p.
	if (!panel.contentClipRect(*this).contains(p)) {
		return nullptr;
	}
	for (std::size_t i = 0; i < panel.widgetCount(); ++i) {
		Widget* w = panel.widgetAt(i);
		// hitTestDeep() recurses into composites (docs/gui/05, "CompositeWidget") to
		// find the specific CHILD a point belongs to; for a plain leaf widget it is
		// exactly the old `w->hitTest(p) ? w : nullptr`.
		if (w->visible()) {
			if (Widget* hit = w->hitTestDeep(p)) {
				return hit;
			}
		}
	}
	return nullptr;
}

Widget* GuiContext::findWidgetInVisiblePanels(WidgetId id) const {
	if (id == kInvalidWidgetId) {
		return nullptr;
	}
	for (auto& panelPtr : m_panels) {
		Panel& panel = *panelPtr;
		if (!panel.visible()) {
			continue;
		}
		for (std::size_t i = 0; i < panel.widgetCount(); ++i) {
			Widget* w = panel.widgetAt(i);
			if (w->id() == id) {
				return w;
			}
			if (Widget* found = w->findDescendant(id)) {
				return found;
			}
		}
	}
	return nullptr;
}

Widget* GuiContext::findWidget(WidgetId id) const {
	if (id == kInvalidWidgetId) {
		return nullptr;
	}
	for (auto& panelPtr : m_panels) {
		Panel& panel = *panelPtr;
		for (std::size_t i = 0; i < panel.widgetCount(); ++i) {
			Widget* w = panel.widgetAt(i);
			if (w->id() == id) {
				return w;
			}
			// A composite's activeId/focusedId is always a CHILD's id, never its own
			// (see CompositeWidget::hitTestDeep) -- descend to find it.
			if (Widget* found = w->findDescendant(id)) {
				return found;
			}
		}
	}
	return nullptr;
}

void GuiContext::updateFocusNavigation() {
	for (const KeyEvent& ev : input().keyQueue) {
		if (!ev.pressed || ev.repeat) {
			continue;
		}
		if (ev.key == Key::Escape) {
			// docs/gui/04-input-and-events.md, "Keyboard": "if a popup is open, close it;
			// else clear focus" -- closing takes priority over the generic default and
			// does NOT also clear focusedId, so the DropDown control itself stays
			// focused (every native combo box collapses its list on Escape without also
			// kicking focus off the control). This also means DropDown itself never
			// needs to inspect the key queue for Escape at all: by the time its own
			// update() runs, ctx.popupOwner() == this is already false, so it just sees
			// "not open" like any other frame the popup happens to be closed.
			//
			// A Closable Modal panel is next in priority, above the generic "clear
			// focus" default -- docs/gui/05-widgets.md, "Panel", "Modal panels": Escape
			// dismissing a confirmation dialog is expected baseline behaviour, the same
			// way clicking its own title-bar X already does (Panel::requestClose() is the
			// exact same call that button makes). A non-Closable modal is left alone --
			// PanelFlags::Closable is the panel's own opt-in signal that it may be
			// dismissed this way at all, same gate the button itself is subject to, so a
			// modal that deliberately omits it (forcing an explicit in-dialog choice)
			// can't be bypassed via Escape either.
			//
			// An open MenuBar dropdown (docs/gui/05-widgets.md, "MenuBar") takes priority
			// over even the popup check -- same "Escape closes whatever's floating on top
			// first" idea, checked first here purely because MenuBar isn't a Widget and so
			// isPopupOpen() can never observe it either way.
			if (m_menuBar.isMenuOpen()) {
				m_menuBar.closeMenu();
			} else if (isPopupOpen()) {
				closePopup();
			} else if (Panel* modal = activeModalPanel()) {
				modal->requestClose();
			} else {
				m_focusedId = kInvalidWidgetId;
			}
			continue;
		}
		if (ev.key != Key::Tab) {
			continue;
		}

		// docs/gui/05-widgets.md, "Panel", "Modal panels": Tab must not be able to leave
		// the modal for a background panel's own controls -- collecting focusable
		// widgets from anywhere else while one is open would make this whole mechanism
		// pointless the moment a keyboard-only user tried it.
		Panel* modal = activeModalPanel();
		std::vector<Widget*> focusable;
		for (auto& panelPtr : m_panels) {
			if (!panelPtr->visible()) {
				continue;
			}
			if (modal && panelPtr.get() != modal) {
				continue;
			}
			for (std::size_t i = 0; i < panelPtr->widgetCount(); ++i) {
				// collectFocusable() applies the same visible/enabled/acceptsFocus test
				// this loop used to inline, and additionally recurses into composites
				// (docs/gui/05, "CompositeWidget") so Tab can reach an individual child.
				panelPtr->widgetAt(i)->collectFocusable(focusable);
			}
		}
		if (focusable.empty()) {
			continue;
		}

		bool shift = (ev.mods & Mod::Shift) != 0;
		auto it = std::find_if(focusable.begin(), focusable.end(),
			[this](Widget* w) { return w->id() == m_focusedId; });

		Widget* next = nullptr;
		if (it == focusable.end()) {
			next = shift ? focusable.back() : focusable.front();
		} else {
			std::size_t idx = static_cast<std::size_t>(it - focusable.begin());
			if (shift) {
				idx = (idx == 0) ? focusable.size() - 1 : idx - 1;
			} else {
				idx = (idx + 1) % focusable.size();
			}
			next = focusable[idx];
		}
		m_focusedId = next->id();
	}
}

void GuiContext::update() {
	// Cursor requests last one frame: widgets re-request every frame they want a shape
	// (see requestCursorShape()), so anything not asked for again falls back to Arrow.
	m_requestedCursor = CursorShape::Arrow;

	const InputState& in = input();
	Vec2 mouse = in.mousePos;
	const bool leftPressed  = in.mousePressed[static_cast<int>(MouseButton::Left)];
	const bool leftReleased = in.mouseReleased[static_cast<int>(MouseButton::Left)];

	// Whether this frame's press lands on the MenuBar -- its row or its open dropdown --
	// decided BEFORE m_menuBar.update(), which on a release in this same frame runs the
	// chosen item's callback and closes the dropdown. A quick click (or a touchpad tap on
	// a slow frame) delivers press and release together; judged afterwards, the press
	// looked like a click on the bare scene (below) and cleared whatever focus the item's
	// callback had just set -- e.g. SaveFileDialog::open() focusing its filename field.
	const bool pressOnMenuBar = leftPressed && m_menuBar.menuCount() > 0 &&
		(m_menuBar.barRect(*this).contains(mouse) ||
		 m_menuBar.containsOpenMenu(*this, mouse));

	// docs/gui/05-widgets.md, "MenuBar": resolved first, ahead of even the popup -- it is
	// not a Widget (see MenuBar.h's class comment) so it cannot participate in the
	// popupOwner()/activeId machinery below at all; it gets its own small, self-contained
	// hit-test/open/close state machine instead, mirroring how Panel itself (also not a
	// Widget) is handled as its own special case throughout this function.
	m_menuBar.update(*this);

	// docs/gui/05-widgets.md, "DropDown": an open popup floats above every panel and is
	// hit-tested BEFORE any of them.
	Widget* popup = popupOwner();
	const bool popupHit = popup && m_popupRect.contains(mouse);

	// "Closes on ... any mouse press outside the popup rect." The owner's own CONTROL is
	// deliberately exempt from this: clicking it is the owner's OWN toggle gesture
	// ("closes on a second click of the control", handled inside DropDown::update()
	// itself). If a control click also closed the popup here, DropDown's own
	// press-driven toggle would then see "currently closed" on the very same press and
	// reopen it -- popup would net stay open on what the user meant as a close click.
	if (popup && leftPressed && !popupHit && !popup->hitTest(mouse)) {
		closePopup();
		popup = nullptr;
	}

	// docs/gui/05-widgets.md, "Panel", "Modal panels": while a Modal panel is open, it is
	// the ONLY panel this walk can ever resolve to -- every other panel (and the 3D scene
	// behind all of them, via wantsMouse()/wantsScroll() below) is unreachable until it
	// closes. A popup belonging to a widget INSIDE the modal is unaffected: popupHit is
	// still checked first, same as always, since the modal is what registered it.
	Panel* modal = activeModalPanel();

	// (a) hit test panels front-to-back; m_panels[0] is frontmost. Skipped entirely when
	// the popup claims the point -- it must win even over a DIFFERENT panel that
	// happens to overlap the popup rect and sits in front of the popup's own owner.
	// Also skipped while the cursor is over the MenuBar's row or its open dropdown, for
	// the identical reason -- a click on "File" must never ALSO register on whatever
	// panel happens to sit underneath the bar.
	Panel* hoveredPanel = nullptr;
	if (!popupHit && !m_menuBar.isHovered()) {
		for (auto& panelPtr : m_panels) {
			Panel* p = panelPtr.get();
			if (modal && p != modal) {
				continue;
			}
			if (p->visible() && p->hitTest(mouse)) {
				hoveredPanel = p;
				break;
			}
		}
	}
	m_hoveredPanel = hoveredPanel;

	// (b)/(c) capture pins the hovered widget regardless of cursor position.
	//
	// docs/gui/05-widgets.md, "Resize grip": the grip and the scrollbar grab are
	// hit-tested BEFORE widgets, so an overlapping corner (docs/gui/05-widgets.md "Panel" geometry:
	// resizeGripSize can exceed windowPadding, putting the grip's hit box a few pixels
	// into the content clip rect's own bottom-right corner) always resolves to the grip
	// over the scrollbar over whatever widget might also be there. Neither is a Widget
	// (Panel itself isn't one -- docs/gui/01-architecture.md, "Ownership"), so they are
	// asked for directly rather than falling out of hitTestWidgets()'s per-widget walk.
	// The title-bar buttons join the same list for the same reason, and go FIRST: they sit
	// inside the title bar, which Panel::update() would otherwise read as the start of a
	// drag (see Panel::hitTestCollapseButton()'s header comment).
	enum class PanelGrab { None, ResizeGrip, ScrollbarGrab, CollapseButton, CloseButton };
	PanelGrab grab = PanelGrab::None;

	Widget* hoveredWidget = nullptr;
	if (popupHit) {
		hoveredWidget = popup;
	} else if (m_activeId != kInvalidWidgetId) {
		hoveredWidget = findWidget(m_activeId);
	} else if (hoveredPanel) {
		if (hoveredPanel->hitTestCollapseButton(*this, mouse)) {
			grab = PanelGrab::CollapseButton;
		} else if (hoveredPanel->hitTestCloseButton(*this, mouse)) {
			grab = PanelGrab::CloseButton;
		} else if (hoveredPanel->hitTestResizeGrip(*this, mouse)) {
			grab = PanelGrab::ResizeGrip;
		} else if (hoveredPanel->hitTestScrollbarGrab(*this, mouse)) {
			grab = PanelGrab::ScrollbarGrab;
		} else {
			hoveredWidget = hitTestWidgets(*hoveredPanel, mouse);
		}
	}
	m_hoveredId = hoveredWidget ? hoveredWidget->id() : kInvalidWidgetId;

	// docs/gui/06-layout-and-theme.md, "Tooltips": "reset the hover timer whenever
	// hoveredId changes." Grip/scrollbar hover (m_hoveredId stays invalid for both, since
	// neither is a Widget) never starts a tooltip timer -- there is no tooltip text to
	// show for either.
	if (m_hoveredId != m_tooltipTargetId) {
		m_tooltipTargetId = m_hoveredId;
		m_tooltipHoverTime = 0.0f;
	} else if (m_hoveredId != kInvalidWidgetId) {
		m_tooltipHoverTime += in.deltaTime;
	}

	// Text selection: a press on anything but the owning widget drops the selection; Ctrl+C
	// copies whatever is currently selected (a focused TextBox does the same for its own text).
	if (leftPressed && m_selectionOwner != kInvalidWidgetId &&
	    (!hoveredWidget || hoveredWidget->id() != m_selectionOwner)) {
		clearSelection(m_selectionOwner);
	}
	for (const KeyEvent& ev : in.keyQueue) {
		if (ev.pressed && !ev.repeat && ev.key == Key::C && (ev.mods & Mod::Ctrl) != 0 && !m_selectedText.empty()) {
			setClipboardText(m_selectedText);
		}
	}

	// Press: establish capture/focus/z-order before dispatching to widgets, so a widget
	// observes ctx.activeId() == id() from inside its own update() this same frame.
	if (leftPressed) {
		if (hoveredPanel) {
			bringPanelToFront(hoveredPanel);
		}
		// "Takes mouse capture like any other widget" (docs/gui/05, "Panel", "Scrolling")
		// -- the grip/scrollbar branches claim m_activeId exactly like the widget branch
		// below does, via the SAME field, which is what makes wantsMouse() stay true and
		// the drag keep tracking once the cursor leaves the panel.
		if (m_activeId == kInvalidWidgetId && grab == PanelGrab::CollapseButton) {
			// Claims capture but does nothing else: both title-bar buttons act on
			// release-inside, which Panel::update() checks (mirroring Button).
			m_activeId = hoveredPanel->collapseButtonId();
		} else if (m_activeId == kInvalidWidgetId && grab == PanelGrab::CloseButton) {
			m_activeId = hoveredPanel->closeButtonId();
		} else if (m_activeId == kInvalidWidgetId && grab == PanelGrab::ResizeGrip) {
			m_activeId = hoveredPanel->resizeGripId();
			hoveredPanel->beginResizeDrag(mouse);
		} else if (m_activeId == kInvalidWidgetId && grab == PanelGrab::ScrollbarGrab) {
			m_activeId = hoveredPanel->scrollbarGrabId();
			hoveredPanel->beginScrollbarDrag(*this, mouse);
		} else if (m_activeId == kInvalidWidgetId && hoveredWidget && hoveredWidget->enabled() &&
		           hoveredWidget->acceptsCapture()) {
			m_activeId = hoveredWidget->id();
			if (hoveredWidget->acceptsFocus()) {
				m_focusedId = hoveredWidget->id();
			} else if (!hoveredWidget->keepsFocusOnPress()) {
				m_focusedId = kInvalidWidgetId;
			}
		} else if (!hoveredWidget && !hoveredPanel && !pressOnMenuBar) {
			// A click on the scene, outside every panel. A click on the menu bar is not
			// one: a menu item acts on the application, and may itself have just moved
			// focus somewhere (see pressOnMenuBar above).
			m_focusedId = kInvalidWidgetId;
		}
	}

	// Focus must not outlive the panel that holds it. A dialog closed while its text
	// field still had focus (Escape, Cancel, the title-bar X -- all of which just hide
	// the panel) left m_focusedId pointing into a hidden panel, and since that widget
	// still reports wantsTextInput(), wantsKeyboard() stayed true indefinitely: the
	// application never got its own keyboard shortcuts back after using a Save As
	// dialog once. Hidden panels don't update, so nothing else was ever going to clear
	// it -- checked here, once per frame, rather than at every call site that can hide
	// a panel.
	if (m_focusedId != kInvalidWidgetId && !findWidgetInVisiblePanels(m_focusedId)) {
		m_focusedId = kInvalidWidgetId;
	}

	updateFocusNavigation();

	// (e) panels update front-to-back (each panel updates its own widgets). Deliberately
	// NOT restricted to the modal panel while one is open: every widget's own
	// press/drag/hover/focus handling already checks ctx.activeId()/hoveredId()/
	// focusedId() against its own id, and those can never resolve to anything outside
	// the modal while it's open (see the hoveredPanel walk above) -- so a background
	// widget's update() is a harmless no-op for anything interactive. What it must NOT
	// be blocked for is passive, time-driven state that has nothing to do with capture --
	// a ProgressBar's indeterminate sweep, a LogView still receiving pushed lines -- a
	// modal blocks INTERACTION, not the rest of the application quietly continuing
	// underneath it.
	for (auto& panelPtr : m_panels) {
		if (panelPtr->visible()) {
			panelPtr->update(*this);
		}
	}

	// activeId is released only after every widget has had a chance to observe it this
	// frame -- e.g. Button's release-inside check reads ctx.activeId() == id() from
	// inside the update() call that just ran above.
	if (leftReleased) {
		m_activeId = kInvalidWidgetId;
	}

	// Apply this frame's cursor only when it changed -- once on entering a text box,
	// once on leaving it -- rather than calling the platform every frame.
	if (m_requestedCursor != m_appliedCursor) {
		m_appliedCursor = m_requestedCursor;
		if (m_hooks.setCursorShape) {
			m_hooks.setCursorShape(m_appliedCursor);
		}
	}
}

void GuiContext::endFrame() {
	// Two layout passes: a wrapping Label's true height is only known once its row width
	// is, which itself is only known after the first pass runs (docs/gui/05, "Label").
	for (auto& panelPtr : m_panels) {
		if (panelPtr->visible()) {
			panelPtr->layout(*this);
			panelPtr->layout(*this);
		}
	}

	m_drawList.clear();
	m_drawList.setWhitePixelUV(m_font.whitePixelUV());

	// The active modal panel (if any) is drawn separately, below, into the overlay list
	// instead of here -- see that block's own comment for why.
	Panel* modal = activeModalPanel();
	for (auto it = m_panels.rbegin(); it != m_panels.rend(); ++it) {
		if (it->get() == modal) {
			continue;
		}
		if ((*it)->visible()) {
			(*it)->draw(m_drawList, *this);
		}
	}

	// docs/gui/05-widgets.md, "Panel", "Modal panels": the backdrop and the modal panel
	// itself draw into the overlay list, which is guaranteed to land above every panel
	// drawn above regardless of the modal's own raw position in m_panels -- the same
	// reason DropDown's popup already has to escape its owner's z-order (see the comment
	// just below). A modal created early and shown later via setVisible(true), rather
	// than freshly createPanel()'d, keeps whatever z-order slot it already had; without
	// this it could end up drawn BEHIND a panel raised afterward even though it is the
	// one actually receiving all interaction, which would look broken. Drawn before the
	// popup/tooltip sections below so a popup opened from a widget INSIDE the modal
	// still lands on top of it, not underneath.
	if (modal) {
		Vec2 display = input().displaySize;
		Rect fullscreen{ 0.0f, 0.0f, display.x, display.y };
		m_overlayList.pushClipRect(fullscreen, /*intersectWithCurrent=*/false);
		m_overlayList.addRectFilled(fullscreen, m_theme.modalBackdrop);
		m_overlayList.popClipRect();
		modal->draw(m_overlayList, *this);
	}

	// docs/gui/05-widgets.md, "MenuBar": drawn into the overlay list, after even the
	// modal backdrop/panel above, so the bar (and its dropdown, if open) stays visually
	// present on top of everything -- MenuBar::update() already made it non-interactive
	// while a modal is active, so this is cosmetic only, not a competing input path.
	Vec2 display = input().displaySize;
	Rect fullscreen{ 0.0f, 0.0f, display.x, display.y };
	m_overlayList.pushClipRect(fullscreen, /*intersectWithCurrent=*/false);
	m_menuBar.draw(m_overlayList, *this);
	m_menuBar.drawOpenMenu(m_overlayList, *this);
	m_overlayList.popClipRect();

	// The popup draws into overlayList AFTER every panel above -- docs/gui/05,
	// "DropDown": it "must escape its parent panel's clip rect and draw above every
	// other panel, including panels in front of its owner." pushClipRect(rect, false)
	// REPLACES rather than intersects the current clip, so the popup is not additionally
	// clamped by whatever clip its owning panel happened to leave pushed.
	if (Widget* owner = popupOwner()) {
		m_overlayList.pushClipRect(m_popupRect, /*intersectWithCurrent=*/false);
		owner->drawPopup(m_overlayList, *this);
		m_overlayList.popClipRect();
	}

	// docs/gui/06-layout-and-theme.md, "Tooltips" -- drawn after the popup, into the same
	// overlay list, so it floats above every panel too. A popup being open already
	// suppresses this (see tooltipWidgetIfVisible()), so there is no ordering conflict
	// between the two ever actually drawing at once.
	if (Widget* w = tooltipWidgetIfVisible()) {
		drawTooltip(*w);
	}

	// m_overlayList is deliberately NOT cleared at the top of this function: content
	// (world labels, tooltips, popups) may be added any time between
	// the previous endFrame() and this one, including during update() above, so clearing
	// it first would discard that frame's additions before they are ever drawn. It is
	// appended here and cleared afterwards instead, ready for the next frame's additions.
	m_drawList.append(m_overlayList);
	m_overlayList.clear();
	m_overlayList.setWhitePixelUV(m_font.whitePixelUV());

	m_platform->endFrame();
}

bool GuiContext::wantsMouse() const {
	// docs/gui/05-widgets.md, "Panel", "Modal panels": swallows the camera hand-off
	// outright while a modal is open, independent of cursor position -- a click past its
	// edge must not reach the 3D scene underneath it. This has to be checked here, not
	// left to fall out of m_hoveredPanel alone: the whole point of a modal is that
	// clicking OUTSIDE it (where m_hoveredPanel would otherwise be null) is exactly the
	// case that must still say yes.
	if (activeModalPanel() != nullptr) {
		return true;
	}
	// m_menuBar.isHovered() covers merely hovering the bar/an open dropdown (matching how
	// m_hoveredPanel alone already claims the mouse for an ordinary panel with no click
	// involved); isMenuOpen() additionally covers a menu that stayed open while the mouse
	// moved back off it entirely (docs/gui/05-widgets.md, "MenuBar").
	return m_activeId != kInvalidWidgetId || m_hoveredPanel != nullptr || isPopupOpen() ||
	       m_menuBar.isHovered() || m_menuBar.isMenuOpen();
}

bool GuiContext::wantsScroll() const {
	// docs/gui/04-input-and-events.md, "Scroll wheel". Unlike
	// wantsMouse() (deliberately true over any panel, to swallow drags/clicks aimed at the
	// panel's own background), this asks the narrower question "will something actually
	// react to a wheel tick right now" so a non-overflowing panel doesn't blind the camera
	// to zoom/dolly for no reason. A modal is the one exception to that narrowing -- see
	// wantsMouse()'s comment; the camera must not dolly through a dialog that has nothing
	// scrollable in it either.
	if (activeModalPanel() != nullptr) {
		return true;
	}
	if (isPopupOpen()) {
		return true;
	}
	if (Widget* w = findWidget(m_hoveredId)) {
		if (w->wantsWheel()) {
			return true;
		}
	}
	return m_hoveredPanel != nullptr && m_hoveredPanel->needsScrollbar();
}

bool GuiContext::wantsKeyboard() const {
	// See wantsMouse()'s comment -- the same "swallow it outright, not just over our own
	// rect" reasoning applies to the keyboard-driven camera (WASD) hand-off.
	if (activeModalPanel() != nullptr) {
		return true;
	}
	if (m_focusedId == kInvalidWidgetId) {
		return false;
	}
	Widget* w = findWidget(m_focusedId);
	return w != nullptr && w->wantsTextInput();
}

void GuiContext::openPopup(Widget* owner, const Rect& screenRect) {
	m_popupOwnerId = owner ? owner->id() : kInvalidWidgetId;
	m_popupRect = screenRect;
}

void GuiContext::closePopup() {
	m_popupOwnerId = kInvalidWidgetId;
}

Widget* GuiContext::popupOwner() const {
	if (m_popupOwnerId == kInvalidWidgetId) {
		return nullptr;
	}
	Widget* w = findWidget(m_popupOwnerId);
	if (!w) {
		// The owner's panel was destroyed while the popup was open -- self-heal instead
		// of leaving m_popupOwnerId pointing at an id nothing will ever claim again
		// (docs/gui/05, "DropDown": "popupOwner must not dangle").
		m_popupOwnerId = kInvalidWidgetId;
	}
	return w;
}

void GuiContext::injectMousePos(Vec2 logicalPos) { m_platform->injectMousePos(logicalPos); }
void GuiContext::injectMouseButton(MouseButton button, bool pressed) { m_platform->injectMouseButton(button, pressed); }
void GuiContext::injectScroll(float delta) { m_platform->injectScroll(delta); }
void GuiContext::injectKey(int key, int mods, bool pressed, bool repeat) { m_platform->injectKey(key, mods, pressed, repeat); }
void GuiContext::injectChar(std::uint32_t codepoint) { m_platform->injectChar(codepoint); }

const InputState& GuiContext::input() const { return m_platform->current(); }

void GuiContext::setFocus(Widget* widget) {
	m_focusedId = widget ? widget->id() : kInvalidWidgetId;
}

void GuiContext::clearFocus() {
	m_focusedId = kInvalidWidgetId;
}

void GuiContext::setActiveId(WidgetId id) { m_activeId = id; }
void GuiContext::clearActiveId() { m_activeId = kInvalidWidgetId; }

std::string GuiContext::clipboardText() const {
	return m_hooks.getClipboardText ? m_hooks.getClipboardText() : std::string();
}

void GuiContext::publishSelection(WidgetId owner, std::string_view text) {
	if (text.empty()) {
		clearSelection(owner);
		return;
	}
	if (m_span.owner != owner) {
		m_span = TextSpan{};
	}
	m_selectionOwner = owner;
	m_selectedText.assign(text);
	m_primaryText = m_selectedText;
	if (m_hooks.setPrimaryText) {
		m_hooks.setPrimaryText(m_primaryText);
	}
}

std::string GuiContext::primaryText() const {
	if (m_hooks.getPrimaryText) {
		return m_hooks.getPrimaryText();
	}
	return m_primaryText;
}

void GuiContext::clearSelection(WidgetId owner) {
	if (m_selectionOwner == owner) {
		m_selectionOwner = kInvalidWidgetId;
		m_selectedText.clear();
	}
	if (m_span.owner == owner) {
		m_span = TextSpan{};
	}
}

void GuiContext::setClipboardText(std::string_view text) const {
	if (m_hooks.setClipboardText) {
		m_hooks.setClipboardText(text);
	}
}

void GuiContext::requestCursorShape(CursorShape shape) const {
	m_requestedCursor = shape;
}

void GuiContext::addWorldLabel(const glm::vec3& worldPos, const glm::mat4& viewProj,
                                std::string_view text, Color color, Vec2 pixelOffset) {
	glm::vec4 clip = viewProj * glm::vec4(worldPos, 1.0f);
	if (clip.w <= 0.0f) {
		return;   // behind the camera
	}
	glm::vec3 ndc = glm::vec3(clip) / clip.w;
	if (ndc.x < -1.0f || ndc.x > 1.0f || ndc.y < -1.0f || ndc.y > 1.0f) {
		return;
	}

	Vec2 screen{
		(ndc.x * 0.5f + 0.5f) * m_lastDisplaySize.x + pixelOffset.x,
		(1.0f - (ndc.y * 0.5f + 0.5f)) * m_lastDisplaySize.y + pixelOffset.y
	};
	m_overlayList.addText(m_font, m_theme.fontSize, screen, color, text);
}

Widget* GuiContext::tooltipWidgetIfVisible() const {
	// Mid-drag (m_activeId set, including a Panel resize/scrollbar drag) or with a popup
	// open, a tooltip would be visual noise on top of something the user is actively
	// doing -- suppress it rather than showing both.
	if (m_activeId != kInvalidWidgetId || isPopupOpen()) {
		return nullptr;
	}
	if (m_hoveredId == kInvalidWidgetId || m_tooltipHoverTime < m_theme.tooltipDelay) {
		return nullptr;
	}
	Widget* w = findWidget(m_hoveredId);
	if (!w || w->tooltip().empty()) {
		return nullptr;
	}
	return w;
}

bool GuiContext::isTooltipVisible() const {
	return tooltipWidgetIfVisible() != nullptr;
}

Rect GuiContext::tooltipBounds() const {
	const Widget* w = tooltipWidgetIfVisible();
	if (!w) {
		return {};
	}
	std::vector<std::string_view> lines;
	return layoutTooltip(*w, lines);
}

Rect GuiContext::layoutTooltip(const Widget& w, std::vector<std::string_view>& lines) const {
	const Vec2 mouse = input().mousePos;
	const Vec2 pad{ 6.0f, 4.0f };
	const Vec2 cursorOffset{ 16.0f, 16.0f };   // below-right of the cursor

	// docs/gui/06-layout-and-theme.md, "Tooltips": wrapped at theme.tooltipMaxWidth, and
	// never wider than the framebuffer allows.
	float wrapWidth = m_theme.tooltipMaxWidth;
	if (m_lastDisplaySize.x > 0.0f) {
		const float available = m_lastDisplaySize.x - pad.x * 2.0f;
		if (wrapWidth <= 0.0f || wrapWidth > available) {
			wrapWidth = std::max(available, 1.0f);
		}
	}
	lines = wrapText(m_font, w.tooltip(), m_theme.fontSize, wrapWidth);
	float textWidth = 0.0f;
	for (std::string_view line : lines) {
		textWidth = std::max(textWidth, m_font.measureText(line, m_theme.fontSize).x);
	}
	const float lineHeight = m_font.lineHeight(m_theme.fontSize);
	Vec2 size{ textWidth + pad.x * 2.0f, lineHeight * static_cast<float>(lines.size()) + pad.y * 2.0f };
	Vec2 pos = mouse + cursorOffset;

	// "flipped if it would leave the framebuffer": independently per axis, to the OTHER
	// side of the cursor; then clamped, so a box too big for either side still starts on screen.
	if (pos.x + size.x > m_lastDisplaySize.x) {
		pos.x = mouse.x - cursorOffset.x - size.x;
	}
	if (pos.y + size.y > m_lastDisplaySize.y) {
		pos.y = mouse.y - cursorOffset.y - size.y;
	}
	pos.x = std::max(0.0f, std::min(pos.x, m_lastDisplaySize.x - size.x));
	pos.y = std::max(0.0f, std::min(pos.y, m_lastDisplaySize.y - size.y));
	return { pos.x, pos.y, size.x, size.y };
}

void GuiContext::drawTooltip(const Widget& w) {
	const Vec2 pad{ 6.0f, 4.0f };
	std::vector<std::string_view> lines;
	const Rect box = layoutTooltip(w, lines);
	m_overlayList.addRectFilled(box, m_theme.windowBg, m_theme.rounding);
	m_overlayList.addRect(box, m_theme.border, 1.0f, m_theme.rounding);
	const float lineHeight = m_font.lineHeight(m_theme.fontSize);
	float y = box.y + pad.y;
	for (std::string_view line : lines) {
		m_overlayList.addText(m_font, m_theme.fontSize, { box.x + pad.x, y }, m_theme.text, line);
		y += lineHeight;
	}
}

void GuiContext::postToMainThread(std::function<void()> fn) {
	std::lock_guard<std::mutex> lock(m_mainThreadMutex);
	m_mainThreadQueue.push_back(std::move(fn));
}

std::string GuiContext::saveLayout() const {
	// %.6f / std::strtof (loadLayout, below) both go through the C locale, not this
	// process's global one -- fine for a config-style file nothing but this parser ever
	// reads, but worth naming: a consumer that has called std::setlocale() to a locale
	// with a non-'.' decimal point would still round-trip correctly against ITSELF (both
	// sides use the same locale), just not against a file produced under a different one.
	std::ostringstream out;
	char line[256];
	for (const auto& panelPtr : m_panels) {
		const Panel& p = *panelPtr;
		if (p.persistenceId().empty()) {
			continue;
		}
		Rect b = p.bounds();
		out << '[' << p.persistenceId() << "]\n";
		std::snprintf(line, sizeof(line), "x=%.6f\ny=%.6f\nw=%.6f\nh=%.6f\ncollapsed=%d\nscrollY=%.6f\n",
		              b.x, b.y, b.w, b.h, p.collapsed() ? 1 : 0, p.scrollY());
		out << line << '\n';
	}
	return out.str();
}

void GuiContext::loadLayout(std::string_view data) {
	Panel* current = nullptr;
	std::istringstream in{ std::string(data) };
	std::string lineStr;
	while (std::getline(in, lineStr)) {
		if (lineStr.empty()) {
			continue;
		}
		if (lineStr.front() == '[' && lineStr.back() == ']') {
			std::string id = lineStr.substr(1, lineStr.size() - 2);
			// Re-resolved by VALUE every time a new section starts, not cached from
			// saveLayout()'s panel list -- loadLayout() may run against a different
			// GuiContext's panels (a fresh session) than the one that wrote `data`, so
			// there is no earlier Panel* to reuse even in principle.
			current = nullptr;
			for (const auto& panelPtr : m_panels) {
				if (panelPtr->persistenceId() == id) {
					current = panelPtr.get();
					break;
				}
			}
			continue;
		}
		if (!current) {
			continue;   // section for a panel that doesn't currently exist -- skip its lines
		}
		std::size_t eq = lineStr.find('=');
		if (eq == std::string::npos) {
			continue;
		}
		std::string key = lineStr.substr(0, eq);
		float value = std::strtof(lineStr.c_str() + eq + 1, nullptr);

		if (key == "collapsed") {
			current->setCollapsed(value != 0.0f);
		} else if (key == "scrollY") {
			// NOT current->bounds()-clamped here -- see Panel::setScrollY()'s comment on
			// why the value is taken as-is and left for the next layout() pass to settle.
			current->setScrollY(value);
		} else if (key == "x" || key == "y" || key == "w" || key == "h") {
			Rect b = current->bounds();
			if (key == "x")      b.x = value;
			else if (key == "y") b.y = value;
			else if (key == "w") b.w = value;
			else                 b.h = value;
			current->setBounds(b);
		}
		// Unrecognised keys are ignored -- see loadLayout()'s header comment on why this
		// is a best-effort restore, not a strict parse.
	}
}

} // namespace lightGraphics::ui
