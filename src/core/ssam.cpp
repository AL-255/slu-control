#include "core/ssam.h"

#include <setupapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace slu {

std::vector<uint8_t> BuildSshCommandBuffer(
    uint8_t tc, uint8_t tid, uint8_t iid, uint8_t cid,
    bool has_response,
    const std::vector<uint8_t>& payload)
{
    uint16_t plen = static_cast<uint16_t>(std::min<size_t>(payload.size(), 600));
    std::vector<uint8_t> buf(sizeof(SshCommandHeader) + plen);
    SshCommandHeader hdr{};
    hdr.target_category = tc;
    hdr.target_id       = tid;
    hdr.instance_id     = iid;
    hdr.has_response    = has_response ? 1 : 0;
    hdr.command_id      = cid;
    hdr.payload_length  = plen;
    std::memcpy(buf.data(), &hdr, sizeof(hdr));
    if (plen > 0) {
        std::memcpy(buf.data() + sizeof(hdr), payload.data(), plen);
    }
    return buf;
}

std::string DecodeSamSensorName(const std::vector<uint8_t>& resp, int channel_iid) {
    // Linux drivers/hwmon/surface_temp.c:
    // struct ssam_tmp_get_name_rsp { __le16 unknown1; char unknown2; char name[18]; } __packed;
    auto extract_printable = [&](size_t start_off) -> std::string {
        if (start_off >= resp.size()) return {};
        std::string s;
        size_t max_end = std::min(resp.size(), start_off + 18);
        for (size_t i = start_off; i < max_end; ++i) {
            uint8_t c = resp[i];
            if (c == 0) break;
            if (c >= 0x20 && c <= 0x7E) {
                s.push_back(static_cast<char>(c));
            }
        }
        // Trim leading/trailing spaces
        size_t a = 0;
        while (a < s.size() && s[a] == ' ') ++a;
        size_t b = s.size();
        while (b > a && s[b - 1] == ' ') --b;
        return s.substr(a, b - a);
    };

    // Standard offset 3 first
    std::string name = extract_printable(3);
    // Fallback: some firmware revisions may omit the 3-byte header or use offset 2
    if (name.empty()) name = extract_printable(2);
    if (name.empty()) name = extract_printable(0);
    if (name.empty()) {
        name = "TS" + std::to_string(channel_iid);
    }
    return name;
}

bool IsProcessElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }
    TOKEN_ELEVATION elev{};
    DWORD sz = sizeof(elev);
    bool elevated = false;
    if (GetTokenInformation(token, TokenElevation, &elev, sizeof(elev), &sz)) {
        elevated = (elev.TokenIsElevated != 0);
    }
    CloseHandle(token);
    return elevated;
}

std::vector<std::wstring> EnumerateDeviceInterfacePaths(const GUID& interface_guid) {
    std::vector<std::wstring> paths;
    HDEVINFO dev_info = SetupDiGetClassDevsW(
        &interface_guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (dev_info == INVALID_HANDLE_VALUE) {
        return paths;
    }

    SP_DEVICE_INTERFACE_DATA if_data{};
    if_data.cbSize = sizeof(if_data);
    for (DWORD idx = 0;
         SetupDiEnumDeviceInterfaces(dev_info, nullptr, &interface_guid, idx, &if_data);
         ++idx)
    {
        DWORD req_size = 0;
        SetupDiGetDeviceInterfaceDetailW(dev_info, &if_data, nullptr, 0, &req_size, nullptr);
        if (req_size == 0) continue;

        std::vector<uint8_t> detail_buf(req_size);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(detail_buf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (SetupDiGetDeviceInterfaceDetailW(dev_info, &if_data, detail, req_size, nullptr, nullptr)) {
            paths.emplace_back(detail->DevicePath);
        }
    }

    SetupDiDestroyDeviceInfoList(dev_info);
    return paths;
}

std::wstring FindDeviceInterfacePath(const GUID& interface_guid, const wchar_t* substr_filter) {
    auto all = EnumerateDeviceInterfacePaths(interface_guid);
    if (all.empty()) return L"";
    if (!substr_filter || !*substr_filter) return all.front();

    std::wstring needle = substr_filter;
    std::transform(needle.begin(), needle.end(), needle.begin(), ::towlower);
    for (const auto& p : all) {
        std::wstring lower = p;
        std::transform(lower.begin(), lower.end(), lower.begin(), ::towlower);
        if (lower.find(needle) != std::wstring::npos) {
            return p;
        }
    }
    return L"";
}

SsamClient::SsamClient() = default;

SsamClient::~SsamClient() {
    Disconnect();
}

bool SsamClient::Connect() {
    std::lock_guard<std::mutex> lk(mutex_);
    if (handle_ != INVALID_HANDLE_VALUE) return true;

    device_path_ = FindDeviceInterfacePath(kGuidSurfaceSerialHub, L"mshw0084");
    if (device_path_.empty()) {
        device_path_ = FindDeviceInterfacePath(kGuidSurfaceSerialHub, nullptr);
    }
    if (device_path_.empty()) {
        last_open_error_ = ERROR_FILE_NOT_FOUND;
        return false;
    }

    handle_ = CreateFileW(
        device_path_.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);

    if (handle_ == INVALID_HANDLE_VALUE) {
        last_open_error_ = GetLastError();
        return false;
    }

    last_open_error_ = 0;
    return true;
}

void SsamClient::Disconnect() {
    std::lock_guard<std::mutex> lk(mutex_);
    if (handle_ != INVALID_HANDLE_VALUE) {
        CloseHandle(handle_);
        handle_ = INVALID_HANDLE_VALUE;
    }
}

bool SsamClient::IsConnected() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return handle_ != INVALID_HANDLE_VALUE;
}

std::wstring SsamClient::DevicePath() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return device_path_;
}

SshResult SsamClient::SendCommand(
    uint8_t tc, uint8_t tid, uint8_t iid, uint8_t cid,
    const std::vector<uint8_t>& payload,
    bool has_response,
    size_t max_resp_len,
    int retries)
{
    std::lock_guard<std::mutex> lk(mutex_);
    SshResult res;
    if (handle_ == INVALID_HANDLE_VALUE) {
        res.win32_error = ERROR_INVALID_HANDLE;
        return res;
    }

    auto in_buf = BuildSshCommandBuffer(tc, tid, iid, cid, has_response, payload);
    std::vector<uint8_t> out_buf(has_response ? std::max<size_t>(max_resp_len, 8) : 0);

    for (int attempt = 0; attempt <= retries; ++attempt) {
        DWORD bytes_ret = 0;
        BOOL ok = DeviceIoControl(
            handle_,
            kIoctlSshSendCommandToTarget,
            in_buf.data(),
            static_cast<DWORD>(in_buf.size()),
            has_response ? out_buf.data() : nullptr,
            has_response ? static_cast<DWORD>(out_buf.size()) : 0,
            &bytes_ret,
            nullptr);

        if (ok) {
            res.ok = true;
            res.win32_error = 0;
            if (has_response && bytes_ret > 0) {
                res.response.assign(out_buf.begin(), out_buf.begin() + std::min<size_t>(bytes_ret, out_buf.size()));
            }
            return res;
        }
        res.win32_error = GetLastError();
        if (attempt < retries) {
            Sleep(80);
        }
    }
    return res;
}

std::string SsamClient::GetFirmwareVersion() {
    if (!cached_fw_version_.empty()) return cached_fw_version_;
    auto r = SendCommand(kSsamTcSam, kSsamTidSam, 0x00, 0x13, {}, true, 16);
    if (r.ok && r.response.size() >= 4) {
        uint32_t v = 0;
        std::memcpy(&v, r.response.data(), 4);
        uint32_t major = (v >> 24) & 0xFF;
        uint32_t minor = (v >> 8) & 0xFFFF;
        uint32_t patch = v & 0xFF;
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%u.%u.%u", major, minor, patch);
        cached_fw_version_ = buf;
        return cached_fw_version_;
    }
    return "Unavailable";
}

std::optional<EcProfile> SsamClient::GetPlatformProfile() {
    // SSAM_SSH_TC_TMP (0x03), CID 0x02 returns struct ssam_tmp_profile_info (profile at offset 0 or 4)
    auto r = SendCommand(kSsamTcTmp, kSsamTidSam, 0x00, 0x02, {}, true, 32);
    if (!r.ok || r.response.size() < 4) return std::nullopt;
    uint32_t raw_profile = 0;
    // In ssam_tmp_profile_info: u32 profile is at bytes 0..3
    std::memcpy(&raw_profile, r.response.data(), 4);
    // Surface Laptop Ultra (MSHW0733) firmware returns 0 on profile read; report tracked profile
    if (raw_profile == 0) {
        return tracked_profile_;
    }
    if (raw_profile >= 1 && raw_profile <= 4) {
        tracked_profile_ = static_cast<EcProfile>(raw_profile);
        return tracked_profile_;
    }
    return tracked_profile_;
}

bool SsamClient::SetPlatformProfile(EcProfile profile) {
    uint32_t val = static_cast<uint32_t>(profile);
    std::vector<uint8_t> payload(4);
    std::memcpy(payload.data(), &val, 4);
    auto r = SendCommand(kSsamTcTmp, kSsamTidSam, 0x00, 0x03, payload, false, 0, 1);
    if (r.ok) {
        tracked_profile_ = profile;
    }
    return r.ok;
}

int SsamClient::EnsureFanCountProbed() {
    if (!fan_count_probed_ && IsConnected()) {
        fan_count_probed_ = true;
        auto f2 = GetFanRpm(0x02);
        detected_fan_count_ = f2.has_value() ? 2 : 1;
    }
    return detected_fan_count_;
}

std::optional<int> SsamClient::GetFanRpm(uint8_t fan_iid) {
    // SSAM_SSH_TC_FAN (0x05), TID=0x01, IID=fan_iid (1..2), CID=0x01 -> uint16_t LE RPM
    auto r = SendCommand(kSsamTcFan, kSsamTidSam, fan_iid, 0x01, {}, true, 8, 0);
    if (r.ok && r.response.size() >= 2) {
        uint16_t rpm = 0;
        std::memcpy(&rpm, r.response.data(), 2);
        return static_cast<int>(rpm);
    }
    return std::nullopt;
}

bool SsamClient::SetFanTier(int tier) {
    tier = std::clamp(tier, 1, 4);
    int n = EnsureFanCountProbed();
    std::vector<uint8_t> payload = {static_cast<uint8_t>(tier)};
    bool any_ok = false;
    for (int i = 1; i <= n; ++i) {
        auto r = SendCommand(kSsamTcFan, kSsamTidSam, static_cast<uint8_t>(i), 0x0E, payload, false, 0, 1);
        any_ok |= r.ok;
    }
    return any_ok;
}

bool SsamClient::SetFanActiveRpm(uint16_t rpm, uint8_t fan_iid) {
    // Verified from SurfaceThermalService.exe::UpdateFanActiveRpmInputBuffer:
    // TC=0x05, TID=0x01, IID=fan_iid, HasResponse=0, CID=0x0B, Payload=uint16_t LE rpm
    std::vector<uint8_t> payload(2);
    std::memcpy(payload.data(), &rpm, 2);
    auto r = SendCommand(kSsamTcFan, kSsamTidSam, fan_iid, 0x0B, payload, false, 0, 1);
    return r.ok;
}

bool SsamClient::SetAllFansActiveRpm(uint16_t rpm) {
    int n = EnsureFanCountProbed();
    bool any_ok = false;
    for (int i = 1; i <= n; ++i) {
        any_ok |= SetFanActiveRpm(rpm, static_cast<uint8_t>(i));
    }
    return any_ok;
}

bool SsamClient::SetFanMaxSones(uint8_t sones, uint8_t fan_iid) {
    // Verified from SurfaceThermalService.exe::UpdateFanMaximumSonesInputBuffer (CID 0x15)
    // and UpdateFanSetMcuMaxSonesInputBuffer (CID 0x16)
    std::vector<uint8_t> payload = {sones};
    auto r1 = SendCommand(kSsamTcFan, kSsamTidSam, fan_iid, 0x15, payload, false, 0, 0);
    auto r2 = SendCommand(kSsamTcFan, kSsamTidSam, fan_iid, 0x16, payload, false, 0, 0);
    return r1.ok || r2.ok;
}

bool SsamClient::SetAllFansMaxSones(uint8_t sones) {
    int n = EnsureFanCountProbed();
    bool any_ok = false;
    for (int i = 1; i <= n; ++i) {
        any_ok |= SetFanMaxSones(sones, static_cast<uint8_t>(i));
    }
    return any_ok;
}

bool SsamClient::SetFanFullSpeed(bool enable) {
    if (!IsConnected()) return false;
    int n = EnsureFanCountProbed();

    bool ok = true;
    for (int i = 1; i <= n; ++i) {
        uint8_t iid = static_cast<uint8_t>(i);
        if (enable) {
            SetFanMaxSones(0xFF, iid);
            SendCommand(kSsamTcFan, kSsamTidSam, iid, 0x0E, {4}, false, 0, 1);
            ok &= SetFanActiveRpm(kFanFullSpeedRpm, iid);
        } else {
            ok &= SetFanActiveRpm(0, iid);
        }
    }
    return ok;
}

std::vector<SamThermalSensor> SsamClient::ReadThermalSensors() {
    std::vector<SamThermalSensor> out;
    if (!IsConnected()) return out;

    if (!sensors_probed_) {
        auto avail = SendCommand(kSsamTcTmp, kSsamTidSam, 0x00, 0x04, {}, true, 8, 1);
        if (!avail.ok || avail.response.size() < 2) return out;
        uint16_t mask = 0;
        std::memcpy(&mask, avail.response.data(), 2);

        cached_sensor_channels_.clear();
        for (int ch = 0; ch < 16; ++ch) {
            if ((mask & (1u << ch)) == 0) continue;
            uint8_t iid = static_cast<uint8_t>(ch + 1);
            // Check temperature first — hide disconnected 0 K channels (matches Linux patch 0026)
            auto tr = SendCommand(kSsamTcTmp, kSsamTidSam, iid, 0x01, {}, true, 8, 0);
            if (!tr.ok || tr.response.size() < 2) continue;
            uint16_t dk = 0;
            std::memcpy(&dk, tr.response.data(), 2);
            if (dk == 0) continue;

            std::string name = "TS" + std::to_string(iid);
            auto nr = SendCommand(kSsamTcTmp, kSsamTidSam, iid, 0x0E, {}, true, 32, 0);
            if (nr.ok && !nr.response.empty()) {
                name = DecodeSamSensorName(nr.response, iid);
            }
            cached_sensor_channels_.emplace_back(iid, name);

            double temp_c = std::round(((static_cast<double>(dk) - 2731.0) / 10.0) * 10.0) / 10.0;
            out.push_back({iid, name, temp_c});
        }
        sensors_probed_ = true;
        return out;
    }

    for (const auto& [iid, name] : cached_sensor_channels_) {
        auto tr = SendCommand(kSsamTcTmp, kSsamTidSam, static_cast<uint8_t>(iid), 0x01, {}, true, 8, 0);
        if (!tr.ok || tr.response.size() < 2) continue;
        uint16_t dk = 0;
        std::memcpy(&dk, tr.response.data(), 2);
        if (dk == 0) continue;
        double temp_c = std::round(((static_cast<double>(dk) - 2731.0) / 10.0) * 10.0) / 10.0;
        out.push_back({iid, name, temp_c});
    }
    return out;
}

std::optional<bool> SsamClient::GetAcOnline() {
    auto r = SendCommand(kSsamTcBat, kSsamTidSam, 0x01, 0x10, {}, true, 8, 1);
    if (r.ok && r.response.size() >= 4) {
        uint32_t psrc = 0;
        std::memcpy(&psrc, r.response.data(), 4);
        return psrc != 0;
    }
    return std::nullopt;
}

std::optional<uint32_t> SsamClient::GetAdapterRatingMw() {
    auto r = SendCommand(kSsamTcBat, kSsamTidSam, 0x01, 0x11, {}, true, 8, 1);
    if (r.ok && r.response.size() >= 4) {
        uint32_t artg = 0;
        std::memcpy(&artg, r.response.data(), 4);
        return artg;
    }
    return std::nullopt;
}

std::optional<SamBatteryUcmInfo> SsamClient::GetBatteryUcm() {
    auto r = SendCommand(kSsamTcBat, kSsamTidSam, 0x01, 0x09, {}, true, 64, 1);
    if (r.ok && r.response.size() >= sizeof(SamBatteryUcmInfo)) {
        SamBatteryUcmInfo info{};
        std::memcpy(&info, r.response.data(), sizeof(info));
        return info;
    }
    return std::nullopt;
}

bool SsamClient::SetBatteryUcm(ChargeMode mode, int limit_pct) {
    limit_pct = std::clamp(limit_pct, 20, 100);
    SamBatteryUcmSet req{};
    if (mode == ChargeMode::Adaptive || limit_pct >= 100) {
        req.mode = 0; // SAM_BATTERY_UCM_ADAPTIVE
        req.settings[0] = 0;
    } else {
        req.mode = 1; // SAM_BATTERY_UCM_USER_LIMIT
        req.settings[0] = static_cast<uint8_t>(limit_pct);
    }
    std::vector<uint8_t> payload(sizeof(req));
    std::memcpy(payload.data(), &req, sizeof(req));
    auto r = SendCommand(kSsamTcBat, kSsamTidSam, 0x01, 0x0A, payload, true, 8, 1);
    if (!r.ok) return false;
    if (!r.response.empty() && r.response[0] != 0) {
        return false; // SAM_BATTERY_UCM_STATUS_OK == 0
    }
    return true;
}

std::optional<SamBatteryExtInfoCustom> SsamClient::GetBatteryExtInfoCustom() {
    auto r = SendCommand(kSsamTcBat, kSsamTidSam, 0x01, 0x23, {}, true, 128, 0);
    if (r.ok && r.response.size() >= sizeof(SamBatteryExtInfoCustom)) {
        SamBatteryExtInfoCustom info{};
        std::memcpy(&info, r.response.data(), sizeof(info));
        return info;
    }
    return std::nullopt;
}

std::optional<SamBatteryBst> SsamClient::GetBatteryBst() {
    auto r = SendCommand(kSsamTcBat, kSsamTidSam, 0x01, 0x03, {}, true, 32, 0);
    if (r.ok && r.response.size() >= sizeof(SamBatteryBst)) {
        SamBatteryBst bst{};
        std::memcpy(&bst, r.response.data(), sizeof(bst));
        return bst;
    }
    return std::nullopt;
}

} // namespace slu
