#include "ui/main_window.h"
#include "ui/theme.h"
#include "resource.h"

#include <commdlg.h>
#include <dwmapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace slu::ui {

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kMsgTelemetryReady = WM_APP + 1;
constexpr UINT kMsgTrayIcon       = WM_APP + 2;
constexpr UINT_PTR kTimerToast    = 1;

constexpr UINT kTrayCmdOpen        = 2001;
constexpr UINT kTrayCmdSilent      = 2002;
constexpr UINT kTrayCmdBalanced    = 2003;
constexpr UINT kTrayCmdPerformance = 2004;
constexpr UINT kTrayCmdMaxCool     = 2005;
constexpr UINT kTrayCmdFullFan     = 2006;
constexpr UINT kTrayCmdExit        = 2007;

constexpr float kSidebarW = 216.0f;
constexpr float kHeaderH  = 64.0f;

std::wstring ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

bool PtInRectF(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

std::wstring FmtFloat(double v, int decimals, const wchar_t* suffix = L"") {
    wchar_t buf[64];
    swprintf_s(buf, L"%.*f%ls", decimals, v, suffix);
    return buf;
}

struct MetricDescriptor {
    std::string  id;
    std::wstring label;
    std::wstring category;
    std::wstring unit;
    D2D1_COLOR_F color;
    float        y_min;
    float        y_max;
    double       value;
    bool         valid;
};

std::vector<MetricDescriptor> CollectMonitoredMetrics(const HardwareSnapshot& s) {
    std::vector<MetricDescriptor> m;
    auto add = [&](const std::string& id, const std::wstring& label, const std::wstring& cat,
                   const std::wstring& unit, D2D1_COLOR_F col, float ymin, float ymax,
                   double val, bool valid) {
        m.push_back({id, label, cat, unit, col, ymin, ymax, val, valid});
    };

    // Thermals & Fan
    add("soc_max_c",     L"SoC Peak Temp",       L"Thermals & Fan", L"°C",  colors::kOrange,    25.0f, 90.0f,   s.soc_max_c, s.soc_max_c > 0.0);
    add("palm_c",        L"Palm-Rest Temp",      L"Thermals & Fan", L"°C",  HexColor(0x38BDF8), 20.0f, 45.0f,   s.palm_status.current_c, s.palm_status.sensor_valid);
    add("chassis_max_c", L"SAM Chassis Peak",    L"Thermals & Fan", L"°C",  HexColor(0xFB7185), 20.0f, 60.0f,   s.chassis_max_c, s.chassis_max_c > 0.0);
    add("fan_rpm",       L"SAM Fan 1 RPM",       L"Thermals & Fan", L"RPM", colors::kAccent,     0.0f, 6500.0f, static_cast<double>(s.fan_rpm), s.fan_rpm_valid);
    add("fan2_rpm",      L"SAM Fan 2 RPM",       L"Thermals & Fan", L"RPM", HexColor(0x60A5FA),  0.0f, 6500.0f, static_cast<double>(s.fan2_rpm), s.fan2_rpm_valid);
    for (const auto& t : s.sam_sensors) {
        std::string uid = "sam_ch:" + std::to_string(t.channel);
        std::wstring lbl = L"SAM #" + std::to_wstring(t.channel) + L" " + ToWide(t.name);
        add(uid, lbl, L"Thermals & Fan", L"°C", HexColor(0x22D3EE), 20.0f, 65.0f, t.temp_c, true);
    }
    for (size_t i = 0; i < s.soc_zones.size(); ++i) {
        const auto& z = s.soc_zones[i];
        std::string uid = "acpi:" + std::to_string(i) + ":" + z.label;
        add(uid, ToWide(z.label), L"Thermals & Fan", L"°C", HexColor(0xF97316), 25.0f, 95.0f, z.temp_c, true);
    }

    // CPU & GPU
    add("gpu_temp_c",    L"Blackwell GPU Temp",  L"CPU & GPU", L"°C",  HexColor(0x34D399), 25.0f, 90.0f,   s.gpu.temp_c, s.gpu.available);
    add("gpu_power_w",   L"Blackwell GPU Power", L"CPU & GPU", L"W",   colors::kGreen,      0.0f, 45.0f,   s.gpu.power_w, s.gpu.available);
    add("gpu_gfx_mhz",   L"GPU Graphics Clock",  L"CPU & GPU", L"MHz", HexColor(0xA78BFA), 300.0f, 3003.0f, static_cast<double>(s.gpu.gfx_mhz), s.gpu.available);
    add("gpu_util_pct",  L"GPU Utilization",     L"CPU & GPU", L"%",   HexColor(0x818CF8),  0.0f, 100.0f,  static_cast<double>(s.gpu.util_pct), s.gpu.available);
    add("cpu_util_pct",  L"CPU Utilization",     L"CPU & GPU", L"%",   HexColor(0x60A5FA),  0.0f, 100.0f,  s.cpu.util_pct, true);
    add("cpu_pcore_mhz", L"P-Core Avg Clock",    L"CPU & GPU", L"MHz", HexColor(0xF472B6), 1300.0f, 4050.0f, static_cast<double>(s.cpu.pcores.cur_avg_mhz), s.cpu.pcores.count > 0);
    add("cpu_ecore_mhz", L"E-Core Avg Clock",    L"CPU & GPU", L"MHz", HexColor(0xC084FC),  300.0f, 2850.0f, static_cast<double>(s.cpu.ecores.cur_avg_mhz), s.cpu.ecores.count > 0);

    // Battery, PD & Power Rails
    add("bat_pct",       L"Battery Level",       L"Battery & PD", L"%",  colors::kGreen,      0.0f, 100.0f, static_cast<double>(s.battery.capacity_pct), s.battery.present);
    add("bat_power_w",   L"Battery Power",       L"Battery & PD", L"W",  colors::kAmber,      0.0f, 80.0f,  s.battery.power_w, s.battery.present);
    add("bat_voltage_v", L"Battery Voltage",     L"Battery & PD", L"V",  HexColor(0xFBBF24), 10.0f, 14.0f,  s.battery.voltage_v, s.battery.present && s.battery.voltage_v > 0.0);
    add("bat_temp_max_c",L"Battery Temp Max",    L"Battery & PD", L"°C", HexColor(0xFB923C), 20.0f, 50.0f,  s.pd.bat_temp_max_c, s.pd.bat_temp_max_c > 0.0);
    add("pd_charge_w",   L"PD Charge Power",     L"Battery & PD", L"W",  HexColor(0x2DD4BF),  0.0f, 120.0f, s.pd.charge_power_w, s.pd.sam_available);
    add("pd_charge_v",   L"PD Charge Voltage",   L"Battery & PD", L"V",  HexColor(0x38BDF8),  0.0f, 28.0f,  s.pd.charge_voltage_v, s.pd.sam_available);
    add("pd_charge_a",   L"PD Charge Current",   L"Battery & PD", L"A",  HexColor(0x818CF8),  0.0f, 6.0f,   s.pd.charge_current_a, s.pd.sam_available);
    for (size_t i = 0; i < s.pd.emi_channels.size(); ++i) {
        const auto& ch = s.pd.emi_channels[i];
        std::string uid = "emi:" + std::to_string(i) + ":" + ch.channel_name;
        add(uid, L"EMI " + ToWide(ch.channel_name), L"Battery & PD", L"W", HexColor(0x10B981), 0.0f, 65.0f, ch.power_w, ch.valid);
    }

    return m;
}

} // namespace

MainWindow::MainWindow(HardwareController& controller)
    : controller_(controller),
      fan_curve_(CurveEditor::Mode::Fan),
      clock_curve_(CurveEditor::Mode::Clock)
{
    draft_cfg_ = controller_.GetConfig();
    fan_curve_.SetPoints(draft_cfg_.curve.fan_points);
    clock_curve_.SetPoints(draft_cfg_.curve.clock_points);
}

MainWindow::~MainWindow() {
    RemoveTrayIcon();
    DiscardDeviceResources();
    if (icon_large_) {
        DestroyIcon(icon_large_);
        icon_large_ = nullptr;
    }
    if (icon_small_) {
        DestroyIcon(icon_small_);
        icon_small_ = nullptr;
    }
}

bool MainWindow::RelaunchElevated() {
    wchar_t exe_path[MAX_PATH] = {};
    if (!GetModuleFileNameW(nullptr, exe_path, MAX_PATH)) return false;
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.lpVerb = L"runas";
    sei.lpFile = exe_path;
    sei.nShow  = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != FALSE;
}

bool MainWindow::Create(HINSTANCE hInstance, int nCmdShow) {
    hinst_ = hInstance;
    if (!CreateDeviceIndependentResources()) return false;

    icon_large_ = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
    icon_small_ = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));

    const wchar_t* kClassName = L"SLUControlMainWindow";
    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc   = MainWindow::WndProcStatic;
    wc.hInstance     = hInstance;
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon         = icon_large_ ? icon_large_ : LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm       = icon_small_ ? icon_small_ : wc.hIcon;
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    int init_w = 1180;
    int init_h = 780;
    hwnd_ = CreateWindowExW(
        0, kClassName, L"Surface Laptop Ultra — Hardware Control Console",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, init_w, init_h,
        nullptr, nullptr, hInstance, this);
    if (!hwnd_) return false;

    dpi_ = GetDpiForWindow(hwnd_);
    // Scale initial window size for high-DPI display (e.g. 3270x2180 OLED)
    int scaled_w = MulDiv(init_w, static_cast<int>(dpi_), 96);
    int scaled_h = MulDiv(init_h, static_cast<int>(dpi_), 96);
    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    scaled_w = std::min(scaled_w, static_cast<int>(wa.right - wa.left - 80));
    scaled_h = std::min(scaled_h, static_cast<int>(wa.bottom - wa.top - 80));
    int pos_x = wa.left + ((wa.right - wa.left) - scaled_w) / 2;
    int pos_y = wa.top  + ((wa.bottom - wa.top) - scaled_h) / 2;
    SetWindowPos(hwnd_, nullptr, pos_x, pos_y, scaled_w, scaled_h, SWP_NOZORDER);

    // Enable Windows 11 Immersive Dark Mode titlebar
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd_, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));

    AddTrayIcon();
    SetTimer(hwnd_, kTimerToast, 400, nullptr);

    // Initial snapshot + start background telemetry & curve worker
    snap_ = controller_.GetLatestSnapshot();
    PushAllMetricSamples();

    controller_.StartBackgroundLoop([this]() {
        if (hwnd_) PostMessageW(hwnd_, kMsgTelemetryReady, 0, 0);
    });

    ShowWindow(hwnd_, nCmdShow);
    UpdateWindow(hwnd_);
    return true;
}

int MainWindow::RunMessageLoop() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

bool MainWindow::CreateDeviceIndependentResources() {
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_factory_.GetAddressOf()))) {
        return false;
    }
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf())))) {
        return false;
    }

    auto make_font = [&](const wchar_t* family, float size, DWRITE_FONT_WEIGHT weight, ComPtr<IDWriteTextFormat>& out) {
        dwrite_->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                  DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", out.GetAddressOf());
        if (out) {
            out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
    };

    make_font(L"Segoe UI", 18.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, font_title_);
    make_font(L"Segoe UI", 14.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, font_heading_);
    make_font(L"Segoe UI", 13.0f, DWRITE_FONT_WEIGHT_REGULAR,   font_body_);
    make_font(L"Segoe UI", 12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, font_body_bold_);
    make_font(L"Segoe UI", 11.5f, DWRITE_FONT_WEIGHT_REGULAR,   font_small_);
    make_font(L"Segoe UI", 22.0f, DWRITE_FONT_WEIGHT_BOLD,      font_kpi_);
    make_font(L"Consolas", 12.0f, DWRITE_FONT_WEIGHT_REGULAR,   font_mono_);
    return true;
}

bool MainWindow::CreateDeviceResources() {
    if (rt_) return true;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    D2D1_SIZE_U sz = D2D1::SizeU(std::max<UINT>(1, rc.right - rc.left),
                                 std::max<UINT>(1, rc.bottom - rc.top));
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties();
    props.dpiX = static_cast<float>(dpi_);
    props.dpiY = static_cast<float>(dpi_);

    HRESULT hr = d2d_factory_->CreateHwndRenderTarget(
        props,
        D2D1::HwndRenderTargetProperties(hwnd_, sz),
        rt_.GetAddressOf());
    return SUCCEEDED(hr);
}

void MainWindow::DiscardDeviceResources() {
    rt_.Reset();
}

D2D1_SIZE_F MainWindow::ClientDipSize() const {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    return D2D1::SizeF(PxToDip(rc.right - rc.left), PxToDip(rc.bottom - rc.top));
}

void MainWindow::AddTrayIcon() {
    if (tray_added_ || !hwnd_) return;
    nid_.cbSize = sizeof(nid_);
    nid_.hWnd   = hwnd_;
    nid_.uID    = 1;
    nid_.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid_.uCallbackMessage = kMsgTrayIcon;
    nid_.hIcon  = icon_small_ ? icon_small_ : LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(nid_.szTip, L"Surface Laptop Ultra Control Console");
    tray_added_ = (Shell_NotifyIconW(NIM_ADD, &nid_) != FALSE);
}

void MainWindow::RemoveTrayIcon() {
    if (!tray_added_) return;
    Shell_NotifyIconW(NIM_DELETE, &nid_);
    tray_added_ = false;
}

void MainWindow::ShowTrayMenu() {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kTrayCmdOpen, L"Open Surface Console");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kTrayCmdSilent,      L"Preset: Silent");
    AppendMenuW(menu, MF_STRING, kTrayCmdBalanced,    L"Preset: Balanced");
    AppendMenuW(menu, MF_STRING, kTrayCmdPerformance, L"Preset: Performance");
    AppendMenuW(menu, MF_STRING, kTrayCmdMaxCool,     L"Preset: Max Cooling (Full Fan)");
    AppendMenuW(menu, MF_STRING, kTrayCmdFullFan,     L"Toggle Full Speed Fan (100%)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kTrayCmdExit, L"Exit (Restore Windows Defaults)");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
}

void MainWindow::PushAllMetricSamples() {
    auto metrics = CollectMonitoredMetrics(snap_);
    for (const auto& m : metrics) {
        auto it = metric_plots_.find(m.id);
        if (it == metric_plots_.end()) {
            it = metric_plots_.emplace(m.id, Sparkline(m.label, m.unit, m.color, m.y_min, m.y_max)).first;
        }
        if (m.valid) {
            it->second.Push(m.value);
        }
    }
}

void MainWindow::ToggleOverviewPlot(const std::string& metric_id) {
    auto& list = draft_cfg_.overview_plots;
    auto it = std::find(list.begin(), list.end(), metric_id);
    if (it != list.end()) {
        if (list.size() <= 1) {
            ShowToast(L"Keep at least one plot on Overview.", true);
            return;
        }
        list.erase(it);
    } else {
        if (list.size() >= 9) {
            ShowToast(L"Maximum of 9 simultaneous plots reached.", true);
            return;
        }
        list.push_back(metric_id);
    }
    // Persist plot layout immediately without resetting hardware curves
    SaveConfig(draft_cfg_);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::OnTelemetryUpdated() {
    snap_ = controller_.GetLatestSnapshot();
    PushAllMetricSamples();

    double sensor_t = snap_.soc_max_c;
    if (draft_cfg_.curve.sensor == CurveSensor::Gpu && snap_.gpu.available) sensor_t = snap_.gpu.temp_c;
    else if (draft_cfg_.curve.sensor == CurveSensor::ChassisMax && snap_.chassis_max_c > 0.0) sensor_t = snap_.chassis_max_c;
    fan_curve_.SetLiveTemp(sensor_t > 0.0 ? std::optional<double>(sensor_t) : std::nullopt);
    clock_curve_.SetLiveTemp(sensor_t > 0.0 ? std::optional<double>(sensor_t) : std::nullopt);

    if (IsWindowVisible(hwnd_)) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void MainWindow::ShowToast(const std::wstring& msg, bool is_error) {
    toast_text_     = msg;
    toast_error_    = is_error;
    toast_until_ms_ = GetTickCount64() + 3500;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::MarkDirty(bool dirty) {
    dirty_ = dirty;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::ApplyDraftConfig() {
    draft_cfg_.curve.fan_points   = fan_curve_.Points();
    draft_cfg_.curve.clock_points = clock_curve_.Points();
    auto res = controller_.ApplyConfig(draft_cfg_, true, false);
    draft_cfg_ = controller_.GetConfig();
    fan_curve_.SetPoints(draft_cfg_.curve.fan_points);
    clock_curve_.SetPoints(draft_cfg_.curve.clock_points);
    dirty_ = false;
    ShowToast(ToWide(res.message), !res.ok);
}

void MainWindow::TriggerPreset(const std::string& key) {
    auto res = controller_.ApplyPreset(key);
    draft_cfg_ = controller_.GetConfig();
    fan_curve_.SetPoints(draft_cfg_.curve.fan_points);
    clock_curve_.SetPoints(draft_cfg_.curve.clock_points);
    dirty_ = false;
    ShowToast(L"Preset '" + ToWide(key) + L"': " + ToWide(res.message), !res.ok);
}

void MainWindow::TriggerResetDefaults() {
    auto res = controller_.ResetDefaults();
    draft_cfg_ = controller_.GetConfig();
    fan_curve_.SetPoints(draft_cfg_.curve.fan_points);
    clock_curve_.SetPoints(draft_cfg_.curve.clock_points);
    dirty_ = false;
    ShowToast(L"Defaults restored: " + ToWide(res.message), !res.ok);
}

void MainWindow::ExportDiagnosticsDialog() {
    wchar_t file_buf[MAX_PATH] = L"slu-diagnostics.json";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = hwnd_;
    ofn.lpstrFilter = L"JSON Files (*.json)\0*.json\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile   = file_buf;
    ofn.nMaxFile    = MAX_PATH;
    ofn.Flags       = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    ofn.lpstrDefExt = L"json";

    if (GetSaveFileNameW(&ofn)) {
        std::string json = controller_.ExportDiagnosticsJson();
        std::ofstream out(file_buf, std::ios::binary | std::ios::trunc);
        if (out) {
            out.write(json.data(), static_cast<std::streamsize>(json.size()));
            ShowToast(L"Diagnostics exported to JSON.", false);
        } else {
            ShowToast(L"Failed to write diagnostics file.", true);
        }
    }
}

void MainWindow::RunSshProbe(
    const std::string& label, uint8_t tc, uint8_t tid, uint8_t iid, uint8_t cid,
    const std::vector<uint8_t>& payload, bool has_resp)
{
    auto r = controller_.SendRawSshCommand(tc, tid, iid, cid, payload, has_resp);
    std::wostringstream ws;
    wchar_t hdr[128];
    swprintf_s(hdr, L"[TC=%02X TID=%02X IID=%02X CID=%02X] %hs -> ",
               tc, tid, iid, cid, label.c_str());
    ws << hdr;
    if (!r.ok) {
        ws << L"ERR win32=" << r.win32_error;
        if (r.win32_error == ERROR_INVALID_HANDLE) ws << L" (SAM offline / need Admin)";
    } else if (!has_resp) {
        ws << L"OK (sent)";
    } else {
        ws << L"OK (" << r.response.size() << L"B): ";
        for (size_t i = 0; i < std::min<size_t>(r.response.size(), 32); ++i) {
            wchar_t hx[8];
            swprintf_s(hx, L"%02X ", r.response[i]);
            ws << hx;
        }
        if (r.response.size() > 32) ws << L"...";
    }
    ssh_log_.insert(ssh_log_.begin(), ws.str());
    if (ssh_log_.size() > 12) ssh_log_.resize(12);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// ---------------- Rendering Primitives ----------------

void MainWindow::DrawCard(const D2D1_RECT_F& r, bool hover) {
    ComPtr<ID2D1SolidColorBrush> br_bg, br_border;
    rt_->CreateSolidColorBrush(hover ? colors::kBgCardHover : colors::kBgCard, &br_bg);
    rt_->CreateSolidColorBrush(hover ? colors::kBorderBright : colors::kBorder, &br_border);
    rt_->FillRoundedRectangle(D2D1::RoundedRect(r, 10.0f, 10.0f), br_bg.Get());
    rt_->DrawRoundedRectangle(D2D1::RoundedRect(r, 10.0f, 10.0f), br_border.Get(), 1.0f);
}

void MainWindow::DrawPill(const D2D1_RECT_F& r, const std::wstring& text, D2D1_COLOR_F bg, D2D1_COLOR_F fg) {
    ComPtr<ID2D1SolidColorBrush> br_bg, br_fg;
    rt_->CreateSolidColorBrush(bg, &br_bg);
    rt_->CreateSolidColorBrush(fg, &br_fg);
    float rad = (r.bottom - r.top) * 0.5f;
    rt_->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), br_bg.Get());
    font_body_bold_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    font_body_bold_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    rt_->DrawText(text.c_str(), static_cast<UINT32>(text.size()), font_body_bold_.Get(), r, br_fg.Get());
    font_body_bold_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    font_body_bold_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
}

void MainWindow::DrawButton(
    const D2D1_RECT_F& r, const std::string& id, const std::wstring& text,
    bool primary, bool enabled, std::function<void()> on_click)
{
    bool hov = enabled && (hover_id_ == id);
    D2D1_COLOR_F bg = !enabled ? HexColor(0x1E222E)
        : (primary ? (hov ? colors::kAccentHover : colors::kAccent)
                   : (hov ? colors::kBgControlHov : colors::kBgControl));
    D2D1_COLOR_F fg = !enabled ? colors::kTextMuted : colors::kTextPrimary;

    ComPtr<ID2D1SolidColorBrush> br_bg, br_border, br_fg;
    rt_->CreateSolidColorBrush(bg, &br_bg);
    rt_->CreateSolidColorBrush(primary ? bg : colors::kBorderBright, &br_border);
    rt_->CreateSolidColorBrush(fg, &br_fg);

    rt_->FillRoundedRectangle(D2D1::RoundedRect(r, 7.0f, 7.0f), br_bg.Get());
    rt_->DrawRoundedRectangle(D2D1::RoundedRect(r, 7.0f, 7.0f), br_border.Get(), 1.0f);

    font_body_bold_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    font_body_bold_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    rt_->DrawText(text.c_str(), static_cast<UINT32>(text.size()), font_body_bold_.Get(), r, br_fg.Get());
    font_body_bold_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    font_body_bold_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);

    if (enabled && on_click) {
        hit_buttons_.push_back({r, id, std::move(on_click)});
    }
}

void MainWindow::DrawToggle(float x, float y, const std::string& id, bool value, std::function<void()> on_toggle) {
    D2D1_RECT_F r = D2D1::RectF(x, y, x + 44.0f, y + 24.0f);
    bool hov = (hover_id_ == id);
    D2D1_COLOR_F bg = value ? (hov ? colors::kAccentHover : colors::kAccent)
                            : (hov ? colors::kBgControlHov : colors::kBgControl);

    ComPtr<ID2D1SolidColorBrush> br_bg, br_border, br_knob;
    rt_->CreateSolidColorBrush(bg, &br_bg);
    rt_->CreateSolidColorBrush(value ? bg : colors::kBorderBright, &br_border);
    rt_->CreateSolidColorBrush(colors::kTextPrimary, &br_knob);

    rt_->FillRoundedRectangle(D2D1::RoundedRect(r, 12.0f, 12.0f), br_bg.Get());
    rt_->DrawRoundedRectangle(D2D1::RoundedRect(r, 12.0f, 12.0f), br_border.Get(), 1.0f);

    float kx = value ? (r.right - 12.0f) : (r.left + 12.0f);
    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, y + 12.0f), 8.5f, 8.5f), br_knob.Get());

    hit_buttons_.push_back({r, id, std::move(on_toggle)});
}

void MainWindow::DrawSlider(
    const D2D1_RECT_F& r, const std::string& id, double value, double min_v, double max_v,
    double step, const std::wstring& value_label, std::function<void(double)> on_change)
{
    float track_r = r.right - 72.0f;
    float track_l = r.left + 6.0f;
    float mid_y   = (r.top + r.bottom) * 0.5f;
    float frac    = static_cast<float>(std::clamp((value - min_v) / std::max(0.001, max_v - min_v), 0.0, 1.0));
    float knob_x  = track_l + frac * (track_r - track_l);

    ComPtr<ID2D1SolidColorBrush> br_track, br_fill, br_knob, br_text;
    rt_->CreateSolidColorBrush(colors::kBgControl, &br_track);
    rt_->CreateSolidColorBrush(colors::kAccent, &br_fill);
    rt_->CreateSolidColorBrush(colors::kTextPrimary, &br_knob);
    rt_->CreateSolidColorBrush(colors::kTextPrimary, &br_text);

    rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(track_l, mid_y - 3.0f, track_r, mid_y + 3.0f), 3.0f, 3.0f), br_track.Get());
    rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(track_l, mid_y - 3.0f, knob_x, mid_y + 3.0f), 3.0f, 3.0f), br_fill.Get());

    bool active = (active_slider_id_ == id || hover_id_ == id);
    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(knob_x, mid_y), active ? 8.5f : 7.0f, active ? 8.5f : 7.0f), br_fill.Get());
    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(knob_x, mid_y), 3.5f, 3.5f), br_knob.Get());

    D2D1_RECT_F val_r = D2D1::RectF(track_r + 10.0f, r.top, r.right, r.bottom);
    font_mono_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    rt_->DrawText(value_label.c_str(), static_cast<UINT32>(value_label.size()), font_mono_.Get(), val_r, br_text.Get());
    font_mono_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);

    D2D1_RECT_F hit_r = D2D1::RectF(track_l - 6.0f, r.top, track_r + 6.0f, r.bottom);
    hit_sliders_.push_back({hit_r, id, min_v, max_v, step, std::move(on_change)});
}

void MainWindow::DrawSegmented(
    float x, float y, float w, float h, const std::string& id_prefix,
    const std::vector<std::wstring>& labels, int selected_idx,
    std::function<void(int)> on_select)
{
    if (labels.empty()) return;
    float bw = w / static_cast<float>(labels.size());
    ComPtr<ID2D1SolidColorBrush> br_bg, br_sel, br_hov, br_border, br_fg, br_sub;
    rt_->CreateSolidColorBrush(HexColor(0x131722), &br_bg);
    rt_->CreateSolidColorBrush(colors::kAccent, &br_sel);
    rt_->CreateSolidColorBrush(colors::kBgControlHov, &br_hov);
    rt_->CreateSolidColorBrush(colors::kBorder, &br_border);
    rt_->CreateSolidColorBrush(colors::kTextPrimary, &br_fg);
    rt_->CreateSolidColorBrush(colors::kTextSecondary, &br_sub);

    D2D1_RECT_F outer = D2D1::RectF(x, y, x + w, y + h);
    rt_->FillRoundedRectangle(D2D1::RoundedRect(outer, 7.0f, 7.0f), br_bg.Get());
    rt_->DrawRoundedRectangle(D2D1::RoundedRect(outer, 7.0f, 7.0f), br_border.Get(), 1.0f);

    font_body_bold_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    font_body_bold_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    for (size_t i = 0; i < labels.size(); ++i) {
        std::string id = id_prefix + "_" + std::to_string(i);
        D2D1_RECT_F r = D2D1::RectF(x + i * bw + 2.0f, y + 2.0f, x + (i + 1) * bw - 2.0f, y + h - 2.0f);
        bool sel = (static_cast<int>(i) == selected_idx);
        bool hov = (hover_id_ == id);
        if (sel) {
            rt_->FillRoundedRectangle(D2D1::RoundedRect(r, 5.0f, 5.0f), br_sel.Get());
        } else if (hov) {
            rt_->FillRoundedRectangle(D2D1::RoundedRect(r, 5.0f, 5.0f), br_hov.Get());
        }
        rt_->DrawText(labels[i].c_str(), static_cast<UINT32>(labels[i].size()),
                      font_body_bold_.Get(), r, sel ? br_fg.Get() : br_sub.Get());
        int captured = static_cast<int>(i);
        hit_buttons_.push_back({r, id, [on_select, captured]() { on_select(captured); }});
    }

    font_body_bold_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    font_body_bold_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
}

void MainWindow::DrawSectionHeader(float x, float& y, float w, const std::wstring& title, const std::wstring& subtitle) {
    ComPtr<ID2D1SolidColorBrush> br_pri, br_sub;
    rt_->CreateSolidColorBrush(colors::kTextPrimary, &br_pri);
    rt_->CreateSolidColorBrush(colors::kTextSecondary, &br_sub);

    rt_->DrawText(title.c_str(), static_cast<UINT32>(title.size()), font_heading_.Get(),
                  D2D1::RectF(x, y, x + w, y + 22.0f), br_pri.Get());
    y += 22.0f;
    if (!subtitle.empty()) {
        rt_->DrawText(subtitle.c_str(), static_cast<UINT32>(subtitle.size()), font_small_.Get(),
                      D2D1::RectF(x, y, x + w, y + 18.0f), br_sub.Get());
        y += 20.0f;
    } else {
        y += 6.0f;
    }
}

// ---------------- Main Render Pass ----------------

void MainWindow::Render() {
    if (!CreateDeviceResources()) return;
    D2D1_SIZE_F sz = ClientDipSize();
    hit_buttons_.clear();
    hit_sliders_.clear();

    rt_->BeginDraw();
    rt_->Clear(colors::kBgCanvas);

    RenderSidebar(kSidebarW, sz.height);
    RenderHeader(kSidebarW, sz.width - kSidebarW);
    RenderContent(kSidebarW, kHeaderH, sz.width - kSidebarW, sz.height - kHeaderH);
    RenderToast(kSidebarW, sz.width - kSidebarW, sz.height);

    HRESULT hr = rt_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        DiscardDeviceResources();
    }
}

void MainWindow::RenderSidebar(float w, float h) {
    ComPtr<ID2D1SolidColorBrush> br_bg, br_border, br_pri, br_sub, br_sel, br_hov;
    rt_->CreateSolidColorBrush(colors::kBgSidebar, &br_bg);
    rt_->CreateSolidColorBrush(colors::kBorder, &br_border);
    rt_->CreateSolidColorBrush(colors::kTextPrimary, &br_pri);
    rt_->CreateSolidColorBrush(colors::kTextSecondary, &br_sub);
    rt_->CreateSolidColorBrush(colors::kAccentSoft, &br_sel);
    rt_->CreateSolidColorBrush(colors::kBgCardHover, &br_hov);

    rt_->FillRectangle(D2D1::RectF(0, 0, w, h), br_bg.Get());
    rt_->DrawLine(D2D1::Point2F(w, 0), D2D1::Point2F(w, h), br_border.Get(), 1.0f);

    // Branding
    rt_->DrawText(L"Surface Control", 15, font_title_.Get(), D2D1::RectF(18, 16, w - 12, 40), br_pri.Get());
    rt_->DrawText(L"Laptop Ultra N1X", 16, font_small_.Get(), D2D1::RectF(18, 40, w - 12, 58), br_sub.Get());

    struct NavItem { PageId id; const char* key; const wchar_t* label; };
    const NavItem items[] = {
        {PageId::Overview,    "nav_overview",    L"Overview"},
        {PageId::EcCurves,    "nav_ec",          L"EC & Fan Curves"},
        {PageId::CpuGpu,      "nav_cpugpu",      L"CPU & GPU (N1X)"},
        {PageId::BatteryPd,   "nav_batpd",       L"Battery & PD Monitor"},
        {PageId::Peripherals, "nav_periph",      L"Peripherals & SSH"},
        {PageId::System,      "nav_system",      L"System & Diagnostics"},
    };

    float y = 78.0f;
    for (const auto& it : items) {
        D2D1_RECT_F r = D2D1::RectF(10.0f, y, w - 10.0f, y + 38.0f);
        bool sel = (active_page_ == it.id);
        bool hov = (hover_id_ == it.key);
        if (sel) {
            rt_->FillRoundedRectangle(D2D1::RoundedRect(r, 7.0f, 7.0f), br_sel.Get());
            ComPtr<ID2D1SolidColorBrush> br_bar;
            rt_->CreateSolidColorBrush(colors::kAccent, &br_bar);
            rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left, r.top + 8.0f, r.left + 3.5f, r.bottom - 8.0f), 2.0f, 2.0f), br_bar.Get());
        } else if (hov) {
            rt_->FillRoundedRectangle(D2D1::RoundedRect(r, 7.0f, 7.0f), br_hov.Get());
        }
        font_body_bold_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        rt_->DrawText(it.label, static_cast<UINT32>(wcslen(it.label)), font_body_bold_.Get(),
                      D2D1::RectF(r.left + 14.0f, r.top, r.right - 8.0f, r.bottom),
                      sel ? br_pri.Get() : br_sub.Get());
        font_body_bold_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);

        PageId target = it.id;
        hit_buttons_.push_back({r, it.key, [this, target]() {
            active_page_ = target;
            scroll_y_ = 0.0f;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }});
        y += 44.0f;
    }

    // Bottom quick status card in sidebar
    D2D1_RECT_F footer = D2D1::RectF(12.0f, h - 76.0f, w - 12.0f, h - 14.0f);
    DrawCard(footer);
    std::wstring fw = L"SAM FW: " + ToWide(snap_.system.sam_firmware);
    rt_->DrawText(fw.c_str(), static_cast<UINT32>(fw.size()), font_small_.Get(),
                  D2D1::RectF(footer.left + 10.0f, footer.top + 10.0f, footer.right - 8.0f, footer.top + 28.0f), br_pri.Get());
    std::wstring mode_str = snap_.curve_status.active
        ? (L"Curve: " + ToWide(snap_.curve_status.fan_tier_name))
        : (L"Profile: " + ToWide(EcProfileToString(snap_.ec_profile)));
    rt_->DrawText(mode_str.c_str(), static_cast<UINT32>(mode_str.size()), font_small_.Get(),
                  D2D1::RectF(footer.left + 10.0f, footer.top + 32.0f, footer.right - 8.0f, footer.bottom - 8.0f), br_sub.Get());
}

void MainWindow::RenderHeader(float x0, float w) {
    ComPtr<ID2D1SolidColorBrush> br_bg, br_border, br_pri, br_sub;
    rt_->CreateSolidColorBrush(colors::kBgHeader, &br_bg);
    rt_->CreateSolidColorBrush(colors::kBorder, &br_border);
    rt_->CreateSolidColorBrush(colors::kTextPrimary, &br_pri);
    rt_->CreateSolidColorBrush(colors::kTextSecondary, &br_sub);

    rt_->FillRectangle(D2D1::RectF(x0, 0, x0 + w, kHeaderH), br_bg.Get());
    rt_->DrawLine(D2D1::Point2F(x0, kHeaderH), D2D1::Point2F(x0 + w, kHeaderH), br_border.Get(), 1.0f);

    const wchar_t* title = L"Overview";
    const wchar_t* sub   = L"Live hardware telemetry & one-click presets";
    switch (active_page_) {
        case PageId::Overview:    title = L"Overview";             sub = L"Live hardware telemetry & one-click presets"; break;
        case PageId::EcCurves:    title = L"EC & Thermal Curves";  sub = L"Surface SAM EC profile, fan tiers & custom hysteresis curves"; break;
        case PageId::CpuGpu:      title = L"CPU & GPU (N1X)";      sub = L"10× Cortex-X925 + 10× Cortex-A725 CPPC & Blackwell GB20B"; break;
        case PageId::BatteryPd:   title = L"Battery & PD Monitor"; sub = L"SAM Smart Charging, USB-C PD telemetry, EMI rails & USB4"; break;
        case PageId::Peripherals: title = L"Peripherals & SSH";    sub = L"Keyboard/OLED backlight & raw Surface Serial Hub debugger"; break;
        case PageId::System:      title = L"System & Diagnostics"; sub = L"Persistence, elevation, defaults & JSON diagnostics"; break;
    }

    rt_->DrawText(title, static_cast<UINT32>(wcslen(title)), font_title_.Get(),
                  D2D1::RectF(x0 + 24.0f, 12.0f, x0 + 360.0f, 36.0f), br_pri.Get());
    rt_->DrawText(sub, static_cast<UINT32>(wcslen(sub)), font_small_.Get(),
                  D2D1::RectF(x0 + 24.0f, 38.0f, x0 + 480.0f, 56.0f), br_sub.Get());

    float rx = x0 + w - 20.0f;

    // Apply Changes button
    D2D1_RECT_F apply_r = D2D1::RectF(rx - 122.0f, 16.0f, rx, 48.0f);
    DrawButton(apply_r, "hdr_apply", L"Apply Changes", true, dirty_, [this]() { ApplyDraftConfig(); });
    rx -= 132.0f;

    // Reset Defaults button
    D2D1_RECT_F reset_r = D2D1::RectF(rx - 116.0f, 16.0f, rx, 48.0f);
    DrawButton(reset_r, "hdr_reset", L"Reset Defaults", false, true, [this]() { TriggerResetDefaults(); });
    rx -= 126.0f;

    // SAM EC Status pill or Elevate (UAC) button
    if (snap_.system.sam_connected) {
        D2D1_RECT_F pill_r = D2D1::RectF(rx - 126.0f, 20.0f, rx, 44.0f);
        DrawPill(pill_r, L"SAM EC Online", colors::kGreenSoft, colors::kGreen);
    } else if (!snap_.system.is_elevated) {
        D2D1_RECT_F elev_r = D2D1::RectF(rx - 150.0f, 16.0f, rx, 48.0f);
        DrawButton(elev_r, "hdr_elevate", L"Elevate (Admin)", false, true, [this]() {
            if (RelaunchElevated()) {
                RemoveTrayIcon();
                PostQuitMessage(0);
            } else {
                ShowToast(L"Elevation cancelled.", true);
            }
        });
    } else {
        D2D1_RECT_F pill_r = D2D1::RectF(rx - 130.0f, 20.0f, rx, 44.0f);
        DrawPill(pill_r, L"SAM EC Offline", colors::kAmberSoft, colors::kAmber);
    }
}

void MainWindow::RenderContent(float x0, float y0, float w, float h) {
    D2D1_RECT_F clip = D2D1::RectF(x0, y0, x0 + w, y0 + h);
    rt_->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    float pad = 24.0f;
    float content_w = std::max(400.0f, w - pad * 2.0f - 10.0f);
    float start_y = y0 + 20.0f - scroll_y_;
    float end_y = start_y;

    switch (active_page_) {
        case PageId::Overview:    end_y = RenderOverviewPage(x0 + pad, start_y, content_w); break;
        case PageId::EcCurves:    end_y = RenderEcCurvesPage(x0 + pad, start_y, content_w); break;
        case PageId::CpuGpu:      end_y = RenderCpuGpuPage(x0 + pad, start_y, content_w); break;
        case PageId::BatteryPd:   end_y = RenderBatteryPdPage(x0 + pad, start_y, content_w); break;
        case PageId::Peripherals: end_y = RenderPeripheralsPage(x0 + pad, start_y, content_w); break;
        case PageId::System:      end_y = RenderSystemPage(x0 + pad, start_y, content_w); break;
    }

    float total_h = (end_y - start_y) + 40.0f;
    max_scroll_ = std::max(0.0f, total_h - h);
    scroll_y_ = std::clamp(scroll_y_, 0.0f, max_scroll_);

    // Scrollbar indicator
    if (max_scroll_ > 1.0f) {
        float bar_h = std::max(36.0f, h * (h / total_h));
        float bar_y = y0 + (scroll_y_ / max_scroll_) * (h - bar_h);
        ComPtr<ID2D1SolidColorBrush> br_sb;
        rt_->CreateSolidColorBrush(HexColor(0xFFFFFF, 0.16f), &br_sb);
        rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0 + w - 8.0f, bar_y + 4.0f, x0 + w - 3.0f, bar_y + bar_h - 4.0f), 2.5f, 2.5f), br_sb.Get());
    }

    rt_->PopAxisAlignedClip();
}

void MainWindow::RenderToast(float x0, float w, float h) {
    if (toast_text_.empty() || GetTickCount64() > toast_until_ms_) return;
    float tw = std::min(520.0f, w - 48.0f);
    float tx = x0 + (w - tw) * 0.5f;
    D2D1_RECT_F r = D2D1::RectF(tx, h - 54.0f, tx + tw, h - 16.0f);
    ComPtr<ID2D1SolidColorBrush> br_bg, br_border, br_fg;
    rt_->CreateSolidColorBrush(toast_error_ ? HexColor(0x3B181E, 0.96f) : HexColor(0x162925, 0.96f), &br_bg);
    rt_->CreateSolidColorBrush(toast_error_ ? colors::kRed : colors::kGreen, &br_border);
    rt_->CreateSolidColorBrush(colors::kTextPrimary, &br_fg);

    rt_->FillRoundedRectangle(D2D1::RoundedRect(r, 8.0f, 8.0f), br_bg.Get());
    rt_->DrawRoundedRectangle(D2D1::RoundedRect(r, 8.0f, 8.0f), br_border.Get(), 1.2f);
    font_body_bold_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    font_body_bold_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    rt_->DrawText(toast_text_.c_str(), static_cast<UINT32>(toast_text_.size()), font_body_bold_.Get(), r, br_fg.Get());
    font_body_bold_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    font_body_bold_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
}

// ---------------- Page 1: Overview ----------------

float MainWindow::RenderOverviewPage(float x, float y, float w) {
    ComPtr<ID2D1SolidColorBrush> br_pri, br_sub, br_acc, br_hot;
    rt_->CreateSolidColorBrush(colors::kTextPrimary, &br_pri);
    rt_->CreateSolidColorBrush(colors::kTextSecondary, &br_sub);
    rt_->CreateSolidColorBrush(colors::kAccent, &br_acc);
    rt_->CreateSolidColorBrush(colors::kOrange, &br_hot);

    // 1. 4 KPI Cards
    float gap = 12.0f;
    float cw = (w - gap * 3.0f) / 4.0f;
    float ch = 96.0f;

    auto draw_kpi = [&](int idx, const wchar_t* title, const std::wstring& val, const std::wstring& sub, D2D1_COLOR_F val_col) {
        D2D1_RECT_F r = D2D1::RectF(x + idx * (cw + gap), y, x + idx * (cw + gap) + cw, y + ch);
        DrawCard(r);
        ComPtr<ID2D1SolidColorBrush> br_v;
        rt_->CreateSolidColorBrush(val_col, &br_v);
        rt_->DrawText(title, static_cast<UINT32>(wcslen(title)), font_small_.Get(),
                      D2D1::RectF(r.left + 14.0f, r.top + 12.0f, r.right - 12.0f, r.top + 28.0f), br_sub.Get());
        rt_->DrawText(val.c_str(), static_cast<UINT32>(val.size()), font_kpi_.Get(),
                      D2D1::RectF(r.left + 14.0f, r.top + 32.0f, r.right - 12.0f, r.top + 64.0f), br_v.Get());
        rt_->DrawText(sub.c_str(), static_cast<UINT32>(sub.size()), font_small_.Get(),
                      D2D1::RectF(r.left + 14.0f, r.top + 68.0f, r.right - 12.0f, r.bottom - 8.0f), br_sub.Get());
    };

    D2D1_COLOR_F soc_col = (snap_.soc_max_c >= 80.0) ? colors::kRed : (snap_.soc_max_c >= 65.0 ? colors::kAmber : colors::kTextPrimary);
    std::wstring soc_val = snap_.soc_max_c > 0.0 ? FmtFloat(snap_.soc_max_c, 1, L" °C") : L"—";
    std::wstring soc_sub = L"CPU " + FmtFloat(snap_.cpu.util_pct, 0, L"%") + L" • " + std::to_wstring(snap_.cpu.pcores.cur_avg_mhz) + L" MHz";
    draw_kpi(0, L"SoC Peak Temp", soc_val, soc_sub, soc_col);

    std::wstring gpu_val = snap_.gpu.available ? FmtFloat(snap_.gpu.temp_c, 1, L" °C") : L"Offline";
    std::wstring gpu_sub = snap_.gpu.available
        ? (FmtFloat(snap_.gpu.power_w, 1, L" W") + L" • " + std::to_wstring(snap_.gpu.gfx_mhz) + L" MHz • " + ToWide(snap_.gpu.pstate))
        : L"NVML unavailable";
    draw_kpi(1, L"Blackwell GB20B GPU", gpu_val, gpu_sub, colors::kGreen);

    std::wstring fan_val;
    if (snap_.fan_rpm_valid && snap_.fan2_rpm_valid) {
        fan_val = std::to_wstring(snap_.fan_rpm) + L" / " + std::to_wstring(snap_.fan2_rpm);
    } else if (snap_.fan_rpm_valid) {
        fan_val = std::to_wstring(snap_.fan_rpm) + L" RPM";
    } else {
        fan_val = L"— RPM";
    }
    std::wstring fan_sub = (snap_.fan2_rpm_valid ? L"RPM (F1/F2) • " : L"") +
        (snap_.curve_status.active
            ? (L"Curve: " + ToWide(snap_.curve_status.fan_tier_name))
            : (snap_.system.sam_connected ? ToWide(EcFanModeDisplayName(draft_cfg_.ec.fan_mode)) : L"Requires Admin"));
    draw_kpi(2, snap_.fan2_rpm_valid ? L"SAM EC Fans (Dual)" : L"SAM EC Fan", fan_val, fan_sub, colors::kAccent);

    std::wstring bat_val = snap_.battery.present ? (std::to_wstring(snap_.battery.capacity_pct) + L"%") : L"—";
    std::wstring bat_sub = ToWide(snap_.battery.status);
    if (snap_.pd.adapter_rating_w > 0.0) {
        bat_sub += L" • PD " + FmtFloat(snap_.pd.adapter_rating_w, 0, L"W");
    } else if (snap_.battery.ucm_available) {
        bat_sub += L" • Cap " + std::to_wstring(snap_.battery.charge_limit) + L"%";
    }
    draw_kpi(3, L"Battery & PD", bat_val, bat_sub, colors::kTextPrimary);

    y += ch + 16.0f;

    // 2. Customizable Live Plots Grid + Metric Picker
    {
        ComPtr<ID2D1SolidColorBrush> br_hdr_pri, br_hdr_sub;
        rt_->CreateSolidColorBrush(colors::kTextPrimary, &br_hdr_pri);
        rt_->CreateSolidColorBrush(colors::kTextSecondary, &br_hdr_sub);

        std::wstring plot_hdr = L"Live Telemetry Plots (" + std::to_wstring(draft_cfg_.overview_plots.size()) +
                                L"/9  •  Refresh: " + FmtFloat(draft_cfg_.curve.poll_interval_s, 1, L"s)");
        rt_->DrawText(plot_hdr.c_str(), static_cast<UINT32>(plot_hdr.size()), font_heading_.Get(),
                      D2D1::RectF(x, y + 4.0f, x + w - 230.0f, y + 26.0f), br_hdr_pri.Get());

        DrawButton(D2D1::RectF(x + w - 224.0f, y, x + w - 108.0f, y + 28.0f),
                   "ov_add_plot", plot_picker_open_ ? L"Done Editing" : L"+ Add / Edit Plots",
                   plot_picker_open_, true, [this]() {
                       plot_picker_open_ = !plot_picker_open_;
                       InvalidateRect(hwnd_, nullptr, FALSE);
                   });
        DrawButton(D2D1::RectF(x + w - 100.0f, y, x + w, y + 28.0f),
                   "ov_reset_plots", L"Reset Plots", false, true, [this]() {
                       draft_cfg_.overview_plots = MakeDefaultConfig().overview_plots;
                       SaveConfig(draft_cfg_);
                       InvalidateRect(hwnd_, nullptr, FALSE);
                   });
        y += 36.0f;

        // Inline Metric Picker Panel when open
        auto catalog = CollectMonitoredMetrics(snap_);
        if (plot_picker_open_) {
            const wchar_t* cats[] = {L"Thermals & Fan", L"CPU & GPU", L"Battery & PD"};
            int chip_cols = 4;
            float cgap = 8.0f;
            float chip_w = (w - 28.0f - cgap * (chip_cols - 1)) / chip_cols;
            float chip_h = 28.0f;

            // Compute height needed for picker card
            float picker_h = 16.0f;
            for (const wchar_t* cat : cats) {
                int cnt = 0;
                for (const auto& m : catalog) if (m.category == cat) ++cnt;
                int rows = std::max(1, (cnt + chip_cols - 1) / chip_cols);
                picker_h += 22.0f + rows * (chip_h + 6.0f) + 6.0f;
            }
            D2D1_RECT_F pick_r = D2D1::RectF(x, y, x + w, y + picker_h);
            DrawCard(pick_r);

            float py = y + 10.0f;
            for (const wchar_t* cat : cats) {
                rt_->DrawText(cat, static_cast<UINT32>(wcslen(cat)), font_small_.Get(),
                              D2D1::RectF(x + 14.0f, py, x + w - 14.0f, py + 18.0f), br_hdr_sub.Get());
                py += 20.0f;
                int idx = 0;
                for (const auto& m : catalog) {
                    if (m.category != cat) continue;
                    int r_i = idx / chip_cols;
                    int c_i = idx % chip_cols;
                    float cx = x + 14.0f + c_i * (chip_w + cgap);
                    float cy = py + r_i * (chip_h + 6.0f);
                    bool selected = (std::find(draft_cfg_.overview_plots.begin(), draft_cfg_.overview_plots.end(), m.id) !=
                                     draft_cfg_.overview_plots.end());
                    std::wstring chip_lbl = (selected ? L"✓ " : L"+ ") + m.label;
                    std::string mid = m.id;
                    DrawButton(D2D1::RectF(cx, cy, cx + chip_w, cy + chip_h),
                               "pick_" + m.id, chip_lbl, selected, true,
                               [this, mid]() { ToggleOverviewPlot(mid); });
                    ++idx;
                }
                int rows = std::max(1, (idx + chip_cols - 1) / chip_cols);
                py += rows * (chip_h + 6.0f) + 6.0f;
            }
            y += picker_h + 12.0f;
        }

        // Render active plot cards in a responsive 1..3 column grid
        size_t nplots = draft_cfg_.overview_plots.size();
        int pcols = (nplots <= 1) ? 1 : ((nplots == 2) ? 2 : 3);
        float pw_plot = (w - gap * (pcols - 1)) / static_cast<float>(pcols);
        float ph_plot = 116.0f;

        for (size_t i = 0; i < nplots; ++i) {
            const std::string& mid = draft_cfg_.overview_plots[i];
            int r_i = static_cast<int>(i) / pcols;
            int c_i = static_cast<int>(i) % pcols;
            float px = x + c_i * (pw_plot + gap);
            float py = y + r_i * (ph_plot + gap);
            D2D1_RECT_F pr = D2D1::RectF(px, py, px + pw_plot, py + ph_plot);

            auto it = metric_plots_.find(mid);
            if (it == metric_plots_.end()) {
                // Placeholder sparkline for a saved dynamic sensor not yet discovered
                Sparkline ph(ToWide(mid), L"", colors::kAccent, 0.0f, 100.0f);
                ph.Render(rt_.Get(), pr, font_small_.Get(), font_body_bold_.Get());
            } else {
                if (mid == "palm_c") {
                    it->second.SetTargetLine(draft_cfg_.palm_target.enabled
                        ? std::optional<double>(draft_cfg_.palm_target.target_c)
                        : std::nullopt);
                } else {
                    it->second.SetTargetLine(std::nullopt);
                }
                it->second.Render(rt_.Get(), pr, font_small_.Get(), font_body_bold_.Get());
            }

            // Small remove '×' button in top-right corner when more than 1 plot exists
            if (nplots > 1) {
                D2D1_RECT_F rm_r = D2D1::RectF(pr.right - 26.0f, pr.top + 6.0f, pr.right - 6.0f, pr.top + 24.0f);
                std::string captured = mid;
                DrawButton(rm_r, "rm_plot_" + mid, L"×", false, true, [this, captured]() {
                    ToggleOverviewPlot(captured);
                });
            }
        }
        int prows = static_cast<int>((nplots + pcols - 1) / pcols);
        y += prows * (ph_plot + gap) + 12.0f;
    }

    // 3. One-Click Hardware Presets
    DrawSectionHeader(x, y, w, L"Hardware Performance Presets",
                      L"Applies EC thermal profile, fan curve, Windows CPPC EPP/clocks, and GPU limits in one click.");
    const auto& presets = GetPresets();
    float pw = (w - gap * 3.0f) / 4.0f;
    float ph = 66.0f;
    for (size_t i = 0; i < presets.size(); ++i) {
        D2D1_RECT_F pr = D2D1::RectF(x + i * (pw + gap), y, x + i * (pw + gap) + pw, y + ph);
        std::string id = std::string("preset_") + presets[i].key;
        bool active = (draft_cfg_.preset == presets[i].key);
        bool hov    = (hover_id_ == id);

        ComPtr<ID2D1SolidColorBrush> br_pbg, br_pbr;
        rt_->CreateSolidColorBrush(active ? colors::kAccentSoft : (hov ? colors::kBgCardHover : colors::kBgCard), &br_pbg);
        rt_->CreateSolidColorBrush(active ? colors::kAccent : (hov ? colors::kBorderBright : colors::kBorder), &br_pbr);
        rt_->FillRoundedRectangle(D2D1::RoundedRect(pr, 9.0f, 9.0f), br_pbg.Get());
        rt_->DrawRoundedRectangle(D2D1::RoundedRect(pr, 9.0f, 9.0f), br_pbr.Get(), active ? 1.6f : 1.0f);

        std::wstring lbl = ToWide(presets[i].label);
        rt_->DrawText(lbl.c_str(), static_cast<UINT32>(lbl.size()), font_heading_.Get(),
                      D2D1::RectF(pr.left + 12.0f, pr.top + 10.0f, pr.right - 10.0f, pr.top + 32.0f), br_pri.Get());
        std::wstring desc = ToWide(presets[i].description);
        font_small_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        rt_->DrawText(desc.c_str(), static_cast<UINT32>(desc.size()), font_small_.Get(),
                      D2D1::RectF(pr.left + 12.0f, pr.top + 32.0f, pr.right - 10.0f, pr.bottom - 6.0f), br_sub.Get());
        font_small_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

        std::string key = presets[i].key;
        hit_buttons_.push_back({pr, id, [this, key]() { TriggerPreset(key); }});
    }
    y += ph + 22.0f;

    // 4. Quick Controls Card
    DrawSectionHeader(x, y, w, L"Quick Controls");
    D2D1_RECT_F qc = D2D1::RectF(x, y, x + w, y + 246.0f);
    DrawCard(qc);

    // Row 0: Full Speed Fan (100% Direct RPM Override)
    bool full_fan = (!draft_cfg_.curve.enabled && !draft_cfg_.palm_target.enabled && draft_cfg_.ec.fan_mode == EcFanMode::FullSpeed);
    rt_->DrawText(L"Full Speed Fan Mode (100% Direct RPM)", 37, font_body_bold_.Get(),
                  D2D1::RectF(qc.left + 16.0f, qc.top + 14.0f, qc.right - 220.0f, qc.top + 34.0f), br_pri.Get());
    rt_->DrawText(L"Forces SAM CID 0x0B active RPM floor (7000 RPM) & uncaps sones ceiling (re-asserted every 2s)", 93, font_small_.Get(),
                  D2D1::RectF(qc.left + 16.0f, qc.top + 34.0f, qc.right - 160.0f, qc.top + 52.0f), br_sub.Get());
    DrawToggle(qc.right - 60.0f, qc.top + 18.0f, "quick_full_fan", full_fan, [this, full_fan]() {
        if (full_fan) {
            draft_cfg_.ec.fan_mode = EcFanMode::Linked;
        } else {
            draft_cfg_.curve.enabled = false;
            draft_cfg_.palm_target.enabled = false;
            draft_cfg_.ec.fan_mode = EcFanMode::FullSpeed;
        }
        ApplyDraftConfig();
    });

    ComPtr<ID2D1SolidColorBrush> br_div;
    rt_->CreateSolidColorBrush(colors::kBorder, &br_div);
    rt_->DrawLine(D2D1::Point2F(qc.left + 16.0f, qc.top + 61.0f), D2D1::Point2F(qc.right - 16.0f, qc.top + 61.0f), br_div.Get(), 1.0f);

    // Row 1: Target Palm-Rest Temperature Control (20..40 C)
    rt_->DrawText(L"Target Palm-Rest Temperature Control (20–40 °C)", 47, font_body_bold_.Get(),
                  D2D1::RectF(qc.left + 16.0f, qc.top + 74.0f, qc.right - 260.0f, qc.top + 94.0f), br_pri.Get());
    std::wstring palm_sub = L"Target: " + FmtFloat(draft_cfg_.palm_target.target_c, 1, L" °C") +
                            L"  •  Now: " + (snap_.palm_status.sensor_valid ? FmtFloat(snap_.palm_status.current_c, 1, L" °C") : L"—") +
                            L" (" + ToWide(snap_.palm_status.sensor_name) + L")";
    rt_->DrawText(palm_sub.c_str(), static_cast<UINT32>(palm_sub.size()), font_small_.Get(),
                  D2D1::RectF(qc.left + 16.0f, qc.top + 94.0f, qc.right - 160.0f, qc.top + 112.0f), br_sub.Get());
    DrawButton(D2D1::RectF(qc.right - 156.0f, qc.top + 76.0f, qc.right - 72.0f, qc.top + 104.0f),
               "quick_palm_cfg", L"Configure", false, true, [this]() {
                   active_page_ = PageId::EcCurves;
                   scroll_y_ = 0.0f;
                   InvalidateRect(hwnd_, nullptr, FALSE);
               });
    DrawToggle(qc.right - 60.0f, qc.top + 78.0f, "quick_palm_en", draft_cfg_.palm_target.enabled, [this]() {
        draft_cfg_.palm_target.enabled = !draft_cfg_.palm_target.enabled;
        ApplyDraftConfig();
    });

    rt_->DrawLine(D2D1::Point2F(qc.left + 16.0f, qc.top + 123.0f), D2D1::Point2F(qc.right - 16.0f, qc.top + 123.0f), br_div.Get(), 1.0f);

    // Row 2: 80% Battery Health Limit
    bool limit80 = (draft_cfg_.battery.charge_mode == ChargeMode::Custom && draft_cfg_.battery.charge_limit <= 80);
    rt_->DrawText(L"80% Battery Health Limit", 24, font_body_bold_.Get(),
                  D2D1::RectF(qc.left + 16.0f, qc.top + 136.0f, qc.right - 220.0f, qc.top + 156.0f), br_pri.Get());
    rt_->DrawText(L"Caps Surface SAM charging at 80% to extend Li-ion battery longevity", 67, font_small_.Get(),
                  D2D1::RectF(qc.left + 16.0f, qc.top + 156.0f, qc.right - 220.0f, qc.top + 174.0f), br_sub.Get());
    DrawToggle(qc.right - 60.0f, qc.top + 142.0f, "quick_bat80", limit80, [this, limit80]() {
        if (limit80) {
            draft_cfg_.battery.charge_mode = ChargeMode::Adaptive;
            draft_cfg_.battery.charge_limit = 100;
        } else {
            draft_cfg_.battery.charge_mode = ChargeMode::Custom;
            draft_cfg_.battery.charge_limit = 80;
        }
        ApplyDraftConfig();
    });

    // Divider
    rt_->DrawLine(D2D1::Point2F(qc.left + 16.0f, qc.top + 184.0f), D2D1::Point2F(qc.right - 16.0f, qc.top + 184.0f), br_div.Get(), 1.0f);

    // Row 3: Keyboard Backlight
    rt_->DrawText(L"Keyboard Backlight (045E:0CC7)", 30, font_body_bold_.Get(),
                  D2D1::RectF(qc.left + 16.0f, qc.top + 197.0f, qc.right - 280.0f, qc.top + 217.0f), br_pri.Get());
    rt_->DrawText(L"Direct I2C-HID output report 0xD5 illumination control", 54, font_small_.Get(),
                  D2D1::RectF(qc.left + 16.0f, qc.top + 217.0f, qc.right - 280.0f, qc.top + 235.0f), br_sub.Get());
    DrawSegmented(qc.right - 250.0f, qc.top + 199.0f, 234.0f, 32.0f, "quick_kbd",
                  {L"Off", L"Low", L"Med", L"High"}, snap_.peripherals.kbd_bl_level,
                  [this](int idx) {
                      bool ok = controller_.SetKeyboardBacklight(idx);
                      snap_.peripherals.kbd_bl_level = idx;
                      ShowToast(ok ? L"Keyboard backlight updated." : L"Failed to set keyboard backlight.", !ok);
                  });

    y += 260.0f;
    return y;
}

// ---------------- Page 2: EC & Fan Curves ----------------

float MainWindow::RenderEcCurvesPage(float x, float y, float w) {
    ComPtr<ID2D1SolidColorBrush> br_pri, br_sub;
    rt_->CreateSolidColorBrush(colors::kTextPrimary, &br_pri);
    rt_->CreateSolidColorBrush(colors::kTextSecondary, &br_sub);

    // 1. Custom Target Palm-Rest Temperature Control (20..40 C)
    DrawSectionHeader(x, y, w, L"Target Palm-Rest Temperature Control (20–40 °C)",
                      L"Closed-loop skin comfort controller: holds palm-rest temperature near your target using SAM EC fan tiers and optional CPU/GPU TDP scaling.");
    D2D1_RECT_F palm_card = D2D1::RectF(x, y, x + w, y + 216.0f);
    DrawCard(palm_card);

    rt_->DrawText(L"Enable Target Palm-Rest Temperature Control", 43, font_body_bold_.Get(),
                  D2D1::RectF(x + 16.0f, y + 14.0f, x + w - 210.0f, y + 34.0f), br_pri.Get());
    std::wstring pinfo = L"Sensor: " + ToWide(snap_.palm_status.sensor_name) +
                         L"  •  Live: " + (snap_.palm_status.sensor_valid ? FmtFloat(snap_.palm_status.current_c, 1, L" °C") : L"—");
    if (snap_.palm_status.enabled) {
        pinfo += L"  →  Fan " + ToWide(snap_.palm_status.fan_tier_name) +
                 L" • " + std::to_wstring(snap_.palm_status.clock_scale_pct) + L"% clk" +
                 (snap_.palm_status.low_tdp_active ? L" • Low-TDP" : L"");
    }
    rt_->DrawText(pinfo.c_str(), static_cast<UINT32>(pinfo.size()), font_small_.Get(),
                  D2D1::RectF(x + 16.0f, y + 34.0f, x + w - 180.0f, y + 52.0f), br_sub.Get());

    if (snap_.palm_status.enabled && snap_.palm_status.sensor_valid) {
        double delta = snap_.palm_status.current_c - draft_cfg_.palm_target.target_c;
        D2D1_COLOR_F pbg = (delta > 1.5) ? colors::kRedSoft : (delta > 0.0 ? colors::kAmberSoft : colors::kGreenSoft);
        D2D1_COLOR_F pfg = (delta > 1.5) ? colors::kRed     : (delta > 0.0 ? colors::kAmber     : colors::kGreen);
        wchar_t dtxt[32];
        swprintf_s(dtxt, L"%+.1f °C", delta);
        DrawPill(D2D1::RectF(x + w - 154.0f, y + 16.0f, x + w - 72.0f, y + 40.0f), dtxt, pbg, pfg);
    }
    DrawToggle(x + w - 60.0f, y + 16.0f, "palm_en", draft_cfg_.palm_target.enabled, [this]() {
        draft_cfg_.palm_target.enabled = !draft_cfg_.palm_target.enabled;
        MarkDirty();
    });

    // Target temperature slider (20.0 .. 40.0 C, 0.5 C step) + quick buttons
    rt_->DrawText(L"Target Temp (20–40 °C)", 22, font_body_bold_.Get(),
                  D2D1::RectF(x + 16.0f, y + 66.0f, x + 190.0f, y + 86.0f), br_pri.Get());
    DrawSlider(D2D1::RectF(x + 190.0f, y + 60.0f, x + w - 210.0f, y + 90.0f),
               "palm_target_c", draft_cfg_.palm_target.target_c, kPalmTargetMinC, kPalmTargetMaxC, 0.5,
               FmtFloat(draft_cfg_.palm_target.target_c, 1, L" °C"),
               [this](double v) {
                   draft_cfg_.palm_target.target_c = std::round(v * 2.0) / 2.0;
                   MarkDirty();
               });
    const double qtemps[] = {25.0, 30.0, 35.0, 40.0};
    for (int qi = 0; qi < 4; ++qi) {
        float qx = x + w - 202.0f + qi * 48.0f;
        wchar_t qlbl[16];
        swprintf_s(qlbl, L"%.0f°", qtemps[qi]);
        double qt = qtemps[qi];
        bool is_sel = (std::abs(draft_cfg_.palm_target.target_c - qt) < 0.05);
        DrawButton(D2D1::RectF(qx, y + 62.0f, qx + 44.0f, y + 88.0f),
                   "palm_q_" + std::to_string(qi), qlbl, is_sel, true, [this, qt]() {
                       draft_cfg_.palm_target.target_c = qt;
                       draft_cfg_.palm_target.enabled = true;
                       MarkDirty();
                   });
    }

    // Palm sensor source
    rt_->DrawText(L"Palm Sensor", 11, font_small_.Get(),
                  D2D1::RectF(x + 16.0f, y + 106.0f, x + 130.0f, y + 126.0f), br_sub.Get());
    DrawSegmented(x + 130.0f, y + 100.0f, w - 146.0f, 30.0f, "palm_sens",
                  {L"Auto Palm/Skin", L"Chassis Avg", L"Chassis Peak", L"Battery Skin"},
                  static_cast<int>(draft_cfg_.palm_target.sensor_mode),
                  [this](int idx) {
                      draft_cfg_.palm_target.sensor_mode = static_cast<PalmSensorMode>(idx);
                      MarkDirty();
                  });

    // Hysteresis slider
    rt_->DrawText(L"Deadband Hysteresis", 19, font_small_.Get(),
                  D2D1::RectF(x + 16.0f, y + 144.0f, x + 170.0f, y + 164.0f), br_sub.Get());
    DrawSlider(D2D1::RectF(x + 174.0f, y + 138.0f, x + w - 16.0f, y + 168.0f),
               "palm_hyst", draft_cfg_.palm_target.hysteresis_c, 0.5, 3.0, 0.5,
               FmtFloat(draft_cfg_.palm_target.hysteresis_c, 1, L" °C"),
               [this](double v) {
                   draft_cfg_.palm_target.hysteresis_c = std::round(v * 2.0) / 2.0;
                   MarkDirty();
               });

    // Allow CPU/GPU TDP throttling toggle
    rt_->DrawText(L"Allow CPU/GPU Clock & EC TDP Scaling to Hold Target", 51, font_body_.Get(),
                  D2D1::RectF(x + 16.0f, y + 180.0f, x + w - 80.0f, y + 200.0f), br_pri.Get());
    DrawToggle(x + w - 60.0f, y + 178.0f, "palm_throt", draft_cfg_.palm_target.throttle_enabled, [this]() {
        draft_cfg_.palm_target.throttle_enabled = !draft_cfg_.palm_target.throttle_enabled;
        MarkDirty();
    });
    y += 232.0f;

    // 2. SAM EC Profile & Fan Override Card
    DrawSectionHeader(x, y, w, L"Surface SAM Embedded Controller (EC)",
                      L"Controls SAM TMP thermal envelope (TC=0x03/CID=0x03) and decoupled FAN tier (TC=0x05/CID=0x0E) via SurfaceSerialHubDriver.");
    D2D1_RECT_F ec_card = D2D1::RectF(x, y, x + w, y + 136.0f);
    DrawCard(ec_card);

    rt_->DrawText(L"EC Thermal & Performance Profile", 32, font_body_bold_.Get(),
                  D2D1::RectF(x + 16.0f, y + 14.0f, x + 320.0f, y + 34.0f), br_pri.Get());
    int prof_idx = 1;
    if (draft_cfg_.ec.profile == EcProfile::LowPower) prof_idx = 0;
    else if (draft_cfg_.ec.profile == EcProfile::Normal) prof_idx = 1;
    else if (draft_cfg_.ec.profile == EcProfile::BetterPerformance) prof_idx = 2;
    else if (draft_cfg_.ec.profile == EcProfile::BestPerformance) prof_idx = 3;

    DrawSegmented(x + 16.0f, y + 36.0f, w - 32.0f, 32.0f, "ec_prof",
                  {L"Low Power", L"Balanced", L"Better Performance", L"Best Performance"}, prof_idx,
                  [this](int idx) {
                      const EcProfile map[] = {EcProfile::LowPower, EcProfile::Normal, EcProfile::BetterPerformance, EcProfile::BestPerformance};
                      draft_cfg_.ec.profile = map[idx];
                      draft_cfg_.preset = "custom";
                      MarkDirty();
                  });

    rt_->DrawText(L"Static EC Fan Mode (Full Speed forces SAM CID 0x0B direct RPM floor + uncaps sones)", 83, font_body_bold_.Get(),
                  D2D1::RectF(x + 16.0f, y + 76.0f, x + w - 16.0f, y + 96.0f), br_pri.Get());
    DrawSegmented(x + 16.0f, y + 96.0f, w - 32.0f, 30.0f, "ec_fan",
                  {L"Linked", L"Quiet (1)", L"Normal (2)", L"High (3)", L"Max (4)", L"Full Speed"},
                  static_cast<int>(draft_cfg_.ec.fan_mode),
                  [this](int idx) {
                      draft_cfg_.ec.fan_mode = static_cast<EcFanMode>(idx);
                      draft_cfg_.preset = "custom";
                      MarkDirty();
                  });
    y += 154.0f;

    // 3. Dynamic Thermal Curve Controller
    DrawSectionHeader(x, y, w, L"Dynamic Thermal & Fan Curve Controller",
                      L"Drag points to shape response • Double-click to add point • Right-click a point to delete.");
    D2D1_RECT_F cc_card = D2D1::RectF(x, y, x + w, y + 178.0f);
    DrawCard(cc_card);

    rt_->DrawText(L"Enable Custom Thermal Fan Curve", 31, font_body_bold_.Get(),
                  D2D1::RectF(x + 16.0f, y + 14.0f, x + 360.0f, y + 34.0f), br_pri.Get());
    std::wstring cstat = snap_.curve_status.active
        ? (L"Active: " + FmtFloat(snap_.curve_status.sensor_temp_c, 1, L"°C → ") + ToWide(snap_.curve_status.fan_tier_name) + L" (" + std::to_wstring(snap_.curve_status.clock_scale_pct) + L"% clk)")
        : L"Inactive — using static EC fan setting";
    rt_->DrawText(cstat.c_str(), static_cast<UINT32>(cstat.size()), font_small_.Get(),
                  D2D1::RectF(x + 16.0f, y + 34.0f, x + w - 80.0f, y + 52.0f), br_sub.Get());
    DrawToggle(x + w - 60.0f, y + 18.0f, "curve_en", draft_cfg_.curve.enabled, [this]() {
        draft_cfg_.curve.enabled = !draft_cfg_.curve.enabled;
        draft_cfg_.preset = "custom";
        MarkDirty();
    });

    // Sensor source
    rt_->DrawText(L"Sensor Source", 13, font_body_bold_.Get(),
                  D2D1::RectF(x + 16.0f, y + 60.0f, x + 150.0f, y + 82.0f), br_pri.Get());
    DrawSegmented(x + 150.0f, y + 56.0f, w - 166.0f, 30.0f, "curve_sens",
                  {L"SoC Peak (ACPI)", L"Blackwell GPU", L"SAM Chassis Peak"},
                  static_cast<int>(draft_cfg_.curve.sensor),
                  [this](int idx) {
                      draft_cfg_.curve.sensor = static_cast<CurveSensor>(idx);
                      MarkDirty();
                  });

    // Hysteresis slider
    rt_->DrawText(L"Cooldown Hysteresis", 19, font_body_bold_.Get(),
                  D2D1::RectF(x + 16.0f, y + 100.0f, x + 170.0f, y + 122.0f), br_pri.Get());
    DrawSlider(D2D1::RectF(x + 174.0f, y + 96.0f, x + w - 16.0f, y + 126.0f),
               "curve_hyst", draft_cfg_.curve.hysteresis_c, 0.5, 10.0, 0.5,
               FmtFloat(draft_cfg_.curve.hysteresis_c, 1, L" °C"),
               [this](double v) {
                   draft_cfg_.curve.hysteresis_c = std::round(v * 2.0) / 2.0;
                   MarkDirty();
               });

    // Curve & Telemetry Refresh Rate (0.5 .. 10.0 s) + quick presets
    rt_->DrawText(L"Curve Refresh Rate", 18, font_body_bold_.Get(),
                  D2D1::RectF(x + 16.0f, y + 140.0f, x + 170.0f, y + 162.0f), br_pri.Get());
    DrawSlider(D2D1::RectF(x + 174.0f, y + 136.0f, x + w - 210.0f, y + 166.0f),
               "curve_refresh", draft_cfg_.curve.poll_interval_s, 0.5, 10.0, 0.5,
               FmtFloat(draft_cfg_.curve.poll_interval_s, 1, L" s"),
               [this](double v) {
                   draft_cfg_.curve.poll_interval_s = std::round(v * 2.0) / 2.0;
                   MarkDirty();
               });
    const double qrates[] = {0.5, 1.0, 2.0, 5.0};
    for (int qi = 0; qi < 4; ++qi) {
        float qx = x + w - 202.0f + qi * 48.0f;
        wchar_t qlbl[16];
        if (qrates[qi] < 1.0) swprintf_s(qlbl, L"%.1fs", qrates[qi]);
        else                  swprintf_s(qlbl, L"%.0fs", qrates[qi]);
        double qr = qrates[qi];
        bool sel = (std::abs(draft_cfg_.curve.poll_interval_s - qr) < 0.05);
        DrawButton(D2D1::RectF(qx, y + 138.0f, qx + 44.0f, y + 164.0f),
                   "curve_rq_" + std::to_string(qi), qlbl, sel, true, [this, qr]() {
                       draft_cfg_.curve.poll_interval_s = qr;
                       MarkDirty();
                   });
    }
    y += 190.0f;

    // Fan Curve Editor Card
    D2D1_RECT_F fc_card = D2D1::RectF(x, y, x + w, y + 252.0f);
    DrawCard(fc_card);
    rt_->DrawText(L"EC Fan Tier Curve (Temperature °C → Quiet / Normal / High / Max)", 64, font_body_bold_.Get(),
                  D2D1::RectF(x + 14.0f, y + 10.0f, x + w - 120.0f, y + 30.0f), br_pri.Get());
    DrawButton(D2D1::RectF(x + w - 104.0f, y + 8.0f, x + w - 12.0f, y + 32.0f), "rst_fcurve", L"Reset", false, true, [this]() {
        auto def = MakeDefaultConfig();
        draft_cfg_.curve.fan_points = def.curve.fan_points;
        fan_curve_.SetPoints(def.curve.fan_points);
        MarkDirty();
    });
    fan_curve_.SetEnabled(draft_cfg_.curve.enabled);
    fan_curve_.SetBounds(D2D1::RectF(x + 10.0f, y + 36.0f, x + w - 10.0f, y + 244.0f));
    fan_curve_.Render(rt_.Get(), font_small_.Get(), font_body_bold_.Get());
    y += 264.0f;

    // Clock Curve Editor Card
    D2D1_RECT_F clkc_card = D2D1::RectF(x, y, x + w, y + 256.0f);
    DrawCard(clkc_card);
    rt_->DrawText(L"Thermal Clock-Scaling Curve (Temperature °C → 40%–100% CPU/GPU Cap)", 67, font_body_bold_.Get(),
                  D2D1::RectF(x + 14.0f, y + 12.0f, x + w - 180.0f, y + 32.0f), br_pri.Get());
    DrawToggle(x + w - 166.0f, y + 10.0f, "clk_curve_en", draft_cfg_.curve.clock_curve_enabled, [this]() {
        draft_cfg_.curve.clock_curve_enabled = !draft_cfg_.curve.clock_curve_enabled;
        MarkDirty();
    });
    DrawButton(D2D1::RectF(x + w - 104.0f, y + 8.0f, x + w - 12.0f, y + 32.0f), "rst_ccurve", L"Reset", false, true, [this]() {
        auto def = MakeDefaultConfig();
        draft_cfg_.curve.clock_points = def.curve.clock_points;
        clock_curve_.SetPoints(def.curve.clock_points);
        MarkDirty();
    });
    clock_curve_.SetEnabled(draft_cfg_.curve.enabled && draft_cfg_.curve.clock_curve_enabled);
    clock_curve_.SetBounds(D2D1::RectF(x + 10.0f, y + 40.0f, x + w - 10.0f, y + 248.0f));
    clock_curve_.Render(rt_.Get(), font_small_.Get(), font_body_bold_.Get());
    y += 272.0f;

    // Live Thermal Sensors Table (SAM chassis + ACPI SoC)
    DrawSectionHeader(x, y, w, L"Live Thermal & Fan Telemetry",
                      L"Surface SAM chassis/VRM sensors (TC=0x03) and ACPI SoC thermal zones.");

    std::vector<std::pair<std::wstring, double>> all_sensors;
    for (const auto& s : snap_.sam_sensors) {
        all_sensors.emplace_back(L"SAM #" + std::to_wstring(s.channel) + L" " + ToWide(s.name), s.temp_c);
    }
    for (const auto& z : snap_.soc_zones) {
        all_sensors.emplace_back(ToWide(z.label), z.temp_c);
    }
    if (snap_.gpu.available) {
        all_sensors.emplace_back(L"Blackwell GB20B GPU", snap_.gpu.temp_c);
    }

    int cols = 3;
    float sgap = 10.0f;
    float scw = (w - sgap * (cols - 1)) / cols;
    float sch = 42.0f;
    if (all_sensors.empty()) {
        D2D1_RECT_F er = D2D1::RectF(x, y, x + w, y + 44.0f);
        DrawCard(er);
        rt_->DrawText(L"No thermal sensors reported yet (elevate to Admin for SAM chassis sensors).", 75,
                      font_small_.Get(), D2D1::RectF(x + 14.0f, y + 14.0f, x + w - 14.0f, y + 34.0f), br_sub.Get());
        y += 54.0f;
    } else {
        for (size_t i = 0; i < all_sensors.size(); ++i) {
            int r_idx = static_cast<int>(i) / cols;
            int c_idx = static_cast<int>(i) % cols;
            float sx = x + c_idx * (scw + sgap);
            float sy = y + r_idx * (sch + 8.0f);
            D2D1_RECT_F sr = D2D1::RectF(sx, sy, sx + scw, sy + sch);
            DrawCard(sr);
            rt_->DrawText(all_sensors[i].first.c_str(), static_cast<UINT32>(all_sensors[i].first.size()),
                          font_small_.Get(), D2D1::RectF(sx + 12.0f, sy + 13.0f, sx + scw - 68.0f, sy + 32.0f), br_sub.Get());
            double t = all_sensors[i].second;
            D2D1_COLOR_F tc = (t >= 80.0) ? colors::kRed : (t >= 65.0 ? colors::kAmber : colors::kGreen);
            ComPtr<ID2D1SolidColorBrush> br_t;
            rt_->CreateSolidColorBrush(tc, &br_t);
            std::wstring tv = FmtFloat(t, 1, L" °C");
            font_mono_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
            rt_->DrawText(tv.c_str(), static_cast<UINT32>(tv.size()), font_mono_.Get(),
                          D2D1::RectF(sx + scw - 74.0f, sy + 13.0f, sx + scw - 12.0f, sy + 32.0f), br_t.Get());
            font_mono_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        }
        int rows = static_cast<int>((all_sensors.size() + cols - 1) / cols);
        y += rows * (sch + 8.0f) + 12.0f;
    }

    return y;
}

// ---------------- Page 3: CPU & GPU ----------------

float MainWindow::RenderCpuGpuPage(float x, float y, float w) {
    ComPtr<ID2D1SolidColorBrush> br_pri, br_sub;
    rt_->CreateSolidColorBrush(colors::kTextPrimary, &br_pri);
    rt_->CreateSolidColorBrush(colors::kTextSecondary, &br_sub);

    // CPU General Card
    DrawSectionHeader(x, y, w, L"NVIDIA N1X CPU — Windows ACPI CPPC Control",
                      L"20 ARM64 cores: 10× Cortex-X925 P-Cores (1.38–4.00 GHz) + 10× Cortex-A725 E-Cores (0.34–2.81 GHz).");
    D2D1_RECT_F cg = D2D1::RectF(x, y, x + w, y + 126.0f);
    DrawCard(cg);

    std::wstring ov = L"Windows Power Overlay: " + ToWide(snap_.cpu.power_overlay) +
                      L"   •   Total CPU Usage: " + FmtFloat(snap_.cpu.util_pct, 1, L"%");
    rt_->DrawText(ov.c_str(), static_cast<UINT32>(ov.size()), font_body_bold_.Get(),
                  D2D1::RectF(x + 16.0f, y + 14.0f, x + w - 16.0f, y + 34.0f), br_pri.Get());

    rt_->DrawText(L"Energy Performance Preference (0=Perf, 100=Eff)", 47, font_small_.Get(),
                  D2D1::RectF(x + 16.0f, y + 46.0f, x + 310.0f, y + 66.0f), br_sub.Get());
    DrawSlider(D2D1::RectF(x + 310.0f, y + 40.0f, x + w - 16.0f, y + 70.0f),
               "cpu_epp", draft_cfg_.cpu.epp_pct, 0, 100, 5,
               std::to_wstring(draft_cfg_.cpu.epp_pct) + L" %",
               [this](double v) {
                   draft_cfg_.cpu.epp_pct = static_cast<int>(std::lround(v));
                   draft_cfg_.preset = "custom";
                   MarkDirty();
               });

    rt_->DrawText(L"Boost Mode", 10, font_small_.Get(),
                  D2D1::RectF(x + 16.0f, y + 86.0f, x + 130.0f, y + 106.0f), br_sub.Get());
    int bm_sel = std::clamp(draft_cfg_.cpu.boost_mode, 0, 4);
    DrawSegmented(x + 130.0f, y + 80.0f, w - 146.0f, 30.0f, "cpu_boost",
                  {L"Disabled", L"Enabled", L"Aggressive", L"Eff. Enabled", L"Eff. Aggressive"}, bm_sel,
                  [this](int idx) {
                      draft_cfg_.cpu.boost_mode = idx;
                      draft_cfg_.preset = "custom";
                      MarkDirty();
                  });
    y += 142.0f;

    // P-Core Cluster Card
    D2D1_RECT_F pc = D2D1::RectF(x, y, x + w, y + 122.0f);
    DrawCard(pc);
    std::wstring plive = L"Cortex-X925 Performance Cluster (" + std::to_wstring(snap_.cpu.pcores.count) +
                         L" cores)  —  Avg " + std::to_wstring(snap_.cpu.pcores.cur_avg_mhz) +
                         L" MHz  •  Peak " + std::to_wstring(snap_.cpu.pcores.cur_max_mhz) + L" MHz";
    rt_->DrawText(plive.c_str(), static_cast<UINT32>(plive.size()), font_body_bold_.Get(),
                  D2D1::RectF(x + 16.0f, y + 14.0f, x + w - 16.0f, y + 34.0f), br_pri.Get());

    rt_->DrawText(L"P-Core Min Frequency", 20, font_small_.Get(), D2D1::RectF(x + 16.0f, y + 48.0f, x + 180.0f, y + 68.0f), br_sub.Get());
    DrawSlider(D2D1::RectF(x + 184.0f, y + 42.0f, x + w - 16.0f, y + 72.0f),
               "p_min", draft_cfg_.cpu.pcore_min_mhz, kPCoreHwMinMhz, kPCoreHwMaxMhz, 50,
               std::to_wstring(draft_cfg_.cpu.pcore_min_mhz) + L" MHz",
               [this](double v) {
                   draft_cfg_.cpu.pcore_min_mhz = static_cast<int>(std::lround(v));
                   if (draft_cfg_.cpu.pcore_min_mhz > draft_cfg_.cpu.pcore_max_mhz) draft_cfg_.cpu.pcore_max_mhz = draft_cfg_.cpu.pcore_min_mhz;
                   draft_cfg_.preset = "custom";
                   MarkDirty();
               });

    rt_->DrawText(L"P-Core Max Cap", 14, font_small_.Get(), D2D1::RectF(x + 16.0f, y + 84.0f, x + 180.0f, y + 104.0f), br_sub.Get());
    DrawSlider(D2D1::RectF(x + 184.0f, y + 78.0f, x + w - 16.0f, y + 108.0f),
               "p_max", draft_cfg_.cpu.pcore_max_mhz, kPCoreHwMinMhz, kPCoreHwMaxMhz, 50,
               std::to_wstring(draft_cfg_.cpu.pcore_max_mhz) + L" MHz",
               [this](double v) {
                   draft_cfg_.cpu.pcore_max_mhz = static_cast<int>(std::lround(v));
                   if (draft_cfg_.cpu.pcore_max_mhz < draft_cfg_.cpu.pcore_min_mhz) draft_cfg_.cpu.pcore_min_mhz = draft_cfg_.cpu.pcore_max_mhz;
                   draft_cfg_.preset = "custom";
                   MarkDirty();
               });
    y += 136.0f;

    // E-Core Cluster Card
    D2D1_RECT_F ec = D2D1::RectF(x, y, x + w, y + 122.0f);
    DrawCard(ec);
    std::wstring elive = L"Cortex-A725 Efficiency Cluster (" + std::to_wstring(snap_.cpu.ecores.count) +
                         L" cores)  —  Avg " + std::to_wstring(snap_.cpu.ecores.cur_avg_mhz) +
                         L" MHz  •  Peak " + std::to_wstring(snap_.cpu.ecores.cur_max_mhz) + L" MHz";
    rt_->DrawText(elive.c_str(), static_cast<UINT32>(elive.size()), font_body_bold_.Get(),
                  D2D1::RectF(x + 16.0f, y + 14.0f, x + w - 16.0f, y + 34.0f), br_pri.Get());

    rt_->DrawText(L"E-Core Min Frequency", 20, font_small_.Get(), D2D1::RectF(x + 16.0f, y + 48.0f, x + 180.0f, y + 68.0f), br_sub.Get());
    DrawSlider(D2D1::RectF(x + 184.0f, y + 42.0f, x + w - 16.0f, y + 72.0f),
               "e_min", draft_cfg_.cpu.ecore_min_mhz, kECoreHwMinMhz, kECoreHwMaxMhz, 50,
               std::to_wstring(draft_cfg_.cpu.ecore_min_mhz) + L" MHz",
               [this](double v) {
                   draft_cfg_.cpu.ecore_min_mhz = static_cast<int>(std::lround(v));
                   if (draft_cfg_.cpu.ecore_min_mhz > draft_cfg_.cpu.ecore_max_mhz) draft_cfg_.cpu.ecore_max_mhz = draft_cfg_.cpu.ecore_min_mhz;
                   draft_cfg_.preset = "custom";
                   MarkDirty();
               });

    rt_->DrawText(L"E-Core Max Cap", 14, font_small_.Get(), D2D1::RectF(x + 16.0f, y + 84.0f, x + 180.0f, y + 104.0f), br_sub.Get());
    DrawSlider(D2D1::RectF(x + 184.0f, y + 78.0f, x + w - 16.0f, y + 108.0f),
               "e_max", draft_cfg_.cpu.ecore_max_mhz, kECoreHwMinMhz, kECoreHwMaxMhz, 50,
               std::to_wstring(draft_cfg_.cpu.ecore_max_mhz) + L" MHz",
               [this](double v) {
                   draft_cfg_.cpu.ecore_max_mhz = static_cast<int>(std::lround(v));
                   if (draft_cfg_.cpu.ecore_max_mhz < draft_cfg_.cpu.ecore_min_mhz) draft_cfg_.cpu.ecore_min_mhz = draft_cfg_.cpu.ecore_max_mhz;
                   draft_cfg_.preset = "custom";
                   MarkDirty();
               });
    y += 144.0f;

    // Blackwell GB20B GPU Card
    DrawSectionHeader(x, y, w, L"NVIDIA Blackwell GB20B iGPU (10DE:2E03)",
                      snap_.gpu.using_nvml ? L"Direct native nvml.dll telemetry & clock locking (300–3003 MHz)."
                                           : L"nvidia-smi fallback telemetry & clock locking (300–3003 MHz).");
    D2D1_RECT_F gc = D2D1::RectF(x, y, x + w, y + 158.0f);
    DrawCard(gc);

    std::wstring glive = ToWide(snap_.gpu.name) + L"  •  " + FmtFloat(snap_.gpu.temp_c, 1, L"°C") +
                         L"  •  " + FmtFloat(snap_.gpu.power_w, 2, L" W") +
                         L"  •  " + std::to_wstring(snap_.gpu.gfx_mhz) + L" MHz  •  " +
                         std::to_wstring(snap_.gpu.util_pct) + L"%  •  " + ToWide(snap_.gpu.pstate);
    rt_->DrawText(glive.c_str(), static_cast<UINT32>(glive.size()), font_body_bold_.Get(),
                  D2D1::RectF(x + 16.0f, y + 14.0f, x + w - 16.0f, y + 34.0f), br_pri.Get());

    rt_->DrawText(L"Lock GPU Graphics Clock Range", 29, font_body_.Get(),
                  D2D1::RectF(x + 16.0f, y + 46.0f, x + 320.0f, y + 68.0f), br_pri.Get());
    DrawToggle(x + w - 60.0f, y + 44.0f, "gpu_lock", draft_cfg_.gpu.clock_lock_enabled, [this]() {
        draft_cfg_.gpu.clock_lock_enabled = !draft_cfg_.gpu.clock_lock_enabled;
        draft_cfg_.preset = "custom";
        MarkDirty();
    });

    rt_->DrawText(L"GPU Min Clock", 13, font_small_.Get(), D2D1::RectF(x + 16.0f, y + 84.0f, x + 180.0f, y + 104.0f), br_sub.Get());
    DrawSlider(D2D1::RectF(x + 184.0f, y + 78.0f, x + w - 16.0f, y + 108.0f),
               "g_min", draft_cfg_.gpu.min_mhz, kGpuHwMinMhz, kGpuHwMaxMhz, 50,
               std::to_wstring(draft_cfg_.gpu.min_mhz) + L" MHz",
               [this](double v) {
                   draft_cfg_.gpu.min_mhz = static_cast<int>(std::lround(v));
                   if (draft_cfg_.gpu.min_mhz > draft_cfg_.gpu.max_mhz) draft_cfg_.gpu.max_mhz = draft_cfg_.gpu.min_mhz;
                   draft_cfg_.preset = "custom";
                   MarkDirty();
               });

    rt_->DrawText(L"GPU Max Clock", 13, font_small_.Get(), D2D1::RectF(x + 16.0f, y + 120.0f, x + 180.0f, y + 140.0f), br_sub.Get());
    DrawSlider(D2D1::RectF(x + 184.0f, y + 114.0f, x + w - 16.0f, y + 144.0f),
               "g_max", draft_cfg_.gpu.max_mhz, kGpuHwMinMhz, kGpuHwMaxMhz, 50,
               std::to_wstring(draft_cfg_.gpu.max_mhz) + L" MHz",
               [this](double v) {
                   draft_cfg_.gpu.max_mhz = static_cast<int>(std::lround(v));
                   if (draft_cfg_.gpu.max_mhz < draft_cfg_.gpu.min_mhz) draft_cfg_.gpu.min_mhz = draft_cfg_.gpu.max_mhz;
                   draft_cfg_.preset = "custom";
                   MarkDirty();
               });
    y += 172.0f;
    return y;
}

// ---------------- Page 4: Battery & PD Status Monitor ----------------

float MainWindow::RenderBatteryPdPage(float x, float y, float w) {
    ComPtr<ID2D1SolidColorBrush> br_pri, br_sub, br_grn, br_acc;
    rt_->CreateSolidColorBrush(colors::kTextPrimary, &br_pri);
    rt_->CreateSolidColorBrush(colors::kTextSecondary, &br_sub);
    rt_->CreateSolidColorBrush(colors::kGreen, &br_grn);
    rt_->CreateSolidColorBrush(colors::kAccent, &br_acc);

    // 1. Surface SAM Smart Charging
    DrawSectionHeader(x, y, w, L"Surface SAM Smart Charging (BAT1)",
                      L"Hardware-enforced charge threshold stored in SAM EC (TC=0x02, CID=0x09/0x0A).");
    D2D1_RECT_F bc = D2D1::RectF(x, y, x + w, y + 138.0f);
    DrawCard(bc);

    rt_->DrawText(L"Charging Mode", 13, font_body_bold_.Get(),
                  D2D1::RectF(x + 16.0f, y + 16.0f, x + 180.0f, y + 36.0f), br_pri.Get());
    DrawSegmented(x + 180.0f, y + 12.0f, w - 196.0f, 30.0f, "bat_mode",
                  {L"Adaptive (100%)", L"Custom Charge Limit"},
                  draft_cfg_.battery.charge_mode == ChargeMode::Custom ? 1 : 0,
                  [this](int idx) {
                      draft_cfg_.battery.charge_mode = (idx == 1) ? ChargeMode::Custom : ChargeMode::Adaptive;
                      if (idx == 0) draft_cfg_.battery.charge_limit = 100;
                      else if (draft_cfg_.battery.charge_limit >= 100) draft_cfg_.battery.charge_limit = 80;
                      MarkDirty();
                  });

    rt_->DrawText(L"Charge End Threshold", 20, font_small_.Get(),
                  D2D1::RectF(x + 16.0f, y + 58.0f, x + 180.0f, y + 78.0f), br_sub.Get());
    DrawSlider(D2D1::RectF(x + 184.0f, y + 52.0f, x + w - 134.0f, y + 82.0f),
               "bat_lim", draft_cfg_.battery.charge_limit, 50, 100, 5,
               std::to_wstring(draft_cfg_.battery.charge_limit) + L" %",
               [this](double v) {
                   int lim = static_cast<int>(std::lround(v / 5.0) * 5);
                   draft_cfg_.battery.charge_limit = lim;
                   draft_cfg_.battery.charge_mode = (lim >= 100) ? ChargeMode::Adaptive : ChargeMode::Custom;
                   MarkDirty();
               });
    DrawButton(D2D1::RectF(x + w - 124.0f, y + 54.0f, x + w - 72.0f, y + 80.0f), "bat_80", L"80%", false, true, [this]() {
        draft_cfg_.battery.charge_mode = ChargeMode::Custom;
        draft_cfg_.battery.charge_limit = 80;
        MarkDirty();
    });
    DrawButton(D2D1::RectF(x + w - 66.0f, y + 54.0f, x + w - 12.0f, y + 80.0f), "bat_100", L"100%", false, true, [this]() {
        draft_cfg_.battery.charge_mode = ChargeMode::Adaptive;
        draft_cfg_.battery.charge_limit = 100;
        MarkDirty();
    });

    std::wstring bstat = L"Status: " + ToWide(snap_.battery.status) + L" (" + std::to_wstring(snap_.battery.capacity_pct) + L"%)" +
                         L"  •  " + FmtFloat(snap_.battery.energy_now_wh, 1, L" / ") + FmtFloat(snap_.battery.energy_full_wh, 1, L" Wh") +
                         L" (Design " + FmtFloat(snap_.battery.energy_design_wh, 1, L" Wh") + L")" +
                         L"  •  Health " + FmtFloat(snap_.battery.health_pct, 1, L"%") +
                         L"  •  Cycles: " + std::to_wstring(snap_.battery.cycle_count) +
                         L"  •  " + FmtFloat(snap_.battery.voltage_v, 2, L" V");
    rt_->DrawText(bstat.c_str(), static_cast<UINT32>(bstat.size()), font_small_.Get(),
                  D2D1::RectF(x + 16.0f, y + 102.0f, x + w - 16.0f, y + 124.0f), br_sub.Get());
    y += 156.0f;

    // 2. USB-C PD Status Monitor (SAM Adapter Telemetry + UCSI Ports)
    DrawSectionHeader(x, y, w, L"USB-C Power Delivery (PD) Status Monitor",
                      L"Real-time SAM adapter/charger rating (ARTG/EXT_INFO), UCSI Type-C ports (045E:0C97), EMI rails & USB4.");

    // PD Summary Strip (4 mini KPI cards)
    float gap = 10.0f;
    float pw = (w - gap * 3.0f) / 4.0f;
    float ph = 72.0f;
    auto draw_pd_kpi = [&](int idx, const wchar_t* lbl, const std::wstring& val, D2D1_COLOR_F col) {
        D2D1_RECT_F r = D2D1::RectF(x + idx * (pw + gap), y, x + idx * (pw + gap) + pw, y + ph);
        DrawCard(r);
        ComPtr<ID2D1SolidColorBrush> br_v;
        rt_->CreateSolidColorBrush(col, &br_v);
        rt_->DrawText(lbl, static_cast<UINT32>(wcslen(lbl)), font_small_.Get(),
                      D2D1::RectF(r.left + 12.0f, r.top + 10.0f, r.right - 8.0f, r.top + 26.0f), br_sub.Get());
        rt_->DrawText(val.c_str(), static_cast<UINT32>(val.size()), font_title_.Get(),
                      D2D1::RectF(r.left + 12.0f, r.top + 32.0f, r.right - 8.0f, r.bottom - 10.0f), br_v.Get());
    };

    draw_pd_kpi(0, L"USB-C AC Source", snap_.battery.ac_online ? L"Online (AC)" : L"Battery",
                snap_.battery.ac_online ? colors::kGreen : colors::kAmber);
    draw_pd_kpi(1, L"PD Adapter Rating", snap_.pd.adapter_rating_w > 0.0 ? FmtFloat(snap_.pd.adapter_rating_w, 1, L" W") : L"—",
                colors::kAccent);
    draw_pd_kpi(2, L"Charge Rail (SAM)", snap_.pd.charge_voltage_v > 0.0
                ? (FmtFloat(snap_.pd.charge_voltage_v, 2, L"V / ") + FmtFloat(snap_.pd.charge_current_a, 2, L"A"))
                : FmtFloat(snap_.battery.power_w, 2, L" W"),
                colors::kTextPrimary);
    draw_pd_kpi(3, L"Battery Temp Max", snap_.pd.bat_temp_max_c > 0.0 ? FmtFloat(snap_.pd.bat_temp_max_c, 1, L" °C") : L"—",
                colors::kTextPrimary);
    y += ph + 14.0f;

    // UCSI Ports Card
    float ucsi_h = 66.0f + static_cast<float>(snap_.pd.ports.size()) * 62.0f;
    D2D1_RECT_F uc = D2D1::RectF(x, y, x + w, y + ucsi_h);
    DrawCard(uc);

    wchar_t ucsi_hdr[128];
    swprintf_s(ucsi_hdr, L"UCSI PPM Mailbox (v%X.%X.%X  •  CCI=0x%08X)",
               (snap_.pd.ucsi_version >> 8) & 0xFF, (snap_.pd.ucsi_version >> 4) & 0xF,
               snap_.pd.ucsi_version & 0xF, snap_.pd.ucsi_last_cci);
    rt_->DrawText(ucsi_hdr, static_cast<UINT32>(wcslen(ucsi_hdr)), font_body_bold_.Get(),
                  D2D1::RectF(x + 16.0f, y + 12.0f, x + w - 190.0f, y + 32.0f), br_pri.Get());
    std::wstring unote = ToWide(snap_.pd.ucsi_note);
    rt_->DrawText(unote.c_str(), static_cast<UINT32>(unote.size()), font_small_.Get(),
                  D2D1::RectF(x + 16.0f, y + 34.0f, x + w - 190.0f, y + 52.0f), br_sub.Get());

    DrawButton(D2D1::RectF(x + w - 178.0f, y + 14.0f, x + w - 14.0f, y + 46.0f),
               "pd_query_ucsi", L"Query UCSI Ports", true, snap_.system.sam_connected, [this]() {
                   std::string msg;
                   bool ok = controller_.QueryUcsiPortsActive(msg);
                   snap_ = controller_.PollOnceNow(false);
                   ShowToast(ToWide(msg), !ok);
               });

    float py = y + 60.0f;
    for (const auto& pt : snap_.pd.ports) {
        D2D1_RECT_F pr = D2D1::RectF(x + 14.0f, py, x + w - 14.0f, py + 54.0f);
        ComPtr<ID2D1SolidColorBrush> br_pbg, br_pbr;
        rt_->CreateSolidColorBrush(HexColor(0x131722), &br_pbg);
        rt_->CreateSolidColorBrush(pt.connected ? colors::kGreen : colors::kBorder, &br_pbr);
        rt_->FillRoundedRectangle(D2D1::RoundedRect(pr, 7.0f, 7.0f), br_pbg.Get());
        rt_->DrawRoundedRectangle(D2D1::RoundedRect(pr, 7.0f, 7.0f), br_pbr.Get(), 1.0f);

        std::wstring ptitle = L"USB-C Port " + std::to_wstring(pt.port_index) + L"  —  " +
                              (pt.connected ? L"Connected" : (pt.queried ? L"Empty" : L"Standby (Click Query UCSI Ports)"));
        rt_->DrawText(ptitle.c_str(), static_cast<UINT32>(ptitle.size()), font_body_bold_.Get(),
                      D2D1::RectF(pr.left + 12.0f, pr.top + 8.0f, pr.right - 140.0f, pr.top + 26.0f), br_pri.Get());

        std::wstring psub = L"Mode: " + ToWide(pt.power_op_mode) + L"  •  Role: " + ToWide(pt.power_direction) +
                            L"  •  Partner: " + ToWide(pt.partner_type);
        if (!pt.partner_pdos.empty()) {
            psub += L"  •  PDOs: ";
            for (size_t k = 0; k < std::min<size_t>(pt.partner_pdos.size(), 4); ++k) {
                if (k > 0) psub += L", ";
                psub += FmtFloat(pt.partner_pdos[k].max_v, 0, L"V/") + FmtFloat(pt.partner_pdos[k].max_a, 1, L"A");
            }
        }
        rt_->DrawText(psub.c_str(), static_cast<UINT32>(psub.size()), font_small_.Get(),
                      D2D1::RectF(pr.left + 12.0f, pr.top + 29.0f, pr.right - 140.0f, pr.bottom - 6.0f), br_sub.Get());

        if (pt.negotiated_w > 0.0) {
            std::wstring pwr = FmtFloat(pt.negotiated_v, 1, L"V ") + FmtFloat(pt.negotiated_w, 1, L"W");
            DrawPill(D2D1::RectF(pr.right - 130.0f, pr.top + 14.0f, pr.right - 12.0f, pr.top + 38.0f),
                     pwr, colors::kGreenSoft, colors::kGreen);
        }
        py += 62.0f;
    }
    y += ucsi_h + 18.0f;

    // 3. Windows EMI Power Rails & USB4 Routers
    DrawSectionHeader(x, y, w, L"Hardware Power Meter Rails (EMI) & USB4 Routers",
                      L"SurfacePowerMeterDriver (IOCTL_EMI_*) and NVDA8100 USB4 Host Routers.");

    float half_w = (w - 12.0f) * 0.5f;
    float emi_h = std::max(84.0f, 40.0f + static_cast<float>(snap_.pd.emi_channels.size()) * 24.0f);
    float u4_h  = std::max(84.0f, 40.0f + static_cast<float>(snap_.pd.usb4_routers.size()) * 28.0f);
    float card_h = std::max(emi_h, u4_h);

    D2D1_RECT_F er = D2D1::RectF(x, y, x + half_w, y + card_h);
    DrawCard(er);
    rt_->DrawText(L"EMI Power Meter Channels", 24, font_body_bold_.Get(),
                  D2D1::RectF(er.left + 14.0f, er.top + 12.0f, er.right - 14.0f, er.top + 32.0f), br_pri.Get());
    if (snap_.pd.emi_channels.empty()) {
        rt_->DrawText(L"No EMI rails active (or access restricted).", 43, font_small_.Get(),
                      D2D1::RectF(er.left + 14.0f, er.top + 40.0f, er.right - 14.0f, er.top + 60.0f), br_sub.Get());
    } else {
        float ey = er.top + 38.0f;
        for (const auto& ch : snap_.pd.emi_channels) {
            std::wstring nm = ToWide(ch.channel_name);
            rt_->DrawText(nm.c_str(), static_cast<UINT32>(nm.size()), font_small_.Get(),
                          D2D1::RectF(er.left + 14.0f, ey, er.right - 84.0f, ey + 20.0f), br_sub.Get());
            std::wstring pw_s = FmtFloat(ch.power_w, 2, L" W");
            font_mono_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
            rt_->DrawText(pw_s.c_str(), static_cast<UINT32>(pw_s.size()), font_mono_.Get(),
                          D2D1::RectF(er.right - 84.0f, ey, er.right - 14.0f, ey + 20.0f), br_grn.Get());
            font_mono_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            ey += 24.0f;
        }
    }

    D2D1_RECT_F ur = D2D1::RectF(x + half_w + 12.0f, y, x + w, y + card_h);
    DrawCard(ur);
    rt_->DrawText(L"USB4 Host Routers (NVDA8100)", 28, font_body_bold_.Get(),
                  D2D1::RectF(ur.left + 14.0f, ur.top + 12.0f, ur.right - 14.0f, ur.top + 32.0f), br_pri.Get());
    if (snap_.pd.usb4_routers.empty()) {
        rt_->DrawText(L"No USB4 root routers detected.", 30, font_small_.Get(),
                      D2D1::RectF(ur.left + 14.0f, ur.top + 40.0f, ur.right - 14.0f, ur.top + 60.0f), br_sub.Get());
    } else {
        float uy = ur.top + 38.0f;
        for (const auto& rt_info : snap_.pd.usb4_routers) {
            std::wstring line = L"Router #" + std::to_wstring(rt_info.index) + L": " + ToWide(rt_info.friendly_name) +
                                L" (" + std::to_wstring(rt_info.attached_devices.size()) + L" attached)";
            rt_->DrawText(line.c_str(), static_cast<UINT32>(line.size()), font_small_.Get(),
                          D2D1::RectF(ur.left + 14.0f, uy, ur.right - 14.0f, uy + 22.0f), br_sub.Get());
            uy += 26.0f;
        }
    }

    y += card_h + 16.0f;
    return y;
}

// ---------------- Page 5: Peripherals & Raw SAM SSH ----------------

float MainWindow::RenderPeripheralsPage(float x, float y, float w) {
    ComPtr<ID2D1SolidColorBrush> br_pri, br_sub, br_grn;
    rt_->CreateSolidColorBrush(colors::kTextPrimary, &br_pri);
    rt_->CreateSolidColorBrush(colors::kTextSecondary, &br_sub);
    rt_->CreateSolidColorBrush(colors::kGreen, &br_grn);

    DrawSectionHeader(x, y, w, L"Illumination & Display Controls",
                      L"Direct HID keyboard backlight (045E:0CC7) and OLED eDP brightness via WMI.");
    D2D1_RECT_F ic = D2D1::RectF(x, y, x + w, y + 112.0f);
    DrawCard(ic);

    rt_->DrawText(L"Keyboard Backlight", 18, font_body_bold_.Get(),
                  D2D1::RectF(x + 16.0f, y + 18.0f, x + 220.0f, y + 38.0f), br_pri.Get());
    DrawSegmented(x + 220.0f, y + 14.0f, w - 236.0f, 32.0f, "periph_kbd",
                  {L"Off (0)", L"Low (3)", L"Medium (6)", L"High (12)"}, snap_.peripherals.kbd_bl_level,
                  [this](int idx) {
                      bool ok = controller_.SetKeyboardBacklight(idx);
                      snap_.peripherals.kbd_bl_level = idx;
                      ShowToast(ok ? L"Keyboard backlight updated." : L"Failed to set keyboard backlight.", !ok);
                  });

    rt_->DrawText(L"OLED Display Brightness", 23, font_body_bold_.Get(),
                  D2D1::RectF(x + 16.0f, y + 68.0f, x + 220.0f, y + 88.0f), br_pri.Get());
    DrawSlider(D2D1::RectF(x + 220.0f, y + 62.0f, x + w - 16.0f, y + 92.0f),
               "periph_oled", snap_.peripherals.oled_bl_pct, 5, 100, 1,
               std::to_wstring(snap_.peripherals.oled_bl_pct) + L" %",
               [this](double v) {
                   int pct = static_cast<int>(std::lround(v));
                   snap_.peripherals.oled_bl_pct = pct;
                   controller_.SetDisplayBacklight(pct);
                   InvalidateRect(hwnd_, nullptr, FALSE);
               });
    y += 130.0f;

    // Raw SAM EC SSH Diagnostic Console
    DrawSectionHeader(x, y, w, L"Surface Serial Hub (SAM EC) Direct Probe Console",
                      L"Send raw IOCTL_SSH_SEND_COMMAND_TO_TARGET (0x04001C48) commands directly to ACPI\\MSHW0084.");

    struct ProbeDef { const char* id; const wchar_t* label; const char* tag; uint8_t tc, tid, iid, cid; std::vector<uint8_t> pl; };
    const ProbeDef probes[] = {
        {"p_fw",   L"SAM FW (01/13)",    "FW_VER",   0x01, 0x01, 0x00, 0x13, {}},
        {"p_fan1", L"Fan 1 RPM (05/01)", "FAN1_RPM", 0x05, 0x01, 0x01, 0x01, {}},
        {"p_fan2", L"Fan 2 RPM (05/01)", "FAN2_RPM", 0x05, 0x01, 0x02, 0x01, {}},
        {"p_tmsk", L"Temp Mask (03/04)", "TMP_MASK", 0x03, 0x01, 0x00, 0x04, {}},
        {"p_tnm1", L"Temp Name 1 (03/0E)","TMP_NM1", 0x03, 0x01, 0x01, 0x0E, {}},
        {"p_ucm",  L"BAT UCM (02/09)",   "BAT_UCM",  0x02, 0x01, 0x01, 0x09, {}},
        {"p_ext",  L"BAT Ext (02/23)",   "BAT_EXT",  0x02, 0x01, 0x01, 0x23, {}},
        {"p_artg", L"PD Rating (02/11)", "BAT_ARTG", 0x02, 0x01, 0x01, 0x11, {}},
        {"p_ucsi", L"UCSI Mail (15/02)", "UCSI_GET", 0x15, 0x01, 0x07, 0x02, {0x32}},
    };

    float gap = 8.0f;
    int cols = 3;
    float bw = (w - gap * (cols - 1)) / cols;
    float bh = 34.0f;
    for (size_t i = 0; i < std::size(probes); ++i) {
        int r = static_cast<int>(i) / cols;
        int c = static_cast<int>(i) % cols;
        D2D1_RECT_F br = D2D1::RectF(x + c * (bw + gap), y + r * (bh + gap),
                                     x + c * (bw + gap) + bw, y + r * (bh + gap) + bh);
        auto p = probes[i];
        DrawButton(br, p.id, p.label, false, true, [this, p]() {
            RunSshProbe(p.tag, p.tc, p.tid, p.iid, p.cid, p.pl, true);
        });
    }
    y += 3 * (bh + gap) + 10.0f;

    // Hex Response Log Card
    D2D1_RECT_F log_r = D2D1::RectF(x, y, x + w, y + 236.0f);
    DrawCard(log_r);
    if (ssh_log_.empty()) {
        rt_->DrawText(L"Click any probe above to issue a live SAM EC request and inspect raw response bytes.", 84,
                      font_small_.Get(), D2D1::RectF(x + 14.0f, y + 14.0f, x + w - 14.0f, y + 34.0f), br_sub.Get());
    } else {
        float ly = y + 12.0f;
        for (const auto& line : ssh_log_) {
            rt_->DrawText(line.c_str(), static_cast<UINT32>(line.size()), font_mono_.Get(),
                          D2D1::RectF(x + 14.0f, ly, x + w - 14.0f, ly + 18.0f), br_grn.Get());
            ly += 18.0f;
        }
    }
    y += 250.0f;
    return y;
}

// ---------------- Page 6: System & Diagnostics ----------------

float MainWindow::RenderSystemPage(float x, float y, float w) {
    ComPtr<ID2D1SolidColorBrush> br_pri, br_sub;
    rt_->CreateSolidColorBrush(colors::kTextPrimary, &br_pri);
    rt_->CreateSolidColorBrush(colors::kTextSecondary, &br_sub);

    DrawSectionHeader(x, y, w, L"Hardware & Driver Identity");
    D2D1_RECT_F hc = D2D1::RectF(x, y, x + w, y + 140.0f);
    DrawCard(hc);

    const std::pair<const wchar_t*, std::wstring> rows[] = {
        {L"Product Model",     ToWide(snap_.system.product_name)},
        {L"BIOS / UEFI",       ToWide(snap_.system.bios_version)},
        {L"SAM EC Firmware",   ToWide(snap_.system.sam_firmware)},
        {L"Privilege Level",   snap_.system.is_elevated ? L"Administrator (Full SAM EC + CPPC + GPU Control)" : L"Standard User (Read-Only Telemetry — Click Elevate)"},
        {L"Surface Serial Hub",ToWide(snap_.system.sam_status_msg)},
    };
    float ry = y + 12.0f;
    for (const auto& [k, v] : rows) {
        rt_->DrawText(k, static_cast<UINT32>(wcslen(k)), font_body_bold_.Get(),
                      D2D1::RectF(x + 16.0f, ry, x + 190.0f, ry + 22.0f), br_sub.Get());
        rt_->DrawText(v.c_str(), static_cast<UINT32>(v.size()), font_body_.Get(),
                      D2D1::RectF(x + 196.0f, ry, x + w - 16.0f, ry + 22.0f), br_pri.Get());
        ry += 24.0f;
    }
    y += 158.0f;

    DrawSectionHeader(x, y, w, L"Application Preferences & Persistence",
                      L"Settings are saved to %LocalAppData%\\SLU-Control\\config.json.");
    D2D1_RECT_F pc = D2D1::RectF(x, y, x + w, y + 108.0f);
    DrawCard(pc);

    rt_->DrawText(L"Apply Saved Profile & Curves on Launch", 38, font_body_bold_.Get(),
                  D2D1::RectF(x + 16.0f, y + 16.0f, x + w - 80.0f, y + 36.0f), br_pri.Get());
    DrawToggle(x + w - 60.0f, y + 14.0f, "sys_apply_boot", draft_cfg_.apply_on_launch, [this]() {
        draft_cfg_.apply_on_launch = !draft_cfg_.apply_on_launch;
        MarkDirty();
    });

    rt_->DrawText(L"Minimize to System Tray on Close (keeps fan curves running)", 59, font_body_bold_.Get(),
                  D2D1::RectF(x + 16.0f, y + 64.0f, x + w - 80.0f, y + 84.0f), br_pri.Get());
    DrawToggle(x + w - 60.0f, y + 62.0f, "sys_tray", draft_cfg_.minimize_to_tray, [this]() {
        draft_cfg_.minimize_to_tray = !draft_cfg_.minimize_to_tray;
        MarkDirty();
    });
    y += 126.0f;

    // Action Buttons
    float gap = 12.0f;
    float bw = (w - gap * 2.0f) / 3.0f;
    DrawButton(D2D1::RectF(x, y, x + bw, y + 38.0f), "sys_reapply", L"Reapply Current Settings", false, true, [this]() {
        auto res = controller_.ApplyConfig(draft_cfg_, false, true);
        ShowToast(ToWide(res.message), !res.ok);
    });
    DrawButton(D2D1::RectF(x + bw + gap, y, x + bw * 2.0f + gap, y + 38.0f), "sys_export", L"Export Diagnostics JSON", true, true, [this]() {
        ExportDiagnosticsDialog();
    });
    DrawButton(D2D1::RectF(x + (bw + gap) * 2.0f, y, x + w, y + 38.0f), "sys_reset", L"Reset Stock Defaults", false, true, [this]() {
        TriggerResetDefaults();
    });

    y += 56.0f;
    return y;
}

// ---------------- Mouse & Window Events ----------------

void MainWindow::OnMouseMove(float x, float y) {
    mouse_x_ = x;
    mouse_y_ = y;

    if (!active_slider_id_.empty()) {
        for (const auto& s : hit_sliders_) {
            if (s.id == active_slider_id_) {
                float frac = std::clamp((x - s.rect.left) / std::max(1.0f, s.rect.right - s.rect.left), 0.0f, 1.0f);
                double raw = s.min_val + frac * (s.max_val - s.min_val);
                if (s.step > 0.0) raw = std::round(raw / s.step) * s.step;
                raw = std::clamp(raw, s.min_val, s.max_val);
                s.on_change(raw);
                return;
            }
        }
    }

    if (active_page_ == PageId::EcCurves) {
        bool mod1 = false, mod2 = false;
        bool redraw1 = fan_curve_.OnMouseMove(x, y, mod1);
        bool redraw2 = clock_curve_.OnMouseMove(x, y, mod2);
        if (mod1) { draft_cfg_.curve.fan_points = fan_curve_.Points(); draft_cfg_.preset = "custom"; dirty_ = true; }
        if (mod2) { draft_cfg_.curve.clock_points = clock_curve_.Points(); draft_cfg_.preset = "custom"; dirty_ = true; }
        if (redraw1 || redraw2) {
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
    }

    std::string next_hov;
    for (const auto& b : hit_buttons_) {
        if (PtInRectF(b.rect, x, y)) { next_hov = b.id; break; }
    }
    if (next_hov.empty()) {
        for (const auto& s : hit_sliders_) {
            if (PtInRectF(s.rect, x, y)) { next_hov = s.id; break; }
        }
    }
    if (next_hov != hover_id_) {
        hover_id_ = next_hov;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void MainWindow::OnLButtonDown(float x, float y) {
    SetCapture(hwnd_);

    if (active_page_ == PageId::EcCurves) {
        if (fan_curve_.OnLButtonDown(x, y) || clock_curve_.OnLButtonDown(x, y)) {
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
    }

    for (const auto& s : hit_sliders_) {
        if (PtInRectF(s.rect, x, y)) {
            active_slider_id_ = s.id;
            float frac = std::clamp((x - s.rect.left) / std::max(1.0f, s.rect.right - s.rect.left), 0.0f, 1.0f);
            double raw = s.min_val + frac * (s.max_val - s.min_val);
            if (s.step > 0.0) raw = std::round(raw / s.step) * s.step;
            raw = std::clamp(raw, s.min_val, s.max_val);
            s.on_change(raw);
            return;
        }
    }

    // Copy callback before invoking since callback may trigger re-layout
    for (const auto& b : hit_buttons_) {
        if (PtInRectF(b.rect, x, y)) {
            auto cb = b.on_click;
            ReleaseCapture();
            if (cb) cb();
            return;
        }
    }
}

void MainWindow::OnLButtonUp(float x, float y) {
    ReleaseCapture();
    active_slider_id_.clear();
    if (active_page_ == PageId::EcCurves) {
        bool c1 = false, c2 = false;
        fan_curve_.OnLButtonUp(x, y, c1);
        clock_curve_.OnLButtonUp(x, y, c2);
        if (c1 || c2) {
            draft_cfg_.curve.fan_points   = fan_curve_.Points();
            draft_cfg_.curve.clock_points = clock_curve_.Points();
            MarkDirty();
        }
    }
}

void MainWindow::OnLButtonDblClk(float x, float y) {
    if (active_page_ == PageId::EcCurves) {
        bool m1 = false, m2 = false;
        fan_curve_.OnLButtonDblClk(x, y, m1);
        clock_curve_.OnLButtonDblClk(x, y, m2);
        if (m1 || m2) {
            draft_cfg_.curve.fan_points   = fan_curve_.Points();
            draft_cfg_.curve.clock_points = clock_curve_.Points();
            draft_cfg_.preset = "custom";
            MarkDirty();
        }
    }
}

void MainWindow::OnRButtonDown(float x, float y) {
    if (active_page_ == PageId::EcCurves) {
        bool m1 = false, m2 = false;
        fan_curve_.OnRButtonDown(x, y, m1);
        clock_curve_.OnRButtonDown(x, y, m2);
        if (m1 || m2) {
            draft_cfg_.curve.fan_points   = fan_curve_.Points();
            draft_cfg_.curve.clock_points = clock_curve_.Points();
            draft_cfg_.preset = "custom";
            MarkDirty();
        }
    }
}

void MainWindow::OnMouseWheel(int delta) {
    scroll_y_ = std::clamp(scroll_y_ - (delta / 120.0f) * 48.0f, 0.0f, max_scroll_);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

LRESULT CALLBACK MainWindow::WndProcStatic(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    MainWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<MainWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->WndProc(hwnd, msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT MainWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            Render();
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_SIZE: {
            if (rt_) {
                rt_->Resize(D2D1::SizeU(LOWORD(lp), HIWORD(lp)));
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_DPICHANGED: {
            dpi_ = HIWORD(wp);
            if (rt_) rt_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
            const auto* suggested = reinterpret_cast<const RECT*>(lp);
            SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                         suggested->right - suggested->left, suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_MOUSEMOVE:
            OnMouseMove(PxToDip(GET_X_LPARAM(lp)), PxToDip(GET_Y_LPARAM(lp)));
            return 0;
        case WM_LBUTTONDOWN:
            OnLButtonDown(PxToDip(GET_X_LPARAM(lp)), PxToDip(GET_Y_LPARAM(lp)));
            return 0;
        case WM_LBUTTONUP:
            OnLButtonUp(PxToDip(GET_X_LPARAM(lp)), PxToDip(GET_Y_LPARAM(lp)));
            return 0;
        case WM_LBUTTONDBLCLK:
            OnLButtonDblClk(PxToDip(GET_X_LPARAM(lp)), PxToDip(GET_Y_LPARAM(lp)));
            return 0;
        case WM_RBUTTONDOWN:
            OnRButtonDown(PxToDip(GET_X_LPARAM(lp)), PxToDip(GET_Y_LPARAM(lp)));
            return 0;
        case WM_MOUSEWHEEL:
            OnMouseWheel(GET_WHEEL_DELTA_WPARAM(wp));
            return 0;
        case kMsgTelemetryReady:
            OnTelemetryUpdated();
            return 0;
        case WM_TIMER:
            if (wp == kTimerToast && !toast_text_.empty() && GetTickCount64() > toast_until_ms_) {
                toast_text_.clear();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case kMsgTrayIcon:
            if (lp == WM_LBUTTONDBLCLK || lp == WM_LBUTTONUP) {
                ShowWindow(hwnd, SW_SHOW);
                ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
            } else if (lp == WM_RBUTTONUP) {
                ShowTrayMenu();
            }
            return 0;
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case kTrayCmdOpen:
                    ShowWindow(hwnd, SW_SHOW);
                    ShowWindow(hwnd, SW_RESTORE);
                    SetForegroundWindow(hwnd);
                    break;
                case kTrayCmdSilent:      TriggerPreset("silent"); break;
                case kTrayCmdBalanced:    TriggerPreset("balanced"); break;
                case kTrayCmdPerformance: TriggerPreset("performance"); break;
                case kTrayCmdMaxCool:     TriggerPreset("max_cooling"); break;
                case kTrayCmdFullFan: {
                    bool is_full = (!draft_cfg_.curve.enabled && !draft_cfg_.palm_target.enabled &&
                                    draft_cfg_.ec.fan_mode == EcFanMode::FullSpeed);
                    draft_cfg_.curve.enabled = false;
                    draft_cfg_.palm_target.enabled = false;
                    draft_cfg_.ec.fan_mode = is_full ? EcFanMode::Linked : EcFanMode::FullSpeed;
                    ApplyDraftConfig();
                    break;
                }
                case kTrayCmdExit:
                    RemoveTrayIcon();
                    DestroyWindow(hwnd);
                    break;
            }
            return 0;
        case WM_CLOSE:
            if (draft_cfg_.minimize_to_tray && tray_added_) {
                ShowWindow(hwnd, SW_HIDE);
                return 0;
            }
            DestroyWindow(hwnd);
            return 0;
        case WM_QUERYENDSESSION:
            return TRUE;
        case WM_ENDSESSION:
            if (wp) {
                controller_.RestoreWindowsDefaultsOnExit();
                RemoveTrayIcon();
            }
            return 0;
        case WM_DESTROY:
            controller_.RestoreWindowsDefaultsOnExit();
            RemoveTrayIcon();
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

} // namespace slu::ui
