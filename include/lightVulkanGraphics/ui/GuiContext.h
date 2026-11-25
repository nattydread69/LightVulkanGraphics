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

// Layer 3: the retained-mode root. Owns the theme, font, panels, and all interaction
// state (hoveredId/activeId/focusedId). See docs/gui/01-architecture.md for the
// per-frame contract this class implements and docs/gui/07-public-api.md for the
// normative signatures.
//
// PlatformHooks lives here per docs/gui/07-public-api.md's header-layout table.
// UiPlatformGlfw.h originally carried its own copy of the struct (it had to exist before
// GuiContext did); it now includes this header and reuses this definition rather than
// duplicating it.

#include "Types.h"
#include "Theme.h"
#include "Font.h"
#include "DrawList.h"
#include "InputState.h"
#include "KeyCodes.h"
#include "MenuBar.h"
#include "Panel.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <glm/glm.hpp>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace lightGraphics::ui {

class UiPlatformGlfw;

struct GuiCreateInfo {
	// The path to a TrueType file to bake. Left empty, the constructor falls back to a
	// small built-in search for the bundled Inter font (env var
	// LIGHT_VULKAN_GRAPHICS_FONT_PATH, build tree, install prefix -- see
	// findBundledFontPath(), GuiContext.cpp) and throws only if that search comes up
	// empty too. A VkApp-based consumer never has to think about any of this:
	// VkApp::initUi() already resolves a concrete path via its own findFontPath() before
	// constructing GuiContext. This fallback exists for a caller constructing a bare
	// GuiContext directly, without VkApp.
	std::string fontPath;
	// Drives the font bake (via GuiContext's constructor). Authoritative over
	// theme.fontSize below -- the constructor overwrites theme.fontSize from this value,
	// so the two can never independently disagree about what size text actually renders
	// at. Set this, not theme.fontSize, to change the GUI's font size.
	float       fontSize      = 14.0f;
	Theme       theme         = Theme::dark();
	int         atlasWidth    = 512;
	int         atlasHeight   = 512;
	bool        enableTooltips = true;
	// 0.0f (default) disables the heading face entirely -- hasHeadingFont() stays false
	// and headingFont() must not be called. A positive value bakes a SECOND Font from
	// the same font bytes as `fontPath`, at this logical size, alongside the primary one
	// (docs/gui/03-text-and-fonts.md, "Headings"): a second, independent baked atlas for
	// headings / larger UI text, distinct from the tabular-figure digit padding (which
	// stays inside the single primary Font). Like fontSize, this is a LOGICAL size --
	// GuiContext folds in contentScale itself before baking, same as the primary font.
	float       headingFontSize = 0.0f;
	// Bake the heading face as a signed distance field instead of a plain bitmap. It then
	// stays crisp at any heading size from one 32px+ bake and across content-scale
	// changes, at the cost of slightly softer corners at small sizes. No effect unless
	// headingFontSize > 0. Needs ui_sdf.frag.spv (installed with the other shaders);
	// without it the heading falls back to a blurry coverage draw.
	bool        headingFontSdf = false;

	// ---- additional faces (FontStyle::Bold / FontStyle::Monospace) ----
	// Path to a bold companion of `fontPath` (e.g. Inter-Bold.ttf), baked at `fontSize`.
	// Empty (default) = no bold face; FontStyle::Bold then resolves to the regular font.
	std::string boldFontPath;
	// Path to a monospace face for logs, code and aligned numbers, baked at `fontSize`.
	// Empty = look for the bundled DejaVuSansMono.ttf with the same search order as the
	// primary font, and quietly do without if it isn't installed. A non-empty path that
	// cannot be read throws, like fontPath.
	std::string monoFontPath;
	// false = never load a monospace face (saves one atlas). FontStyle::Monospace then
	// resolves to the regular font.
	bool        enableMonoFont = true;

	// Faces consulted, in order, for any codepoint the primary face lacks (symbols, CJK,
	// emoji...), shared by every style. Baked into the same atlas as the glyphs they back,
	// so there is no extra draw call. A path that cannot be read throws.
	std::vector<std::string> fallbackFontPaths;

	// Apply pair kerning (default). Disable for strictly metric-compatible layout.
	bool        kerning = true;
	// Bake glyphs missing from the default ranges the first time they are drawn
	// (default). Disable to restrict the atlas to the fixed ranges.
	bool        dynamicGlyphs = true;
};

// A resolved style: the Font to measure/draw with, the LOGICAL pixel size to pass as
// `pixelSize`, and the TextureId to pass to DrawList::addText() (kAtlasTextureId for
// Regular, or before VkApp has registered the style's atlas).
struct StyledFont {
	const Font& font;
	float pixelSize;
	TextureId textureId;
};

struct PlatformHooks {
	std::function<std::string()>          getClipboardText;
	std::function<void(std::string_view)> setClipboardText;
	std::function<void(CursorShape)>      setCursorShape;
	// The system PRIMARY selection (X11 select-then-middle-click). Optional: left empty where the platform
	// has none, and GuiContext keeps an in-application primary text instead.
	std::function<void(std::string_view)> setPrimaryText;
	std::function<std::string()>          getPrimaryText;
};

class GuiContext {
public:
	// Throws std::runtime_error if fontPath cannot be opened or fails to bake (see
	// docs/gui/07-public-api.md, "Error handling policy" -- construction failures throw).
	// An empty fontPath also throws, but only once the built-in search described on
	// GuiCreateInfo::fontPath (above) has already failed to find anything either.
	GuiContext(const GuiCreateInfo&, PlatformHooks);
	~GuiContext();

	GuiContext(const GuiContext&)            = delete;
	GuiContext& operator=(const GuiContext&) = delete;

	// ---- menu bar (docs/gui/05-widgets.md, "MenuBar") ----
	// A single, global, always-on-top row of dropdown menus fixed to the window's top
	// edge -- NOT the per-panel TabBar. Starts empty (menuCount() == 0, drawn as
	// nothing, zero interaction cost) until addMenu() is called on it.
	MenuBar&       menuBar()       { return m_menuBar; }
	const MenuBar& menuBar() const { return m_menuBar; }

	// ---- panels ----
	Panel* createPanel(std::string title, Rect bounds, PanelFlags flags = PanelFlags::Default);
	void   destroyPanel(Panel*);
	void   destroyAllPanels();
	std::size_t panelCount() const { return m_panels.size(); }
	Panel* panelAt(std::size_t index) const;   // index 0 = frontmost
	// The frontmost currently-visible PanelFlags::Modal panel, or nullptr if none is open
	// (docs/gui/05-widgets.md, "Panel", "Modal panels"). m_panels is already stored
	// front-to-back, so this is the first Modal match found walking it -- which is also
	// exactly what governs input while it's non-null: hover/hit-testing and Tab-focus
	// collection are restricted to this one panel, and wantsMouse()/wantsKeyboard()/
	// wantsScroll() all report true unconditionally. If more than one Modal panel is
	// visible at once (a confirmation opened from inside another modal), the newest one
	// -- inserted frontmost by createPanel() -- blocks the older one too, the same way a
	// nested native dialog blocks its parent, without this needing an explicit stack.
	Panel* activeModalPanel() const;

	// ---- frame ----
	void beginFrame(Vec2 displaySize, float contentScale, float deltaTime);
	void update();
	void endFrame();
	const DrawList& drawList() const { return m_drawList; }

	// ---- input hand-off ----
	// All three unconditionally report true whenever activeModalPanel() is non-null,
	// regardless of cursor position or focus state -- docs/gui/05-widgets.md, "Panel",
	// "Modal panels": a modal has to swallow the camera hand-off outright, not just over
	// its own rect, or a click past its edge would reach the 3D scene underneath it.
	bool wantsMouse()    const;
	bool wantsKeyboard() const;
	// docs/gui/04-input-and-events.md, "Scroll wheel": the resolution of "wheel
	// over a panel with no overflow currently dies silently" (wantsMouse() is true over
	// ANY panel, scrollable or not, so the wheel neither scrolled the panel nor reached
	// the camera). True when SOMETHING under the cursor will actually consume the wheel
	// this frame -- an open popup, a specific hovered widget that claims it
	// (Widget::wantsWheel(), e.g. SliderT/DropDown), or a hovered panel that currently has
	// overflow to scroll (Panel::needsScrollbar()). False otherwise, even while hovering a
	// panel, so the camera keeps getting the wheel when there is nothing here for it to do.
	bool wantsScroll() const;

	// ---- input injection (called by the platform layer or by tests) ----
	void injectMousePos(Vec2 logicalPos);
	void injectMouseButton(MouseButton, bool pressed);
	void injectScroll(float delta);
	void injectKey(int key, int mods, bool pressed, bool repeat);
	void injectChar(std::uint32_t codepoint);

	// ---- accessors ----
	Theme&       theme() { return m_theme; }
	const Theme& theme() const { return m_theme; }
	const Font&  font() const { return m_font; }
	const InputState& input() const;

	// ---- heading face (docs/gui/03-text-and-fonts.md, "Headings") ----
	// True iff GuiCreateInfo::headingFontSize was positive at construction. headingFont()
	// and headingFontSize() below are only valid to call when this is true -- a widget
	// that wants to use the heading face (Label::setHeading()) must check this first and
	// fall back to the primary font otherwise, since not every consumer configures one.
	bool hasHeadingFont() const { return m_styles[1].enabled; }
	const Font& headingFont() const { return m_styles[1].font; }
	// The LOGICAL size the heading face was baked at (GuiCreateInfo::headingFontSize),
	// i.e. what to pass as `pixelSize` to measureText()/addText() on headingFont() --
	// mirrors how theme.fontSize is the render size for the primary font.
	float headingFontSize() const { return m_styles[1].sizeLogical; }
	// The TextureId the heading atlas is registered under (VkApp::registerUiTexture(),
	// docs/gui/05-widgets.md, "Image"), or kAtlasTextureId if it hasn't been registered
	// yet -- GuiContext cannot register it itself (it stays Vulkan-agnostic; see
	// docs/gui/02-rendering.md, "Target layering"), so the Vulkan-aware owner (VkApp)
	// registers the atlas after construction and reports the id back here. A DrawList
	// draw call made with this still-default id before that handoff happens (or in a
	// bare, headless GuiContext with no VkApp at all) simply batches into the PRIMARY
	// atlas's command instead -- harmless in a headless test, since no real texture is
	// ever sampled there anyway.
	TextureId headingFontTextureId() const { return m_styles[1].textureId; }
	void setHeadingFontTextureId(TextureId id) { m_styles[1].textureId = id; }

	// ---- font styles (regular / heading / bold / monospace) ----
	// True iff the style has its own baked face (Regular is always true).
	bool hasStyleFont(FontStyle style) const;
	// The face, size and texture to use for `style`; Regular if the style isn't available.
	StyledFont styledFont(FontStyle style) const;
	bool styleFontIsSdf(FontStyle style) const;
	// The registered-texture bookkeeping VkApp performs for non-primary faces (the primary
	// atlas is the renderer's built-in texture 0). Ignored for Regular.
	TextureId styleFontTextureId(FontStyle style) const;
	void setStyleFontTextureId(FontStyle style, TextureId id);
	// True when `style`'s atlas has gained glyphs (Font::atlasRevision()) since the last
	// markFontUploaded() -- i.e. its GPU copy is stale. VkApp polls this every frame.
	bool fontNeedsUpload(FontStyle style) const;
	void markFontUploaded(FontStyle style);

	WidgetId hoveredId() const { return m_hoveredId; }
	WidgetId activeId()  const { return m_activeId; }
	// Size of the display in logical pixels as of the last beginFrame() ((0, 0) before it).
	Vec2 displaySize() const { return m_lastDisplaySize; }
	WidgetId focusedId() const { return m_focusedId; }
	void     setFocus(Widget*);
	void     clearFocus();
	// The topmost panel whose rect contains the cursor this frame, or nullptr -- what
	// m_hoveredId/m_hoveredPanel were already resolved from in update(). Exposed so a
	// Panel can tell "the cursor is over ME specifically" apart from "over some other
	// panel that happens to overlap mine" (docs/gui/05, "Panel", "Scrolling": the wheel
	// must scroll only the panel actually under the cursor).
	Panel* hoveredPanel() const { return m_hoveredPanel; }

	// ---- tooltips (docs/gui/06-layout-and-theme.md, "Tooltips") ----
	// True the same frame endFrame() would draw a tooltip. The geometry itself only ever
	// lands in the overlay draw list, so this is the test-facing hook
	// (tests/ui/test_panel.cpp) for "the timer reset" without parsing DrawList output.
	bool isTooltipVisible() const;
	// Where this frame's tooltip box is (or would be) drawn, in logical pixels; an empty
	// rect when none is visible. Long text wraps at theme().tooltipMaxWidth and '\n'
	// starts a new line, so a tooltip can explain a control in a sentence or two.
	Rect tooltipBounds() const;

	// ---- platform pass-through ----
	// docs/gui/07-public-api.md's GuiContext table (written before any widget needed the
	// platform directly) does not list these; PlatformHooks lives on this class
	// specifically so a widget deep inside a panel can reach the platform without every
	// intermediate layer re-exposing it. TextBox is what forced the issue: copy/cut/paste
	// need clipboard access, and hovering a text box requests the I-beam cursor.
	std::string clipboardText() const;
	void        setClipboardText(std::string_view text) const;

	// ---- text selection (docs/gui/05-widgets.md, "Text selection") ----
	// Read-only text widgets (Label, LogView, ListBox, TreeView) let the user drag-select their
	// text. The widget that owns the current selection publishes the selected text here:
	//  * Ctrl+C copies it to the system clipboard, from anywhere in the UI;
	//  * "primary" text -- the most recent non-empty selection, kept after the selection itself is
	//    dropped -- is what a middle-click pastes into a TextBox (the X11 select-then-middle-click
	//    idiom, inside the application; the system PRIMARY selection is not reachable through GLFW).
	// A left press on anything other than the owner clears the selection.
	// A selection can run across several widgets (drag from one Label down into the next); each widget in
	// it highlights its own part. `widgets` is in reading order; the first/last positions are
	// (line, byte) in the first and last widget, the ones in between are selected whole. Set by the
	// widget that owns the selection, cleared with it.
	struct TextSpan {
		WidgetId              owner = kInvalidWidgetId;
		std::vector<WidgetId> widgets;
		int                   firstLine = 0;
		std::size_t           firstByte = 0;
		int                   lastLine = 0;
		std::size_t           lastByte = 0;
	};
	void            setTextSpan(TextSpan span) { m_span = std::move(span); }
	const TextSpan& textSpan() const { return m_span; }
	void     publishSelection(WidgetId owner, std::string_view text);
	void     clearSelection(WidgetId owner);
	WidgetId selectionOwner() const { return m_selectionOwner; }
	const std::string& selectedText() const { return m_selectedText; }
	// What a middle-click pastes: the system PRIMARY selection when the platform provides one (so it can come
	// from another program), else the last selection made inside the application.
	std::string primaryText() const;
	// Asks for `shape` for the CURRENT frame only -- call it from update() every frame the
	// shape should hold. Every update() starts from Arrow, and the platform's
	// setCursorShape hook is called only when the shape that results at the end of
	// update() differs from the one last applied.
	void        requestCursorShape(CursorShape shape) const;

	// ---- internal: used by Panel and widget update() implementations, not part of the
	// consumer-facing surface normative in docs/gui/07-public-api.md, but required for
	// the generic capture/focus/z-order machinery docs/gui/01-architecture.md describes.
	void setActiveId(WidgetId);
	void clearActiveId();
	Widget* findWidget(WidgetId) const;
	// Like findWidget(), but only through panels that are currently visible: used once
	// per frame to drop focus a closing panel would otherwise keep hold of.
	Widget* findWidgetInVisiblePanels(WidgetId) const;
	void bringPanelToFront(Panel*);

	// ---- popup (docs/gui/05-widgets.md, "DropDown") ----
	// At most one popup is open at a time -- opening a new one implicitly replaces
	// whatever was open, exactly as clicking a second DropDown while the first is still
	// expanded should look. `screenRect` is expected to be re-supplied by the owner
	// every frame it stays open (DropDown::update() calls this unconditionally each
	// frame it is open, recomputed from its own current bounds): that is what makes the
	// popup FOLLOW the owner when the owning panel is dragged, scrolled, or resized,
	// rather than the rect going stale -- see docs/gui/05's "Popup position when the
	// world moves under it".
	void openPopup(Widget* owner, const Rect& screenRect);
	void closePopup();
	bool isPopupOpen() const { return popupOwner() != nullptr; }
	// Resolves the current popup owner through findWidget(), which naturally answers
	// nullptr if the owner (or its whole panel) has been destroyed since the popup was
	// opened, self-healing m_popupOwnerId back to "no popup" in that case -- see
	// docs/gui/05's "handle the panel being destroyed while its popup is open". Every
	// other popup accessor funnels through this one so that guarantee always applies.
	Widget* popupOwner() const;
	Rect popupRect() const { return m_popupRect; }

	// ---- extras ----
	void addWorldLabel(const glm::vec3& worldPos, const glm::mat4& viewProj,
	                    std::string_view text, Color, Vec2 pixelOffset = {});
	void postToMainThread(std::function<void()>);
	bool atlasNeedsRebuild() const { return m_atlasNeedsRebuild; }
	void acknowledgeAtlasRebuild() { m_atlasNeedsRebuild = false; }

	// ---- layout persistence (docs/gui/05-widgets.md, "Panel", "Layout persistence") ----
	// Serializes bounds/collapsed/scrollY for every CURRENT panel that has a non-empty
	// Panel::persistenceId() set -- panels without one are silently skipped (see
	// Panel::setPersistenceId's comment on why this is opt-in rather than title-keyed).
	// The format is a small dependency-free `[id]` + `key=value` text blob, not
	// JSON/INI-via-a-library, matching 00-overview.md's "zero external GUI dependency"
	// goal -- there is intentionally no schema version or nesting, because there is
	// nothing here that needs either.
	std::string saveLayout() const;
	// Applies saved state to whichever CURRENTLY EXISTING panels have a matching
	// persistenceId() -- a panel created after this call, or whose id isn't present in
	// `data`, is left exactly as it was constructed. Unrecognised sections/keys and
	// malformed numbers are skipped line-by-line rather than thrown: this is a
	// best-effort restore of a previous session's layout, not a construction-time
	// contract (docs/gui/07-public-api.md, "Error handling policy" -- this falls under
	// "per-frame operations never throw", not "construction failures throw", since it can
	// run at any point after panels exist, not only at startup).
	void loadLayout(std::string_view data);

private:
	void rebakeFont(float contentScale);
	void updateFocusNavigation();
	Widget* hitTestWidgets(Panel&, Vec2) const;
	// Returns the widget a tooltip should be drawn for this frame, or nullptr -- shared by
	// endFrame() (which draws it) and isTooltipVisible() (which just answers the question).
	Widget* tooltipWidgetIfVisible() const;
	void drawTooltip(const Widget&);
	// The wrapped lines and box shared by drawTooltip() and tooltipBounds().
	Rect layoutTooltip(const Widget&, std::vector<std::string_view>& lines) const;

	Theme    m_theme;
	Font     m_font;
	DrawList m_drawList;
	DrawList m_overlayList;
	MenuBar  m_menuBar;

	std::vector<std::uint8_t> m_fontData;   // kept around so beginFrame() can rebake on DPI change
	float m_fontSizeLogical = 14.0f;
	int   m_atlasWidth = 512;
	int   m_atlasHeight = 512;

	// Heading face -- see hasHeadingFont()/headingFont() above. m_headingFont is baked
	// from the SAME m_fontData as the primary font (headings are a second SIZE of the
	// same face, not a second font file -- see GuiCreateInfo::headingFontSize), so no
	// second copy of the font bytes is kept here.
	// Index = FontStyle. [0] (Regular) only carries the upload bookkeeping; the primary
	// font itself is m_font. Each secondary slot owns its font bytes: bold/mono come from
	// different files, and the heading face shares m_fontData (copied in for simplicity).
	struct StyleSlot {
		Font font;
		bool enabled = false;
		bool sdf = false;
		float sizeLogical = 0.0f;
		TextureId textureId = kAtlasTextureId;
		std::vector<std::uint8_t> data;
		std::uint64_t uploadedRevision = 0;
	};
	std::array<StyleSlot, kFontStyleCount> m_styles;
	void bakeStyle(StyleSlot& slot, float contentScale);
	// Minimum SDF bake height: distance fields scale well *down* but not far *up*.
	static constexpr float kMinSdfBakeHeight = 32.0f;

	PlatformHooks m_hooks;
	std::unique_ptr<UiPlatformGlfw> m_platform;
	// requestCursorShape() bookkeeping: what widgets asked for during this update()
	// (mutable: the request call is const, same as the clipboard hooks beside it), and
	// what was last handed to m_hooks.setCursorShape. The hook used to be called
	// straight from requestCursorShape(), and nothing ever asked for Arrow again -- the
	// I-beam from hovering one text box stuck for the rest of the session.
	mutable CursorShape m_requestedCursor = CursorShape::Arrow;
	CursorShape m_appliedCursor = CursorShape::Arrow;

	std::vector<std::unique_ptr<Panel>> m_panels;   // front-to-back; index 0 = frontmost

	WidgetId m_hoveredId = kInvalidWidgetId;
	WidgetId m_activeId  = kInvalidWidgetId;
	WidgetId m_focusedId = kInvalidWidgetId;
	WidgetId m_selectionOwner = kInvalidWidgetId;
	TextSpan m_span;
	std::string m_selectedText;   // owner's current selection (empty when none)
	std::string m_primaryText;    // last non-empty selection, for middle-click paste
	Panel*   m_hoveredPanel = nullptr;

	// docs/gui/06-layout-and-theme.md, "Tooltips": "reset the hover timer whenever
	// hoveredId changes... track it in GuiContext, not the widget, so only one tooltip can
	// ever be pending." m_tooltipTargetId is the id the timer below is currently counting
	// for; it is deliberately a separate field from m_hoveredId rather than reusing it, so
	// "did hoveredId change since last frame" has something to compare against.
	WidgetId m_tooltipTargetId = kInvalidWidgetId;
	float    m_tooltipHoverTime = 0.0f;

	// mutable: popupOwner() is const (queried from wantsMouse(), also const) but still
	// needs to self-heal this back to kInvalidWidgetId when the owner no longer exists.
	mutable WidgetId m_popupOwnerId = kInvalidWidgetId;
	Rect m_popupRect;

	Vec2 m_lastDisplaySize;
	bool m_atlasNeedsRebuild = false;

	std::mutex m_mainThreadMutex;
	std::vector<std::function<void()>> m_mainThreadQueue;
};

} // namespace lightGraphics::ui
