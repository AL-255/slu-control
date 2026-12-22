#include "core/cpu_gpu.h"

#include <windows.h>
#include <powrprof.h>
#include <winternl.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <vector>

namespace slu {

namespace {

// Windows SUB_PROCESSOR power setting GUIDs (verified on Surface Laptop Ultra N1X)
constexpr GUID kSubProcessor = {
    0x54533251, 0x82be, 0x4824, {0x96, 0xc1, 0x47, 0xb6, 0x0b, 0x74, 0x0d, 0x00}
};
constexpr GUID kGuidMinFreqClass0 = {
    0x2ac92cea, 0x5efa, 0x4a1b, {0xbe, 0xd5, 0x1a, 0x2b, 0xd9, 0xaa, 0x0b, 0x94}
};
constexpr GUID kGuidMinFreqClass1 = {
    0x2ac92cea, 0x5efa, 0x4a1b, {0xbe, 0xd5, 0x1a, 0x2b, 0xd9, 0xaa, 0x0b, 0x95}
};
constexpr GUID kGuidMaxFreqClass0 = {
    0x75b0ae3f, 0xbce0, 0x45a7, {0x8c, 0x89, 0xc9, 0x61, 0x1c, 0x25, 0xe1, 0x00}
};
constexpr GUID kGuidMaxFreqClass1 = {
    0x75b0ae3f, 0xbce0, 0x45a7, {0x8c, 0x89, 0xc9, 0x61, 0x1c, 0x25, 0xe1, 0x01}
};
constexpr GUID kGuidEppClass0 = {
    0x36687f9e, 0xe3a5, 0x4dbf, {0xb1, 0xdc, 0x15, 0xeb, 0x38, 0x1c, 0x68, 0x63}
};
constexpr GUID kGuidEppClass1 = {
    0x36687f9e, 0xe3a5, 0x4dbf, {0xb1, 0xdc, 0x15, 0xeb, 0x38, 0x1c, 0x68, 0x64}
};
constexpr GUID kGuidBoostMode = {
    0xbe337238, 0x0d82, 0x4146, {0xa9, 0x60, 0x4f, 0x37, 0x49, 0xd4, 0x70, 0xc7}
};

// Windows 11 Power Mode Overlay GUIDs
constexpr GUID kOverlayBetterBattery = {
    0x961cc777, 0x2547, 0x4f9d, {0x81, 0x74, 0x7d, 0x86, 0x18, 0x1b, 0x8a, 0x7a}
};
constexpr GUID kOverlayBalanced = {
    0x00000000, 0x0000, 0x0000, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}
};
constexpr GUID kOverlayBestPerformance = {
    0xded574b5, 0x45a0, 0x4f42, {0x87, 0x37, 0x46, 0x34, 0x5c, 0x09, 0xc2, 0x38}
};

using FnPowerSetActiveOverlayScheme  = DWORD (WINAPI*)(const GUID*);
using FnPowerGetActualOverlayScheme  = DWORD (WINAPI*)(GUID*);

struct ProcessorPowerInfo {
    ULONG Number;
    ULONG MaxMhz;
    ULONG CurrentMhz;
    ULONG MhzLimit;
    ULONG MaxIdleState;
    ULONG CurrentIdleState;
};

uint64_t FileTimeToU64(const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

// Minimal NVML ABI declarations (stable C ABI in nvml.dll)
using NvmlReturn = int;
constexpr NvmlReturn kNvmlSuccess = 0;
constexpr unsigned int kNvmlTempGpu = 0;
constexpr unsigned int kNvmlClockGraphics = 0;

struct NvmlUtilization {
    unsigned int gpu;
    unsigned int memory;
};

using FnNvmlInitV2                 = NvmlReturn (*)(void);
using FnNvmlShutdown               = NvmlReturn (*)(void);
using FnNvmlDeviceGetHandleByIndex = NvmlReturn (*)(unsigned int, void**);
using FnNvmlDeviceGetName          = NvmlReturn (*)(void*, char*, unsigned int);
using FnNvmlDeviceGetTemp          = NvmlReturn (*)(void*, unsigned int, unsigned int*);
using FnNvmlDeviceGetPowerUsage    = NvmlReturn (*)(void*, unsigned int*);
using FnNvmlDeviceGetClockInfo     = NvmlReturn (*)(void*, unsigned int, unsigned int*);
using FnNvmlDeviceGetUtil          = NvmlReturn (*)(void*, NvmlUtilization*);
using FnNvmlDeviceGetPstate        = NvmlReturn (*)(void*, unsigned int*);
using FnNvmlDeviceSetLockedClocks  = NvmlReturn (*)(void*, unsigned int, unsigned int);
using FnNvmlDeviceResetLockedClocks= NvmlReturn (*)(void*);

std::string RunProcessCapture(const std::wstring& cmdline) {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE hRead = nullptr, hWrite = nullptr;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) return {};
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = hWrite;
    si.hStdError  = hWrite;

    PROCESS_INFORMATION pi{};
    std::wstring mutable_cmd = cmdline;
    BOOL ok = CreateProcessW(nullptr, mutable_cmd.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(hWrite);
    std::string out;
    if (ok) {
        char buf[512];
        DWORD n = 0;
        while (ReadFile(hRead, buf, sizeof(buf), &n, nullptr) && n > 0) {
            out.append(buf, n);
        }
        WaitForSingleObject(pi.hProcess, 2500);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    CloseHandle(hRead);
    return out;
}

} // namespace

CpuGpuController::CpuGpuController() = default;

CpuGpuController::~CpuGpuController() {
    ShutdownNvml();
}

CpuTelemetry CpuGpuController::GetCpuTelemetry() {
    CpuTelemetry info;
    info.pcores.hw_min_mhz = kPCoreHwMinMhz;
    info.pcores.hw_max_mhz = kPCoreHwMaxMhz;
    info.ecores.hw_min_mhz = kECoreHwMinMhz;
    info.ecores.hw_max_mhz = kECoreHwMaxMhz;

    // 1. CPU utilization via GetSystemTimes
    FILETIME idle_ft{}, kern_ft{}, user_ft{};
    if (GetSystemTimes(&idle_ft, &kern_ft, &user_ft)) {
        uint64_t idle = FileTimeToU64(idle_ft);
        uint64_t kern = FileTimeToU64(kern_ft);
        uint64_t user = FileTimeToU64(user_ft);
        if (prev_kernel_ != 0) {
            uint64_t d_idle = idle - prev_idle_;
            uint64_t d_tot  = (kern - prev_kernel_) + (user - prev_user_);
            if (d_tot > 0 && d_tot >= d_idle) {
                info.util_pct = std::round((static_cast<double>(d_tot - d_idle) * 100.0 / d_tot) * 10.0) / 10.0;
            }
        }
        prev_idle_   = idle;
        prev_kernel_ = kern;
        prev_user_   = user;
    }

    // 2. Per-core frequencies via CallNtPowerInformation(ProcessorInformation)
    SYSTEM_INFO si{};
    GetNativeSystemInfo(&si);
    DWORD ncpu = std::max<DWORD>(1, si.dwNumberOfProcessors);
    std::vector<ProcessorPowerInfo> ppi(ncpu);
    if (CallNtPowerInformation(ProcessorInformation, nullptr, 0,
                               ppi.data(), static_cast<ULONG>(ppi.size() * sizeof(ProcessorPowerInfo))) == 0)
    {
        int p_sum = 0, e_sum = 0;
        for (const auto& c : ppi) {
            bool is_pcore = (c.MaxMhz >= 3300);
            if (is_pcore) {
                info.pcores.count++;
                p_sum += static_cast<int>(c.CurrentMhz);
                info.pcores.cur_max_mhz = std::max(info.pcores.cur_max_mhz, static_cast<int>(c.CurrentMhz));
                info.pcores.hw_max_mhz  = std::max(info.pcores.hw_max_mhz, static_cast<int>(c.MaxMhz));
            } else {
                info.ecores.count++;
                e_sum += static_cast<int>(c.CurrentMhz);
                info.ecores.cur_max_mhz = std::max(info.ecores.cur_max_mhz, static_cast<int>(c.CurrentMhz));
                info.ecores.hw_max_mhz  = std::max(info.ecores.hw_max_mhz, static_cast<int>(c.MaxMhz));
            }
        }
        if (info.pcores.count > 0) info.pcores.cur_avg_mhz = p_sum / info.pcores.count;
        if (info.ecores.count > 0) info.ecores.cur_avg_mhz = e_sum / info.ecores.count;
    }

    // 3. Active Power Scheme CPPC values
    GUID* active_scheme = nullptr;
    if (PowerGetActiveScheme(nullptr, &active_scheme) == ERROR_SUCCESS && active_scheme) {
        SYSTEM_POWER_STATUS sps{};
        bool on_ac = (GetSystemPowerStatus(&sps) && sps.ACLineStatus == 1);
        auto read_idx = [&](const GUID& setting, DWORD def_val) -> DWORD {
            DWORD val = def_val;
            DWORD err = on_ac
                ? PowerReadACValueIndex(nullptr, active_scheme, &kSubProcessor, &setting, &val)
                : PowerReadDCValueIndex(nullptr, active_scheme, &kSubProcessor, &setting, &val);
            return (err == ERROR_SUCCESS) ? val : def_val;
        };
        DWORD e_min = read_idx(kGuidMinFreqClass0, 0);
        DWORD e_max = read_idx(kGuidMaxFreqClass0, 0);
        DWORD p_min = read_idx(kGuidMinFreqClass1, 0);
        DWORD p_max = read_idx(kGuidMaxFreqClass1, 0);
        info.ecores.min_mhz = (e_min == 0) ? kECoreHwMinMhz : static_cast<int>(e_min);
        info.ecores.max_mhz = (e_max == 0) ? kECoreHwMaxMhz : static_cast<int>(e_max);
        info.pcores.min_mhz = (p_min == 0) ? kPCoreHwMinMhz : static_cast<int>(p_min);
        info.pcores.max_mhz = (p_max == 0) ? kPCoreHwMaxMhz : static_cast<int>(p_max);
        info.ecores.epp_pct = static_cast<int>(read_idx(kGuidEppClass0, 50));
        info.pcores.epp_pct = static_cast<int>(read_idx(kGuidEppClass1, 50));
        info.boost_mode     = static_cast<int>(read_idx(kGuidBoostMode, 2));
        LocalFree(active_scheme);
    }

    // 4. Windows Power Mode Overlay
    info.power_overlay = "Balanced";
    if (HMODULE hPowr = GetModuleHandleW(L"powrprof.dll")) {
        auto fn_get = reinterpret_cast<FnPowerGetActualOverlayScheme>(
            GetProcAddress(hPowr, "PowerGetActualOverlayScheme"));
        if (fn_get) {
            GUID ov{};
            if (fn_get(&ov) == ERROR_SUCCESS) {
                if (IsEqualGUID(ov, kOverlayBetterBattery))        info.power_overlay = "Better Battery";
                else if (IsEqualGUID(ov, kOverlayBestPerformance)) info.power_overlay = "Best Performance";
                else                                               info.power_overlay = "Balanced";
            }
        }
    }

    return info;
}

bool CpuGpuController::ApplyCpuSettings(const CpuConfig& cfg, int clock_scale_pct) {
    GUID* active_scheme = nullptr;
    if (PowerGetActiveScheme(nullptr, &active_scheme) != ERROR_SUCCESS || !active_scheme) {
        return false;
    }

    double scale = std::clamp(clock_scale_pct, 40, 100) / 100.0;
    int eff_pmax = std::max(cfg.pcore_min_mhz,
        static_cast<int>(std::lround(kPCoreHwMinMhz + (cfg.pcore_max_mhz - kPCoreHwMinMhz) * scale)));
    int eff_emax = std::max(cfg.ecore_min_mhz,
        static_cast<int>(std::lround(kECoreHwMinMhz + (cfg.ecore_max_mhz - kECoreHwMinMhz) * scale)));

    // 0 in Windows powercfg means "no cap / hardware default"
    DWORD pmin_val = (cfg.pcore_min_mhz <= kPCoreHwMinMhz) ? 0u : static_cast<DWORD>(cfg.pcore_min_mhz);
    DWORD pmax_val = (eff_pmax >= kPCoreHwMaxMhz)          ? 0u : static_cast<DWORD>(eff_pmax);
    DWORD emin_val = (cfg.ecore_min_mhz <= kECoreHwMinMhz) ? 0u : static_cast<DWORD>(cfg.ecore_min_mhz);
    DWORD emax_val = (eff_emax >= kECoreHwMaxMhz)          ? 0u : static_cast<DWORD>(eff_emax);
    DWORD epp_val  = static_cast<DWORD>(std::clamp(cfg.epp_pct, 0, 100));
    DWORD boost    = static_cast<DWORD>(std::clamp(cfg.boost_mode, 0, 6));

    bool ok = true;
    auto write_both = [&](const GUID& setting, DWORD val) {
        DWORD e1 = PowerWriteACValueIndex(nullptr, active_scheme, &kSubProcessor, &setting, val);
        DWORD e2 = PowerWriteDCValueIndex(nullptr, active_scheme, &kSubProcessor, &setting, val);
        if (e1 != ERROR_SUCCESS && e2 != ERROR_SUCCESS) ok = false;
    };

    write_both(kGuidMinFreqClass0, emin_val);
    write_both(kGuidMaxFreqClass0, emax_val);
    write_both(kGuidMinFreqClass1, pmin_val);
    write_both(kGuidMaxFreqClass1, pmax_val);
    write_both(kGuidEppClass0,     epp_val);
    write_both(kGuidEppClass1,     epp_val);
    write_both(kGuidBoostMode,     boost);

    PowerSetActiveScheme(nullptr, active_scheme);
    LocalFree(active_scheme);
    return ok;
}

bool CpuGpuController::SyncWindowsPowerOverlay(EcProfile profile) {
    HMODULE hPowr = GetModuleHandleW(L"powrprof.dll");
    if (!hPowr) return false;
    auto fn_set = reinterpret_cast<FnPowerSetActiveOverlayScheme>(
        GetProcAddress(hPowr, "PowerSetActiveOverlayScheme"));
    if (!fn_set) return false;

    const GUID* target = &kOverlayBalanced;
    if (profile == EcProfile::LowPower) {
        target = &kOverlayBetterBattery;
    } else if (profile == EcProfile::BestPerformance || profile == EcProfile::BetterPerformance) {
        target = &kOverlayBestPerformance;
    }
    return fn_set(target) == ERROR_SUCCESS;
}

bool CpuGpuController::InitNvml() {
    if (nvml_initialized_) return true;
    if (nvml_tried_) return false;
    nvml_tried_ = true;

    HMODULE h = LoadLibraryW(L"nvml.dll");
    if (!h) {
        h = LoadLibraryW(L"C:\\Windows\\System32\\nvml.dll");
    }
    if (!h) return false;

    auto fn_init = reinterpret_cast<FnNvmlInitV2>(GetProcAddress(h, "nvmlInit_v2"));
    auto fn_get  = reinterpret_cast<FnNvmlDeviceGetHandleByIndex>(GetProcAddress(h, "nvmlDeviceGetHandleByIndex_v2"));
    if (!fn_init || !fn_get) {
        FreeLibrary(h);
        return false;
    }
    if (fn_init() != kNvmlSuccess) {
        FreeLibrary(h);
        return false;
    }
    void* dev = nullptr;
    if (fn_get(0, &dev) != kNvmlSuccess || !dev) {
        if (auto fn_shut = reinterpret_cast<FnNvmlShutdown>(GetProcAddress(h, "nvmlShutdown"))) {
            fn_shut();
        }
        FreeLibrary(h);
        return false;
    }

    nvml_dll_ = h;
    nvml_dev_ = dev;
    nvml_initialized_ = true;
    return true;
}

void CpuGpuController::ShutdownNvml() {
    if (nvml_dll_) {
        auto h = static_cast<HMODULE>(nvml_dll_);
        if (nvml_initialized_) {
            if (auto fn_shut = reinterpret_cast<FnNvmlShutdown>(GetProcAddress(h, "nvmlShutdown"))) {
                fn_shut();
            }
        }
        FreeLibrary(h);
        nvml_dll_ = nullptr;
        nvml_dev_ = nullptr;
        nvml_initialized_ = false;
    }
}

GpuTelemetry CpuGpuController::GetGpuViaNvidiaSmi() {
    GpuTelemetry info;
    std::string out = RunProcessCapture(
        L"nvidia-smi --query-gpu=name,temperature.gpu,power.draw,clocks.current.graphics,utilization.gpu,pstate --format=csv,noheader,nounits");
    if (out.empty()) return info;
    size_t nl = out.find('\n');
    std::string line = (nl != std::string::npos) ? out.substr(0, nl) : out;
    std::vector<std::string> parts;
    std::stringstream ss(line);
    std::string item;
    while (std::getline(ss, item, ',')) {
        size_t a = item.find_first_not_of(" \t\r\n");
        size_t b = item.find_last_not_of(" \t\r\n");
        parts.push_back((a == std::string::npos) ? "" : item.substr(a, b - a + 1));
    }
    if (parts.size() >= 6) {
        info.available = true;
        info.name = parts[0];
        try { info.temp_c   = std::round(std::stod(parts[1]) * 10.0) / 10.0; } catch (...) {}
        try { info.power_w  = std::round(std::stod(parts[2]) * 100.0) / 100.0; } catch (...) {}
        try { info.gfx_mhz  = static_cast<int>(std::stod(parts[3])); } catch (...) {}
        try { info.util_pct = static_cast<int>(std::stod(parts[4])); } catch (...) {}
        info.pstate = parts[5];
    }
    return info;
}

GpuTelemetry CpuGpuController::GetGpuTelemetry() {
    if (!InitNvml()) {
        return GetGpuViaNvidiaSmi();
    }

    GpuTelemetry info;
    info.available  = true;
    info.using_nvml = true;
    auto h = static_cast<HMODULE>(nvml_dll_);

    if (auto fn = reinterpret_cast<FnNvmlDeviceGetName>(GetProcAddress(h, "nvmlDeviceGetName"))) {
        char buf[128] = {};
        if (fn(nvml_dev_, buf, sizeof(buf)) == kNvmlSuccess && buf[0]) {
            info.name = buf;
        }
    }
    if (auto fn = reinterpret_cast<FnNvmlDeviceGetTemp>(GetProcAddress(h, "nvmlDeviceGetTemperature"))) {
        unsigned int t = 0;
        if (fn(nvml_dev_, kNvmlTempGpu, &t) == kNvmlSuccess) {
            info.temp_c = static_cast<double>(t);
        }
    }
    if (auto fn = reinterpret_cast<FnNvmlDeviceGetPowerUsage>(GetProcAddress(h, "nvmlDeviceGetPowerUsage"))) {
        unsigned int mw = 0;
        if (fn(nvml_dev_, &mw) == kNvmlSuccess) {
            info.power_w = std::round((mw / 1000.0) * 100.0) / 100.0;
        }
    }
    if (auto fn = reinterpret_cast<FnNvmlDeviceGetClockInfo>(GetProcAddress(h, "nvmlDeviceGetClockInfo"))) {
        unsigned int mhz = 0;
        if (fn(nvml_dev_, kNvmlClockGraphics, &mhz) == kNvmlSuccess) {
            info.gfx_mhz = static_cast<int>(mhz);
        }
    }
    if (auto fn = reinterpret_cast<FnNvmlDeviceGetUtil>(GetProcAddress(h, "nvmlDeviceGetUtilizationRates"))) {
        NvmlUtilization u{};
        if (fn(nvml_dev_, &u) == kNvmlSuccess) {
            info.util_pct = static_cast<int>(u.gpu);
        }
    }
    if (auto fn = reinterpret_cast<FnNvmlDeviceGetPstate>(GetProcAddress(h, "nvmlDeviceGetPerformanceState"))) {
        unsigned int ps = 0;
        if (fn(nvml_dev_, &ps) == kNvmlSuccess && ps <= 15) {
            info.pstate = "P" + std::to_string(ps);
        }
    }
    return info;
}

bool CpuGpuController::ApplyGpuSettings(const GpuConfig& cfg, int clock_scale_pct) {
    double scale = std::clamp(clock_scale_pct, 40, 100) / 100.0;
    bool eff_lock = cfg.clock_lock_enabled || (clock_scale_pct < 100);
    int eff_min = std::clamp(cfg.min_mhz, kGpuHwMinMhz, kGpuHwMaxMhz);
    int base_max = cfg.clock_lock_enabled ? std::clamp(cfg.max_mhz, eff_min, kGpuHwMaxMhz) : kGpuHwMaxMhz;
    int eff_max = std::max(eff_min,
        static_cast<int>(std::lround(kGpuHwMinMhz + (base_max - kGpuHwMinMhz) * scale)));

    if (last_gpu_lock_valid_ &&
        last_gpu_locked_ == eff_lock &&
        (!eff_lock || (last_gpu_min_mhz_ == eff_min && last_gpu_max_mhz_ == eff_max)))
    {
        return true;
    }

    bool ok = false;
    if (InitNvml()) {
        auto h = static_cast<HMODULE>(nvml_dll_);
        if (eff_lock) {
            if (auto fn = reinterpret_cast<FnNvmlDeviceSetLockedClocks>(GetProcAddress(h, "nvmlDeviceSetGpuLockedClocks"))) {
                ok = (fn(nvml_dev_, static_cast<unsigned int>(eff_min), static_cast<unsigned int>(eff_max)) == kNvmlSuccess);
            }
        } else {
            if (auto fn = reinterpret_cast<FnNvmlDeviceResetLockedClocks>(GetProcAddress(h, "nvmlDeviceResetGpuLockedClocks"))) {
                ok = (fn(nvml_dev_) == kNvmlSuccess);
            }
        }
    }

    if (!ok) {
        std::wstring cmd = eff_lock
            ? (L"nvidia-smi -lgc " + std::to_wstring(eff_min) + L"," + std::to_wstring(eff_max))
            : L"nvidia-smi -rgc";
        std::string res = RunProcessCapture(cmd);
        ok = (res.find("Failed") == std::string::npos && res.find("denied") == std::string::npos && !res.empty());
    }

    if (ok) {
        last_gpu_lock_valid_ = true;
        last_gpu_locked_     = eff_lock;
        last_gpu_min_mhz_    = eff_min;
        last_gpu_max_mhz_    = eff_max;
    }
    return ok;
}

} // namespace slu
