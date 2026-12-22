#include "core/telemetry.h"

#include <windows.h>
#include <winioctl.h>
#include <batclass.h>
#include <comdef.h>
#include <hidsdi.h>
#include <poclass.h>
#include <setupapi.h>
#include <wbemidl.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <sstream>

namespace slu {

namespace {

// Standard Windows GUID_DEVICE_BATTERY {72631E54-78A4-11D0-BCF7-00AA00B7B32A}
constexpr GUID kGuidDeviceBattery = {
    0x72631e54, 0x78a4, 0x11d0, {0xbc, 0xf7, 0x00, 0xaa, 0x00, 0xb7, 0xb3, 0x2a}
};

std::string BstrToUtf8(BSTR bstr) {
    if (!bstr) return {};
    int sz = WideCharToMultiByte(CP_UTF8, 0, bstr, -1, nullptr, 0, nullptr, nullptr);
    if (sz <= 1) return {};
    std::string out(static_cast<size_t>(sz - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, bstr, -1, out.data(), sz - 1, nullptr, nullptr);
    return out;
}

std::string EscapeJson(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (static_cast<unsigned char>(c) >= 0x20) out += c;
    }
    return out;
}

// Open HID handle for Surface Laptop Ultra Keyboard Backlight (MSHW0794 Col07 / 045E:0CC7 UP=0x000C U=0x0007)
HANDLE OpenKeyboardBacklightHid(bool write_access) {
    GUID hid_guid{};
    HidD_GetHidGuid(&hid_guid);
    auto paths = EnumerateDeviceInterfacePaths(hid_guid);
    for (const auto& p : paths) {
        std::wstring low = p;
        std::transform(low.begin(), low.end(), low.begin(), ::towlower);
        // Prefer MSHW0794 Col07 (Consumer Usage 0x0007) or any VID_045E PID_0CC7 Col07
        if (low.find(L"mshw0794") == std::wstring::npos && low.find(L"0cc7") == std::wstring::npos) {
            continue;
        }
        DWORD access = write_access ? (GENERIC_READ | GENERIC_WRITE) : GENERIC_READ;
        HANDLE h = CreateFileW(p.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE && !write_access) {
            h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_EXISTING, 0, nullptr);
        }
        if (h == INVALID_HANDLE_VALUE) continue;

        PHIDP_PREPARSED_DATA preparsed = nullptr;
        if (HidD_GetPreparsedData(h, &preparsed)) {
            HIDP_CAPS caps{};
            if (HidP_GetCaps(preparsed, &caps) == HIDP_STATUS_SUCCESS) {
                if (caps.UsagePage == 0x000C && caps.Usage == 0x0007) {
                    HidD_FreePreparsedData(preparsed);
                    return h;
                }
            }
            HidD_FreePreparsedData(preparsed);
        }
        CloseHandle(h);
    }
    return INVALID_HANDLE_VALUE;
}

// Helper for scoped COM WMI connection
struct WmiSession {
    IWbemServices* svc = nullptr;
    bool com_inited = false;

    bool Connect(const wchar_t* ns) {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (SUCCEEDED(hr)) com_inited = true;
        else if (hr != RPC_E_CHANGED_MODE) return false;

        IWbemLocator* loc = nullptr;
        hr = CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER,
                              IID_IWbemLocator, reinterpret_cast<void**>(&loc));
        if (FAILED(hr) || !loc) return false;

        BSTR bns = SysAllocString(ns);
        hr = loc->ConnectServer(bns, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &svc);
        SysFreeString(bns);
        loc->Release();
        if (FAILED(hr) || !svc) {
            svc = nullptr;
            return false;
        }
        CoSetProxyBlanket(svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
                          RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
        return true;
    }

    ~WmiSession() {
        if (svc) svc->Release();
        if (com_inited) CoUninitialize();
    }
};

} // namespace

HardwareController::HardwareController() {
    cfg_ = LoadConfig();
}

HardwareController::~HardwareController() {
    StopBackgroundLoop();
    ssam_.Disconnect();
}

bool HardwareController::Initialize() {
    ssam_.Connect();
    cached_sysinfo_ = ReadSystemInfo();
    sysinfo_loaded_ = true;

    if (cfg_.apply_on_launch && ssam_.IsConnected()) {
        ApplyConfig(cfg_, false, true);
    }
    PollOnceNow(true);
    return true;
}

void HardwareController::StartBackgroundLoop(std::function<void()> on_snapshot_updated) {
    StopBackgroundLoop();
    stop_flag_.store(false);
    on_update_cb_ = std::move(on_snapshot_updated);
    worker_ = std::thread(&HardwareController::BackgroundThreadFunc, this);
}

void HardwareController::StopBackgroundLoop() {
    stop_flag_.store(true);
    if (worker_.joinable()) {
        worker_.join();
    }
}

void HardwareController::BackgroundThreadFunc() {
    while (!stop_flag_.load()) {
        try {
            PollOnceNow(true);
            if (on_update_cb_) on_update_cb_();
        } catch (...) {}

        double interval_s = 2.0;
        {
            std::lock_guard<std::mutex> lk(cfg_mutex_);
            interval_s = std::clamp(cfg_.curve.poll_interval_s, 0.5, 10.0);
        }
        int total_ms = static_cast<int>(std::lround(interval_s * 1000.0));
        for (int waited = 0; waited < total_ms && !stop_flag_.load(); waited += 100) {
            Sleep(100);
        }
    }
}

AppConfig HardwareController::GetConfig() const {
    std::lock_guard<std::mutex> lk(cfg_mutex_);
    return cfg_;
}

ApplyResult HardwareController::ApplyConfig(const AppConfig& raw_cfg, bool persist, bool force_all) {
    restored_on_exit_.store(false);
    std::lock_guard<std::mutex> hw_lk(hw_mutex_);
    AppConfig prev_cfg;
    AppConfig clean = ValidateConfig(raw_cfg);
    {
        std::lock_guard<std::mutex> cfg_lk(cfg_mutex_);
        prev_cfg = cfg_;
        cfg_ = clean;
    }
    if (persist) {
        SaveConfig(clean);
    }

    curve_eval_.Reset();
    palm_eval_.Reset();
    last_applied_curve_fan_ = 0;
    last_applied_curve_clk_ = 100;
    last_palm_low_tdp_      = false;

    std::vector<std::string> errors;

    // 1. EC Platform Profile + Windows Power Overlay
    cpu_gpu_.SyncWindowsPowerOverlay(clean.ec.profile);
    if (ssam_.IsConnected()) {
        if (!ssam_.SetPlatformProfile(clean.ec.profile)) {
            errors.push_back("EC profile");
        }
        // If neither palm target nor custom curve is driving the fan, apply static EC fan mode
        if (!clean.curve.enabled && !clean.palm_target.enabled) {
            if (clean.ec.fan_mode == EcFanMode::FullSpeed) {
                if (!ssam_.SetFanFullSpeed(true)) {
                    errors.push_back("EC full speed fan");
                } else {
                    last_applied_fan_rpm_ = kFanFullSpeedRpm;
                }
            } else {
                // Always release any active RPM floor (0 RPM) before setting tier or linked mode
                if (last_applied_fan_rpm_ != 0 || prev_cfg.ec.fan_mode == EcFanMode::FullSpeed || force_all) {
                    ssam_.SetFanFullSpeed(false);
                    last_applied_fan_rpm_ = 0;
                }
                if (clean.ec.fan_mode == EcFanMode::Linked) {
                    // Re-sending profile re-syncs EC fan tier
                    ssam_.SetPlatformProfile(clean.ec.profile);
                } else {
                    int tier = static_cast<int>(clean.ec.fan_mode);
                    if (!ssam_.SetFanTier(tier)) {
                        errors.push_back("EC fan tier");
                    }
                }
            }
        }
        // Battery UCM smart charging (only write when changed or forced)
        if (force_all ||
            clean.battery.charge_mode != prev_cfg.battery.charge_mode ||
            clean.battery.charge_limit != prev_cfg.battery.charge_limit)
        {
            if (!ssam_.SetBatteryUcm(clean.battery.charge_mode, clean.battery.charge_limit)) {
                errors.push_back("battery charge limit");
            } else {
                last_ucm_poll_ms_ = 0; // force refresh on next poll
            }
        }
    } else {
        errors.push_back("SAM EC offline (run as Administrator)");
    }

    // 2. CPU CPPC (Windows Power Scheme)
    if (!cpu_gpu_.ApplyCpuSettings(clean.cpu, 100)) {
        errors.push_back("CPU CPPC settings");
    }

    // 3. GPU Clock Lock
    if (!cpu_gpu_.ApplyGpuSettings(clean.gpu, 100)) {
        if (clean.gpu.clock_lock_enabled) {
            errors.push_back("GPU clock lock (requires Admin)");
        }
    }

    if (!clean.curve.enabled) {
        curve_status_.active = false;
        curve_status_.sensor_temp_c = 0.0;
        curve_status_.fan_tier = static_cast<int>(clean.ec.fan_mode);
        curve_status_.fan_tier_name = EcFanModeDisplayName(clean.ec.fan_mode);
        curve_status_.clock_scale_pct = 100;
    }

    ApplyResult res;
    if (errors.empty()) {
        res.ok = true;
        res.message = "Applied successfully.";
    } else {
        res.ok = false;
        res.message = "Partial apply; failed: ";
        for (size_t i = 0; i < errors.size(); ++i) {
            if (i > 0) res.message += ", ";
            res.message += errors[i];
        }
    }
    return res;
}

ApplyResult HardwareController::ApplyPreset(const std::string& preset_key) {
    AppConfig cur = GetConfig();
    AppConfig next = ApplyPresetToConfig(cur, preset_key);
    return ApplyConfig(next, true, false);
}

ApplyResult HardwareController::ResetDefaults() {
    return ApplyConfig(MakeDefaultConfig(), true, true);
}

void HardwareController::RestoreWindowsDefaultsOnExit() {
    if (restored_on_exit_.exchange(true)) return;
    // Stop background loop first so no curve/keep-alive tick races shutdown cleanup
    StopBackgroundLoop();

    std::lock_guard<std::mutex> hw_lk(hw_mutex_);
    AppConfig stock = MakeDefaultConfig();

    // 1. Release SAM EC direct fan RPM floor (0 RPM) and return EC to Balanced (Normal)
    if (ssam_.IsConnected()) {
        ssam_.SetFanFullSpeed(false);
        ssam_.SetFanTier(2); // Normal EC fan curve
        ssam_.SetPlatformProfile(EcProfile::Normal);
        last_applied_fan_rpm_ = 0;
        last_applied_curve_fan_ = 0;
        last_palm_low_tdp_ = false;
    }

    // 2. Restore Windows Power Overlay & unlock CPU CPPC min/max frequencies to Balanced defaults
    cpu_gpu_.SyncWindowsPowerOverlay(EcProfile::Normal);
    cpu_gpu_.ApplyCpuSettings(stock.cpu, 100);

    // 3. Reset Blackwell GB20B GPU locked clocks back to dynamic driver control
    cpu_gpu_.ApplyGpuSettings(stock.gpu, 100);
    last_applied_curve_clk_ = 100;
}

bool HardwareController::SetKeyboardBacklight(int level) {
    level = std::clamp(level, 0, 3);
    HANDLE h = OpenKeyboardBacklightHid(true);
    if (h == INVALID_HANDLE_VALUE) return false;

    if (!kbd_levels_probed_) {
        uint8_t fbuf[5] = {0xD5, 0, 0, 0, 0};
        if (HidD_GetFeature(h, fbuf, sizeof(fbuf)) && fbuf[4] > fbuf[1]) {
            std::memcpy(kbd_levels_, fbuf + 1, 4);
        }
        kbd_levels_probed_ = true;
    }

    uint8_t out_rep[2] = {0xD5, kbd_levels_[level]};
    DWORD written = 0;
    BOOL ok = WriteFile(h, out_rep, sizeof(out_rep), &written, nullptr);
    if (!ok) {
        ok = HidD_SetOutputReport(h, out_rep, sizeof(out_rep));
    }
    CloseHandle(h);
    return ok != FALSE;
}

bool HardwareController::SetDisplayBacklight(int pct) {
    pct = std::clamp(pct, 1, 100);
    WmiSession wmi;
    if (!wmi.Connect(L"ROOT\\WMI")) return false;

    IEnumWbemClassObject* enumerator = nullptr;
    BSTR lang = SysAllocString(L"WQL");
    BSTR query = SysAllocString(L"SELECT * FROM WmiMonitorBrightnessMethods");
    HRESULT hr = wmi.svc->ExecQuery(lang, query, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY,
                                    nullptr, &enumerator);
    SysFreeString(lang);
    SysFreeString(query);
    if (FAILED(hr) || !enumerator) return false;

    bool ok = false;
    IWbemClassObject* obj = nullptr;
    ULONG ret = 0;
    if (enumerator->Next(WBEM_INFINITE, 1, &obj, &ret) == S_OK && obj) {
        VARIANT path_var;
        VariantInit(&path_var);
        if (SUCCEEDED(obj->Get(L"__PATH", 0, &path_var, nullptr, nullptr)) && path_var.vt == VT_BSTR) {
            IWbemClassObject* cls = nullptr;
            BSTR bcls = SysAllocString(L"WmiMonitorBrightnessMethods");
            if (SUCCEEDED(wmi.svc->GetObject(bcls, 0, nullptr, &cls, nullptr)) && cls) {
                IWbemClassObject* in_def = nullptr;
                BSTR bmth = SysAllocString(L"WmiSetBrightness");
                if (SUCCEEDED(cls->GetMethod(bmth, 0, &in_def, nullptr)) && in_def) {
                    IWbemClassObject* in_inst = nullptr;
                    if (SUCCEEDED(in_def->SpawnInstance(0, &in_inst)) && in_inst) {
                        VARIANT v_timeout, v_bright;
                        VariantInit(&v_timeout);
                        VariantInit(&v_bright);
                        v_timeout.vt = VT_I4; v_timeout.lVal = 1;
                        v_bright.vt  = VT_UI1; v_bright.bVal = static_cast<BYTE>(pct);
                        in_inst->Put(L"Timeout", 0, &v_timeout, 0);
                        in_inst->Put(L"Brightness", 0, &v_bright, 0);
                        if (SUCCEEDED(wmi.svc->ExecMethod(path_var.bstrVal, bmth, 0, nullptr, in_inst, nullptr, nullptr))) {
                            ok = true;
                        }
                        in_inst->Release();
                    }
                    in_def->Release();
                }
                SysFreeString(bmth);
                cls->Release();
            }
            SysFreeString(bcls);
        }
        VariantClear(&path_var);
        obj->Release();
    }
    enumerator->Release();
    return ok;
}

bool HardwareController::SetFanDirectRpm(uint16_t rpm) {
    std::lock_guard<std::mutex> lk(hw_mutex_);
    if (!ssam_.IsConnected()) return false;
    bool ok = false;
    if (rpm == 0) {
        ok = ssam_.SetFanFullSpeed(false);
    } else if (rpm >= kFanFullSpeedRpm) {
        ok = ssam_.SetFanFullSpeed(true);
    } else {
        ssam_.SetAllFansMaxSones(0xFF);
        ok = ssam_.SetAllFansActiveRpm(rpm);
    }
    if (ok) last_applied_fan_rpm_ = rpm;
    return ok;
}

bool HardwareController::QueryUcsiPortsActive(std::string& msg) {
    std::lock_guard<std::mutex> lk(hw_mutex_);
    return pd_monitor_.QueryUcsiPortsActive(ssam_, msg);
}

SshResult HardwareController::SendRawSshCommand(
    uint8_t tc, uint8_t tid, uint8_t iid, uint8_t cid,
    const std::vector<uint8_t>& payload, bool has_response)
{
    std::lock_guard<std::mutex> lk(hw_mutex_);
    return ssam_.SendCommand(tc, tid, iid, cid, payload, has_response, 256, 0);
}

std::vector<ThermalZoneReading> HardwareController::ReadAcpiThermalZones() {
    std::vector<ThermalZoneReading> zones;
    WmiSession wmi;
    if (!wmi.Connect(L"ROOT\\WMI")) return zones;

    IEnumWbemClassObject* enumerator = nullptr;
    BSTR lang  = SysAllocString(L"WQL");
    BSTR query = SysAllocString(L"SELECT InstanceName, CurrentTemperature FROM MSAcpi_ThermalZoneTemperature");
    HRESULT hr = wmi.svc->ExecQuery(lang, query, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY,
                                    nullptr, &enumerator);
    SysFreeString(lang);
    SysFreeString(query);
    if (FAILED(hr) || !enumerator) return zones;

    IWbemClassObject* obj = nullptr;
    ULONG ret = 0;
    while (enumerator->Next(WBEM_INFINITE, 1, &obj, &ret) == S_OK && obj) {
        VARIANT v_name, v_temp;
        VariantInit(&v_name);
        VariantInit(&v_temp);
        if (SUCCEEDED(obj->Get(L"InstanceName", 0, &v_name, nullptr, nullptr)) &&
            SUCCEEDED(obj->Get(L"CurrentTemperature", 0, &v_temp, nullptr, nullptr)))
        {
            if (v_name.vt == VT_BSTR && (v_temp.vt == VT_I4 || v_temp.vt == VT_UI4)) {
                double dk = static_cast<double>(v_temp.ulVal);
                double c  = std::round(((dk - 2732.0) / 10.0) * 10.0) / 10.0;
                if (c > 0.0 && c < 140.0) {
                    std::string inst = BstrToUtf8(v_name.bstrVal);
                    // Extract short zone name (e.g. "ACPI\ThermalZone\TSOC_0" -> "TSOC")
                    std::string label = inst;
                    size_t slash = label.rfind('\\');
                    if (slash != std::string::npos) label = label.substr(slash + 1);
                    size_t us = label.rfind('_');
                    if (us != std::string::npos) label = label.substr(0, us);
                    zones.push_back({inst, "ACPI " + label, c});
                }
            }
        }
        VariantClear(&v_name);
        VariantClear(&v_temp);
        obj->Release();
    }
    enumerator->Release();
    return zones;
}

BatteryTelemetry HardwareController::ReadBatteryTelemetry(bool force_ucm) {
    BatteryTelemetry b;

    // 1. Standard Win32 System Power Status (always works without Admin)
    SYSTEM_POWER_STATUS sps{};
    if (GetSystemPowerStatus(&sps)) {
        b.ac_online = (sps.ACLineStatus == 1);
        if (sps.BatteryLifePercent <= 100) {
            b.present = true;
            b.capacity_pct = sps.BatteryLifePercent;
        }
        if ((sps.BatteryFlag & 8) != 0) b.status = "Charging";
        else if (b.ac_online)           b.status = "Not charging";
        else                            b.status = "Discharging";
    }

    // 2. Win32 Battery Class IOCTLs (works without Admin for detailed Wh, V, rate, cycles, health!)
    auto bat_paths = EnumerateDeviceInterfacePaths(kGuidDeviceBattery);
    for (const auto& p : bat_paths) {
        HANDLE h = CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        }
        if (h == INVALID_HANDLE_VALUE) continue;

        ULONG tag = 0;
        DWORD wait = 0, bytes = 0;
        if (DeviceIoControl(h, IOCTL_BATTERY_QUERY_TAG, &wait, sizeof(wait), &tag, sizeof(tag), &bytes, nullptr) && tag != 0) {
            b.present = true;
            BATTERY_QUERY_INFORMATION bqi{};
            bqi.BatteryTag = tag;

            bqi.InformationLevel = BatteryInformation;
            BATTERY_INFORMATION bi{};
            if (DeviceIoControl(h, IOCTL_BATTERY_QUERY_INFORMATION, &bqi, sizeof(bqi), &bi, sizeof(bi), &bytes, nullptr)) {
                b.energy_design_wh = std::round((bi.DesignedCapacity / 1000.0) * 100.0) / 100.0;
                b.energy_full_wh   = std::round((bi.FullChargedCapacity / 1000.0) * 100.0) / 100.0;
                b.cycle_count      = static_cast<int>(bi.CycleCount);
                if (bi.DesignedCapacity > 0) {
                    b.health_pct = std::round((static_cast<double>(bi.FullChargedCapacity) * 100.0 / bi.DesignedCapacity) * 10.0) / 10.0;
                }
            }

            bqi.InformationLevel = BatteryDeviceName;
            wchar_t wbuf[128] = {};
            if (DeviceIoControl(h, IOCTL_BATTERY_QUERY_INFORMATION, &bqi, sizeof(bqi), wbuf, sizeof(wbuf), &bytes, nullptr)) {
                int sz = WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, nullptr, 0, nullptr, nullptr);
                if (sz > 1) {
                    b.model.resize(static_cast<size_t>(sz - 1));
                    WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, b.model.data(), sz - 1, nullptr, nullptr);
                }
            }

            bqi.InformationLevel = BatteryManufactureName;
            std::memset(wbuf, 0, sizeof(wbuf));
            if (DeviceIoControl(h, IOCTL_BATTERY_QUERY_INFORMATION, &bqi, sizeof(bqi), wbuf, sizeof(wbuf), &bytes, nullptr)) {
                int sz = WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, nullptr, 0, nullptr, nullptr);
                if (sz > 1) {
                    b.manufacturer.resize(static_cast<size_t>(sz - 1));
                    WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, b.manufacturer.data(), sz - 1, nullptr, nullptr);
                }
            }

            BATTERY_WAIT_STATUS bws{};
            bws.BatteryTag = tag;
            BATTERY_STATUS bs{};
            if (DeviceIoControl(h, IOCTL_BATTERY_QUERY_STATUS, &bws, sizeof(bws), &bs, sizeof(bs), &bytes, nullptr)) {
                b.ac_online     = (bs.PowerState & BATTERY_POWER_ON_LINE) != 0;
                b.voltage_v     = std::round((bs.Voltage / 1000.0) * 100.0) / 100.0;
                b.energy_now_wh = std::round((bs.Capacity / 1000.0) * 100.0) / 100.0;
                if (bs.Rate != static_cast<LONG>(BATTERY_UNKNOWN_RATE)) {
                    b.power_w = std::round((std::abs(static_cast<double>(bs.Rate)) / 1000.0) * 100.0) / 100.0;
                }
                if (bs.PowerState & BATTERY_CHARGING)         b.status = "Charging";
                else if (bs.PowerState & BATTERY_DISCHARGING) b.status = "Discharging";
                else if (b.ac_online)                         b.status = "Not charging";
                else                                          b.status = "Idle";
                if (b.energy_full_wh > 0.1) {
                    b.capacity_pct = std::clamp(static_cast<int>(std::lround((b.energy_now_wh / b.energy_full_wh) * 100.0)), 0, 100);
                }
            }
            CloseHandle(h);
            break;
        }
        CloseHandle(h);
    }

    // 3. SAM EC Smart Charging UCM (cached 25s unless forced)
    uint64_t now = GetTickCount64();
    if (ssam_.IsConnected() && (force_ucm || last_ucm_poll_ms_ == 0 || (now - last_ucm_poll_ms_) >= 25000)) {
        if (auto ucm = ssam_.GetBatteryUcm()) {
            cached_ucm_avail_ = true;
            if (ucm->mode == 1) {
                cached_ucm_mode_  = ChargeMode::Custom;
                cached_ucm_limit_ = std::clamp<int>(ucm->settings[0], 20, 100);
            } else {
                cached_ucm_mode_  = ChargeMode::Adaptive;
                cached_ucm_limit_ = 100;
            }
        }
        last_ucm_poll_ms_ = now;
    }
    b.ucm_available = cached_ucm_avail_;
    b.charge_mode   = cached_ucm_mode_;
    b.charge_limit  = cached_ucm_limit_;
    return b;
}

PeripheralTelemetry HardwareController::ReadPeripherals() {
    PeripheralTelemetry p;

    // Keyboard backlight HID (045E:0CC7 Report 0xD5/0xD6)
    HANDLE hk = OpenKeyboardBacklightHid(false);
    if (hk != INVALID_HANDLE_VALUE) {
        p.kbd_bl_available = true;
        if (!kbd_levels_probed_) {
            uint8_t fbuf[5] = {0xD5, 0, 0, 0, 0};
            if (HidD_GetFeature(hk, fbuf, sizeof(fbuf)) && fbuf[4] > fbuf[1]) {
                std::memcpy(kbd_levels_, fbuf + 1, 4);
            }
            kbd_levels_probed_ = true;
        }
        uint8_t gbuf[2] = {0xD6, 0};
        if (HidD_GetFeature(hk, gbuf, sizeof(gbuf))) {
            int raw = gbuf[1];
            int best = 0, best_diff = 999;
            for (int i = 0; i < 4; ++i) {
                int d = std::abs(static_cast<int>(kbd_levels_[i]) - raw);
                if (d < best_diff) { best_diff = d; best = i; }
            }
            p.kbd_bl_level = best;
        }
        CloseHandle(hk);
    }

    // OLED Display backlight via WMI WmiMonitorBrightness
    WmiSession wmi;
    if (wmi.Connect(L"ROOT\\WMI")) {
        IEnumWbemClassObject* enumerator = nullptr;
        BSTR lang  = SysAllocString(L"WQL");
        BSTR query = SysAllocString(L"SELECT CurrentBrightness FROM WmiMonitorBrightness");
        if (SUCCEEDED(wmi.svc->ExecQuery(lang, query, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY,
                                         nullptr, &enumerator)) && enumerator)
        {
            IWbemClassObject* obj = nullptr;
            ULONG ret = 0;
            if (enumerator->Next(WBEM_INFINITE, 1, &obj, &ret) == S_OK && obj) {
                VARIANT v;
                VariantInit(&v);
                if (SUCCEEDED(obj->Get(L"CurrentBrightness", 0, &v, nullptr, nullptr)) &&
                    (v.vt == VT_UI1 || v.vt == VT_I4 || v.vt == VT_UI4))
                {
                    p.oled_bl_available = true;
                    p.oled_bl_pct = (v.vt == VT_UI1) ? v.bVal : static_cast<int>(v.lVal);
                }
                VariantClear(&v);
                obj->Release();
            }
            enumerator->Release();
        }
        SysFreeString(lang);
        SysFreeString(query);
    }

    return p;
}

SystemInfo HardwareController::ReadSystemInfo() {
    SystemInfo s;
    s.is_elevated   = IsProcessElevated();
    s.sam_connected = ssam_.IsConnected();

    if (s.sam_connected) {
        s.sam_firmware   = ssam_.GetFirmwareVersion();
        s.sam_status_msg = "SAM EC Connected (SurfaceSerialHubDriver)";
    } else if (!s.is_elevated) {
        s.sam_status_msg = "Standard User — Elevate (Admin) for SAM EC access";
    } else {
        s.sam_status_msg = "SAM EC Unavailable (Win32 error " + std::to_string(ssam_.LastOpenError()) + ")";
    }

    // Query product name & BIOS version from Registry (instant, no WMI overhead)
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\BIOS", 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        auto read_str = [&](const wchar_t* name, std::string& dst) {
            wchar_t wbuf[256] = {};
            DWORD sz = sizeof(wbuf);
            if (RegQueryValueExW(hKey, name, nullptr, nullptr, reinterpret_cast<LPBYTE>(wbuf), &sz) == ERROR_SUCCESS) {
                int ulen = WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, nullptr, 0, nullptr, nullptr);
                if (ulen > 1) {
                    dst.resize(static_cast<size_t>(ulen - 1));
                    WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, dst.data(), ulen - 1, nullptr, nullptr);
                }
            }
        };
        read_str(L"SystemProductName", s.product_name);
        read_str(L"BIOSVersion", s.bios_version);
        RegCloseKey(hKey);
    }
    return s;
}

void HardwareController::EvaluateCurveLocked(HardwareSnapshot& snap) {
    AppConfig cfg = GetConfig();

    // Always resolve current palm-rest / skin temperature so the UI displays it live even when control is off
    auto select_palm_sensor = [&](double& out_c, std::string& out_name) -> bool {
        auto to_upper = [](std::string s) {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
            return s;
        };

        if (cfg.palm_target.sensor_mode == PalmSensorMode::Battery) {
            if (snap.pd.bat_temp_avg_c > 0.0) { out_c = snap.pd.bat_temp_avg_c; out_name = "SAM Battery Avg"; return true; }
            if (snap.pd.bat_temp_max_c > 0.0) { out_c = snap.pd.bat_temp_max_c; out_name = "SAM Battery Max"; return true; }
        }

        if (!snap.sam_sensors.empty()) {
            if (cfg.palm_target.sensor_mode == PalmSensorMode::ChassisMax) {
                const SamThermalSensor* best = &snap.sam_sensors[0];
                for (const auto& s : snap.sam_sensors) if (s.temp_c > best->temp_c) best = &s;
                out_c = best->temp_c;
                out_name = "SAM Peak (" + best->name + ")";
                return true;
            }
            if (cfg.palm_target.sensor_mode == PalmSensorMode::ChassisAvg) {
                double sum = 0.0;
                for (const auto& s : snap.sam_sensors) sum += s.temp_c;
                out_c = std::round((sum / static_cast<double>(snap.sam_sensors.size())) * 10.0) / 10.0;
                out_name = "SAM Chassis Avg (" + std::to_string(snap.sam_sensors.size()) + ")";
                return true;
            }
            // AutoPalm: prefer explicit palm-rest / skin / keyboard / base sensors by SAM name
            const char* kPreferred[] = {"PALM", "PTS", "SKIN", "KTS", "KBD", "RTS", "VTS", "BASE", "BAT"};
            for (const char* kw : kPreferred) {
                for (const auto& s : snap.sam_sensors) {
                    if (to_upper(s.name).find(kw) != std::string::npos) {
                        out_c = s.temp_c;
                        out_name = "SAM " + s.name;
                        return true;
                    }
                }
            }
            // Otherwise use median/lowest-warm chassis sensor (typically closest to palm rest vs hot VRM/SoC)
            std::vector<SamThermalSensor> sorted = snap.sam_sensors;
            std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.temp_c < b.temp_c; });
            const auto& chosen = sorted[sorted.size() / 2];
            out_c = chosen.temp_c;
            out_name = "SAM " + chosen.name;
            return true;
        }

        if (snap.pd.bat_temp_avg_c > 0.0) {
            out_c = snap.pd.bat_temp_avg_c;
            out_name = "SAM Battery Avg";
            return true;
        }
        if (snap.soc_max_c > 0.0) {
            // Fallback proxy when SAM EC is offline (standard user): estimate chassis skin proxy
            out_c = snap.soc_max_c;
            out_name = "SoC Proxy (Elevate for SAM Skin)";
            return true;
        }
        return false;
    };

    double palm_c = 0.0;
    std::string palm_name = "Unavailable";
    bool palm_valid = select_palm_sensor(palm_c, palm_name);

    palm_status_.enabled      = cfg.palm_target.enabled;
    palm_status_.sensor_valid = palm_valid;
    palm_status_.sensor_name  = palm_name;
    palm_status_.current_c    = std::round(palm_c * 10.0) / 10.0;
    palm_status_.target_c     = cfg.palm_target.target_c;

    // 1. Target Palm-Rest Temperature Control (20..30 C) takes closed-loop control when enabled
    if (cfg.palm_target.enabled && palm_valid) {
        auto out = palm_eval_.Evaluate(palm_c, cfg.palm_target);
        if (ssam_.IsConnected()) {
            if (out.fan_tier != last_applied_curve_fan_) {
                if (ssam_.SetFanTier(out.fan_tier)) {
                    last_applied_curve_fan_ = out.fan_tier;
                }
            }
            // Drive direct SAM CID 0x0B active RPM on ALL fans (re-assert periodically while >0 so MPTF cannot override)
            if (out.fan_target_rpm > 0) {
                if (out.fan_target_rpm >= kFanFullSpeedRpm) {
                    ssam_.SetFanFullSpeed(true);
                } else {
                    ssam_.SetAllFansMaxSones(0xFF);
                    ssam_.SetAllFansActiveRpm(out.fan_target_rpm);
                }
                last_applied_fan_rpm_ = out.fan_target_rpm;
            } else if (last_applied_fan_rpm_ != 0) {
                ssam_.SetFanFullSpeed(false);
                last_applied_fan_rpm_ = 0;
            }
        }
        if (cfg.palm_target.throttle_enabled) {
            if (out.clock_scale_pct != last_applied_curve_clk_) {
                cpu_gpu_.ApplyCpuSettings(cfg.cpu, out.clock_scale_pct);
                cpu_gpu_.ApplyGpuSettings(cfg.gpu, out.clock_scale_pct);
                last_applied_curve_clk_ = out.clock_scale_pct;
            }
            if (ssam_.IsConnected() && out.prefer_low_tdp != last_palm_low_tdp_) {
                EcProfile target_ec = out.prefer_low_tdp ? EcProfile::LowPower : cfg.ec.profile;
                ssam_.SetPlatformProfile(target_ec);
                // Re-apply fan tier & active RPM on ALL fans so EC doesn't drop fan speed when entering LowPower TDP envelope
                ssam_.SetFanTier(out.fan_tier);
                if (out.fan_target_rpm > 0) {
                    ssam_.SetAllFansActiveRpm(out.fan_target_rpm);
                }
                last_palm_low_tdp_ = out.prefer_low_tdp;
            }
        }

        palm_status_.fan_tier        = out.fan_tier;
        palm_status_.fan_tier_name   = (out.fan_target_rpm >= kFanFullSpeedRpm)
            ? "Full Speed"
            : (out.fan_target_rpm > 0 ? (std::string(FanTierName(out.fan_tier)) + " (" + std::to_string(out.fan_target_rpm) + " RPM)") : FanTierName(out.fan_tier));
        palm_status_.clock_scale_pct = out.clock_scale_pct;
        palm_status_.low_tdp_active  = out.prefer_low_tdp;
        snap.palm_status             = palm_status_;

        curve_status_.active          = true;
        curve_status_.sensor_temp_c   = palm_status_.current_c;
        curve_status_.fan_tier        = out.fan_tier;
        curve_status_.fan_tier_name   = std::string("Palm ") + palm_status_.fan_tier_name;
        curve_status_.clock_scale_pct = out.clock_scale_pct;
        snap.curve_status             = curve_status_;
        return;
    }

    palm_status_.fan_tier        = static_cast<int>(cfg.ec.fan_mode);
    palm_status_.fan_tier_name   = EcFanModeDisplayName(cfg.ec.fan_mode);
    palm_status_.clock_scale_pct = 100;
    palm_status_.low_tdp_active  = false;
    snap.palm_status             = palm_status_;

    // 2. Otherwise evaluate standard 2D Thermal Curve if enabled
    if (!cfg.curve.enabled) {
        // Keep-alive re-assertion for static Full Speed mode so Windows SurfaceThermalService (MPTF)
        // cannot drop the fan back down on its periodic thermal loop ticks.
        if (cfg.ec.fan_mode == EcFanMode::FullSpeed && ssam_.IsConnected()) {
            ssam_.SetFanFullSpeed(true);
            last_applied_fan_rpm_ = kFanFullSpeedRpm;
        }
        curve_status_.active = false;
        curve_status_.sensor_temp_c = 0.0;
        curve_status_.fan_tier = static_cast<int>(cfg.ec.fan_mode);
        curve_status_.fan_tier_name = EcFanModeDisplayName(cfg.ec.fan_mode);
        curve_status_.clock_scale_pct = 100;
        snap.curve_status = curve_status_;
        return;
    }

    double temp_c = snap.soc_max_c;
    if (cfg.curve.sensor == CurveSensor::Gpu && snap.gpu.available) {
        temp_c = snap.gpu.temp_c;
    } else if (cfg.curve.sensor == CurveSensor::ChassisMax && snap.chassis_max_c > 0.0) {
        temp_c = snap.chassis_max_c;
    } else if (temp_c <= 0.0 && snap.gpu.available) {
        temp_c = snap.gpu.temp_c;
    }

    int fan_tier = curve_eval_.EvaluateFanTier(cfg.curve.fan_points, temp_c, cfg.curve.hysteresis_c);
    if (ssam_.IsConnected() && fan_tier != last_applied_curve_fan_) {
        if (ssam_.SetFanTier(fan_tier)) {
            last_applied_curve_fan_ = fan_tier;
        }
    }

    int clk_pct = 100;
    if (cfg.curve.clock_curve_enabled) {
        clk_pct = curve_eval_.EvaluateClockPct(cfg.curve.clock_points, temp_c, cfg.curve.hysteresis_c);
        if (clk_pct != last_applied_curve_clk_) {
            cpu_gpu_.ApplyCpuSettings(cfg.cpu, clk_pct);
            cpu_gpu_.ApplyGpuSettings(cfg.gpu, clk_pct);
            last_applied_curve_clk_ = clk_pct;
        }
    }

    curve_status_.active          = true;
    curve_status_.sensor_temp_c   = std::round(temp_c * 10.0) / 10.0;
    curve_status_.fan_tier        = fan_tier;
    curve_status_.fan_tier_name   = FanTierName(fan_tier);
    curve_status_.clock_scale_pct = clk_pct;
    snap.curve_status             = curve_status_;
}

HardwareSnapshot HardwareController::PollOnceNow(bool include_sam_chassis) {
    std::lock_guard<std::mutex> hw_lk(hw_mutex_);

    if (!sysinfo_loaded_) {
        cached_sysinfo_ = ReadSystemInfo();
        sysinfo_loaded_ = true;
    }

    HardwareSnapshot snap;
    snap.system = cached_sysinfo_;
    snap.ec_profile = ssam_.IsConnected()
        ? ssam_.GetPlatformProfile().value_or(ssam_.TrackedProfile())
        : GetConfig().ec.profile;

    // Scale SAM UART read cadences with the user's configured refresh rate while keeping COM3 safe
    double poll_s = 2.0;
    bool sam_needed_fast = false;
    {
        std::lock_guard<std::mutex> clk(cfg_mutex_);
        poll_s = std::clamp(cfg_.curve.poll_interval_s, 0.5, 10.0);
        sam_needed_fast = cfg_.palm_target.enabled ||
                          (cfg_.curve.enabled && cfg_.curve.sensor == CurveSensor::ChassisMax);
    }
    uint64_t fan_period_ms     = static_cast<uint64_t>(std::max(1000.0, poll_s * 1000.0));
    uint64_t sensors_period_ms = static_cast<uint64_t>(sam_needed_fast ? std::max(1000.0, poll_s * 1000.0)
                                                                       : std::max(2000.0, poll_s * 2000.0));

    // Fan 1 & Fan 2 RPM
    uint64_t now = GetTickCount64();
    if (ssam_.IsConnected() && (last_fan_poll_ms_ == 0 || (now - last_fan_poll_ms_) >= fan_period_ms)) {
        if (auto rpm1 = ssam_.GetFanRpm(0x01)) {
            cached_fan_rpm_   = *rpm1;
            cached_fan_valid_ = true;
        }
        if (auto rpm2 = ssam_.GetFanRpm(0x02)) {
            cached_fan2_rpm_   = *rpm2;
            cached_fan2_valid_ = true;
        }
        last_fan_poll_ms_ = now;
    }
    snap.fan_rpm        = cached_fan_rpm_;
    snap.fan_rpm_valid  = cached_fan_valid_;
    snap.fan2_rpm       = cached_fan2_rpm_;
    snap.fan2_rpm_valid = cached_fan2_valid_;

    // SAM Chassis/VRM Thermal Sensors
    if (include_sam_chassis && ssam_.IsConnected() &&
        (last_sam_sensors_ms_ == 0 || (now - last_sam_sensors_ms_) >= sensors_period_ms))
    {
        auto sensors = ssam_.ReadThermalSensors();
        if (!sensors.empty()) {
            cached_sam_sensors_ = std::move(sensors);
        }
        last_sam_sensors_ms_ = now;
    }
    snap.sam_sensors = cached_sam_sensors_;
    for (const auto& s : snap.sam_sensors) {
        snap.chassis_max_c = std::max(snap.chassis_max_c, s.temp_c);
    }

    // ACPI SoC Thermal Zones
    snap.soc_zones = ReadAcpiThermalZones();
    for (const auto& z : snap.soc_zones) {
        snap.soc_max_c = std::max(snap.soc_max_c, z.temp_c);
    }

    // CPU & GPU
    snap.cpu = cpu_gpu_.GetCpuTelemetry();
    snap.gpu = cpu_gpu_.GetGpuTelemetry();

    // If ACPI thermal zones returned empty (e.g. non-admin or WMI restricted), reflect GPU temp as SoC fallback
    if (snap.soc_max_c <= 0.0 && snap.gpu.available) {
        snap.soc_max_c = snap.gpu.temp_c;
    }

    // Battery, PD Monitor, Peripherals
    snap.battery     = ReadBatteryTelemetry(false);
    snap.pd          = pd_monitor_.Poll(ssam_);
    snap.peripherals = ReadPeripherals();

    // Evaluate closed-loop thermal curve
    EvaluateCurveLocked(snap);

    {
        std::lock_guard<std::mutex> slk(snap_mutex_);
        latest_snap_ = snap;
    }
    return snap;
}

HardwareSnapshot HardwareController::GetLatestSnapshot() const {
    std::lock_guard<std::mutex> slk(snap_mutex_);
    return latest_snap_;
}

std::string HardwareController::ExportDiagnosticsJson() const {
    auto snap = GetLatestSnapshot();
    auto cfg  = GetConfig();
    std::ostringstream os;
    os << std::fixed << std::setprecision(2);
    os << "{\n";
    os << "  \"system\": {\n";
    os << "    \"product_name\": \"" << EscapeJson(snap.system.product_name) << "\",\n";
    os << "    \"bios_version\": \"" << EscapeJson(snap.system.bios_version) << "\",\n";
    os << "    \"sam_firmware\": \"" << EscapeJson(snap.system.sam_firmware) << "\",\n";
    os << "    \"is_elevated\": " << (snap.system.is_elevated ? "true" : "false") << ",\n";
    os << "    \"sam_connected\": " << (snap.system.sam_connected ? "true" : "false") << "\n";
    os << "  },\n";
    os << "  \"ec\": {\n";
    os << "    \"profile\": \"" << EcProfileToString(snap.ec_profile) << "\",\n";
    os << "    \"fan1_rpm\": " << snap.fan_rpm << ",\n";
    os << "    \"fan2_rpm\": " << snap.fan2_rpm << ",\n";
    os << "    \"soc_max_c\": " << snap.soc_max_c << ",\n";
    os << "    \"chassis_max_c\": " << snap.chassis_max_c << "\n";
    os << "  },\n";
    os << "  \"gpu\": {\n";
    os << "    \"available\": " << (snap.gpu.available ? "true" : "false") << ",\n";
    os << "    \"name\": \"" << EscapeJson(snap.gpu.name) << "\",\n";
    os << "    \"temp_c\": " << snap.gpu.temp_c << ",\n";
    os << "    \"power_w\": " << snap.gpu.power_w << ",\n";
    os << "    \"gfx_mhz\": " << snap.gpu.gfx_mhz << ",\n";
    os << "    \"util_pct\": " << snap.gpu.util_pct << ",\n";
    os << "    \"pstate\": \"" << EscapeJson(snap.gpu.pstate) << "\"\n";
    os << "  },\n";
    os << "  \"cpu\": {\n";
    os << "    \"util_pct\": " << snap.cpu.util_pct << ",\n";
    os << "    \"power_overlay\": \"" << EscapeJson(snap.cpu.power_overlay) << "\",\n";
    os << "    \"pcores_count\": " << snap.cpu.pcores.count << ",\n";
    os << "    \"pcores_cur_avg_mhz\": " << snap.cpu.pcores.cur_avg_mhz << ",\n";
    os << "    \"ecores_count\": " << snap.cpu.ecores.count << ",\n";
    os << "    \"ecores_cur_avg_mhz\": " << snap.cpu.ecores.cur_avg_mhz << "\n";
    os << "  },\n";
    os << "  \"battery\": {\n";
    os << "    \"present\": " << (snap.battery.present ? "true" : "false") << ",\n";
    os << "    \"ac_online\": " << (snap.battery.ac_online ? "true" : "false") << ",\n";
    os << "    \"status\": \"" << EscapeJson(snap.battery.status) << "\",\n";
    os << "    \"capacity_pct\": " << snap.battery.capacity_pct << ",\n";
    os << "    \"voltage_v\": " << snap.battery.voltage_v << ",\n";
    os << "    \"power_w\": " << snap.battery.power_w << ",\n";
    os << "    \"health_pct\": " << snap.battery.health_pct << ",\n";
    os << "    \"cycle_count\": " << snap.battery.cycle_count << ",\n";
    os << "    \"charge_limit\": " << snap.battery.charge_limit << "\n";
    os << "  },\n";
    os << "  \"pd\": {\n";
    os << "    \"adapter_rating_w\": " << snap.pd.adapter_rating_w << ",\n";
    os << "    \"charge_voltage_v\": " << snap.pd.charge_voltage_v << ",\n";
    os << "    \"charge_current_a\": " << snap.pd.charge_current_a << ",\n";
    os << "    \"charge_power_w\": " << snap.pd.charge_power_w << ",\n";
    os << "    \"ucsi_version\": " << snap.pd.ucsi_version << ",\n";
    os << "    \"usb4_routers\": " << snap.pd.usb4_routers.size() << ",\n";
    os << "    \"emi_channels\": " << snap.pd.emi_channels.size() << "\n";
    os << "  },\n";
    os << "  \"config\": " << SerializeConfigJson(cfg);
    os << "}\n";
    return os.str();
}

} // namespace slu
