#include "core/config.h"
#include "core/pd_monitor.h"
#include "core/ssam.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>

using namespace slu;

static void TestConfigRoundTrip() {
    AppConfig cfg = ApplyPresetToConfig(MakeDefaultConfig(), "silent");
    cfg.battery.charge_mode = ChargeMode::Custom;
    cfg.battery.charge_limit = 75;
    cfg.curve.hysteresis_c = 4.5;
    cfg.curve.poll_interval_s = 0.5;
    cfg.overview_plots = {"soc_max_c", "palm_c", "fan_rpm", "gpu_gfx_mhz"};

    std::string json = SerializeConfigJson(cfg);
    AppConfig parsed = ParseConfigJson(json);

    assert(parsed.preset == "silent");
    assert(parsed.ec.profile == EcProfile::LowPower);
    assert(parsed.ec.fan_mode == EcFanMode::Quiet);
    assert(parsed.battery.charge_mode == ChargeMode::Custom);
    assert(parsed.battery.charge_limit == 75);
    assert(parsed.cpu.pcore_max_mhz == 2600);
    assert(parsed.gpu.clock_lock_enabled == true);
    assert(parsed.gpu.max_mhz == 1600);
    assert(parsed.curve.enabled == true);
    assert(std::abs(parsed.curve.hysteresis_c - 4.5) < 0.01);
    assert(std::abs(parsed.curve.poll_interval_s - 0.5) < 0.01);
    assert(parsed.overview_plots.size() == 4);
    assert(parsed.overview_plots[2] == "fan_rpm");
    assert(parsed.overview_plots[3] == "gpu_gfx_mhz");
    assert(parsed.curve.fan_points.size() == 4);
    assert(parsed.curve.clock_points.size() == 4);
    std::cout << "[PASS] TestConfigRoundTrip\n";
}

static void TestThermalCurveHysteresis() {
    std::vector<CurvePoint> fan_pts = {{40, 1}, {55, 2}, {70, 3}, {82, 4}};
    ThermalCurveEvaluator eval;

    // Ramp up immediately
    assert(eval.EvaluateFanTier(fan_pts, 40.0, 3.0) == 1);
    assert(eval.EvaluateFanTier(fan_pts, 56.0, 3.0) == 2);
    assert(eval.EvaluateFanTier(fan_pts, 71.0, 3.0) == 3);
    assert(eval.EvaluateFanTier(fan_pts, 83.0, 3.0) == 4);

    // Slight dip inside hysteresis band must hold tier 4
    assert(eval.EvaluateFanTier(fan_pts, 75.0, 3.0) == 4);
    // Cool well below threshold -> steps down
    assert(eval.EvaluateFanTier(fan_pts, 65.0, 3.0) == 3);
    assert(eval.EvaluateFanTier(fan_pts, 35.0, 3.0) == 1);

    // Clock curve hysteresis
    std::vector<CurvePoint> clk_pts = {{50, 100}, {72, 100}, {82, 85}, {90, 65}};
    assert(eval.EvaluateClockPct(clk_pts, 60.0, 3.0) == 100);
    assert(eval.EvaluateClockPct(clk_pts, 82.0, 3.0) == 85);
    assert(eval.EvaluateClockPct(clk_pts, 90.0, 3.0) == 65);
    // Small cooldown must hold throttled state
    assert(eval.EvaluateClockPct(clk_pts, 88.0, 3.0) == 65);
    // Full cooldown recovers
    assert(eval.EvaluateClockPct(clk_pts, 55.0, 3.0) == 100);
    std::cout << "[PASS] TestThermalCurveHysteresis\n";
}

static void TestSshCommandBuffer() {
    // FAN set tier 3: TC=0x05, TID=0x01, IID=0x01, CID=0x0E, has_response=false, payload={0x03}
    auto buf = BuildSshCommandBuffer(kSsamTcFan, kSsamTidSam, 0x01, 0x0E, false, {0x03});
    assert(buf.size() == 8);
    assert(buf[0] == 0x05);
    assert(buf[1] == 0x01);
    assert(buf[2] == 0x01);
    assert(buf[3] == 0x00); // has_response = 0
    assert(buf[4] == 0x0E);
    uint16_t plen = 0;
    std::memcpy(&plen, buf.data() + 5, 2);
    assert(plen == 1);
    assert(buf[7] == 0x03);

    // SAM FW version: TC=0x01, TID=0x01, IID=0x00, CID=0x13, has_response=true, payload={}
    auto fw = BuildSshCommandBuffer(kSsamTcSam, kSsamTidSam, 0x00, 0x13, true, {});
    assert(fw.size() == 7);
    assert(fw[3] == 0x01);
    assert(fw[4] == 0x13);
    std::memcpy(&plen, fw.data() + 5, 2);
    assert(plen == 0);
    // SAM Active Fan RPM override (CID=0x0B): TC=0x05, TID=0x01, IID=0x01, CID=0x0B, payload=7000 LE (0x58, 0x1B)
    uint16_t rpm = kFanFullSpeedRpm;
    std::vector<uint8_t> rpm_pl(2);
    std::memcpy(rpm_pl.data(), &rpm, 2);
    auto rpm_buf = BuildSshCommandBuffer(kSsamTcFan, kSsamTidSam, 0x01, 0x0B, false, rpm_pl);
    assert(rpm_buf.size() == 9);
    assert(rpm_buf[0] == 0x05 && rpm_buf[4] == 0x0B && rpm_buf[5] == 0x02 && rpm_buf[6] == 0x00);
    assert(rpm_buf[7] == 0x58 && rpm_buf[8] == 0x1B);
    // SAM thermal sensor name decoding (struct ssam_tmp_get_name_rsp: 3-byte header + ASCII name)
    std::vector<uint8_t> name_rsp = {0x01, 0x00, 0x00, 'I', '_', 'R', 'T', 'S', 0x00, 0x00, 0x00};
    assert(DecodeSamSensorName(name_rsp, 1) == "I_RTS");
    std::vector<uint8_t> blank_rsp = {0x01, 0x00, 0x00, 0x00, 0x00};
    assert(DecodeSamSensorName(blank_rsp, 5) == "TS5");
    std::cout << "[PASS] TestSshCommandBuffer\n";
}

static void TestPdPdoAndUcsiDecoders() {
    // Standard 20V 5A (100W) Fixed Supply PDO:
    // Voltage = 20V / 0.05 = 400 (0x190) << 10, Current = 5A / 0.01 = 500 (0x1F4)
    uint32_t pdo_100w = (400u << 10) | 500u;
    auto info = DecodePdPdo(pdo_100w);
    assert(info.type == "Fixed");
    assert(std::abs(info.max_v - 20.0) < 0.01);
    assert(std::abs(info.max_a - 5.0) < 0.01);
    assert(std::abs(info.max_w - 100.0) < 0.1);

    // SPR PPS APDO: 3.3V-21.0V @ 5.0A -> supply=3, apdo=0, max_v=210<<17, min_v=33<<8, max_a=100
    uint32_t pdo_pps = (3u << 30) | (210u << 17) | (33u << 8) | 100u;
    auto pps = DecodePdPdo(pdo_pps);
    assert(pps.type == "PPS");
    assert(std::abs(pps.min_v - 3.3) < 0.05);
    assert(std::abs(pps.max_v - 21.0) < 0.05);
    assert(std::abs(pps.max_a - 5.0) < 0.05);

    // UCSI GET_CONNECTOR_STATUS sample: Connected, USB PD (3), Sink (0), Partner=DFP (1), RDO pos=4 @ 3.25A, Nominal charging
    uint8_t msg[16] = {};
    uint16_t flags = (3u) | (1u << 3) | (0u << 4) | (1u << 13);
    std::memcpy(msg + 2, &flags, 2);
    uint32_t rdo = (4u << 28) | (325u << 10) | 325u;
    std::memcpy(msg + 4, &rdo, 4);
    msg[8] = 1; // Nominal charging
    auto st = DecodeUcsiConnectorStatus(2, msg);
    assert(st.port_index == 2);
    assert(st.connected == true);
    assert(st.power_op_mode == "USB PD");
    assert(st.power_direction == "Sink (Consumer)");
    assert(st.selected_pdo_pos == 4);
    assert(std::abs(st.negotiated_a - 3.25) < 0.01);
    assert(st.charging_status == "Nominal");
    std::cout << "[PASS] TestPdPdoAndUcsiDecoders\n";
}

static void TestPalmRestTargetController() {
    AppConfig cfg = MakeDefaultConfig();
    cfg.palm_target.enabled = true;
    cfg.palm_target.target_c = 15.0; // Below 20 C -> must clamp to 20.0 C
    cfg = ValidateConfig(cfg);
    assert(std::abs(cfg.palm_target.target_c - 20.0) < 0.01);

    cfg.palm_target.target_c = 45.0; // Above 40 C -> must clamp to 40.0 C
    cfg = ValidateConfig(cfg);
    assert(std::abs(cfg.palm_target.target_c - 40.0) < 0.01);

    cfg.palm_target.target_c = 36.5; // Valid inside 20..40 C range
    cfg = ValidateConfig(cfg);
    assert(std::abs(cfg.palm_target.target_c - 36.5) < 0.01);

    cfg.palm_target.target_c = 25.0;
    cfg.palm_target.hysteresis_c = 1.0;
    cfg.palm_target.throttle_enabled = true;
    cfg.palm_target.sensor_mode = PalmSensorMode::AutoPalm;

    // JSON round-trip
    std::string json = SerializeConfigJson(cfg);
    AppConfig parsed = ParseConfigJson(json);
    assert(parsed.palm_target.enabled == true);
    assert(std::abs(parsed.palm_target.target_c - 25.0) < 0.01);
    assert(parsed.palm_target.throttle_enabled == true);

    // Closed-loop controller behavior around 25.0 C target
    PalmRestController ctrl;
    auto o1 = ctrl.Evaluate(22.0, cfg.palm_target); // 3C below target
    assert(o1.fan_tier == 1 && o1.clock_scale_pct == 100 && !o1.prefer_low_tdp);

    auto o2 = ctrl.Evaluate(24.5, cfg.palm_target); // approaching target
    assert(o2.fan_tier == 2 && o2.clock_scale_pct == 100);

    auto o3 = ctrl.Evaluate(26.0, cfg.palm_target); // +1.0C above target -> High fan + 85% clk + 4800 RPM
    assert(o3.fan_tier == 3 && o3.fan_target_rpm == 4800 && o3.clock_scale_pct == 85 && !o3.prefer_low_tdp);

    auto o4 = ctrl.Evaluate(27.5, cfg.palm_target); // +2.5C above target -> Max fan + Full Speed RPM + throttled + Low TDP
    assert(o4.fan_tier == 4 && o4.fan_target_rpm == kFanFullSpeedRpm && o4.clock_scale_pct <= 65 && o4.prefer_low_tdp);

    // Small cooldown inside 1.0 C hysteresis band keeps Max fan
    auto o5 = ctrl.Evaluate(26.0, cfg.palm_target);
    assert(o5.fan_tier == 4 && o5.fan_target_rpm == kFanFullSpeedRpm);

    // Full cooldown recovers back to Quiet & 0 RPM auto & 100% clocks
    auto o6 = ctrl.Evaluate(22.0, cfg.palm_target);
    assert(o6.fan_tier == 1 && o6.fan_target_rpm == 0 && o6.clock_scale_pct == 100 && !o6.prefer_low_tdp);

    // Max Cooling preset uses FullSpeed fan mode
    AppConfig max_cfg = ApplyPresetToConfig(MakeDefaultConfig(), "max_cooling");
    assert(max_cfg.ec.fan_mode == EcFanMode::FullSpeed);
    assert(EcFanModeFromString("full") == EcFanMode::FullSpeed);
    assert(EcFanModeFromString("full_speed") == EcFanMode::FullSpeed);
    assert(std::string(EcFanModeToString(EcFanMode::FullSpeed)) == "full_speed");
    std::cout << "[PASS] TestPalmRestTargetController\n";
}

int main() {
    TestConfigRoundTrip();
    TestThermalCurveHysteresis();
    TestPalmRestTargetController();
    TestSshCommandBuffer();
    TestPdPdoAndUcsiDecoders();
    std::cout << "All core unit tests passed.\n";
    return 0;
}
