#include "core/config.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

namespace slu {

namespace {

template <typename T>
T ClampVal(T v, T lo, T hi) {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

std::vector<CurvePoint> SanitizePoints(
    const std::vector<CurvePoint>& raw,
    int y_min,
    int y_max,
    const std::vector<CurvePoint>& fallback)
{
    if (raw.size() < 2) return fallback;
    std::vector<CurvePoint> pts;
    pts.reserve(std::min<size_t>(raw.size(), 8));
    for (size_t i = 0; i < raw.size() && i < 8; ++i) {
        CurvePoint p;
        p.temp_c = ClampVal(raw[i].temp_c, 30, 95);
        p.value  = ClampVal(raw[i].value, y_min, y_max);
        pts.push_back(p);
    }
    std::sort(pts.begin(), pts.end(), [](const CurvePoint& a, const CurvePoint& b) {
        return a.temp_c < b.temp_c;
    });
    std::vector<CurvePoint> dedup;
    for (auto p : pts) {
        if (!dedup.empty() && p.temp_c <= dedup.back().temp_c) {
            p.temp_c = std::min(95, dedup.back().temp_c + 2);
        }
        if (!dedup.empty() && p.temp_c <= dedup.back().temp_c) {
            dedup.back().value = p.value;
        } else {
            dedup.push_back(p);
        }
    }
    return dedup.size() >= 2 ? dedup : fallback;
}

// Lightweight JSON extraction helpers (zero external dependency)
std::string Trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::optional<std::string> ExtractRawValue(const std::string& json, const std::string& key, size_t start_pos = 0, size_t end_pos = std::string::npos) {
    if (end_pos == std::string::npos || end_pos > json.size()) end_pos = json.size();
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle, start_pos);
    if (pos == std::string::npos || pos >= end_pos) return std::nullopt;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos || pos >= end_pos) return std::nullopt;
    ++pos;
    while (pos < end_pos && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) ++pos;
    if (pos >= end_pos) return std::nullopt;

    if (json[pos] == '"') {
        size_t end_q = json.find('"', pos + 1);
        if (end_q == std::string::npos || end_q > end_pos) return std::nullopt;
        return json.substr(pos + 1, end_q - pos - 1);
    }
    if (json[pos] == '{' || json[pos] == '[') {
        char open_c = json[pos];
        char close_c = (open_c == '{') ? '}' : ']';
        int depth = 0;
        bool in_str = false;
        for (size_t i = pos; i < end_pos; ++i) {
            if (json[i] == '"' && (i == 0 || json[i - 1] != '\\')) in_str = !in_str;
            if (in_str) continue;
            if (json[i] == open_c) ++depth;
            else if (json[i] == close_c) {
                --depth;
                if (depth == 0) return json.substr(pos, i - pos + 1);
            }
        }
        return std::nullopt;
    }
    size_t stop = pos;
    while (stop < end_pos && json[stop] != ',' && json[stop] != '}' && json[stop] != ']' && json[stop] != '\n' && json[stop] != '\r') ++stop;
    return Trim(json.substr(pos, stop - pos));
}

int ParseIntOr(const std::optional<std::string>& v, int def) {
    if (!v) return def;
    try { return std::stoi(*v); } catch (...) { return def; }
}

double ParseDoubleOr(const std::optional<std::string>& v, double def) {
    if (!v) return def;
    try { return std::stod(*v); } catch (...) { return def; }
}

bool ParseBoolOr(const std::optional<std::string>& v, bool def) {
    if (!v) return def;
    if (*v == "true") return true;
    if (*v == "false") return false;
    return def;
}

std::vector<std::string> ParseStringArray(const std::optional<std::string>& arr, const std::vector<std::string>& fallback) {
    if (!arr) return fallback;
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos < arr->size()) {
        size_t q1 = arr->find('"', pos);
        if (q1 == std::string::npos) break;
        size_t q2 = arr->find('"', q1 + 1);
        if (q2 == std::string::npos) break;
        std::string s = arr->substr(q1 + 1, q2 - q1 - 1);
        if (!s.empty() && std::find(out.begin(), out.end(), s) == out.end()) {
            out.push_back(std::move(s));
        }
        pos = q2 + 1;
        if (out.size() >= 9) break;
    }
    return out.empty() ? fallback : out;
}

std::vector<CurvePoint> ParsePointsArray(const std::optional<std::string>& arr, const std::vector<CurvePoint>& fallback) {
    if (!arr) return fallback;
    std::vector<CurvePoint> pts;
    size_t pos = 0;
    while (pos < arr->size()) {
        size_t lb = arr->find('[', pos);
        if (lb == std::string::npos) break;
        if (lb == 0) { pos = 1; continue; } // outer '['
        size_t rb = arr->find(']', lb + 1);
        if (rb == std::string::npos) break;
        std::string inner = arr->substr(lb + 1, rb - lb - 1);
        size_t comma = inner.find(',');
        if (comma != std::string::npos) {
            try {
                int t = static_cast<int>(std::lround(std::stod(Trim(inner.substr(0, comma)))));
                int y = static_cast<int>(std::lround(std::stod(Trim(inner.substr(comma + 1)))));
                pts.push_back({t, y});
            } catch (...) {}
        }
        pos = rb + 1;
    }
    return pts.size() >= 2 ? pts : fallback;
}

} // namespace

const std::vector<PresetInfo>& GetPresets() {
    static const std::vector<PresetInfo> kPresets = {
        {"silent",      "Silent",      "Low-noise EC fan, power-saving CPPC EPP, gentle clock caps."},
        {"balanced",    "Balanced",    "Full N1X frequency range with adaptive SAM EC thermal management."},
        {"performance", "Performance", "High-responsiveness EC thermal envelope and aggressive CPPC boost."},
        {"max_cooling", "Max Cooling", "Best Performance EC profile with maximum fan tier and unlocked clocks."},
    };
    return kPresets;
}

AppConfig MakeDefaultConfig() {
    return AppConfig{};
}

AppConfig ApplyPresetToConfig(const AppConfig& current, const std::string& preset_key) {
    AppConfig cfg = current;
    if (preset_key == "stock") {
        cfg = MakeDefaultConfig();
        cfg.battery = current.battery;
        return ValidateConfig(cfg);
    }
    cfg.preset = preset_key;
    if (preset_key == "silent") {
        cfg.ec.profile  = EcProfile::LowPower;
        cfg.ec.fan_mode = EcFanMode::Quiet;
        cfg.cpu.epp_pct = 80;
        cfg.cpu.boost_mode = 3; // Efficient Enabled
        cfg.cpu.pcore_min_mhz = kPCoreHwMinMhz;
        cfg.cpu.pcore_max_mhz = 2600;
        cfg.cpu.ecore_min_mhz = kECoreHwMinMhz;
        cfg.cpu.ecore_max_mhz = 2000;
        cfg.gpu.clock_lock_enabled = true;
        cfg.gpu.min_mhz = kGpuHwMinMhz;
        cfg.gpu.max_mhz = 1600;
        cfg.curve.enabled = true;
        cfg.curve.sensor = CurveSensor::SocMax;
        cfg.curve.hysteresis_c = 4.0;
        cfg.curve.fan_points = {{45, 1}, {65, 2}, {78, 3}, {88, 4}};
        cfg.curve.clock_curve_enabled = true;
        cfg.curve.clock_points = {{50, 100}, {70, 90}, {80, 75}, {88, 55}};
    } else if (preset_key == "balanced") {
        cfg.ec.profile  = EcProfile::Normal;
        cfg.ec.fan_mode = EcFanMode::Linked;
        cfg.cpu.epp_pct = 50;
        cfg.cpu.boost_mode = 2;
        cfg.cpu.pcore_min_mhz = kPCoreHwMinMhz;
        cfg.cpu.pcore_max_mhz = kPCoreHwMaxMhz;
        cfg.cpu.ecore_min_mhz = kECoreHwMinMhz;
        cfg.cpu.ecore_max_mhz = kECoreHwMaxMhz;
        cfg.gpu.clock_lock_enabled = false;
        cfg.gpu.min_mhz = kGpuHwMinMhz;
        cfg.gpu.max_mhz = kGpuHwMaxMhz;
        cfg.curve.enabled = false;
        cfg.curve.sensor = CurveSensor::SocMax;
        cfg.curve.hysteresis_c = 3.0;
        cfg.curve.fan_points = {{40, 1}, {55, 2}, {70, 3}, {82, 4}};
        cfg.curve.clock_curve_enabled = false;
        cfg.curve.clock_points = {{50, 100}, {72, 100}, {82, 85}, {90, 65}};
    } else if (preset_key == "performance") {
        cfg.ec.profile  = EcProfile::BestPerformance;
        cfg.ec.fan_mode = EcFanMode::Linked;
        cfg.cpu.epp_pct = 15;
        cfg.cpu.boost_mode = 2;
        cfg.cpu.pcore_min_mhz = kPCoreHwMinMhz;
        cfg.cpu.pcore_max_mhz = kPCoreHwMaxMhz;
        cfg.cpu.ecore_min_mhz = kECoreHwMinMhz;
        cfg.cpu.ecore_max_mhz = kECoreHwMaxMhz;
        cfg.gpu.clock_lock_enabled = false;
        cfg.gpu.min_mhz = kGpuHwMinMhz;
        cfg.gpu.max_mhz = kGpuHwMaxMhz;
        cfg.curve.enabled = true;
        cfg.curve.sensor = CurveSensor::SocMax;
        cfg.curve.hysteresis_c = 2.5;
        cfg.curve.fan_points = {{38, 1}, {50, 2}, {62, 3}, {74, 4}};
        cfg.curve.clock_curve_enabled = false;
        cfg.curve.clock_points = {{50, 100}, {80, 100}, {88, 90}, {94, 75}};
    } else if (preset_key == "max_cooling") {
        cfg.ec.profile  = EcProfile::BestPerformance;
        cfg.ec.fan_mode = EcFanMode::FullSpeed;
        cfg.cpu.epp_pct = 0;
        cfg.cpu.boost_mode = 2;
        cfg.cpu.pcore_min_mhz = kPCoreHwMinMhz;
        cfg.cpu.pcore_max_mhz = kPCoreHwMaxMhz;
        cfg.cpu.ecore_min_mhz = kECoreHwMinMhz;
        cfg.cpu.ecore_max_mhz = kECoreHwMaxMhz;
        cfg.gpu.clock_lock_enabled = false;
        cfg.gpu.min_mhz = kGpuHwMinMhz;
        cfg.gpu.max_mhz = kGpuHwMaxMhz;
        cfg.curve.enabled = false;
        cfg.curve.sensor = CurveSensor::SocMax;
        cfg.curve.hysteresis_c = 2.0;
        cfg.curve.fan_points = {{35, 2}, {48, 3}, {60, 4}, {75, 4}};
        cfg.curve.clock_curve_enabled = false;
        cfg.curve.clock_points = {{50, 100}, {85, 100}, {92, 90}, {95, 80}};
    }
    return ValidateConfig(cfg);
}

AppConfig ValidateConfig(AppConfig cfg) {
    AppConfig def = MakeDefaultConfig();
    cfg.battery.charge_limit = ClampVal(cfg.battery.charge_limit, 20, 100);
    cfg.cpu.epp_pct = ClampVal(cfg.cpu.epp_pct, 0, 100);
    cfg.cpu.boost_mode = ClampVal(cfg.cpu.boost_mode, 0, 6);
    cfg.cpu.pcore_min_mhz = ClampVal(cfg.cpu.pcore_min_mhz, kPCoreHwMinMhz, kPCoreHwMaxMhz);
    cfg.cpu.pcore_max_mhz = ClampVal(cfg.cpu.pcore_max_mhz, kPCoreHwMinMhz, kPCoreHwMaxMhz);
    if (cfg.cpu.pcore_min_mhz > cfg.cpu.pcore_max_mhz) cfg.cpu.pcore_min_mhz = cfg.cpu.pcore_max_mhz;
    cfg.cpu.ecore_min_mhz = ClampVal(cfg.cpu.ecore_min_mhz, kECoreHwMinMhz, kECoreHwMaxMhz);
    cfg.cpu.ecore_max_mhz = ClampVal(cfg.cpu.ecore_max_mhz, kECoreHwMinMhz, kECoreHwMaxMhz);
    if (cfg.cpu.ecore_min_mhz > cfg.cpu.ecore_max_mhz) cfg.cpu.ecore_min_mhz = cfg.cpu.ecore_max_mhz;

    cfg.gpu.min_mhz = ClampVal(cfg.gpu.min_mhz, kGpuHwMinMhz, kGpuHwMaxMhz);
    cfg.gpu.max_mhz = ClampVal(cfg.gpu.max_mhz, kGpuHwMinMhz, kGpuHwMaxMhz);
    if (cfg.gpu.min_mhz > cfg.gpu.max_mhz) cfg.gpu.min_mhz = cfg.gpu.max_mhz;

    cfg.curve.hysteresis_c    = std::round(ClampVal(cfg.curve.hysteresis_c, 0.5, 10.0) * 10.0) / 10.0;
    cfg.curve.poll_interval_s = std::round(ClampVal(cfg.curve.poll_interval_s, 0.5, 10.0) * 2.0) / 2.0;
    cfg.curve.fan_points      = SanitizePoints(cfg.curve.fan_points, 1, 4, def.curve.fan_points);
    cfg.curve.clock_points    = SanitizePoints(cfg.curve.clock_points, 40, 100, def.curve.clock_points);

    if (cfg.overview_plots.empty()) {
        cfg.overview_plots = def.overview_plots;
    } else if (cfg.overview_plots.size() > 9) {
        cfg.overview_plots.resize(9);
    }

    cfg.palm_target.target_c     = std::round(ClampVal(cfg.palm_target.target_c, kPalmTargetMinC, kPalmTargetMaxC) * 2.0) / 2.0;
    cfg.palm_target.hysteresis_c = std::round(ClampVal(cfg.palm_target.hysteresis_c, 0.5, 3.0) * 2.0) / 2.0;
    return cfg;
}

const char* EcProfileToString(EcProfile p) {
    switch (p) {
        case EcProfile::LowPower:          return "low-power";
        case EcProfile::Normal:            return "balanced";
        case EcProfile::BetterPerformance: return "balanced-performance";
        case EcProfile::BestPerformance:   return "performance";
    }
    return "balanced";
}

const char* EcProfileDisplayName(EcProfile p) {
    switch (p) {
        case EcProfile::LowPower:          return "Low Power (Battery Saver)";
        case EcProfile::Normal:            return "Balanced (Normal)";
        case EcProfile::BetterPerformance: return "Better Performance";
        case EcProfile::BestPerformance:   return "Best Performance";
    }
    return "Balanced (Normal)";
}

EcProfile EcProfileFromString(const std::string& s) {
    if (s == "low-power" || s == "low_power" || s == "battery-saver" || s == "2") return EcProfile::LowPower;
    if (s == "balanced-performance" || s == "better-performance" || s == "3")    return EcProfile::BetterPerformance;
    if (s == "performance" || s == "best-performance" || s == "4")               return EcProfile::BestPerformance;
    return EcProfile::Normal;
}

const char* EcFanModeToString(EcFanMode m) {
    switch (m) {
        case EcFanMode::Linked:    return "linked";
        case EcFanMode::Quiet:     return "quiet";
        case EcFanMode::Normal:    return "normal";
        case EcFanMode::High:      return "high";
        case EcFanMode::Max:       return "max";
        case EcFanMode::FullSpeed: return "full_speed";
    }
    return "linked";
}

const char* EcFanModeDisplayName(EcFanMode m) {
    switch (m) {
        case EcFanMode::Linked:    return "Linked to EC Profile";
        case EcFanMode::Quiet:     return "Quiet (EC Tier 1)";
        case EcFanMode::Normal:    return "Normal (EC Tier 2)";
        case EcFanMode::High:      return "High (EC Tier 3)";
        case EcFanMode::Max:       return "Max (EC Tier 4)";
        case EcFanMode::FullSpeed: return "Full Speed (100% RPM)";
    }
    return "Linked to EC Profile";
}

const char* FanTierName(int tier) {
    switch (tier) {
        case 1: return "Quiet";
        case 2: return "Normal";
        case 3: return "High";
        case 4: return "Max";
        case 5: return "Full Speed";
        default: return "Linked";
    }
}

EcFanMode EcFanModeFromString(const std::string& s) {
    if (s == "quiet" || s == "1")  return EcFanMode::Quiet;
    if (s == "normal" || s == "2") return EcFanMode::Normal;
    if (s == "high" || s == "3")   return EcFanMode::High;
    if (s == "max" || s == "4")    return EcFanMode::Max;
    if (s == "full" || s == "full_speed" || s == "full-speed" || s == "100%" || s == "5") return EcFanMode::FullSpeed;
    return EcFanMode::Linked;
}

const char* CurveSensorToString(CurveSensor s) {
    switch (s) {
        case CurveSensor::SocMax:     return "soc_max";
        case CurveSensor::Gpu:        return "gpu";
        case CurveSensor::ChassisMax: return "chassis_max";
    }
    return "soc_max";
}

const char* CurveSensorDisplayName(CurveSensor s) {
    switch (s) {
        case CurveSensor::SocMax:     return "SoC Peak Temperature (ACPI)";
        case CurveSensor::Gpu:        return "Blackwell GB20B GPU Temperature";
        case CurveSensor::ChassisMax: return "Surface Chassis Peak (SAM)";
    }
    return "SoC Peak Temperature (ACPI)";
}

CurveSensor CurveSensorFromString(const std::string& s) {
    if (s == "gpu") return CurveSensor::Gpu;
    if (s == "chassis_max") return CurveSensor::ChassisMax;
    return CurveSensor::SocMax;
}

const char* PalmSensorModeToString(PalmSensorMode m) {
    switch (m) {
        case PalmSensorMode::AutoPalm:   return "auto_palm";
        case PalmSensorMode::ChassisAvg: return "chassis_avg";
        case PalmSensorMode::ChassisMax: return "chassis_max";
        case PalmSensorMode::Battery:    return "battery";
    }
    return "auto_palm";
}

const char* PalmSensorModeDisplayName(PalmSensorMode m) {
    switch (m) {
        case PalmSensorMode::AutoPalm:   return "Auto (Palm / Skin Sensor)";
        case PalmSensorMode::ChassisAvg: return "SAM Chassis Average";
        case PalmSensorMode::ChassisMax: return "SAM Chassis Peak";
        case PalmSensorMode::Battery:    return "Battery Skin / Cell";
    }
    return "Auto (Palm / Skin Sensor)";
}

PalmSensorMode PalmSensorModeFromString(const std::string& s) {
    if (s == "chassis_avg") return PalmSensorMode::ChassisAvg;
    if (s == "chassis_max") return PalmSensorMode::ChassisMax;
    if (s == "battery")     return PalmSensorMode::Battery;
    return PalmSensorMode::AutoPalm;
}

void PalmRestController::Reset() {
    last_fan_tier_.reset();
    last_clock_pct_.reset();
    last_low_tdp_ = false;
}

PalmControlOutput PalmRestController::Evaluate(double current_palm_c, const PalmTargetConfig& cfg) {
    PalmControlOutput out;
    double target = ClampVal(cfg.target_c, kPalmTargetMinC, kPalmTargetMaxC);
    double hyst   = ClampVal(cfg.hysteresis_c, 0.5, 3.0);

    auto tier_for_err = [](double err) -> int {
        if (err > 1.5)  return 4; // Max fan
        if (err > 0.0)  return 3; // High fan (at or above target)
        if (err > -1.5) return 2; // Normal fan (approaching target)
        return 1;                 // Quiet fan (comfortably below target)
    };

    double err = current_palm_c - target;
    int raw_tier = tier_for_err(err);
    if (!last_fan_tier_) {
        last_fan_tier_ = raw_tier;
    } else if (raw_tier > *last_fan_tier_) {
        last_fan_tier_ = raw_tier; // Ramp up immediately
    } else if (raw_tier < *last_fan_tier_) {
        int adj_tier = tier_for_err(err + hyst);
        if (adj_tier < *last_fan_tier_) {
            last_fan_tier_ = adj_tier;
        }
    }
    out.fan_tier = *last_fan_tier_;

    // Map fan tier to direct SAM CID 0x0B active RPM so palm-rest cooling actually spins up
    // even when SoC temperature alone wouldn't trigger the EC's built-in fan table.
    switch (out.fan_tier) {
        case 4:  out.fan_target_rpm = kFanFullSpeedRpm; break; // Full speed blast
        case 3:  out.fan_target_rpm = 4800; break;             // Strong active cooling
        case 2:  out.fan_target_rpm = 3200; break;             // Moderate active airflow
        default: out.fan_target_rpm = 0;    break;             // Release back to EC quiet/auto
    }

    if (cfg.throttle_enabled) {
        auto clk_for_err = [](double e) -> int {
            if (e <= 0.0) return 100;
            // Smooth proportional reduction: -15% per 1.0 C above target, floor 40%
            double pct = 100.0 - e * 15.0;
            int q = static_cast<int>(std::lround(pct / 5.0) * 5);
            return ClampVal(q, 40, 100);
        };
        int raw_clk = clk_for_err(err);
        if (!last_clock_pct_) {
            last_clock_pct_ = raw_clk;
        } else if (raw_clk < *last_clock_pct_) {
            last_clock_pct_ = raw_clk; // Throttle down immediately
        } else if (raw_clk > *last_clock_pct_) {
            int adj_clk = clk_for_err(err + hyst);
            if (adj_clk > *last_clock_pct_) {
                last_clock_pct_ = adj_clk;
            }
        }
        out.clock_scale_pct = *last_clock_pct_;

        if (err >= 2.0) {
            last_low_tdp_ = true;
        } else if (err <= (2.0 - hyst)) {
            last_low_tdp_ = false;
        }
        out.prefer_low_tdp = last_low_tdp_;
    } else {
        last_clock_pct_ = 100;
        last_low_tdp_ = false;
        out.clock_scale_pct = 100;
        out.prefer_low_tdp = false;
    }

    return out;
}

double InterpolateCurve(const std::vector<CurvePoint>& pts, double temp_c) {
    if (pts.empty()) return 0.0;
    if (temp_c <= pts.front().temp_c) return static_cast<double>(pts.front().value);
    if (temp_c >= pts.back().temp_c)  return static_cast<double>(pts.back().value);
    for (size_t i = 0; i + 1 < pts.size(); ++i) {
        int t0 = pts[i].temp_c;
        int y0 = pts[i].value;
        int t1 = pts[i + 1].temp_c;
        int y1 = pts[i + 1].value;
        if (temp_c >= t0 && temp_c <= t1) {
            if (t1 == t0) return static_cast<double>(y1);
            double frac = (temp_c - t0) / static_cast<double>(t1 - t0);
            return y0 + frac * (y1 - y0);
        }
    }
    return static_cast<double>(pts.back().value);
}

void ThermalCurveEvaluator::Reset() {
    last_fan_tier_.reset();
    last_clock_pct_.reset();
}

int ThermalCurveEvaluator::EvaluateFanTier(const std::vector<CurvePoint>& pts, double temp_c, double hysteresis_c) {
    int raw_tier = static_cast<int>(std::lround(ClampVal(InterpolateCurve(pts, temp_c), 1.0, 4.0)));
    if (!last_fan_tier_) {
        last_fan_tier_ = raw_tier;
        return raw_tier;
    }
    if (raw_tier > *last_fan_tier_) {
        // Ramp UP immediately
        last_fan_tier_ = raw_tier;
        return raw_tier;
    }
    if (raw_tier < *last_fan_tier_) {
        // Require cooling past hysteresis band before stepping DOWN
        int adj_tier = static_cast<int>(std::lround(ClampVal(InterpolateCurve(pts, temp_c + hysteresis_c), 1.0, 4.0)));
        if (adj_tier < *last_fan_tier_) {
            last_fan_tier_ = adj_tier;
        }
    }
    return *last_fan_tier_;
}

int ThermalCurveEvaluator::EvaluateClockPct(const std::vector<CurvePoint>& pts, double temp_c, double hysteresis_c) {
    auto quantize = [&](double t) {
        int q = static_cast<int>(std::lround(InterpolateCurve(pts, t) / 5.0) * 5);
        return ClampVal(q, 40, 100);
    };
    int raw_pct = quantize(temp_c);
    if (!last_clock_pct_) {
        last_clock_pct_ = raw_pct;
        return raw_pct;
    }
    if (raw_pct < *last_clock_pct_) {
        // Throttle down promptly
        last_clock_pct_ = raw_pct;
        return raw_pct;
    }
    if (raw_pct > *last_clock_pct_) {
        // Recover clocks only once cooled past hysteresis
        int adj_pct = quantize(temp_c + hysteresis_c);
        if (adj_pct > *last_clock_pct_) {
            last_clock_pct_ = adj_pct;
        }
    }
    return *last_clock_pct_;
}

std::wstring GetConfigFilePath() {
    PWSTR base_path = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &base_path)) && base_path) {
        dir = std::wstring(base_path) + L"\\SLU-Control";
        CoTaskMemFree(base_path);
    } else {
        dir = L".";
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\config.json";
}

std::string SerializeConfigJson(const AppConfig& cfg) {
    std::ostringstream os;
    os << "{\n";
    os << "  \"version\": " << cfg.version << ",\n";
    os << "  \"preset\": \"" << cfg.preset << "\",\n";
    os << "  \"apply_on_launch\": " << (cfg.apply_on_launch ? "true" : "false") << ",\n";
    os << "  \"minimize_to_tray\": " << (cfg.minimize_to_tray ? "true" : "false") << ",\n";
    os << "  \"overview_plots\": [";
    for (size_t i = 0; i < cfg.overview_plots.size(); ++i) {
        if (i > 0) os << ", ";
        os << "\"" << cfg.overview_plots[i] << "\"";
    }
    os << "],\n";
    os << "  \"ec\": {\n";
    os << "    \"platform_profile\": \"" << EcProfileToString(cfg.ec.profile) << "\",\n";
    os << "    \"fan_mode\": \"" << EcFanModeToString(cfg.ec.fan_mode) << "\"\n";
    os << "  },\n";
    os << "  \"battery\": {\n";
    os << "    \"charge_mode\": \"" << (cfg.battery.charge_mode == ChargeMode::Custom ? "custom" : "adaptive") << "\",\n";
    os << "    \"charge_limit\": " << cfg.battery.charge_limit << "\n";
    os << "  },\n";
    os << "  \"cpu\": {\n";
    os << "    \"epp_pct\": " << cfg.cpu.epp_pct << ",\n";
    os << "    \"boost_mode\": " << cfg.cpu.boost_mode << ",\n";
    os << "    \"pcore_min_mhz\": " << cfg.cpu.pcore_min_mhz << ",\n";
    os << "    \"pcore_max_mhz\": " << cfg.cpu.pcore_max_mhz << ",\n";
    os << "    \"ecore_min_mhz\": " << cfg.cpu.ecore_min_mhz << ",\n";
    os << "    \"ecore_max_mhz\": " << cfg.cpu.ecore_max_mhz << "\n";
    os << "  },\n";
    os << "  \"gpu\": {\n";
    os << "    \"clock_lock_enabled\": " << (cfg.gpu.clock_lock_enabled ? "true" : "false") << ",\n";
    os << "    \"min_mhz\": " << cfg.gpu.min_mhz << ",\n";
    os << "    \"max_mhz\": " << cfg.gpu.max_mhz << "\n";
    os << "  },\n";
    os << "  \"curve\": {\n";
    os << "    \"enabled\": " << (cfg.curve.enabled ? "true" : "false") << ",\n";
    os << "    \"sensor\": \"" << CurveSensorToString(cfg.curve.sensor) << "\",\n";
    os << "    \"hysteresis_c\": " << cfg.curve.hysteresis_c << ",\n";
    os << "    \"poll_interval_s\": " << cfg.curve.poll_interval_s << ",\n";
    os << "    \"fan_points\": [";
    for (size_t i = 0; i < cfg.curve.fan_points.size(); ++i) {
        if (i > 0) os << ", ";
        os << "[" << cfg.curve.fan_points[i].temp_c << ", " << cfg.curve.fan_points[i].value << "]";
    }
    os << "],\n";
    os << "    \"clock_curve_enabled\": " << (cfg.curve.clock_curve_enabled ? "true" : "false") << ",\n";
    os << "    \"clock_points\": [";
    for (size_t i = 0; i < cfg.curve.clock_points.size(); ++i) {
        if (i > 0) os << ", ";
        os << "[" << cfg.curve.clock_points[i].temp_c << ", " << cfg.curve.clock_points[i].value << "]";
    }
    os << "]\n";
    os << "  },\n";
    os << "  \"palm_target\": {\n";
    os << "    \"enabled\": " << (cfg.palm_target.enabled ? "true" : "false") << ",\n";
    os << "    \"target_c\": " << cfg.palm_target.target_c << ",\n";
    os << "    \"hysteresis_c\": " << cfg.palm_target.hysteresis_c << ",\n";
    os << "    \"throttle_enabled\": " << (cfg.palm_target.throttle_enabled ? "true" : "false") << ",\n";
    os << "    \"sensor_mode\": \"" << PalmSensorModeToString(cfg.palm_target.sensor_mode) << "\"\n";
    os << "  }\n";
    os << "}\n";
    return os.str();
}

AppConfig ParseConfigJson(const std::string& json) {
    AppConfig cfg = MakeDefaultConfig();
    if (auto v = ExtractRawValue(json, "preset")) cfg.preset = *v;
    cfg.apply_on_launch  = ParseBoolOr(ExtractRawValue(json, "apply_on_launch"), cfg.apply_on_launch);
    cfg.minimize_to_tray = ParseBoolOr(ExtractRawValue(json, "minimize_to_tray"), cfg.minimize_to_tray);
    cfg.overview_plots   = ParseStringArray(ExtractRawValue(json, "overview_plots"), cfg.overview_plots);

    if (auto ec = ExtractRawValue(json, "ec")) {
        if (auto p = ExtractRawValue(*ec, "platform_profile")) cfg.ec.profile = EcProfileFromString(*p);
        if (auto f = ExtractRawValue(*ec, "fan_mode")) cfg.ec.fan_mode = EcFanModeFromString(*f);
    }
    if (auto bat = ExtractRawValue(json, "battery")) {
        if (auto cm = ExtractRawValue(*bat, "charge_mode")) {
            cfg.battery.charge_mode = (*cm == "adaptive") ? ChargeMode::Adaptive : ChargeMode::Custom;
        }
        cfg.battery.charge_limit = ParseIntOr(ExtractRawValue(*bat, "charge_limit"), cfg.battery.charge_limit);
    }
    if (auto cpu = ExtractRawValue(json, "cpu")) {
        cfg.cpu.epp_pct       = ParseIntOr(ExtractRawValue(*cpu, "epp_pct"), cfg.cpu.epp_pct);
        cfg.cpu.boost_mode    = ParseIntOr(ExtractRawValue(*cpu, "boost_mode"), cfg.cpu.boost_mode);
        cfg.cpu.pcore_min_mhz = ParseIntOr(ExtractRawValue(*cpu, "pcore_min_mhz"), cfg.cpu.pcore_min_mhz);
        cfg.cpu.pcore_max_mhz = ParseIntOr(ExtractRawValue(*cpu, "pcore_max_mhz"), cfg.cpu.pcore_max_mhz);
        cfg.cpu.ecore_min_mhz = ParseIntOr(ExtractRawValue(*cpu, "ecore_min_mhz"), cfg.cpu.ecore_min_mhz);
        cfg.cpu.ecore_max_mhz = ParseIntOr(ExtractRawValue(*cpu, "ecore_max_mhz"), cfg.cpu.ecore_max_mhz);
    }
    if (auto gpu = ExtractRawValue(json, "gpu")) {
        cfg.gpu.clock_lock_enabled = ParseBoolOr(ExtractRawValue(*gpu, "clock_lock_enabled"), cfg.gpu.clock_lock_enabled);
        cfg.gpu.min_mhz = ParseIntOr(ExtractRawValue(*gpu, "min_mhz"), cfg.gpu.min_mhz);
        cfg.gpu.max_mhz = ParseIntOr(ExtractRawValue(*gpu, "max_mhz"), cfg.gpu.max_mhz);
    }
    if (auto curve = ExtractRawValue(json, "curve")) {
        cfg.curve.enabled             = ParseBoolOr(ExtractRawValue(*curve, "enabled"), cfg.curve.enabled);
        cfg.curve.clock_curve_enabled = ParseBoolOr(ExtractRawValue(*curve, "clock_curve_enabled"), cfg.curve.clock_curve_enabled);
        if (auto s = ExtractRawValue(*curve, "sensor")) cfg.curve.sensor = CurveSensorFromString(*s);
        cfg.curve.hysteresis_c        = ParseDoubleOr(ExtractRawValue(*curve, "hysteresis_c"), cfg.curve.hysteresis_c);
        cfg.curve.poll_interval_s     = ParseDoubleOr(ExtractRawValue(*curve, "poll_interval_s"), cfg.curve.poll_interval_s);
        cfg.curve.fan_points          = ParsePointsArray(ExtractRawValue(*curve, "fan_points"), cfg.curve.fan_points);
        cfg.curve.clock_points        = ParsePointsArray(ExtractRawValue(*curve, "clock_points"), cfg.curve.clock_points);
    }
    if (auto palm = ExtractRawValue(json, "palm_target")) {
        cfg.palm_target.enabled          = ParseBoolOr(ExtractRawValue(*palm, "enabled"), cfg.palm_target.enabled);
        cfg.palm_target.target_c         = ParseDoubleOr(ExtractRawValue(*palm, "target_c"), cfg.palm_target.target_c);
        cfg.palm_target.hysteresis_c     = ParseDoubleOr(ExtractRawValue(*palm, "hysteresis_c"), cfg.palm_target.hysteresis_c);
        cfg.palm_target.throttle_enabled = ParseBoolOr(ExtractRawValue(*palm, "throttle_enabled"), cfg.palm_target.throttle_enabled);
        if (auto sm = ExtractRawValue(*palm, "sensor_mode")) {
            cfg.palm_target.sensor_mode = PalmSensorModeFromString(*sm);
        }
    }
    return ValidateConfig(cfg);
}

AppConfig LoadConfig(const std::wstring& path) {
    std::wstring p = path.empty() ? GetConfigFilePath() : path;
    std::ifstream in(p, std::ios::binary);
    if (!in) return MakeDefaultConfig();
    std::ostringstream ss;
    ss << in.rdbuf();
    return ParseConfigJson(ss.str());
}

bool SaveConfig(const AppConfig& cfg, const std::wstring& path) {
    AppConfig clean = ValidateConfig(cfg);
    std::wstring p = path.empty() ? GetConfigFilePath() : path;
    std::wstring tmp = p + L".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        std::string data = SerializeConfigJson(clean);
        out.write(data.data(), static_cast<std::streamsize>(data.size()));
        if (!out.good()) return false;
    }
    return MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

} // namespace slu
