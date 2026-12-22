#include "core/config.h"
#include "core/telemetry.h"

#include <windows.h>

#include <cstdio>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

namespace {

void PrintHelp() {
    std::cout <<
        "slu-ctl — Surface Laptop Ultra (N1X) Hardware Control CLI (Windows)\n"
        "Usage:\n"
        "  slu-ctl status                       Print live telemetry snapshot\n"
        "  slu-ctl profile <mode>               Set EC profile (low-power|balanced|balanced-performance|performance)\n"
        "  slu-ctl fan <mode>                   Set EC fan (linked|quiet|normal|high|max|full|rpm <0|2000-7000>)\n"
        "  slu-ctl palm-target <20-40|off>      Set 20-40 C target palm-rest temperature control\n"
        "  slu-ctl preset <name>                Apply preset (silent|balanced|performance|max_cooling)\n"
        "  slu-ctl battery adaptive             Switch SAM smart charging to Adaptive (100%)\n"
        "  slu-ctl battery limit <20-100>       Set SAM battery charge limit %\n"
        "  slu-ctl pd [--ucsi]                  Print USB-C PD status, EMI rails & USB4 routers\n"
        "  slu-ctl kbd <0-3>                    Set Surface keyboard backlight (0=Off..3=High)\n"
        "  slu-ctl raw-ssh <tc> <tid> <iid> <cid> [hex payload bytes...]\n"
        "  slu-ctl diag                         Export full JSON diagnostics to stdout\n";
}

void PrintStatus(const slu::HardwareSnapshot& s) {
    std::cout << std::fixed << std::setprecision(1);
    std::cout << "=== " << s.system.product_name << " ===\n";
    std::cout << "  BIOS: " << s.system.bios_version
              << " | SAM FW: " << s.system.sam_firmware
              << " | Admin: " << (s.system.is_elevated ? "Yes" : "No")
              << " | SAM EC: " << (s.system.sam_connected ? "Connected" : "Offline") << "\n";
    std::cout << "  EC Profile: " << slu::EcProfileDisplayName(s.ec_profile)
              << " | Fan 1: " << (s.fan_rpm_valid ? (std::to_string(s.fan_rpm) + " RPM") : "N/A")
              << " | Fan 2: " << (s.fan2_rpm_valid ? (std::to_string(s.fan2_rpm) + " RPM") : "N/A")
              << " | SoC Peak: " << s.soc_max_c << " C"
              << " | Chassis Peak: " << s.chassis_max_c << " C\n";
    std::cout << "  Palm-Rest: " << (s.palm_status.sensor_valid ? (std::to_string(s.palm_status.current_c).substr(0, 4) + " C") : "N/A")
              << " (" << s.palm_status.sensor_name << ")"
              << " | Target Control: " << (s.palm_status.enabled ? "ON" : "OFF")
              << " (Target " << s.palm_status.target_c << " C -> " << s.palm_status.fan_tier_name
              << ", " << s.palm_status.clock_scale_pct << "% clk)\n";
    std::cout << "  CPU (" << s.cpu.power_overlay << "): " << s.cpu.util_pct << "% util"
              << " | P-Cores(" << s.cpu.pcores.count << "): " << s.cpu.pcores.cur_avg_mhz << " MHz"
              << " | E-Cores(" << s.cpu.ecores.count << "): " << s.cpu.ecores.cur_avg_mhz << " MHz\n";
    std::cout << "  GPU: " << s.gpu.name
              << " | " << s.gpu.temp_c << " C"
              << " | " << std::setprecision(2) << s.gpu.power_w << " W"
              << " | " << s.gpu.gfx_mhz << " MHz"
              << " | " << s.gpu.util_pct << "% | " << s.gpu.pstate
              << (s.gpu.using_nvml ? " (NVML)" : " (smi)") << "\n";
    std::cout << std::setprecision(1);
    std::cout << "  Battery: " << s.battery.capacity_pct << "% (" << s.battery.status << ")"
              << " | " << std::setprecision(2) << s.battery.voltage_v << " V"
              << " | " << s.battery.power_w << " W"
              << " | Health " << std::setprecision(1) << s.battery.health_pct << "% (" << s.battery.cycle_count << " cycles)"
              << " | Limit: " << (s.battery.ucm_available ? (std::to_string(s.battery.charge_limit) + "%") : "N/A") << "\n";
    std::cout << "  USB-C PD: AC=" << (s.battery.ac_online ? "Online" : "Battery")
              << " | Adapter Rating=" << s.pd.adapter_rating_w << " W"
              << " | Charge Rail=" << std::setprecision(2) << s.pd.charge_voltage_v << "V/" << s.pd.charge_current_a << "A"
              << " | EMI Rails=" << s.pd.emi_channels.size()
              << " | USB4 Routers=" << s.pd.usb4_routers.size() << "\n";
    std::cout << "  Peripherals: Kbd BL=" << (s.peripherals.kbd_bl_available ? std::to_string(s.peripherals.kbd_bl_level) : "N/A")
              << "/3 | OLED BL=" << (s.peripherals.oled_bl_available ? (std::to_string(s.peripherals.oled_bl_pct) + "%") : "N/A") << "\n";

    if (!s.sam_sensors.empty()) {
        std::cout << "  SAM Chassis Sensors:\n";
        for (const auto& t : s.sam_sensors) {
            std::cout << "    [" << t.channel << "] " << std::setw(12) << std::left << t.name
                      << std::right << std::setprecision(1) << t.temp_c << " C\n";
        }
    }
    if (!s.soc_zones.empty()) {
        std::cout << "  ACPI Thermal Zones:\n";
        for (const auto& z : s.soc_zones) {
            std::cout << "    " << std::setw(14) << std::left << z.label
                      << std::right << std::setprecision(1) << z.temp_c << " C\n";
        }
    }
}

void PrintPdStatus(const slu::HardwareSnapshot& s) {
    std::cout << std::fixed << std::setprecision(2);
    std::cout << "=== USB-C PD & Power Monitor ===\n";
    std::cout << "  AC Online:       " << (s.battery.ac_online ? "Yes" : "No") << "\n";
    std::cout << "  Adapter Rating:  " << s.pd.adapter_rating_w << " W (SAM BAT ARTG 0x02/0x11)\n";
    std::cout << "  Charge Voltage:  " << s.pd.charge_voltage_v << " V\n";
    std::cout << "  Charge Current:  " << s.pd.charge_current_a << " A (" << s.pd.charge_power_w << " W)\n";
    std::cout << "  Battery Temp:    Max " << s.pd.bat_temp_max_c << " C / Avg " << s.pd.bat_temp_avg_c << " C\n";
    std::cout << "  UCSI Mailbox:    " << (s.pd.ucsi_mailbox_readable ? "Readable" : "Unavailable")
              << " (v" << std::hex << ((s.pd.ucsi_version >> 8) & 0xFF) << "."
              << ((s.pd.ucsi_version >> 4) & 0xF) << "." << (s.pd.ucsi_version & 0xF)
              << ", CCI=0x" << s.pd.ucsi_last_cci << std::dec << ")\n";
    for (const auto& p : s.pd.ports) {
        std::cout << "  Port " << p.port_index << ": " << (p.connected ? "Connected" : (p.queried ? "Empty" : "Standby"))
                  << " | Mode=" << p.power_op_mode
                  << " | Role=" << p.power_direction
                  << " | Partner=" << p.partner_type;
        if (p.negotiated_w > 0.0) {
            std::cout << " | Contract=" << p.negotiated_v << "V " << p.negotiated_a << "A (" << p.negotiated_w << "W)";
        }
        std::cout << "\n";
        for (size_t k = 0; k < p.partner_pdos.size(); ++k) {
            const auto& pdo = p.partner_pdos[k];
            std::cout << "    PDO[" << (k + 1) << "] " << pdo.type << " "
                      << pdo.min_v << "-" << pdo.max_v << "V " << pdo.max_a << "A (" << pdo.max_w << "W)\n";
        }
    }
    if (!s.pd.emi_channels.empty()) {
        std::cout << "  EMI Power Rails:\n";
        for (const auto& ch : s.pd.emi_channels) {
            std::cout << "    " << ch.meter_name << " / " << ch.channel_name << ": " << ch.power_w << " W\n";
        }
    }
    if (!s.pd.usb4_routers.empty()) {
        std::cout << "  USB4 Host Routers:\n";
        for (const auto& r : s.pd.usb4_routers) {
            std::cout << "    Router #" << r.index << ": " << r.friendly_name
                      << " (" << r.attached_devices.size() << " attached)\n";
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    if (argc < 2) {
        PrintHelp();
        return 0;
    }

    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
    const std::string& cmd = args[0];

    if (cmd == "-h" || cmd == "--help" || cmd == "help") {
        PrintHelp();
        return 0;
    }

    slu::HardwareController ctrl;
    ctrl.Initialize();

    if (cmd == "status") {
        PrintStatus(ctrl.GetLatestSnapshot());
        return 0;
    }
    if (cmd == "diag") {
        std::cout << ctrl.ExportDiagnosticsJson();
        return 0;
    }
    if (cmd == "pd") {
        if (args.size() >= 2 && args[1] == "--ucsi") {
            std::string msg;
            bool ok = ctrl.QueryUcsiPortsActive(msg);
            std::cout << "[UCSI] " << msg << "\n";
            if (ok) ctrl.PollOnceNow(false);
        }
        PrintPdStatus(ctrl.GetLatestSnapshot());
        return 0;
    }
    if (cmd == "profile" && args.size() >= 2) {
        auto cfg = ctrl.GetConfig();
        cfg.ec.profile = slu::EcProfileFromString(args[1]);
        auto res = ctrl.ApplyConfig(cfg, true, false);
        std::cout << res.message << "\n";
        return res.ok ? 0 : 1;
    }
    if (cmd == "fan" && args.size() >= 2) {
        if (args[1] == "rpm" && args.size() >= 3) {
            int rpm = std::stoi(args[2]);
            if (rpm < 0 || rpm > 9000) {
                std::cerr << "RPM must be 0 (auto) or 1..9000.\n";
                return 2;
            }
            bool ok = ctrl.SetFanDirectRpm(static_cast<uint16_t>(rpm));
            std::cout << (ok ? ("Direct SAM fan RPM set to " + std::to_string(rpm) + ".\n")
                             : "Failed to set direct fan RPM (Admin required).\n");
            return ok ? 0 : 1;
        }
        auto cfg = ctrl.GetConfig();
        cfg.curve.enabled = false;
        cfg.palm_target.enabled = false;
        cfg.ec.fan_mode = slu::EcFanModeFromString(args[1]);
        auto res = ctrl.ApplyConfig(cfg, true, false);
        std::cout << res.message << "\n";
        return res.ok ? 0 : 1;
    }
    if (cmd == "palm-target" && args.size() >= 2) {
        auto cfg = ctrl.GetConfig();
        if (args[1] == "off" || args[1] == "disable") {
            cfg.palm_target.enabled = false;
        } else {
            double target_c = std::stod(args[1]);
            if (target_c < slu::kPalmTargetMinC || target_c > slu::kPalmTargetMaxC) {
                std::cerr << "Target palm-rest temperature must be between 20 and 40 C.\n";
                return 2;
            }
            cfg.palm_target.enabled = true;
            cfg.palm_target.target_c = target_c;
        }
        auto res = ctrl.ApplyConfig(cfg, true, false);
        std::cout << "Palm-rest target "
                  << (cfg.palm_target.enabled ? ("set to " + std::to_string(cfg.palm_target.target_c) + " C") : "disabled")
                  << ": " << res.message << "\n";
        return res.ok ? 0 : 1;
    }
    if (cmd == "preset" && args.size() >= 2) {
        auto res = ctrl.ApplyPreset(args[1]);
        std::cout << res.message << "\n";
        return res.ok ? 0 : 1;
    }
    if (cmd == "battery" && args.size() >= 2) {
        auto cfg = ctrl.GetConfig();
        if (args[1] == "adaptive") {
            cfg.battery.charge_mode = slu::ChargeMode::Adaptive;
            cfg.battery.charge_limit = 100;
        } else if (args[1] == "limit" && args.size() >= 3) {
            cfg.battery.charge_mode = slu::ChargeMode::Custom;
            cfg.battery.charge_limit = std::stoi(args[2]);
        } else {
            PrintHelp();
            return 2;
        }
        auto res = ctrl.ApplyConfig(cfg, true, true);
        std::cout << res.message << "\n";
        return res.ok ? 0 : 1;
    }
    if (cmd == "kbd" && args.size() >= 2) {
        int lvl = std::stoi(args[1]);
        bool ok = ctrl.SetKeyboardBacklight(lvl);
        std::cout << (ok ? "Keyboard backlight set.\n" : "Failed to set keyboard backlight.\n");
        return ok ? 0 : 1;
    }
    if (cmd == "raw-ssh" && args.size() >= 5) {
        uint8_t tc  = static_cast<uint8_t>(std::stoul(args[1], nullptr, 16));
        uint8_t tid = static_cast<uint8_t>(std::stoul(args[2], nullptr, 16));
        uint8_t iid = static_cast<uint8_t>(std::stoul(args[3], nullptr, 16));
        uint8_t cid = static_cast<uint8_t>(std::stoul(args[4], nullptr, 16));
        std::vector<uint8_t> payload;
        for (size_t i = 5; i < args.size(); ++i) {
            payload.push_back(static_cast<uint8_t>(std::stoul(args[i], nullptr, 16)));
        }
        auto r = ctrl.SendRawSshCommand(tc, tid, iid, cid, payload, true);
        if (!r.ok) {
            std::cerr << "SSH command failed, Win32 error=" << r.win32_error << "\n";
            return 1;
        }
        std::cout << "OK (" << r.response.size() << " bytes):";
        for (uint8_t b : r.response) {
            char hx[8];
            std::snprintf(hx, sizeof(hx), " %02X", b);
            std::cout << hx;
        }
        std::cout << "\n";
        return 0;
    }

    PrintHelp();
    return 2;
}
