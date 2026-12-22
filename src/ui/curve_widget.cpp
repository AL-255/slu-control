#include "ui/curve_widget.h"
#include "ui/theme.h"

#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace slu::ui {

using Microsoft::WRL::ComPtr;

namespace {

std::wstring Utf8ToWide(const char* s) {
    if (!s || !*s) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (n <= 1) return L"";
    std::wstring out(static_cast<size_t>(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, -1, out.data(), n - 1);
    return out;
}

} // namespace

CurveEditor::CurveEditor(Mode mode)
    : mode_(mode),
      y_min_(mode == Mode::Fan ? 1.0f : 40.0f),
      y_max_(mode == Mode::Fan ? 4.0f : 100.0f)
{
    if (mode_ == Mode::Fan) {
        points_ = {{40, 1}, {55, 2}, {70, 3}, {82, 4}};
    } else {
        points_ = {{50, 100}, {72, 100}, {82, 85}, {90, 65}};
    }
}

void CurveEditor::SetPoints(const std::vector<CurvePoint>& pts) {
    if (pts.size() >= 2) {
        points_ = pts;
    }
}

D2D1_RECT_F CurveEditor::PlotRect() const {
    float left   = bounds_.left + 60.0f;
    float right  = bounds_.right - 16.0f;
    float top    = bounds_.top + 14.0f;
    float bottom = bounds_.bottom - 28.0f;
    if (right < left + 40.0f) right = left + 40.0f;
    if (bottom < top + 40.0f) bottom = top + 40.0f;
    return D2D1::RectF(left, top, right, bottom);
}

D2D1_POINT_2F CurveEditor::DataToPx(float temp_c, float y_val) const {
    D2D1_RECT_F r = PlotRect();
    float nx = (temp_c - kXMin) / (kXMax - kXMin);
    float ny = (y_val - y_min_) / (y_max_ - y_min_);
    return D2D1::Point2F(r.left + nx * (r.right - r.left),
                         r.top + (1.0f - ny) * (r.bottom - r.top));
}

void CurveEditor::PxToData(float px, float py, float& temp_c, float& y_val) const {
    D2D1_RECT_F r = PlotRect();
    float nx = std::clamp((px - r.left) / (r.right - r.left), 0.0f, 1.0f);
    float ny = std::clamp(1.0f - (py - r.top) / (r.bottom - r.top), 0.0f, 1.0f);
    temp_c = kXMin + nx * (kXMax - kXMin);
    y_val  = y_min_ + ny * (y_max_ - y_min_);
}

std::optional<size_t> CurveEditor::FindNearestPoint(float px, float py, float radius) const {
    std::optional<size_t> best;
    float best_d = radius;
    for (size_t i = 0; i < points_.size(); ++i) {
        D2D1_POINT_2F pt = DataToPx(static_cast<float>(points_[i].temp_c), static_cast<float>(points_[i].value));
        float d = std::hypot(px - pt.x, py - pt.y);
        if (d <= best_d) {
            best_d = d;
            best = i;
        }
    }
    return best;
}

bool CurveEditor::OnMouseMove(float x, float y, bool& curve_modified) {
    curve_modified = false;
    if (!enabled_) {
        if (hover_idx_) { hover_idx_.reset(); return true; }
        return false;
    }
    if (drag_idx_) {
        size_t i = *drag_idx_;
        float t_raw = 0, y_raw = 0;
        PxToData(x, y, t_raw, y_raw);
        float lo_t = (i == 0) ? kXMin : static_cast<float>(points_[i - 1].temp_c + 2);
        float hi_t = (i + 1 == points_.size()) ? kXMax : static_cast<float>(points_[i + 1].temp_c - 2);
        int new_t = static_cast<int>(std::lround(std::clamp(t_raw, lo_t, hi_t)));
        int new_y = (mode_ == Mode::Fan)
            ? static_cast<int>(std::lround(std::clamp(y_raw, 1.0f, 4.0f)))
            : static_cast<int>(std::lround(std::clamp(y_raw, 40.0f, 100.0f) / 5.0f) * 5);

        if (points_[i].temp_c != new_t || points_[i].value != new_y) {
            points_[i].temp_c = new_t;
            points_[i].value  = new_y;
            curve_modified = true;
            return true;
        }
        return false;
    }

    auto h = FindNearestPoint(x, y, 14.0f);
    if (h != hover_idx_) {
        hover_idx_ = h;
        return true;
    }
    return false;
}

bool CurveEditor::OnLButtonDown(float x, float y) {
    if (!enabled_) return false;
    drag_idx_ = FindNearestPoint(x, y, 16.0f);
    return drag_idx_.has_value();
}

bool CurveEditor::OnLButtonUp(float, float, bool& curve_committed) {
    curve_committed = false;
    if (drag_idx_) {
        drag_idx_.reset();
        curve_committed = true;
        return true;
    }
    return false;
}

bool CurveEditor::OnLButtonDblClk(float x, float y, bool& curve_modified) {
    curve_modified = false;
    if (!enabled_ || points_.size() >= 7) return false;
    D2D1_RECT_F r = PlotRect();
    if (x < r.left || x > r.right || y < r.top || y > r.bottom) return false;
    if (FindNearestPoint(x, y, 14.0f).has_value()) return false;

    float t_raw = 0, y_raw = 0;
    PxToData(x, y, t_raw, y_raw);
    int new_t = static_cast<int>(std::lround(std::clamp(t_raw, kXMin, kXMax)));
    for (const auto& p : points_) {
        if (std::abs(p.temp_c - new_t) < 2) return false;
    }
    int new_y = (mode_ == Mode::Fan)
        ? static_cast<int>(std::lround(std::clamp(y_raw, 1.0f, 4.0f)))
        : static_cast<int>(std::lround(std::clamp(y_raw, 40.0f, 100.0f) / 5.0f) * 5);

    points_.push_back({new_t, new_y});
    std::sort(points_.begin(), points_.end(), [](const CurvePoint& a, const CurvePoint& b) {
        return a.temp_c < b.temp_c;
    });
    curve_modified = true;
    return true;
}

bool CurveEditor::OnRButtonDown(float x, float y, bool& curve_modified) {
    curve_modified = false;
    if (!enabled_ || points_.size() <= 2) return false;
    auto idx = FindNearestPoint(x, y, 16.0f);
    if (!idx) return false;
    points_.erase(points_.begin() + static_cast<ptrdiff_t>(*idx));
    hover_idx_.reset();
    curve_modified = true;
    return true;
}

void CurveEditor::Render(ID2D1RenderTarget* rt, IDWriteTextFormat* font_small, IDWriteTextFormat* font_bold) const {
    D2D1_RECT_F r = PlotRect();

    ComPtr<ID2D1SolidColorBrush> br_bg, br_border, br_grid, br_text, br_accent, br_fill, br_white, br_needle, br_tipbg;
    D2D1_COLOR_F accent_col = enabled_
        ? (mode_ == Mode::Fan ? colors::kAccent : colors::kGreen)
        : colors::kTextMuted;
    D2D1_COLOR_F fill_col = accent_col;
    fill_col.a = 0.22f;

    rt->CreateSolidColorBrush(HexColor(0x131722), &br_bg);
    rt->CreateSolidColorBrush(colors::kBorder, &br_border);
    rt->CreateSolidColorBrush(HexColor(0xFFFFFF, 0.08f), &br_grid);
    rt->CreateSolidColorBrush(colors::kTextSecondary, &br_text);
    rt->CreateSolidColorBrush(accent_col, &br_accent);
    rt->CreateSolidColorBrush(fill_col, &br_fill);
    rt->CreateSolidColorBrush(colors::kTextPrimary, &br_white);
    rt->CreateSolidColorBrush(colors::kOrange, &br_needle);
    rt->CreateSolidColorBrush(HexColor(0x0B0D12, 0.92f), &br_tipbg);

    // Plot background
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, 8.0f, 8.0f);
    rt->FillRoundedRectangle(rr, br_bg.Get());
    rt->DrawRoundedRectangle(rr, br_border.Get(), 1.0f);

    // Vertical grid lines (30..90 C)
    for (int t = 30; t <= 90; t += 10) {
        D2D1_POINT_2F p = DataToPx(static_cast<float>(t), y_min_);
        rt->DrawLine(D2D1::Point2F(p.x, r.top), D2D1::Point2F(p.x, r.bottom), br_grid.Get(), 1.0f);
        wchar_t lbl[16];
        swprintf_s(lbl, L"%d°C", t);
        D2D1_RECT_F tr = D2D1::RectF(p.x - 18.0f, r.bottom + 5.0f, p.x + 22.0f, r.bottom + 24.0f);
        rt->DrawText(lbl, static_cast<UINT32>(wcslen(lbl)), font_small, tr, br_text.Get());
    }

    // Horizontal grid lines
    if (mode_ == Mode::Fan) {
        const wchar_t* labels[] = {L"Quiet", L"Normal", L"High", L"Max"};
        for (int tier = 1; tier <= 4; ++tier) {
            D2D1_POINT_2F p = DataToPx(kXMin, static_cast<float>(tier));
            rt->DrawLine(D2D1::Point2F(r.left, p.y), D2D1::Point2F(r.right, p.y), br_grid.Get(), 1.0f);
            D2D1_RECT_F tr = D2D1::RectF(bounds_.left + 4.0f, p.y - 8.0f, r.left - 8.0f, p.y + 10.0f);
            rt->DrawText(labels[tier - 1], static_cast<UINT32>(wcslen(labels[tier - 1])), font_small, tr, br_text.Get());
        }
    } else {
        for (int pct = 40; pct <= 100; pct += 20) {
            D2D1_POINT_2F p = DataToPx(kXMin, static_cast<float>(pct));
            rt->DrawLine(D2D1::Point2F(r.left, p.y), D2D1::Point2F(r.right, p.y), br_grid.Get(), 1.0f);
            wchar_t lbl[16];
            swprintf_s(lbl, L"%d%%", pct);
            D2D1_RECT_F tr = D2D1::RectF(bounds_.left + 10.0f, p.y - 8.0f, r.left - 8.0f, p.y + 10.0f);
            rt->DrawText(lbl, static_cast<UINT32>(wcslen(lbl)), font_small, tr, br_text.Get());
        }
    }

    if (points_.size() < 2) return;

    // Build curve polyline
    std::vector<D2D1_POINT_2F> poly;
    poly.push_back(DataToPx(kXMin, static_cast<float>(points_.front().value)));
    for (const auto& pt : points_) {
        poly.push_back(DataToPx(static_cast<float>(pt.temp_c), static_cast<float>(pt.value)));
    }
    poly.push_back(DataToPx(kXMax, static_cast<float>(points_.back().value)));

    // Clip to plot area for fill + line + needle
    rt->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    ComPtr<ID2D1Factory> factory;
    rt->GetFactory(&factory);
    ComPtr<ID2D1PathGeometry> path;
    if (SUCCEEDED(factory->CreatePathGeometry(&path))) {
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(path->Open(&sink))) {
            sink->BeginFigure(D2D1::Point2F(poly.front().x, r.bottom), D2D1_FIGURE_BEGIN_FILLED);
            for (const auto& pt : poly) sink->AddLine(pt);
            sink->AddLine(D2D1::Point2F(poly.back().x, r.bottom));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
            rt->FillGeometry(path.Get(), br_fill.Get());
        }
    }

    for (size_t i = 0; i + 1 < poly.size(); ++i) {
        rt->DrawLine(poly[i], poly[i + 1], br_accent.Get(), 2.4f);
    }

    // Live temperature needle
    if (live_temp_c_ && *live_temp_c_ > 0.0) {
        float ct = std::clamp(static_cast<float>(*live_temp_c_), kXMin, kXMax);
        float cy = static_cast<float>(InterpolateCurve(points_, ct));
        if (mode_ == Mode::Fan) cy = std::round(cy);
        D2D1_POINT_2F lp = DataToPx(ct, cy);

        rt->DrawLine(D2D1::Point2F(lp.x, r.top), D2D1::Point2F(lp.x, r.bottom), br_needle.Get(), 1.5f);
        rt->FillEllipse(D2D1::Ellipse(lp, 5.5f, 5.5f), br_needle.Get());
        rt->FillEllipse(D2D1::Ellipse(lp, 2.3f, 2.3f), br_white.Get());
    }

    rt->PopAxisAlignedClip();

    // Control point handles + active tooltip
    for (size_t i = 0; i < points_.size(); ++i) {
        D2D1_POINT_2F p = DataToPx(static_cast<float>(points_[i].temp_c), static_cast<float>(points_[i].value));
        bool active = (hover_idx_ && *hover_idx_ == i) || (drag_idx_ && *drag_idx_ == i);
        float rad = active ? 7.0f : 5.2f;

        if (active) {
            rt->FillEllipse(D2D1::Ellipse(p, rad + 4.0f, rad + 4.0f), br_fill.Get());
        }
        rt->FillEllipse(D2D1::Ellipse(p, rad, rad), br_accent.Get());
        rt->FillEllipse(D2D1::Ellipse(p, rad - 2.2f, rad - 2.2f), br_white.Get());

        if (active) {
            wchar_t tip[64];
            if (mode_ == Mode::Fan) {
                std::wstring tn = Utf8ToWide(FanTierName(points_[i].value));
                swprintf_s(tip, L"%d°C → %ls", points_[i].temp_c, tn.c_str());
            } else {
                swprintf_s(tip, L"%d°C → %d%%", points_[i].temp_c, points_[i].value);
            }
            float tw = 88.0f;
            float bx = std::clamp(p.x - tw * 0.5f, r.left + 4.0f, r.right - tw - 4.0f);
            float by = std::max(bounds_.top + 2.0f, p.y - 28.0f);
            D2D1_RECT_F tr = D2D1::RectF(bx, by, bx + tw, by + 20.0f);
            rt->FillRoundedRectangle(D2D1::RoundedRect(tr, 4.0f, 4.0f), br_tipbg.Get());
            rt->DrawRoundedRectangle(D2D1::RoundedRect(tr, 4.0f, 4.0f), br_border.Get(), 1.0f);
            D2D1_RECT_F text_r = D2D1::RectF(bx + 6.0f, by + 2.0f, bx + tw - 4.0f, by + 18.0f);
            rt->DrawText(tip, static_cast<UINT32>(wcslen(tip)), font_bold, text_r, br_white.Get());
        }
    }
}

Sparkline::Sparkline(std::wstring title, std::wstring unit, D2D1_COLOR_F color,
                     float y_min, float y_max, size_t max_samples)
    : title_(std::move(title)), unit_(std::move(unit)), color_(color),
      y_min_(y_min), y_max_(y_max), max_samples_(max_samples)
{}

void Sparkline::Push(double value) {
    samples_.push_back(value);
    while (samples_.size() > max_samples_) {
        samples_.pop_front();
    }
}

void Sparkline::Render(ID2D1RenderTarget* rt, const D2D1_RECT_F& rect,
                       IDWriteTextFormat* font_small, IDWriteTextFormat* font_bold) const
{
    ComPtr<ID2D1SolidColorBrush> br_bg, br_border, br_line, br_fill, br_text, br_sub;
    D2D1_COLOR_F fill_col = color_;
    fill_col.a = 0.22f;

    rt->CreateSolidColorBrush(colors::kBgCard, &br_bg);
    rt->CreateSolidColorBrush(colors::kBorder, &br_border);
    rt->CreateSolidColorBrush(color_, &br_line);
    rt->CreateSolidColorBrush(fill_col, &br_fill);
    rt->CreateSolidColorBrush(colors::kTextPrimary, &br_text);
    rt->CreateSolidColorBrush(colors::kTextSecondary, &br_sub);

    rt->FillRoundedRectangle(D2D1::RoundedRect(rect, 10.0f, 10.0f), br_bg.Get());
    rt->DrawRoundedRectangle(D2D1::RoundedRect(rect, 10.0f, 10.0f), br_border.Get(), 1.0f);

    // Header text
    D2D1_RECT_F title_r = D2D1::RectF(rect.left + 12.0f, rect.top + 8.0f, rect.right - 12.0f, rect.top + 26.0f);
    rt->DrawText(title_.c_str(), static_cast<UINT32>(title_.size()), font_small, title_r, br_sub.Get());

    if (!samples_.empty()) {
        double peak = *std::max_element(samples_.begin(), samples_.end());
        wchar_t val_txt[64];
        swprintf_s(val_txt, L"Now: %.1f %ls  (Peak: %.1f)", samples_.back(), unit_.c_str(), peak);
        D2D1_RECT_F val_r = D2D1::RectF(rect.left + 12.0f, rect.top + 24.0f, rect.right - 12.0f, rect.top + 42.0f);
        rt->DrawText(val_txt, static_cast<UINT32>(wcslen(val_txt)), font_bold, val_r, br_text.Get());
    }

    if (samples_.size() < 2) return;

    float px0 = rect.left + 10.0f;
    float px1 = rect.right - 10.0f;
    float py0 = rect.top + 44.0f;
    float py1 = rect.bottom - 10.0f;
    if (py1 <= py0 + 8.0f || px1 <= px0 + 8.0f) return;

    double lo = y_min_;
    double hi = y_max_;
    for (double v : samples_) {
        lo = std::min(lo, v);
        hi = std::max(hi, v);
    }
    if (target_line_) {
        lo = std::min(lo, *target_line_ - 2.0);
        hi = std::max(hi, *target_line_ + 2.0);
    }
    if (hi - lo < 1.0) hi = lo + 1.0;

    // Optional horizontal target reference line (e.g. Palm-Rest target temperature)
    if (target_line_) {
        float ny = static_cast<float>((*target_line_ - lo) / (hi - lo));
        float ty = py0 + (1.0f - std::clamp(ny, 0.0f, 1.0f)) * (py1 - py0);
        ComPtr<ID2D1SolidColorBrush> br_tgt;
        rt->CreateSolidColorBrush(HexColor(0xF59E0B, 0.80f), &br_tgt);
        rt->DrawLine(D2D1::Point2F(px0, ty), D2D1::Point2F(px1, ty), br_tgt.Get(), 1.2f);
    }

    std::vector<D2D1_POINT_2F> pts;
    pts.reserve(samples_.size());
    float rw = px1 - px0;
    float rh = py1 - py0;
    size_t n = samples_.size();
    float offset = static_cast<float>(max_samples_ - n) / static_cast<float>(std::max<size_t>(1, max_samples_ - 1)) * rw;
    for (size_t i = 0; i < n; ++i) {
        float x = px0 + offset + (static_cast<float>(i) / static_cast<float>(std::max<size_t>(1, max_samples_ - 1))) * rw;
        float ny = static_cast<float>((samples_[i] - lo) / (hi - lo));
        float y = py0 + (1.0f - std::clamp(ny, 0.0f, 1.0f)) * rh;
        pts.push_back(D2D1::Point2F(x, y));
    }

    ComPtr<ID2D1Factory> factory;
    rt->GetFactory(&factory);
    ComPtr<ID2D1PathGeometry> path;
    if (SUCCEEDED(factory->CreatePathGeometry(&path))) {
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(path->Open(&sink))) {
            sink->BeginFigure(D2D1::Point2F(pts.front().x, py1), D2D1_FIGURE_BEGIN_FILLED);
            for (const auto& p : pts) sink->AddLine(p);
            sink->AddLine(D2D1::Point2F(pts.back().x, py1));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
            rt->FillGeometry(path.Get(), br_fill.Get());
        }
    }

    for (size_t i = 0; i + 1 < pts.size(); ++i) {
        rt->DrawLine(pts[i], pts[i + 1], br_line.Get(), 2.0f);
    }
}

} // namespace slu::ui
