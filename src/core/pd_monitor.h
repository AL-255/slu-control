#pragma once

#include "core/ssam.h"

#include <cstdint>
#include <string>
#include <vector>

namespace slu {

struct PdPdoInfo {
    uint32_t    raw = 0;
    std::string type; // "Fixed", "Battery", "Variable", "PPS", "EPR AVS"
    double      min_v = 0.0;
    double      max_v = 0.0;
    double      max_a = 0.0;
    double      max_w = 0.0;
};

struct UcsiPortStatus {
    int                    port_index = 1; // 1..3
    bool                   queried = false;
    bool                   connected = false;
    std::string            power_op_mode;   // "Default", "BC", "PD", "1.5A", "3.0A", "EPR"
    std::string            power_direction; // "Sink (Consumer)", "Source (Provider)"
    std::string            partner_type;    // "DFP", "UFP", "Powered Cable", "Debug", "Audio", "None"
    std::string            charging_status; // "Not Charging", "Nominal", "Slow", "Very Slow"
    uint32_t               rdo = 0;
    int                    selected_pdo_pos = 0;
    double                 negotiated_v = 0.0;
    double                 negotiated_a = 0.0;
    double                 negotiated_w = 0.0;
    std::vector<PdPdoInfo> partner_pdos;
};

struct EmiPowerChannel {
    std::string meter_name;
    std::string channel_name;
    double      power_w = 0.0;
    uint64_t    last_energy_pwh = 0;
    uint64_t    last_time_100ns = 0;
    bool        valid = false;
};

struct Usb4RouterInfo {
    int                      index = 0;
    std::string              instance_id;
    std::string              friendly_name;
    bool                     active = false;
    std::vector<std::string> attached_devices;
};

struct PdMonitorSnapshot {
    // SAM BAT Adapter / Charger Telemetry (always safe, zero UCSI contention)
    bool     sam_available = false;
    bool     ac_online = false;
    double   adapter_rating_w = 0.0;
    double   charge_voltage_v = 0.0;
    double   charge_current_a = 0.0;
    double   charge_power_w = 0.0;
    double   bat_temp_max_c = 0.0;
    double   bat_temp_avg_c = 0.0;
    bool     bcl_enabled = false;
    uint32_t protection_status = 0;

    // UCSI PPM Mailbox (passive read-only snapshot + optional active per-port query)
    bool        ucsi_mailbox_readable = false;
    uint16_t    ucsi_version = 0;
    uint32_t    ucsi_last_cci = 0;
    int         ucsi_num_connectors = 3;
    std::string ucsi_note;
    std::vector<UcsiPortStatus> ports;

    // Windows EMI Power Meter Rails (SurfacePowerMeterDriver)
    std::vector<EmiPowerChannel> emi_channels;

    // USB4 Host Routers (ACPI\NVDA8100\0..2)
    std::vector<Usb4RouterInfo> usb4_routers;
};

// Pure protocol decoders (unit-testable)
PdPdoInfo DecodePdPdo(uint32_t raw_pdo);
UcsiPortStatus DecodeUcsiConnectorStatus(int port_index, const uint8_t msg_in[16]);

class PdMonitor {
public:
    PdMonitor();
    ~PdMonitor();

    // Safe periodic poll: SAM adapter telemetry + EMI power rails + USB4 PnP + passive UCSI mailbox read
    PdMonitorSnapshot Poll(SsamClient& ssam);

    // Explicit on-demand active UCSI per-port query (checks CCI idle first to avoid racing UcmUcsiCx)
    bool QueryUcsiPortsActive(SsamClient& ssam, std::string& status_msg);

    const std::vector<UcsiPortStatus>& LastUcsiPorts() const { return cached_ucsi_ports_; }

private:
    struct EmiDeviceState {
        std::wstring device_path;
        std::string  meter_name;
        uint16_t     version = 0;
        std::vector<std::string> channel_names;
        std::vector<uint64_t>    prev_energy;
        std::vector<uint64_t>    prev_time;
        std::vector<double>      last_watts;
    };

    void InitEmiDevices();
    std::vector<EmiPowerChannel> PollEmiChannels();
    std::vector<Usb4RouterInfo> EnumerateUsb4Routers();
    bool ReadUcsiMailboxPassive(SsamClient& ssam, uint8_t report49[49]);
    bool SendUcsiCommand(SsamClient& ssam, uint64_t control, uint8_t msg_in_out[16], uint32_t& cci_out);

    bool emi_initialized_ = false;
    std::vector<EmiDeviceState> emi_devices_;
    std::vector<UcsiPortStatus> cached_ucsi_ports_;
    bool ucsi_active_queried_ = false;
    uint16_t cached_ucsi_ver_ = 0;
    uint32_t cached_ucsi_cci_ = 0;
    int cached_num_connectors_ = 3;
};

} // namespace slu
