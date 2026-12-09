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

#include <lightVulkanGraphics/ui/widgets/RangeSlider.h>
#include <lightVulkanGraphics/ui/GuiContext.h>
#include <lightVulkanGraphics/ui/DrawList.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>

namespace lightGraphics::ui {
namespace {
void validateRange(double minVal, double maxVal) {
	if (!std::isfinite(minVal) || !std::isfinite(maxVal) || minVal > maxVal || !std::isfinite(maxVal - minVal)) {
		throw std::invalid_argument("RangeSlider requires finite ordered bounds with a finite span");
	}
}
}

RangeSlider::RangeSlider(std::string label, double minVal, double maxVal)
	: RangeSlider(std::move(label), minVal, maxVal, minVal, maxVal) {}

RangeSlider::RangeSlider(std::string label, double minVal, double maxVal, double lower, double upper) {
	validateRange(minVal, maxVal);
	m_min = minVal;
	m_max = maxVal;
	setLabel(std::move(label));
	setValues(lower, upper);
}

void RangeSlider::setRange(double minVal, double maxVal) {
	validateRange(minVal, maxVal);
	if (m_min == minVal && m_max == maxVal) {
		return;
	}
	m_min = minVal;
	m_max = maxVal;
	m_dragging = m_changed = false;
	setValues(m_lower, m_upper);
}

double RangeSlider::clampValue(double value, double lower, double upper) const {
	value = std::clamp(value, lower, upper);
	if (m_step > 0 && value != lower && value != upper) {
		const double steps = (value - m_min) / m_step;
		if (std::isfinite(steps)) {
			value = std::clamp(m_min + std::round(steps) * m_step, lower, upper);
		}
	}
	return value;
}

void RangeSlider::setValues(double lower, double upper, bool fireCallback) {
	if (!std::isfinite(lower) || !std::isfinite(upper)) {
		throw std::invalid_argument("RangeSlider values must be finite");
	}
	m_lower = clampValue(lower, m_min, m_max);
	m_upper = clampValue(upper, m_lower, m_max);
	if (fireCallback && m_onChange) {
		m_onChange(m_lower, m_upper);
	}
}

void RangeSlider::setStep(double step) {
	if (!std::isfinite(step) || step < 0) {
		throw std::invalid_argument("RangeSlider step must be finite and nonnegative");
	}
	m_step = step;
	setValues(m_lower, m_upper);
}

Vec2 RangeSlider::preferredSize(const GuiContext& ctx) const {
	return {0, ctx.theme().rowHeight * 2};
}

Rect RangeSlider::trackRect(const GuiContext& ctx) const {
	const auto row = ctx.theme().rowHeight;
	const auto handleWidth = std::max(12.0f, ctx.theme().sliderHandleWidth);
	return {m_bounds.x + handleWidth / 2, m_bounds.y + row + 5,
		std::max(0.0f, m_bounds.w - handleWidth), std::max(1.0f, row - 10)};
}

double RangeSlider::valueAt(float x, const Rect& track) const {
	if (track.w <= 0 || m_min == m_max) {
		return m_min;
	}
	const auto t = std::clamp((double(x) - track.x) / track.w, 0.0, 1.0);
	return t == 1 ? m_max : m_min + t * (m_max - m_min);
}

float RangeSlider::positionOf(double value, const Rect& track) const {
	return std::round(track.x + float(m_max > m_min ? (value - m_min) / (m_max - m_min) : 0) * track.w);
}

bool RangeSlider::moveHandle(double value) {
	const auto previous = m_upperHandle ? m_upper : m_lower;
	const auto next = clampValue(value, m_upperHandle ? m_lower : m_min, m_upperHandle ? m_max : m_upper);
	if (next == previous) {
		return false;
	}
	(m_upperHandle ? m_upper : m_lower) = next;
	if (m_onChange) {
		m_onChange(m_lower, m_upper);
	}
	return true;
}

void RangeSlider::update(GuiContext& ctx) {
	if (!effectivelyEnabled() || m_min == m_max) {
		m_dragging = m_changed = false;
		return;
	}
	const auto& in = ctx.input();
	const auto bar = trackRect(ctx);
	const int left = static_cast<int>(MouseButton::Left);
	if (ctx.activeId() == id()) {
		if (in.mousePressed[left] && in.mousePos.y >= m_bounds.y + ctx.theme().rowHeight && bar.w > 0) {
			const auto at = valueAt(in.mousePos.x, bar);
			// Coincident handles can be expanded to the left or right.
			m_upperHandle = m_lower == m_upper ? at >= m_lower : std::abs(at - m_upper) < std::abs(at - m_lower);
			m_dragging = true;
			m_dragLastMouseX = in.mousePos.x;
			const auto handleX = positionOf(m_upperHandle ? m_upper : m_lower, bar);
			const auto handleWidth = std::max(12.0f, ctx.theme().sliderHandleWidth);
			// Grabbing a rounded-pixel handle must not alter its precise numeric value.
			m_changed = std::abs(in.mousePos.x - handleX) > handleWidth / 2 && moveHandle(at);
			m_dragValue = m_upperHandle ? m_upper : m_lower;
		} else if (in.mouseDown[left] && m_dragging && bar.w > 0) {
			const auto dx = double(in.mousePos.x) - m_dragLastMouseX;
			m_dragLastMouseX = in.mousePos.x;
			const auto sensitivity = (in.modsDown & Mod::Shift) ? .1 : 1.0;
			// Retain sub-step motion rather than discarding it every frame when snapping.
			m_dragValue = std::clamp(m_dragValue + dx / bar.w * (m_max - m_min) * sensitivity,
				m_upperHandle ? m_lower : m_min, m_upperHandle ? m_max : m_upper);
			m_changed = moveHandle(m_dragValue) || m_changed;
		}
		if (in.mouseReleased[left] && m_dragging) {
			m_dragging = false;
			if (m_changed && m_onCommit) {
				m_onCommit(m_lower, m_upper);
			}
		}
	} else {
		m_dragging = m_changed = false;
	}
	if (ctx.focusedId() != id()) {
		return;
	}
	for (const auto& ev : in.keyQueue) {
		if (!ev.pressed) {
			continue;
		}
		if (ev.key == Key::Up || ev.key == Key::Down) {
			m_upperHandle = ev.key == Key::Down;
			continue;
		}
		const auto step = m_step > 0 ? m_step : (m_max - m_min) * ((ev.mods & Mod::Shift) ? .001 : .01);
		double value = m_upperHandle ? m_upper : m_lower;
		if (ev.key == Key::Left || ev.key == Key::Right) {
			value += ev.key == Key::Left ? -step : step;
		} else if (ev.key == Key::Home || ev.key == Key::End) {
			value = ev.key == Key::Home ? (m_upperHandle ? m_lower : m_min) : (m_upperHandle ? m_max : m_upper);
		} else {
			continue;
		}
		if (moveHandle(value) && m_onCommit) {
			m_onCommit(m_lower, m_upper);
		}
	}
}

std::string RangeSlider::formatValues() const {
	char lower[96], upper[96];
	std::snprintf(lower, sizeof(lower), m_format.c_str(), m_lower);
	std::snprintf(upper, sizeof(upper), m_format.c_str(), m_upper);
	return std::string(lower) + " - " + upper + m_unitSuffix;
}

void RangeSlider::draw(DrawList& dl, const GuiContext& ctx) const {
	if (!visible()) {
		return;
	}
	const auto& th = ctx.theme();
	const bool enabled = effectivelyEnabled() && m_min < m_max;
	const auto text = enabled ? th.text : th.textDisabled;
	Rect header{m_bounds.x, m_bounds.y, m_bounds.w, th.rowHeight};
	if (m_showValue && !m_label.empty()) {
		header.w *= th.labelWidthRatio;
	}
	dl.addTextClipped(ctx.font(), th.fontSize, header, text, label(), Align::Start, Align::Center);
	if (m_showValue) {
		Rect values{header.x + (m_label.empty() ? 0 : header.w), header.y,
			m_bounds.w - (m_label.empty() ? 0 : header.w), header.h};
		dl.addTextClipped(ctx.font(), th.fontSize, values, text, formatValues(), Align::End, Align::Center, TextFlags::Tabular);
	}
	const auto bar = trackRect(ctx);
	const auto lowerX = positionOf(m_lower, bar), upperX = positionOf(m_upper, bar);
	dl.addRectFilled(bar, th.frameBg, th.rounding);
	dl.addRectFilled({lowerX, bar.y, std::max(0.0f, upperX - lowerX), bar.h},
		enabled ? th.accent : th.accent.withAlpha(.35f), th.rounding);
	const auto handleWidth = std::max(12.0f, th.sliderHandleWidth);
	for (const bool upper : {false, true}) {
		const auto at = upper ? upperX : lowerX;
		const Rect handle{at - handleWidth / 2, bar.y - 5, handleWidth, bar.h + 10};
		const bool selected = ctx.focusedId() == id() && m_upperHandle == upper;
		const auto fill = selected ? th.accentActive : ctx.hoveredId() == id() ? th.accentHovered : th.accent;
		dl.addRectFilled(handle, enabled ? fill : th.frameBg, th.rounding);
		dl.addRect(handle, selected && enabled ? th.text : th.border, 1, th.rounding);
		dl.addLine({at, handle.y + 5}, {at, handle.y + handle.h - 5}, text, 1);
	}
}

} // namespace lightGraphics::ui
