#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace slu {

// Hardware envelope for Microsoft Surface Laptop Ultra (2115) + NVIDIA RTX Spark N1X
inline constexpr int kPCoreHwMinMhz = 1378;
inline constexpr int kPCoreHwMaxMhz = 4004;
inline constexpr int kECoreHwMinMhz = 338;
inline constexpr int kECoreHwMaxMhz = 2808;
inline constexpr int kGpuHwMinMhz   = 300;
inline constexpr int kGpuHwMaxMhz   = 3003;

// SAM EC Thermal / Performance profile (SSAM_SSH_TC_TMP 0x03/0x03)
enum class EcProfile : uint32_t {
    Normal            = 1, // Balanced
    LowPower          = 2, // Battery Saver
    BetterPerformance = 3, // Balanced-Performance
    BestPerformance   = 4, // Performance
};

// SAM EC Fan mode (SSAM_SSH_TC_FAN 0x05/0x0E profile tiers + 0x05/0x0B direct active RPM)
inline constexpr uint16_t kFanFullSpeedRpm = 7000;

enum class EcFanMode : int {
    Linked    = 0, // Follow EC platform profile
    Quiet     = 1,
    Normal    = 2,
    High      = 3,
    Max       = 4,
    FullSpeed = 5, // Direct SAM CID 0x0B active RPM floor (7000 RPM) + uncap sones (0x15/0x16)
};

enum class ChargeMode : int {
    Adaptive = 0, // SAM_BATTERY_UCM_ADAPTIVE
    Custom   = 1, // SAM_BATTERY_UCM_USER_LIMIT
};

enum class CurveSensor : int {
    SocMax     = 0, // Max of ACPI SoC thermal zones
    Gpu        = 1, // Blackwell GB20B GPU temp
    ChassisMax = 2, // Max of SAM chassis/VRM sensors
};

struct CurvePoint {
    int temp_c = 50;
    int value  = 2; // 1..4 for fan tier, 40..100 for clock scale %
};

struct EcConfig {
    EcProfile profile  = EcProfile::Normal;
    EcFanMode fan_mode = EcFanMode::Linked;
};

struct BatteryConfig {
    ChargeMode charge_mode = ChargeMode::Custom;
    int charge_limit       = 80; // 20..100 %
};

struct CpuConfig {
    int epp_pct       = 50; // Windows EPP 0..100% (0=Max Perf, 50=Balanced, 100=Max Efficiency)
    int boost_mode    = 2;  // 0=Disabled, 1=Enabled, 2=Aggressive, 3=Efficient Enabled, 4=Efficient Aggressive
    int pcore_min_mhz = kPCoreHwMinMhz;
    int pcore_max_mhz = kPCoreHwMaxMhz;
    int ecore_min_mhz = kECoreHwMinMhz;
    int ecore_max_mhz = kECoreHwMaxMhz;
};

struct GpuConfig {
    bool clock_lock_enabled = false;
    int min_mhz             = kGpuHwMinMhz;
    int max_mhz             = kGpuHwMaxMhz;
};

struct CurveConfig {
    bool enabled              = false;
    CurveSensor sensor        = CurveSensor::SocMax;
    double hysteresis_c       = 3.0; // 0.5..10.0 C
    double poll_interval_s    = 2.0; // 0.5..10.0 s (curve & telemetry refresh rate)
    std::vector<CurvePoint> fan_points = {
        {40, 1}, {55, 2}, {70, 3}, {82, 4}
    };
    bool clock_curve_enabled  = false;
    std::vector<CurvePoint> clock_points = {
        {50, 100}, {72, 100}, {82, 85}, {90, 65}
    };
};

inline constexpr double kPalmTargetMinC = 20.0;
inline constexpr double kPalmTargetMaxC = 40.0;

enum class PalmSensorMode : int {
    AutoPalm   = 0, // Auto-select palm-rest / skin SAM sensor (fallback to chassis/battery)
    ChassisAvg = 1, // Average of SAM chassis sensors
    ChassisMax = 2, // Peak of SAM chassis sensors
    Battery    = 3, // SAM battery skin/cell temperature
};

struct PalmTargetConfig {
    bool           enabled          = false;
    double         target_c         = 28.0; // User target: 20.0..40.0 C
    double         hysteresis_c     = 1.0;  // 0.5..3.0 C
    bool           throttle_enabled = true; // Allow CPU/GPU clock & EC TDP scaling to hold target
    PalmSensorMode sensor_mode      = PalmSensorMode::AutoPalm;
};

struct AppConfig {
    int version          = 1;
    std::string preset   = "balanced";
    bool apply_on_launch = false;
    bool minimize_to_tray = true;
    std::vector<std::string> overview_plots = {"soc_max_c", "palm_c", "gpu_power_w"};
    EcConfig ec;
    BatteryConfig battery;
    CpuConfig cpu;
    GpuConfig gpu;
    CurveConfig curve;
    PalmTargetConfig palm_target;
};

struct PresetInfo {
    const char* key;
    const char* label;
    const char* description;
};

const std::vector<PresetInfo>& GetPresets();
AppConfig MakeDefaultConfig();
AppConfig ApplyPresetToConfig(const AppConfig& current, const std::string& preset_key);
AppConfig ValidateConfig(AppConfig cfg);

const char* EcProfileToString(EcProfile p);
const char* EcProfileDisplayName(EcProfile p);
EcProfile EcProfileFromString(const std::string& s);

const char* EcFanModeToString(EcFanMode m);
const char* EcFanModeDisplayName(EcFanMode m);
const char* FanTierName(int tier);
EcFanMode EcFanModeFromString(const std::string& s);

const char* CurveSensorToString(CurveSensor s);
const char* CurveSensorDisplayName(CurveSensor s);
CurveSensor CurveSensorFromString(const std::string& s);

const char* PalmSensorModeToString(PalmSensorMode m);
const char* PalmSensorModeDisplayName(PalmSensorMode m);
PalmSensorMode PalmSensorModeFromString(const std::string& s);

double InterpolateCurve(const std::vector<CurvePoint>& pts, double temp_c);

struct PalmControlOutput {
    int      fan_tier        = 1;    // 1..4
    uint16_t fan_target_rpm  = 0;    // Direct SAM CID 0x0B active RPM (0 = auto EC)
    int      clock_scale_pct = 100;  // 40..100%
    bool     prefer_low_tdp  = false;
};

class PalmRestController {
public:
    void Reset();
    PalmControlOutput Evaluate(double current_palm_c, const PalmTargetConfig& cfg);

private:
    std::optional<int> last_fan_tier_;
    std::optional<int> last_clock_pct_;
    bool               last_low_tdp_ = false;
};

class ThermalCurveEvaluator {
public:
    void Reset();
    int EvaluateFanTier(const std::vector<CurvePoint>& pts, double temp_c, double hysteresis_c);
    int EvaluateClockPct(const std::vector<CurvePoint>& pts, double temp_c, double hysteresis_c);

    std::optional<int> LastFanTier() const { return last_fan_tier_; }
    std::optional<int> LastClockPct() const { return last_clock_pct_; }

private:
    std::optional<int> last_fan_tier_;
    std::optional<int> last_clock_pct_;
};

// Persistence (%ProgramData%\SLU-Control\config.json with user-local fallback)
std::wstring GetConfigFilePath();
AppConfig LoadConfig(const std::wstring& path = L"");
bool SaveConfig(const AppConfig& cfg, const std::wstring& path = L"");
std::string SerializeConfigJson(const AppConfig& cfg);
AppConfig ParseConfigJson(const std::string& json);

} // namespace slu
