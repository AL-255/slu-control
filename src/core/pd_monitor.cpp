#include "core/pd_monitor.h"

#include <windows.h>
#include <winioctl.h>
#include <initguid.h>
#include <emi.h>
#include <cfgmgr32.h>
#include <hidsdi.h>
#include <setupapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace slu {

namespace {

// SurfacePowerMeterDriver also registers custom GUID {AAA1E791-BC4F-4E5D-AF22-98041220D2AD}
constexpr GUID kGuidSurfacePowerMeterAlt = {
    0xaaa1e791, 0xbc4f, 0x4e5d,
    {0xaf, 0x22, 0x98, 0x04, 0x12, 0x20, 0xd2, 0xad}
};

constexpr GUID kGuidUsb4RootRouter = {
    0x3b6d80c9, 0x039c, 0x44ca,
    {0xba, 0x0e, 0x33, 0xba, 0x62, 0xa5, 0xcf, 0xb8}
};

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int sz = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (sz <= 0) return {};
    std::string out(static_cast<size_t>(sz), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), sz, nullptr, nullptr);
    return out;
}

// UCSI HID Feature Report 0x32 offsets (matches Linux ucsi_surface_hid.c)
constexpr uint8_t kUcsiHidReportId   = 0x32;
constexpr size_t  kUcsiHidReportLen  = 49;
constexpr size_t  kUcsiOffVersion    = 1;
constexpr size_t  kUcsiOffCci        = 5;
constexpr size_t  kUcsiOffControl    = 9;
constexpr size_t  kUcsiOffMessageIn  = 17;

// UCSI CCI flags
constexpr uint32_t kUcsiCciBusy            = (1u << 28);
constexpr uint32_t kUcsiCciAckComplete     = (1u << 29);
constexpr uint32_t kUcsiCciError           = (1u << 30);
constexpr uint32_t kUcsiCciCommandComplete = (1u << 31);

// UCSI Commands
constexpr uint8_t kUcsiCmdAckCcCi             = 0x04;
constexpr uint8_t kUcsiCmdGetCapability       = 0x06;
constexpr uint8_t kUcsiCmdGetPdos             = 0x10;
constexpr uint8_t kUcsiCmdGetConnectorStatus  = 0x12;

} // namespace

PdPdoInfo DecodePdPdo(uint32_t raw_pdo) {
    PdPdoInfo info;
    info.raw = raw_pdo;
    if (raw_pdo == 0) {
        info.type = "Empty";
        return info;
    }
    uint32_t supply_type = (raw_pdo >> 30) & 0x3;
    if (supply_type == 0) {
        // Fixed Supply PDO: Voltage [19:10] in 50mV, Max Current [9:0] in 10mA
        info.type  = "Fixed";
        double v   = ((raw_pdo >> 10) & 0x3FF) * 0.05;
        double a   = (raw_pdo & 0x3FF) * 0.01;
        info.min_v = v;
        info.max_v = v;
        info.max_a = a;
        info.max_w = std::round(v * a * 10.0) / 10.0;
    } else if (supply_type == 1) {
        // Battery Supply PDO: Max V [29:20] 50mV, Min V [19:10] 50mV, Max Power [9:0] 250mW
        info.type  = "Battery";
        info.max_v = ((raw_pdo >> 20) & 0x3FF) * 0.05;
        info.min_v = ((raw_pdo >> 10) & 0x3FF) * 0.05;
        info.max_w = (raw_pdo & 0x3FF) * 0.25;
        info.max_a = (info.max_v > 0.0) ? (info.max_w / info.max_v) : 0.0;
    } else if (supply_type == 2) {
        // Variable Supply PDO: Max V [29:20] 50mV, Min V [19:10] 50mV, Max Current [9:0] 10mA
        info.type  = "Variable";
        info.max_v = ((raw_pdo >> 20) & 0x3FF) * 0.05;
        info.min_v = ((raw_pdo >> 10) & 0x3FF) * 0.05;
        info.max_a = (raw_pdo & 0x3FF) * 0.01;
        info.max_w = std::round(info.max_v * info.max_a * 10.0) / 10.0;
    } else {
        // Augmented PDO (APDO): bits [29:28] determine subtype
        uint32_t apdo_type = (raw_pdo >> 28) & 0x3;
        if (apdo_type == 0) {
            // SPR Programmable Power Supply (PPS): Max V [24:17] 100mV, Min V [15:8] 100mV, Max I [6:0] 50mA
            info.type  = "PPS";
            info.max_v = ((raw_pdo >> 17) & 0xFF) * 0.1;
            info.min_v = ((raw_pdo >> 8) & 0xFF) * 0.1;
            info.max_a = (raw_pdo & 0x7F) * 0.05;
            info.max_w = std::round(info.max_v * info.max_a * 10.0) / 10.0;
        } else if (apdo_type == 1) {
            // EPR Adjustable Voltage Supply (AVS): Max V [25:17] 100mV, Min V [15:8] 100mV, PDP [7:0] 1W
            info.type  = "EPR AVS";
            info.max_v = ((raw_pdo >> 17) & 0x1FF) * 0.1;
            info.min_v = ((raw_pdo >> 8) & 0xFF) * 0.1;
            info.max_w = static_cast<double>(raw_pdo & 0xFF);
            info.max_a = (info.max_v > 0.0) ? std::round((info.max_w / info.max_v) * 100.0) / 100.0 : 0.0;
        } else {
            info.type = "APDO";
        }
    }
    return info;
}

UcsiPortStatus DecodeUcsiConnectorStatus(int port_index, const uint8_t msg_in[16]) {
    UcsiPortStatus st;
    st.port_index = port_index;
    st.queried = true;

    // UCSI GET_CONNECTOR_STATUS (9+ bytes):
    // bytes [0..1]: Connector Status Change (16 bits)
    // byte  [2]:
    //   [2:0] Power Operation Mode (0=None,1=USB Default,2=BC,3=PD,4=Type-C 1.5A,5=Type-C 3.0A,6=Type-C 5A/EPR)
    //   [3]   Connect Status
    //   [4]   Power Direction (0=Consumer/Sink, 1=Provider/Source)
    //   [7:5] Connector Partner Flags (bits 0..2)
    // byte  [3]:
    //   [4:0] Connector Partner Flags (bits 3..7)
    //   [7:5] Connector Partner Type (1=DFP, 2=UFP, 3=Powered Cable No UFP, 4=Powered Cable+UFP, 5=Debug, 6=Audio)
    // bytes [4..7]: Request Data Object (RDO, 32-bit LE)
    // byte  [8]:
    //   [1:0] Battery Charging Capability Status (0=Not Charging, 1=Nominal, 2=Slow, 3=Very Slow)
    uint16_t flags = 0;
    std::memcpy(&flags, msg_in + 2, 2);

    uint32_t op_mode = flags & 0x7u;
    st.connected     = ((flags >> 3) & 0x1u) != 0;
    bool is_provider = ((flags >> 4) & 0x1u) != 0;
    uint32_t partner_type = (flags >> 13) & 0x7u;

    switch (op_mode) {
        case 1: st.power_op_mode = "USB Default"; break;
        case 2: st.power_op_mode = "BC 1.2"; break;
        case 3: st.power_op_mode = "USB PD"; break;
        case 4: st.power_op_mode = "Type-C 1.5A"; break;
        case 5: st.power_op_mode = "Type-C 3.0A"; break;
        case 6: st.power_op_mode = "USB PD EPR"; break;
        default: st.power_op_mode = st.connected ? "Default" : "Disconnected"; break;
    }

    st.power_direction = st.connected ? (is_provider ? "Source (Provider)" : "Sink (Consumer)") : "—";

    switch (partner_type) {
        case 1: st.partner_type = "DFP (Host/Charger)"; break;
        case 2: st.partner_type = "UFP (Device)"; break;
        case 3: st.partner_type = "Powered Cable"; break;
        case 4: st.partner_type = "Powered Cable + UFP"; break;
        case 5: st.partner_type = "Debug Accessory"; break;
        case 6: st.partner_type = "Audio Accessory"; break;
        default: st.partner_type = st.connected ? "Connected" : "None"; break;
    }

    std::memcpy(&st.rdo, msg_in + 4, 4);
    if (st.rdo != 0) {
        // Standard Fixed/Variable RDO: Object Position [30:28] (or [31:28] in PD 3.1 EPR), Operating Current [19:10] in 10mA
        st.selected_pdo_pos = static_cast<int>((st.rdo >> 28) & 0xFu);
        st.negotiated_a = ((st.rdo >> 10) & 0x3FFu) * 0.01;
    }

    uint8_t bcs = msg_in[8] & 0x03u;
    switch (bcs) {
        case 1: st.charging_status = "Nominal"; break;
        case 2: st.charging_status = "Slow Charging"; break;
        case 3: st.charging_status = "Very Slow Charging"; break;
        default: st.charging_status = "Not Charging"; break;
    }

    return st;
}

PdMonitor::PdMonitor() {
    cached_ucsi_ports_.resize(3);
    for (int i = 0; i < 3; ++i) {
        cached_ucsi_ports_[i].port_index = i + 1;
        cached_ucsi_ports_[i].power_op_mode = "Not queried";
        cached_ucsi_ports_[i].power_direction = "—";
        cached_ucsi_ports_[i].partner_type = "—";
        cached_ucsi_ports_[i].charging_status = "—";
    }
}

PdMonitor::~PdMonitor() = default;

void PdMonitor::InitEmiDevices() {
    if (emi_initialized_) return;
    emi_initialized_ = true;

    std::vector<std::wstring> paths = EnumerateDeviceInterfacePaths(GUID_DEVICE_ENERGY_METER);
    auto alt = EnumerateDeviceInterfacePaths(kGuidSurfacePowerMeterAlt);
    for (const auto& p : alt) {
        if (std::find(paths.begin(), paths.end(), p) == paths.end()) {
            paths.push_back(p);
        }
    }

    for (const auto& path : paths) {
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;

        EMI_VERSION ver{};
        DWORD bytes = 0;
        if (!DeviceIoControl(h, IOCTL_EMI_GET_VERSION, nullptr, 0, &ver, sizeof(ver), &bytes, nullptr)) {
            CloseHandle(h);
            continue;
        }
        EMI_METADATA_SIZE meta_sz{};
        if (!DeviceIoControl(h, IOCTL_EMI_GET_METADATA_SIZE, nullptr, 0, &meta_sz, sizeof(meta_sz), &bytes, nullptr) ||
            meta_sz.MetadataSize == 0 || meta_sz.MetadataSize > 65536) {
            CloseHandle(h);
            continue;
        }

        std::vector<uint8_t> meta_buf(meta_sz.MetadataSize);
        if (!DeviceIoControl(h, IOCTL_EMI_GET_METADATA, nullptr, 0, meta_buf.data(), meta_sz.MetadataSize, &bytes, nullptr)) {
            CloseHandle(h);
            continue;
        }

        EmiDeviceState dev;
        dev.device_path = path;
        dev.version = ver.EmiVersion;

        if (ver.EmiVersion == EMI_VERSION_V1 && meta_sz.MetadataSize >= sizeof(EMI_METADATA_V1)) {
            const auto* m1 = reinterpret_cast<const EMI_METADATA_V1*>(meta_buf.data());
            std::wstring model(m1->HardwareModel, wcsnlen(m1->HardwareModel, EMI_NAME_MAX));
            std::wstring cname(m1->MeteredHardwareName, m1->MeteredHardwareNameSize / sizeof(wchar_t));
            while (!cname.empty() && cname.back() == L'\0') cname.pop_back();
            dev.meter_name = WideToUtf8(model.empty() ? L"PowerMeter" : model);
            dev.channel_names.push_back(WideToUtf8(cname.empty() ? L"System" : cname));
        } else if (ver.EmiVersion == EMI_VERSION_V2 && meta_sz.MetadataSize >= sizeof(EMI_METADATA_V2)) {
            const auto* m2 = reinterpret_cast<const EMI_METADATA_V2*>(meta_buf.data());
            std::wstring model(m2->HardwareModel, wcsnlen(m2->HardwareModel, EMI_NAME_MAX));
            dev.meter_name = WideToUtf8(model.empty() ? L"SurfacePowerMeter" : model);
            const uint8_t* ptr = reinterpret_cast<const uint8_t*>(m2->Channels);
            const uint8_t* end = meta_buf.data() + meta_sz.MetadataSize;
            for (USHORT c = 0; c < m2->ChannelCount && ptr + FIELD_OFFSET(EMI_CHANNEL_V2, ChannelName) <= end; ++c) {
                const auto* ch = reinterpret_cast<const EMI_CHANNEL_V2*>(ptr);
                size_t len = EMI_CHANNEL_V2_LENGTH(ch->ChannelNameSize);
                if (ptr + len > end) break;
                std::wstring cname(ch->ChannelName, ch->ChannelNameSize / sizeof(wchar_t));
                while (!cname.empty() && cname.back() == L'\0') cname.pop_back();
                dev.channel_names.push_back(WideToUtf8(cname.empty() ? (L"Ch" + std::to_wstring(c)) : cname));
                ptr += len;
            }
        }

        CloseHandle(h);
        if (!dev.channel_names.empty()) {
            size_t n = dev.channel_names.size();
            dev.prev_energy.assign(n, 0);
            dev.prev_time.assign(n, 0);
            dev.last_watts.assign(n, 0.0);
            emi_devices_.push_back(std::move(dev));
        }
    }
}

std::vector<EmiPowerChannel> PdMonitor::PollEmiChannels() {
    InitEmiDevices();
    std::vector<EmiPowerChannel> out;

    for (auto& dev : emi_devices_) {
        HANDLE h = CreateFileW(dev.device_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;

        size_t n = dev.channel_names.size();
        std::vector<EMI_CHANNEL_MEASUREMENT_DATA> data(n);
        DWORD bytes = 0;
        if (DeviceIoControl(h, IOCTL_EMI_GET_MEASUREMENT, nullptr, 0,
                            data.data(), static_cast<DWORD>(n * sizeof(EMI_CHANNEL_MEASUREMENT_DATA)),
                            &bytes, nullptr))
        {
            size_t got = std::min(n, static_cast<size_t>(bytes / sizeof(EMI_CHANNEL_MEASUREMENT_DATA)));
            for (size_t i = 0; i < got; ++i) {
                uint64_t e = data[i].AbsoluteEnergy;
                uint64_t t = data[i].AbsoluteTime;
                double watts = dev.last_watts[i];
                if (dev.prev_time[i] != 0 && t > dev.prev_time[i] && e >= dev.prev_energy[i]) {
                    double de = static_cast<double>(e - dev.prev_energy[i]);
                    double dt = static_cast<double>(t - dev.prev_time[i]);
                    // 1 pWh / 100ns tick = 0.036 W
                    watts = std::round(((de / dt) * 0.036) * 100.0) / 100.0;
                    dev.last_watts[i] = watts;
                }
                dev.prev_energy[i] = e;
                dev.prev_time[i]   = t;

                EmiPowerChannel ch;
                ch.meter_name      = dev.meter_name;
                ch.channel_name    = dev.channel_names[i];
                ch.power_w         = watts;
                ch.last_energy_pwh = e;
                ch.last_time_100ns = t;
                ch.valid           = true;
                out.push_back(std::move(ch));
            }
        }
        CloseHandle(h);
    }
    return out;
}

std::vector<Usb4RouterInfo> PdMonitor::EnumerateUsb4Routers() {
    std::vector<Usb4RouterInfo> routers;
    auto paths = EnumerateDeviceInterfacePaths(kGuidUsb4RootRouter);

    HDEVINFO dev_info = SetupDiGetClassDevsW(
        &kGuidUsb4RootRouter, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (dev_info == INVALID_HANDLE_VALUE) {
        return routers;
    }

    SP_DEVINFO_DATA dev_data{};
    dev_data.cbSize = sizeof(dev_data);
    for (DWORD idx = 0; SetupDiEnumDeviceInfo(dev_info, idx, &dev_data); ++idx) {
        Usb4RouterInfo r;
        r.index = static_cast<int>(idx);
        r.active = true;

        wchar_t inst_id[256] = {};
        if (CM_Get_Device_IDW(dev_data.DevInst, inst_id, 256, 0) == CR_SUCCESS) {
            r.instance_id = WideToUtf8(inst_id);
        }

        wchar_t desc[256] = {};
        if (SetupDiGetDeviceRegistryPropertyW(dev_info, &dev_data, SPDRP_FRIENDLYNAME, nullptr,
                                              reinterpret_cast<PBYTE>(desc), sizeof(desc), nullptr) ||
            SetupDiGetDeviceRegistryPropertyW(dev_info, &dev_data, SPDRP_DEVICEDESC, nullptr,
                                              reinterpret_cast<PBYTE>(desc), sizeof(desc), nullptr))
        {
            r.friendly_name = WideToUtf8(desc);
        } else {
            r.friendly_name = "USB4 Root Router " + std::to_string(idx);
        }

        // Enumerate direct child devices attached to this USB4 router
        DEVINST child = 0;
        if (CM_Get_Child(&child, dev_data.DevInst, 0) == CR_SUCCESS) {
            do {
                wchar_t cid[256] = {};
                if (CM_Get_Device_IDW(child, cid, 256, 0) == CR_SUCCESS) {
                    r.attached_devices.push_back(WideToUtf8(cid));
                }
                DEVINST sib = 0;
                if (CM_Get_Sibling(&sib, child, 0) != CR_SUCCESS) break;
                child = sib;
            } while (child != 0);
        }

        routers.push_back(std::move(r));
    }

    SetupDiDestroyDeviceInfoList(dev_info);
    return routers;
}

bool PdMonitor::ReadUcsiMailboxPassive(SsamClient& ssam, uint8_t report49[49]) {
    // 1. Try Windows HID GET_FEATURE on HID\Target_SAM&Category_HID (045E:0C97) first
    GUID hid_guid{};
    HidD_GetHidGuid(&hid_guid);
    auto hid_paths = EnumerateDeviceInterfacePaths(hid_guid);
    for (const auto& p : hid_paths) {
        std::wstring low = p;
        std::transform(low.begin(), low.end(), low.begin(), ::towlower);
        if (low.find(L"target_sam") == std::wstring::npos && low.find(L"0c97") == std::wstring::npos) {
            continue;
        }
        HANDLE h = CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        }
        if (h != INVALID_HANDLE_VALUE) {
            std::memset(report49, 0, kUcsiHidReportLen);
            report49[0] = kUcsiHidReportId;
            if (HidD_GetFeature(h, report49, kUcsiHidReportLen)) {
                CloseHandle(h);
                return true;
            }
            CloseHandle(h);
        }
    }

    // 2. Fallback: passive GET_FEATURE via SurfaceSerialHubDriver (TC=0x15 HID, IID=0x07, CID=0x02)
    if (ssam.IsConnected()) {
        std::vector<uint8_t> payload = {kUcsiHidReportId};
        auto r = ssam.SendCommand(kSsamTcHid, kSsamTidSam, 0x07, 0x02, payload, true, 64, 0);
        if (r.ok && r.response.size() >= kUcsiHidReportLen) {
            std::memcpy(report49, r.response.data(), kUcsiHidReportLen);
            return true;
        }
    }
    return false;
}

bool PdMonitor::SendUcsiCommand(SsamClient& ssam, uint64_t control, uint8_t msg_in_out[16], uint32_t& cci_out) {
    if (!ssam.IsConnected()) return false;

    // Build 49-byte Feature Report 0x32: [0]=0x32, [9..16]=control
    std::vector<uint8_t> report(kUcsiHidReportLen, 0);
    report[0] = kUcsiHidReportId;
    std::memcpy(report.data() + kUcsiOffControl, &control, 8);

    // Send SET_FEATURE via SAM TC=0x15 HID, IID=0x07, CID=0x03
    auto sr = ssam.SendCommand(kSsamTcHid, kSsamTidSam, 0x07, 0x03, report, false, 0, 0);
    if (!sr.ok) return false;

    // Poll GET_FEATURE until CommandComplete (max 600ms)
    for (int i = 0; i < 12; ++i) {
        Sleep(50);
        uint8_t resp[kUcsiHidReportLen] = {};
        if (!ReadUcsiMailboxPassive(ssam, resp)) continue;
        uint32_t cci = 0;
        std::memcpy(&cci, resp + kUcsiOffCci, 4);
        if ((cci & kUcsiCciBusy) != 0) continue;
        if ((cci & (kUcsiCciCommandComplete | kUcsiCciAckComplete | kUcsiCciError)) != 0) {
            cci_out = cci;
            std::memcpy(msg_in_out, resp + kUcsiOffMessageIn, 16);
            // Send ACK_CC_CI (Command Complete Acknowledge = bit 17)
            uint64_t ack = static_cast<uint64_t>(kUcsiCmdAckCcCi) | (1ull << 17);
            std::vector<uint8_t> ack_rep(kUcsiHidReportLen, 0);
            ack_rep[0] = kUcsiHidReportId;
            std::memcpy(ack_rep.data() + kUcsiOffControl, &ack, 8);
            ssam.SendCommand(kSsamTcHid, kSsamTidSam, 0x07, 0x03, ack_rep, false, 0, 0);
            return (cci & kUcsiCciError) == 0;
        }
    }
    return false;
}

bool PdMonitor::QueryUcsiPortsActive(SsamClient& ssam, std::string& status_msg) {
    if (!ssam.IsConnected()) {
        status_msg = "SAM EC unavailable (Administrator privileges required).";
        return false;
    }

    // First verify UCSI mailbox is completely idle so we don't race UcmUcsiCx
    uint8_t cur[kUcsiHidReportLen] = {};
    if (!ReadUcsiMailboxPassive(ssam, cur)) {
        status_msg = "Unable to read UCSI HID Feature Report 0x32 from SAM.";
        return false;
    }
    uint32_t cci = 0;
    std::memcpy(&cci, cur + kUcsiOffCci, 4);
    std::memcpy(&cached_ucsi_ver_, cur + kUcsiOffVersion, 2);
    if ((cci & kUcsiCciBusy) != 0 || (cci & 0xFEu) != 0) {
        status_msg = "UCSI PPM is currently busy servicing Windows UcmUcsiCx; retry in a moment.";
        return false;
    }

    // 1. GET_CAPABILITY (0x06) to confirm number of connectors
    uint8_t cap_msg[16] = {};
    uint32_t cap_cci = 0;
    if (SendUcsiCommand(ssam, static_cast<uint64_t>(kUcsiCmdGetCapability), cap_msg, cap_cci)) {
        int n = static_cast<int>(cap_msg[4] & 0x7Fu);
        if (n >= 1 && n <= 8) cached_num_connectors_ = n;
    }

    // 2. Query GET_CONNECTOR_STATUS (0x12) + Partner Source PDOs (0x10) for each port
    std::vector<UcsiPortStatus> results;
    for (int port = 1; port <= cached_num_connectors_; ++port) {
        uint64_t cmd_status = static_cast<uint64_t>(kUcsiCmdGetConnectorStatus)
                            | (static_cast<uint64_t>(port & 0x7F) << 16);
        uint8_t st_msg[16] = {};
        uint32_t st_cci = 0;
        if (!SendUcsiCommand(ssam, cmd_status, st_msg, st_cci)) {
            UcsiPortStatus empty_st;
            empty_st.port_index = port;
            empty_st.power_op_mode = "Query failed";
            results.push_back(std::move(empty_st));
            continue;
        }
        auto pst = DecodeUcsiConnectorStatus(port, st_msg);

        // If connected with PD, fetch up to 4 Partner Source PDOs (offset 0)
        if (pst.connected) {
            // GET_PDOS: cmd=0x10, connector[22:16], partner_pdo[23]=1, pdo_offset[31:24]=0, num_pdos[33:32]=3 (4 PDOs), src_or_sink[34]=1 (Source)
            uint64_t cmd_pdos = static_cast<uint64_t>(kUcsiCmdGetPdos)
                              | (static_cast<uint64_t>(port & 0x7F) << 16)
                              | (1ull << 23)
                              | (0ull << 24)
                              | (3ull << 32)
                              | (1ull << 34);
            uint8_t pdo_msg[16] = {};
            uint32_t pdo_cci = 0;
            if (SendUcsiCommand(ssam, cmd_pdos, pdo_msg, pdo_cci)) {
                size_t data_len = (pdo_cci >> 8) & 0xFFu;
                size_t count = std::min<size_t>(4, data_len / 4);
                for (size_t k = 0; k < count; ++k) {
                    uint32_t raw = 0;
                    std::memcpy(&raw, pdo_msg + k * 4, 4);
                    if (raw != 0) {
                        pst.partner_pdos.push_back(DecodePdPdo(raw));
                    }
                }
                // Match RDO object position (1-indexed) to calculate exact negotiated V & W
                if (pst.selected_pdo_pos >= 1 &&
                    static_cast<size_t>(pst.selected_pdo_pos) <= pst.partner_pdos.size())
                {
                    const auto& sel = pst.partner_pdos[static_cast<size_t>(pst.selected_pdo_pos - 1)];
                    pst.negotiated_v = sel.max_v;
                    if (pst.negotiated_a <= 0.0) pst.negotiated_a = sel.max_a;
                    pst.negotiated_w = std::round(pst.negotiated_v * pst.negotiated_a * 10.0) / 10.0;
                }
            }
        }
        results.push_back(std::move(pst));
    }

    cached_ucsi_ports_ = std::move(results);
    ucsi_active_queried_ = true;
    status_msg = "Queried " + std::to_string(cached_ucsi_ports_.size()) + " USB-C UCSI ports via SAM HID.";
    return true;
}

PdMonitorSnapshot PdMonitor::Poll(SsamClient& ssam) {
    PdMonitorSnapshot snap;
    snap.sam_available = ssam.IsConnected();

    if (ssam.IsConnected()) {
        if (auto ac = ssam.GetAcOnline()) snap.ac_online = *ac;
        if (auto artg = ssam.GetAdapterRatingMw()) {
            snap.adapter_rating_w = std::round((static_cast<double>(*artg) / 1000.0) * 10.0) / 10.0;
        }
        if (auto ext = ssam.GetBatteryExtInfoCustom()) {
            snap.charge_voltage_v = std::round((ext->charge_voltage_mv / 1000.0) * 100.0) / 100.0;
            snap.charge_current_a = std::round((ext->charge_current_ma / 1000.0) * 100.0) / 100.0;
            snap.charge_power_w   = std::round((snap.charge_voltage_v * snap.charge_current_a) * 10.0) / 10.0;
            if (ext->temp_max_dk > 0) {
                snap.bat_temp_max_c = std::round(((ext->temp_max_dk - 2731.0) / 10.0) * 10.0) / 10.0;
            }
            if (ext->temp_avg_dk > 0) {
                snap.bat_temp_avg_c = std::round(((ext->temp_avg_dk - 2731.0) / 10.0) * 10.0) / 10.0;
            }
            snap.bcl_enabled       = (ext->bcl_enable != 0);
            snap.protection_status = ext->protection_status;
        }
    }

    // Passive read-only UCSI mailbox snapshot (does not send SET_FEATURE)
    uint8_t report49[kUcsiHidReportLen] = {};
    if (ReadUcsiMailboxPassive(ssam, report49)) {
        snap.ucsi_mailbox_readable = true;
        std::memcpy(&cached_ucsi_ver_, report49 + kUcsiOffVersion, 2);
        std::memcpy(&cached_ucsi_cci_, report49 + kUcsiOffCci, 4);
    }
    snap.ucsi_version        = cached_ucsi_ver_;
    snap.ucsi_last_cci       = cached_ucsi_cci_;
    snap.ucsi_num_connectors = cached_num_connectors_;
    snap.ports               = cached_ucsi_ports_;
    if (!ucsi_active_queried_) {
        snap.ucsi_note = "Passive mode active (safe with Windows UcmUcsiCx). Click 'Query UCSI Ports' for on-demand per-port PDO/RDO scan.";
    } else {
        snap.ucsi_note = "Last active UCSI per-port scan cached. Click 'Query UCSI Ports' to refresh.";
    }

    snap.emi_channels = PollEmiChannels();
    snap.usb4_routers = EnumerateUsb4Routers();
    return snap;
}

} // namespace slu
