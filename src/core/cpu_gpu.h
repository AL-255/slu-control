#pragma once

#include "core/config.h"

#include <string>

namespace slu {

struct CpuClusterTelemetry {
    int count       = 0;
    int cur_avg_mhz = 0;
    int cur_max_mhz = 0;
    int min_mhz     = 0;
    int max_mhz     = 0;
    int hw_min_mhz  = 0;
    int hw_max_mhz  = 0;
    int epp_pct     = 50;
};

struct CpuTelemetry {
    CpuClusterTelemetry pcores; // 10x Cortex-X925 (Efficiency Class 1)
    CpuClusterTelemetry ecores; // 10x Cortex-A725 (Efficiency Class 0)
    int                 boost_mode = 2;
    double              util_pct = 0.0;
    std::string         power_overlay; // "Better Battery", "Balanced", "Best Performance"
};

struct GpuTelemetry {
    bool        available = false;
    bool        using_nvml = false;
    std::string name = "NVIDIA RTX Spark N1X (GB20B)";
    double      temp_c = 0.0;
    double      power_w = 0.0;
    int         gfx_mhz = 0;
    int         util_pct = 0;
    std::string pstate = "N/A";
    int         hw_min_mhz = kGpuHwMinMhz;
    int         hw_max_mhz = kGpuHwMaxMhz;
};

class CpuGpuController {
public:
    CpuGpuController();
    ~CpuGpuController();

    CpuTelemetry GetCpuTelemetry();
    bool ApplyCpuSettings(const CpuConfig& cfg, int clock_scale_pct = 100);
    bool SyncWindowsPowerOverlay(EcProfile profile);

    GpuTelemetry GetGpuTelemetry();
    bool ApplyGpuSettings(const GpuConfig& cfg, int clock_scale_pct = 100);

private:
    bool InitNvml();
    void ShutdownNvml();
    GpuTelemetry GetGpuViaNvidiaSmi();

    // CPU utilization delta state
    uint64_t prev_idle_   = 0;
    uint64_t prev_kernel_ = 0;
    uint64_t prev_user_   = 0;

    // NVML dynamic bindings
    void* nvml_dll_ = nullptr;
    void* nvml_dev_ = nullptr;
    bool  nvml_initialized_ = false;
    bool  nvml_tried_ = false;

    // Cache last applied GPU lock to avoid redundant calls
    bool last_gpu_lock_valid_ = false;
    bool last_gpu_locked_     = false;
    int  last_gpu_min_mhz_    = 0;
    int  last_gpu_max_mhz_    = 0;
};

} // namespace slu
