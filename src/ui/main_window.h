#pragma once

#include "core/config.h"
#include "core/telemetry.h"
#include "ui/curve_widget.h"

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace slu::ui {

enum class PageId {
    Overview = 0,
    EcCurves,
    CpuGpu,
    BatteryPd,
    Peripherals,
    System
};

struct HitButton {
    D2D1_RECT_F rect{};
    std::string id;
    std::function<void()> on_click;
};

struct HitSlider {
    D2D1_RECT_F rect{};
    std::string id;
    double min_val = 0.0;
    double max_val = 100.0;
    double step    = 1.0;
    std::function<void(double)> on_change;
};

class MainWindow {
public:
    explicit MainWindow(HardwareController& controller);
    ~MainWindow();

    bool Create(HINSTANCE hInstance, int nCmdShow);
    int RunMessageLoop();

    static bool RelaunchElevated();

private:
    static LRESULT CALLBACK WndProcStatic(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    bool CreateDeviceIndependentResources();
    bool CreateDeviceResources();
    void DiscardDeviceResources();

    void AddTrayIcon();
    void RemoveTrayIcon();
    void ShowTrayMenu();

    void OnTelemetryUpdated();
    void PushAllMetricSamples();
    void ToggleOverviewPlot(const std::string& metric_id);
    void ShowToast(const std::wstring& msg, bool is_error = false);
    void MarkDirty(bool dirty = true);
    void ApplyDraftConfig();
    void TriggerPreset(const std::string& key);
    void TriggerResetDefaults();
    void ExportDiagnosticsDialog();
    void RunSshProbe(const std::string& label, uint8_t tc, uint8_t tid, uint8_t iid, uint8_t cid,
                     const std::vector<uint8_t>& payload, bool has_resp);

    // Coordinate conversion (physical px <-> DIP)
    float PxToDip(int px) const { return static_cast<float>(px) * 96.0f / static_cast<float>(dpi_); }
    D2D1_SIZE_F ClientDipSize() const;

    // Rendering
    void Render();
    void RenderSidebar(float w, float h);
    void RenderHeader(float x0, float w);
    void RenderContent(float x0, float y0, float w, float h);
    void RenderToast(float x0, float w, float h);

    // Individual pages (return total content height for scrolling)
    float RenderOverviewPage(float x, float y, float w);
    float RenderEcCurvesPage(float x, float y, float w);
    float RenderCpuGpuPage(float x, float y, float w);
    float RenderBatteryPdPage(float x, float y, float w);
    float RenderPeripheralsPage(float x, float y, float w);
    float RenderSystemPage(float x, float y, float w);

    // Drawing primitives (automatically register hit targets when interactive)
    void DrawCard(const D2D1_RECT_F& r, bool hover = false);
    void DrawPill(const D2D1_RECT_F& r, const std::wstring& text, D2D1_COLOR_F bg, D2D1_COLOR_F fg);
    void DrawButton(const D2D1_RECT_F& r, const std::string& id, const std::wstring& text,
                    bool primary, bool enabled, std::function<void()> on_click);
    void DrawToggle(float x, float y, const std::string& id, bool value, std::function<void()> on_toggle);
    void DrawSlider(const D2D1_RECT_F& r, const std::string& id, double value, double min_v, double max_v,
                    double step, const std::wstring& value_label, std::function<void(double)> on_change);
    void DrawSegmented(float x, float y, float w, float h, const std::string& id_prefix,
                       const std::vector<std::wstring>& labels, int selected_idx,
                       std::function<void(int)> on_select);
    void DrawSectionHeader(float x, float& y, float w, const std::wstring& title, const std::wstring& subtitle = L"");

    // Input handlers
    void OnMouseMove(float x, float y);
    void OnLButtonDown(float x, float y);
    void OnLButtonUp(float x, float y);
    void OnLButtonDblClk(float x, float y);
    void OnRButtonDown(float x, float y);
    void OnMouseWheel(int delta);

    HardwareController& controller_;
    HWND hwnd_ = nullptr;
    HINSTANCE hinst_ = nullptr;
    HICON icon_large_ = nullptr;
    HICON icon_small_ = nullptr;
    UINT dpi_ = 96;
    bool tray_added_ = false;
    NOTIFYICONDATAW nid_{};

    Microsoft::WRL::ComPtr<ID2D1Factory>          d2d_factory_;
    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> rt_;
    Microsoft::WRL::ComPtr<IDWriteFactory>        dwrite_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat>     font_title_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat>     font_heading_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat>     font_body_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat>     font_body_bold_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat>     font_small_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat>     font_kpi_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat>     font_mono_;

    PageId active_page_ = PageId::Overview;
    float  scroll_y_    = 0.0f;
    float  max_scroll_  = 0.0f;

    AppConfig        draft_cfg_;
    HardwareSnapshot snap_;
    bool             dirty_ = false;

    std::unordered_map<std::string, Sparkline> metric_plots_;
    bool        plot_picker_open_ = false;
    CurveEditor fan_curve_;
    CurveEditor clock_curve_;

    // Interactive state
    std::vector<HitButton> hit_buttons_;
    std::vector<HitSlider> hit_sliders_;
    std::string hover_id_;
    std::string active_slider_id_;
    float       mouse_x_ = -1.0f;
    float       mouse_y_ = -1.0f;

    // Toast notification
    std::wstring toast_text_;
    bool         toast_error_ = false;
    uint64_t     toast_until_ms_ = 0;

    // Raw SSH Explorer log
    std::vector<std::wstring> ssh_log_;
};

} // namespace slu::ui
