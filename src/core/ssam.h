#pragma once

#include "core/config.h"

#include <windows.h>

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace slu {

// Surface Serial Hub Driver (ACPI\MSHW0084) device interface GUID:
// {99BBC337-05D6-4819-B648-39589FEBB93E}
inline constexpr GUID kGuidSurfaceSerialHub = {
    0x99bbc337, 0x05d6, 0x4819,
    {0xb6, 0x48, 0x39, 0x58, 0x9f, 0xeb, 0xb9, 0x3e}
};

// Surface Serial Hub IOCTLs (reverse-engineered from SurfaceSerialHubDriver.sys)
inline constexpr DWORD kIoctlSshPendingRead         = 0x04001C44;
inline constexpr DWORD kIoctlSshSendCommandToTarget = 0x04001C48;
inline constexpr DWORD kIoctlSshRegisterEvent       = 0x04001C4C;
inline constexpr DWORD kIoctlSshUnregisterEvent     = 0x04001C50;

// SSAM Target Categories
inline constexpr uint8_t kSsamTcSam = 0x01;
inline constexpr uint8_t kSsamTcBat = 0x02;
inline constexpr uint8_t kSsamTcTmp = 0x03;
inline constexpr uint8_t kSsamTcPmc = 0x04;
inline constexpr uint8_t kSsamTcFan = 0x05;
inline constexpr uint8_t kSsamTcPom = 0x06;
inline constexpr uint8_t kSsamTcHid = 0x15;
inline constexpr uint8_t kSsamTcUsc = 0x1B;

inline constexpr uint8_t kSsamTidSam = 0x01;
inline constexpr uint8_t kSsamTidKip = 0x02;

#pragma pack(push, 1)
struct SshCommandHeader {
    uint8_t  target_category;
    uint8_t  target_id;
    uint8_t  instance_id;
    uint8_t  has_response;   // 0 = no response, 1 = expect response
    uint8_t  command_id;
    uint16_t payload_length; // 0..600 bytes
};
static_assert(sizeof(SshCommandHeader) == 7, "SSH command header must be 7 bytes");

struct SamBatteryUcmInfo {
    uint32_t supported_modes;
    uint8_t  mode;      // 0=Adaptive, 1=UserLimit, 2=NoLimitTimeout
    uint8_t  prev_mode;
    uint8_t  settings[4];
};
static_assert(sizeof(SamBatteryUcmInfo) == 10);

struct SamBatteryUcmSet {
    uint8_t mode;
    uint8_t settings[4];
};
static_assert(sizeof(SamBatteryUcmSet) == 5);

struct SamBatteryExtInfoCustom {
    uint8_t  charge_mode;
    uint8_t  bcl_enable;
    uint8_t  battery_disable;
    uint8_t  auth_status;
    uint32_t protection_status;
    char     serial[19];
    uint16_t charge_voltage_mv;
    uint16_t charge_current_ma;
    uint8_t  discharge_ewma_level;
    uint16_t temp_max_dk; // 0.1 Kelvin
    uint16_t temp_avg_dk; // 0.1 Kelvin
    uint8_t  user_charge_mode;
    uint8_t  cmd_revision;
    uint8_t  ucm_no_limit_restriction;
};
static_assert(sizeof(SamBatteryExtInfoCustom) == 39);

struct SamBatteryBst {
    uint32_t state;
    uint32_t present_rate;
    uint32_t remaining_capacity;
    uint32_t present_voltage;
};
static_assert(sizeof(SamBatteryBst) == 16);
#pragma pack(pop)

struct SamThermalSensor {
    int         channel = 0; // 1..16
    std::string name;
    double      temp_c = 0.0;
};

struct SshResult {
    bool                 ok = false;
    DWORD                win32_error = 0;
    std::vector<uint8_t> response;
};

// Build the exact 7-byte + payload IOCTL_SSH_SEND_COMMAND_TO_TARGET request buffer
std::vector<uint8_t> BuildSshCommandBuffer(
    uint8_t tc, uint8_t tid, uint8_t iid, uint8_t cid,
    bool has_response,
    const std::vector<uint8_t>& payload = {});

// Decode struct ssam_tmp_get_name_rsp (TC=0x03, CID=0x0E): 3-byte header + up to 18-byte ASCII name
std::string DecodeSamSensorName(const std::vector<uint8_t>& resp, int channel_iid);

bool IsProcessElevated();
std::wstring FindDeviceInterfacePath(const GUID& interface_guid, const wchar_t* substr_filter = nullptr);
std::vector<std::wstring> EnumerateDeviceInterfacePaths(const GUID& interface_guid);

class SsamClient {
public:
    SsamClient();
    ~SsamClient();

    SsamClient(const SsamClient&) = delete;
    SsamClient& operator=(const SsamClient&) = delete;

    bool Connect();
    void Disconnect();
    bool IsConnected() const;
    std::wstring DevicePath() const;
    DWORD LastOpenError() const { return last_open_error_; }

    // Raw command transport via SurfaceSerialHubDriver.sys
    SshResult SendCommand(
        uint8_t tc, uint8_t tid, uint8_t iid, uint8_t cid,
        const std::vector<uint8_t>& payload,
        bool has_response,
        size_t max_resp_len = 256,
        int retries = 1);

    // High-level SAM EC commands
    std::string GetFirmwareVersion();
    std::optional<EcProfile> GetPlatformProfile();
    bool SetPlatformProfile(EcProfile profile);

    std::optional<int> GetFanRpm(uint8_t fan_iid = 0x01);
    bool SetFanTier(int tier); // 1=Quiet, 2=Normal, 3=High, 4=Max (CID 0x0E) on all detected fans
    // Direct SAM Active Fan RPM floor (TC=0x05, CID=0x0B, uint16_t LE RPM; 0 releases back to auto EC)
    bool SetFanActiveRpm(uint16_t rpm, uint8_t fan_iid = 0x01);
    bool SetAllFansActiveRpm(uint16_t rpm);
    // Uncap/set SAM Maximum Sones (CID=0x15) & MCU Max Sones (CID=0x16)
    bool SetFanMaxSones(uint8_t sones, uint8_t fan_iid = 0x01);
    bool SetAllFansMaxSones(uint8_t sones);
    // Force 100% hardware full speed (uncap sones + tier 4 + 7000 RPM floor) or release (0 RPM)
    bool SetFanFullSpeed(bool enable);
    int  EnsureFanCountProbed();
    int  DetectedFanCount() const { return detected_fan_count_; }

    std::vector<SamThermalSensor> ReadThermalSensors();

    // Battery & Adapter (TC=0x02 BAT)
    std::optional<bool> GetAcOnline();
    std::optional<uint32_t> GetAdapterRatingMw();
    std::optional<SamBatteryUcmInfo> GetBatteryUcm();
    bool SetBatteryUcm(ChargeMode mode, int limit_pct);
    std::optional<SamBatteryExtInfoCustom> GetBatteryExtInfoCustom();
    std::optional<SamBatteryBst> GetBatteryBst();

    // Last set profile (SLU MSHW0733 returns 0 on TMP_PROFILE_GET)
    EcProfile TrackedProfile() const { return tracked_profile_; }

private:
    mutable std::mutex mutex_;
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    std::wstring device_path_;
    DWORD last_open_error_ = 0;

    std::string cached_fw_version_;
    EcProfile tracked_profile_ = EcProfile::Normal;

    // Discovered thermal sensor channels (cached once to save UART traffic)
    bool sensors_probed_ = false;
    std::vector<std::pair<int, std::string>> cached_sensor_channels_;

    // Detected fan instances (1 or 2)
    bool fan_count_probed_ = false;
    int  detected_fan_count_ = 1;
};

} // namespace slu
