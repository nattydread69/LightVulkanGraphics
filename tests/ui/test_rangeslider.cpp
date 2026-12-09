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

// RangeSlider: real headless GuiContext input/capture, bounds and precision.
#include <lightVulkanGraphics/ui/Ui.h>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace ui = lightGraphics::ui;
namespace {

ui::GuiCreateInfo info() {
	ui::GuiCreateInfo value;
	value.fontPath = LVG_UI_TEST_FONT_PATH;
	return value;
}

struct Fixture {
	ui::GuiContext ctx{info(), ui::PlatformHooks{}};
	ui::Panel* panel = ctx.createPanel("Range", {20, 20, 400, 250});
	ui::RangeSlider* slider = panel->add<ui::RangeSlider>("Frequency", -50, 150, -20, 80);
	Fixture() { step(); }
	void step() {
		ctx.beginFrame({800, 600}, 1, .016f);
		ctx.update();
		ctx.endFrame();
	}
	float x(double value) const {
		const auto b = slider->bounds();
		const auto hw = std::max(12.0f, ctx.theme().sliderHandleWidth);
		return b.x + hw / 2 + float((value - slider->minimum()) / (slider->maximum() - slider->minimum())) * (b.w - hw);
	}
	float y() const { return slider->bounds().y + ctx.theme().rowHeight * 1.5f; }
	void press(float at) {
		ctx.injectMousePos({at, y()});
		ctx.injectMouseButton(ui::MouseButton::Left, true);
		step();
	}
	void move(float at) { ctx.injectMousePos({at, y()}); step(); }
	void release() { ctx.injectMouseButton(ui::MouseButton::Left, false); step(); }
	void key(int key, int mods = 0) { ctx.injectKey(key, mods, true, false); step(); }
};

template <typename F> void invalid(F action) {
	bool threw = false;
	try { action(); } catch (const std::invalid_argument&) { threw = true; }
	assert(threw);
}

void boundsPrecisionAndCallbacks() {
	ui::RangeSlider s("Temperature", -50, 150);
	assert(s.lowerValue() == -50 && s.upperValue() == 150);
	int changed = 0, committed = 0;
	s.setOnChange([&](double lo, double hi) { ++changed; assert(lo <= hi); });
	s.setOnCommit([&](double, double) { ++committed; });
	s.setValues(-100, 200);
	assert(s.lowerValue() == -50 && s.upperValue() == 150 && changed == 0);
	s.setValues(10, -10, true);
	assert(s.lowerValue() == 10 && s.upperValue() == 10 && changed == 1 && committed == 0);
	s.setRange(-1, 1);
	assert(s.lowerValue() == 1 && s.upperValue() == 1);
	s.setRange(0, .07);
	s.setValues(.07, .07);
	assert(s.lowerValue() == .07 && s.upperValue() == .07);
	s.setRange(1e12, 1e12 + .1);
	s.setValues(1e12 + .01, 1e12 + .07);
	assert(s.lowerValue() == 1e12 + .01 && s.upperValue() == 1e12 + .07);
	const auto lo = s.lowerValue(), hi = s.upperValue();
	invalid([&] { s.setRange(10, 0); });
	invalid([&] { s.setRange(0, std::numeric_limits<double>::infinity()); });
	invalid([&] { s.setValues(std::numeric_limits<double>::quiet_NaN(), hi); });
	invalid([&] { s.setStep(-1); });
	invalid([] { ui::RangeSlider bad("", -std::numeric_limits<double>::max(), std::numeric_limits<double>::max()); });
	assert(s.lowerValue() == lo && s.upperValue() == hi && changed == 1);
}

void mouseCaptureOrderingAndReentrantSync() {
	Fixture f;
	int changes = 0, commits = 0;
	f.slider->setOnChange([&](double lo, double hi) {
		++changes;
		// A consumer may synchronize its numeric controls on every change.
		f.slider->setRange(-50, 150);
		f.slider->setValues(lo, hi);
	});
	f.slider->setOnCommit([&](double lo, double hi) { ++commits; assert(lo <= hi); });
	f.press(f.x(0));
	assert(std::abs(f.slider->lowerValue()) < 1e-4 && changes == 1 && commits == 0);
	f.move(f.x(150) + 5000);
	assert(f.ctx.activeId() == f.slider->id());
	assert(f.slider->lowerValue() == 80 && f.slider->upperValue() == 80);
	f.release();
	assert(commits == 1 && changes == 2 && f.ctx.activeId() == ui::kInvalidWidgetId);
	// At coincident handles either side can be grabbed to expand the range.
	f.press(std::round(f.x(80)) - 2);
	f.move(f.x(30));
	f.release();
	assert(f.slider->lowerValue() < 35 && f.slider->upperValue() == 80);
	f.slider->setValues(30, 30);
	f.press(std::round(f.x(30)) + 2);
	f.move(f.x(100));
	f.release();
	assert(f.slider->lowerValue() == 30 && f.slider->upperValue() > 95);
}

void handleGrabDoesNotRoundValue() {
	Fixture f;
	f.slider->setRange(0, .07);
	f.slider->setValues(.012345678901, .062345678901);
	const auto precise = f.slider->lowerValue();
	f.press(std::round(f.x(precise)));
	f.release();
	assert(f.slider->lowerValue() == precise);
}

void snappingRetainsSmallMouseMovements() {
	Fixture f;
	f.slider->setRange(0, 100);
	f.slider->setValues(0, 100);
	f.slider->setStep(5);
	const auto start = f.x(0);
	f.press(start);
	for (int i = 1; i <= 12; ++i) { f.move(start + i); }
	f.release();
	assert(f.slider->lowerValue() == 5);
	ui::RangeSlider s("", 0, 10);
	s.setStep(3);
	for (int i = -20; i <= 20; ++i) {
		s.setValues(i * .7, 10 - i * .3);
		assert(0 <= s.lowerValue() && s.lowerValue() <= s.upperValue() && s.upperValue() <= 10);
	}
	s.setValues(0, 10);
	assert(s.upperValue() == 10); // Maximum remains reachable when step does not divide the span.
}

void keyboardAndFineDrag() {
	Fixture f;
	f.press(std::round(f.x(-20)));
	f.release();
	f.key(ui::Key::Up);
	f.key(ui::Key::Right);
	f.key(ui::Key::Right, ui::Mod::Shift);
	assert(std::abs(f.slider->lowerValue() - (-17.8)) < 1e-9);
	f.key(ui::Key::Down);
	f.key(ui::Key::Left);
	assert(f.slider->upperValue() == 78);
	f.key(ui::Key::Home);
	assert(f.slider->lowerValue() == f.slider->upperValue());
	f.key(ui::Key::End);
	f.key(ui::Key::Up);
	f.key(ui::Key::Home);
	assert(f.slider->lowerValue() == -50 && f.slider->upperValue() == 150);
	f.slider->setRange(0, 100);
	f.slider->setValues(20, 100);
	const auto start = std::round(f.x(20));
	f.press(start);
	f.move(start + 40);
	const auto normal = f.slider->lowerValue() - 20;
	f.release();
	f.slider->setValues(20, 100);
	f.press(start);
	f.ctx.injectKey(ui::Key::Unknown, ui::Mod::Shift, true, false);
	f.move(start + 40);
	assert(std::abs(f.slider->lowerValue() - 20 - normal * .1) < 1e-8);
	f.release();
}

void disabledDegenerateAndDrawing() {
	Fixture f;
	int commits = 0;
	f.slider->setOnCommit([&](double, double) { ++commits; });
	f.press(f.x(0));
	f.slider->setEnabled(false);
	f.move(f.x(120));
	f.release();
	f.key(ui::Key::Right);
	assert(std::abs(f.slider->lowerValue()) < 1e-4 && f.slider->upperValue() == 80 && commits == 0);
	f.slider->setEnabled(true);
	f.slider->setRange(5, 5);
	f.press(f.slider->bounds().x + 20);
	f.key(ui::Key::End);
	f.release();
	assert(f.slider->lowerValue() == 5 && f.slider->upperValue() == 5 && commits == 0);
	f.slider->setRange(-100, 100);
	f.slider->setValues(-40, 60);
	f.slider->setFormat("%.2f");
	f.slider->setUnitSuffix(" Hz");
	f.ctx.theme() = ui::Theme::light();
	f.step();
	f.slider->setShowValue(false);
	f.step();
	// Disabling an ancestor must suppress both mouse and keyboard changes too.
	auto* section = f.panel->add<ui::CollapsingSection>("Disabled", true);
	auto* child = section->add<ui::RangeSlider>("Child", -1, 1);
	section->setEnabled(false);
	f.step();
	f.ctx.injectMousePos({child->bounds().x + 40, child->bounds().y + 33});
	f.ctx.injectMouseButton(ui::MouseButton::Left, true);
	f.step();
	f.ctx.injectKey(ui::Key::Right, 0, true, false);
	f.step();
	assert(child->lowerValue() == -1 && child->upperValue() == 1 && !child->effectivelyEnabled());
}

} // namespace

int main() {
	boundsPrecisionAndCallbacks();
	mouseCaptureOrderingAndReentrantSync();
	handleGrabDoesNotRoundValue();
	snappingRetainsSmallMouseMovements();
	keyboardAndFineDrag();
	disabledDegenerateAndDrawing();
	std::cout << "RangeSlider bounds, precision, real input/capture, callbacks, stepping, keyboard and disabled states passed\n";
}
