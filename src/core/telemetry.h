#pragma once

#include "core/config.h"
#include "core/cpu_gpu.h"
#include "core/pd_monitor.h"
#include "core/ssam.h"

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace slu {

struct ThermalZoneReading {
    std::string id;
    std::string label;
    double      temp_c = 0.0;
};

struct BatteryTelemetry {
    bool        present = false;
    bool        ac_online = false;
    std::string status = "Unknown";
    int         capacity_pct = 0;
    ChargeMode  charge_mode = ChargeMode::Adaptive;
    int         charge_limit = 100;
    bool        ucm_available = false;
    double      power_w = 0.0;
    double      voltage_v = 0.0;
    double      energy_now_wh = 0.0;
    double      energy_full_wh = 0.0;
    double      energy_design_wh = 0.0;
    double      health_pct = 100.0;
    int         cycle_count = 0;
    std::string manufacturer;
    std::string model;
};

struct PeripheralTelemetry {
    bool kbd_bl_available = false;
    int  kbd_bl_level     = 0; // 0..3
    int  kbd_bl_max       = 3;

    bool oled_bl_available = false;
    int  oled_bl_pct       = 50; // 0..100
};

struct CurveRuntimeStatus {
    bool        active = false;
    double      sensor_temp_c = 0.0;
    int         fan_tier = 0;
    std::string fan_tier_name = "Linked";
    int         clock_scale_pct = 100;
};

struct PalmRestRuntimeStatus {
    bool        enabled = false;
    bool        sensor_valid = false;
    std::string sensor_name = "Unavailable";
    double      current_c = 0.0;
    double      target_c = 26.0;
    int         fan_tier = 1;
    std::string fan_tier_name = "Quiet";
    int         clock_scale_pct = 100;
    bool        low_tdp_active = false;
};

struct SystemInfo {
    std::string product_name = "Microsoft Surface Laptop Ultra";
    std::string bios_version = "Unknown";
    std::string os_version   = "Windows 11 ARM64";
    std::string sam_firmware = "Unavailable";
    bool        is_elevated  = false;
    bool        sam_connected = false;
    std::string sam_status_msg;
};

struct HardwareSnapshot {
    SystemInfo                       system;
    EcProfile                        ec_profile = EcProfile::Normal;
    int                              fan_rpm = 0;
    bool                             fan_rpm_valid = false;
    int                              fan2_rpm = 0;
    bool                             fan2_rpm_valid = false;
    double                           soc_max_c = 0.0;
    double                           chassis_max_c = 0.0;
    std::vector<ThermalZoneReading>  soc_zones;
    std::vector<SamThermalSensor>    sam_sensors;
    BatteryTelemetry                 battery;
    PdMonitorSnapshot                pd;
    CpuTelemetry                     cpu;
    GpuTelemetry                     gpu;
    PeripheralTelemetry              peripherals;
    CurveRuntimeStatus               curve_status;
    PalmRestRuntimeStatus            palm_status;
};

struct ApplyResult {
    bool        ok = true;
    std::string message;
};

class HardwareController {
public:
    HardwareController();
    ~HardwareController();

    bool Initialize();
    void StartBackgroundLoop(std::function<void()> on_snapshot_updated = nullptr);
    void StopBackgroundLoop();

    // Config & Apply
    AppConfig GetConfig() const;
    ApplyResult ApplyConfig(const AppConfig& cfg, bool persist = true, bool force_all = false);
    ApplyResult ApplyPreset(const std::string& preset_key);
    ApplyResult ResetDefaults();

    // Safely release all dynamic runtime overrides (fan RPM floor, EC profile, CPU caps, GPU clock lock)
    // back to stock Balanced Windows defaults without overwriting saved config.json or battery limit.
    void RestoreWindowsDefaultsOnExit();

    // Direct quick actions
    bool SetKeyboardBacklight(int level);
    bool SetDisplayBacklight(int pct);
    bool SetFanDirectRpm(uint16_t rpm); // 0 = auto EC, >0 = direct active RPM floor
    bool QueryUcsiPortsActive(std::string& msg);
    SshResult SendRawSshCommand(uint8_t tc, uint8_t tid, uint8_t iid, uint8_t cid,
                                const std::vector<uint8_t>& payload, bool has_response);

    // Telemetry snapshot (cached from background loop or synchronous one-shot for CLI)
    HardwareSnapshot GetLatestSnapshot() const;
    HardwareSnapshot PollOnceNow(bool include_sam_chassis = true);

    std::string ExportDiagnosticsJson() const;

private:
    void BackgroundThreadFunc();
    void EvaluateCurveLocked(HardwareSnapshot& snap);
    std::vector<ThermalZoneReading> ReadAcpiThermalZones();
    BatteryTelemetry ReadBatteryTelemetry(bool force_ucm = false);
    PeripheralTelemetry ReadPeripherals();
    SystemInfo ReadSystemInfo();

    SsamClient       ssam_;
    PdMonitor        pd_monitor_;
    CpuGpuController cpu_gpu_;

    mutable std::mutex cfg_mutex_;
    AppConfig          cfg_;

    mutable std::mutex hw_mutex_;
    ThermalCurveEvaluator curve_eval_;
    PalmRestController    palm_eval_;
    int      last_applied_curve_fan_ = 0;
    uint16_t last_applied_fan_rpm_   = 0;
    int      last_applied_curve_clk_ = 100;
    bool     last_palm_low_tdp_      = false;
    CurveRuntimeStatus    curve_status_;
    PalmRestRuntimeStatus palm_status_;

    // Throttling caches to protect COM3 UART bandwidth
    uint64_t last_fan_poll_ms_ = 0;
    int      cached_fan_rpm_ = 0;
    bool     cached_fan_valid_ = false;
    int      cached_fan2_rpm_ = 0;
    bool     cached_fan2_valid_ = false;
    uint64_t last_sam_sensors_ms_ = 0;
    std::vector<SamThermalSensor> cached_sam_sensors_;
    uint64_t last_ucm_poll_ms_ = 0;
    bool     cached_ucm_avail_ = false;
    ChargeMode cached_ucm_mode_ = ChargeMode::Adaptive;
    int      cached_ucm_limit_ = 100;

    // Keyboard backlight HID levels
    uint8_t kbd_levels_[4] = {0, 3, 6, 12};
    bool    kbd_levels_probed_ = false;

    mutable std::mutex snap_mutex_;
    HardwareSnapshot   latest_snap_;
    SystemInfo         cached_sysinfo_;
    bool               sysinfo_loaded_ = false;

    std::atomic<bool>  stop_flag_{false};
    std::atomic<bool>  restored_on_exit_{false};
    std::thread        worker_;
    std::function<void()> on_update_cb_;
};

} // namespace slu
