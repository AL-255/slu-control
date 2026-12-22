#pragma once

#include "core/config.h"

#include <d2d1.h>
#include <dwrite.h>

#include <deque>
#include <optional>
#include <string>
#include <vector>

namespace slu::ui {

// Direct2D + DirectWrite interactive 2D curve editor (Temperature 30..95 C -> Fan Tier 1..4 or Clock % 40..100)
class CurveEditor {
public:
    enum class Mode { Fan, Clock };

    explicit CurveEditor(Mode mode);

    void SetPoints(const std::vector<CurvePoint>& pts);
    const std::vector<CurvePoint>& Points() const { return points_; }

    void SetLiveTemp(std::optional<double> temp_c) { live_temp_c_ = temp_c; }
    void SetEnabled(bool enabled) { enabled_ = enabled; }
    bool IsDragging() const { return drag_idx_.has_value(); }

    void SetBounds(const D2D1_RECT_F& rect) { bounds_ = rect; }
    D2D1_RECT_F Bounds() const { return bounds_; }

    void Render(ID2D1RenderTarget* rt, IDWriteTextFormat* font_small, IDWriteTextFormat* font_bold) const;

    // Mouse interaction in DIP coordinates. Returns true if curve points were modified or hover changed.
    bool OnMouseMove(float x, float y, bool& curve_modified);
    bool OnLButtonDown(float x, float y);
    bool OnLButtonUp(float x, float y, bool& curve_committed);
    bool OnLButtonDblClk(float x, float y, bool& curve_modified);
    bool OnRButtonDown(float x, float y, bool& curve_modified);

private:
    static constexpr float kXMin = 30.0f;
    static constexpr float kXMax = 95.0f;

    D2D1_RECT_F PlotRect() const;
    D2D1_POINT_2F DataToPx(float temp_c, float y_val) const;
    void PxToData(float px, float py, float& temp_c, float& y_val) const;
    std::optional<size_t> FindNearestPoint(float px, float py, float radius = 14.0f) const;

    Mode mode_;
    float y_min_ = 1.0f;
    float y_max_ = 4.0f;
    bool enabled_ = true;
    D2D1_RECT_F bounds_{0, 0, 460, 200};
    std::vector<CurvePoint> points_;
    std::optional<double> live_temp_c_;
    std::optional<size_t> drag_idx_;
    std::optional<size_t> hover_idx_;
};

// Rolling 60-sample smooth Direct2D sparkline chart
class Sparkline {
public:
    Sparkline(std::wstring title, std::wstring unit, D2D1_COLOR_F color, float y_min, float y_max, size_t max_samples = 60);

    void Push(double value);
    void SetTargetLine(std::optional<double> target_val) { target_line_ = target_val; }
    void Render(ID2D1RenderTarget* rt, const D2D1_RECT_F& rect,
                IDWriteTextFormat* font_small, IDWriteTextFormat* font_bold) const;

private:
    std::wstring title_;
    std::wstring unit_;
    D2D1_COLOR_F color_;
    float y_min_;
    float y_max_;
    size_t max_samples_;
    std::deque<double> samples_;
    std::optional<double> target_line_;
};

} // namespace slu::ui
