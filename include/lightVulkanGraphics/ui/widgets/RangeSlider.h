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

#include "../Widget.h"

#include <functional>
#include <string>
#include <utility>

// Defined from 3.6: the reusable two-handle numeric range widget.
#define LVG_UI_HAS_RANGE_SLIDER 1

namespace lightGraphics::ui {

// Two ordered values in an arbitrary finite numeric domain. See docs/gui/05-widgets.md,
// "RangeSlider" for mouse, keyboard and callback contracts. No time/file semantics.
class RangeSlider : public Widget {
public:
	RangeSlider(std::string label, double minVal, double maxVal);
	RangeSlider(std::string label, double minVal, double maxVal, double lower, double upper);

	double minimum() const { return m_min; }
	double maximum() const { return m_max; }
	double lowerValue() const { return m_lower; }
	double upperValue() const { return m_upper; }
	void setRange(double minVal, double maxVal);
	// Clamp lower to the domain, then upper to [lower, max]. Non-finite values and
	// invalid domains throw invalid_argument without changing the current state.
	void setValues(double lower, double upper, bool fireCallback = false);
	// Zero = continuous. Positive steps snap relative to min; max remains reachable.
	void setStep(double step);
	void setFormat(std::string printfFmt) { m_format = std::move(printfFmt); }
	void setUnitSuffix(std::string suffix) { m_unitSuffix = std::move(suffix); }
	void setShowValue(bool show) { m_showValue = show; }
	void setOnChange(std::function<void(double, double)> callback) { m_onChange = std::move(callback); }
	void setOnCommit(std::function<void(double, double)> callback) { m_onCommit = std::move(callback); }

	Vec2 preferredSize(const GuiContext&) const override;
	void update(GuiContext&) override;
	void draw(DrawList&, const GuiContext&) const override;
	bool acceptsFocus() const override { return true; }

private:
	Rect trackRect(const GuiContext&) const;
	double clampValue(double value, double lower, double upper) const;
	double valueAt(float x, const Rect& track) const;
	float positionOf(double value, const Rect& track) const;
	bool moveHandle(double value);
	std::string formatValues() const;
	double m_min = 0, m_max = 1, m_lower = 0, m_upper = 1, m_step = 0;
	bool m_upperHandle = false, m_dragging = false, m_changed = false;
	float m_dragLastMouseX = 0;
	double m_dragValue = 0;
	bool m_showValue = true;
	std::string m_format = "%.6g", m_unitSuffix;
	std::function<void(double, double)> m_onChange, m_onCommit;
};

} // namespace lightGraphics::ui
