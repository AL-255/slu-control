<p align="center">
  <img src="resources/app_icon.png" width="96" height="96" alt="SLUControl Icon" />
</p>

# Surface Laptop Ultra (N1X) Hardware Control Console for Windows

Native **C++20 ARM64 Win32 + Direct2D/DirectWrite** hardware control center and CLI for the **Microsoft Surface Laptop Ultra (`2115`) + NVIDIA RTX Spark N1X**, interfacing directly with Microsoft's signed Windows Surface drivers (`SurfaceSerialHubDriver.sys`, `SurfacePowerMeterDriver.sys`, `SurfaceBatteryMiniport.sys`), Windows CPPC power management, `nvml.dll`, and Surface I2C-HID peripherals — with **no custom kernel driver** and **Secure Boot fully intact**.

## Features

- **Direct SAM EC Control (`SurfaceSerialHubDriver.sys`, `ACPI\MSHW0084`)**:
  - Talks directly to `{99BBC337-05D6-4819-B648-39589FEBB93E}` using `IOCTL_SSH_SEND_COMMAND_TO_TARGET` (`0x04001C48`).
  - Switch EC thermal/performance profiles (`low-power`, `balanced`, `balanced-performance`, `performance`, `TC=0x03/CID=0x03`) synced with Windows 11 Power Mode Overlay.
  - Decouple SAM EC Fan profile (`Quiet / Normal / High / Max`, `TC=0x05/CID=0x0E`), **Full Speed Fan Mode (100% RPM)** via direct SAM Active Fan RPM override (`TC=0x05/CID=0x0B`, `7000 RPM` + uncapping acoustic sones ceilings `CID=0x15`/`0x16` with 2s keep-alive against Windows `SurfaceThermalService` MPTF), and read live SAM Fan RPM (`TC=0x05/CID=0x01`).
  - Read all populated SAM chassis/VRM thermal sensors (`TC=0x03`, `CID=0x04/0x01/0x0E`) alongside ACPI SoC thermal zones (`MSAcpi_ThermalZoneTemperature`).
- **Target Palm-Rest Temperature Control (`20.0–40.0 °C`)**:
  - Set a custom target palm-rest/skin temperature anywhere from `20 °C` to `40 °C` (in `0.5 °C` steps, with `25° / 30° / 35° / 40°` quick presets).
  - Closed-loop controller automatically selects the SAM palm/skin sensor (`Auto Palm/Skin`, `Chassis Avg`, `Chassis Peak`, or `Battery Skin`) and dynamically steps SAM EC fan tiers (`Quiet → Max`) with deadband hysteresis plus optional proportional CPU/GPU clock & EC TDP scaling to keep the palm rest at your target.
- **Customizable Live Telemetry Plots**:
  - Add or remove up to 9 live 60-sample sparkline plots on the Overview page from any monitored hardware metric: SoC/Palm-Rest/Chassis/GPU/Battery temperatures, every individual SAM chassis sensor & ACPI thermal zone, Fan RPM, CPU/GPU clocks & utilization, Battery/PD voltage/current/wattage, and every EMI power rail.
- **Interactive Direct2D Thermal & Fan Curve Editor**:
  - Drag points, double-click to add, right-click to remove.
  - Closed-loop background controller with configurable **Curve & Telemetry Refresh Rate (`0.5–10.0 s`)**, cooldown hysteresis (`0.5–10 °C`), and sensor source selection (`SoC Peak`, `Blackwell GPU`, or `SAM Chassis`).
  - Supports both **Temperature → EC Fan Tier** and **Temperature → CPU/GPU Clock Scale (40–100%)** curves, plus system tray background operation.
  - **Safe Exit Cleanup**: Exiting `SLUControl.exe` (via Tray → Exit, window close, or Windows logoff/shutdown) automatically releases any active SAM fan RPM override (`0 RPM`), returns the EC profile and Windows Power Overlay to `Balanced`, unlocks CPU CPPC frequency caps, and resets GPU locked clocks so Windows continues operating normally (while preserving your saved `config.json` and battery charge limit).
- **USB-C PD Status Monitor, EMI Power Rails & USB4**:
  - Reads SAM adapter rating (`TC=0x02/CID=0x11 ARTG`), AC source (`CID=0x10 PSRC`), live charge voltage/current/wattage & battery temperatures (`CID=0x23 EXT_INFO_CUSTOM`).
  - Passive read-only UCSI PPM mailbox monitor (`045E:0C97`, Feature Report `0x32`) + on-demand **Query UCSI Ports** per-port PD/RDO/PDO scanner (Fixed, PPS, EPR AVS) that checks CCI idle before querying so it stays safe alongside Windows `UcmUcsiCx`.
  - Real-time Windows Energy Metering Interface (`IOCTL_EMI_*`) system power rail wattage (`SurfacePowerMeterDriver`).
  - Live USB4 Host Router (`ACPI\NVDA8100`) & attached device tree status.
- **NVIDIA N1X CPU & Blackwell GB20B GPU**:
  - Separate Min/Max MHz bounds, CPPC EPP (`0–100%`), and Boost Mode for the **10× Cortex-X925 P-Cores** (Efficiency Class 1) and **10× Cortex-A725 E-Cores** (Efficiency Class 0).
  - Native `nvml.dll` telemetry (zero process-spawning overhead) and GPU graphics clock range locking (`300–3003 MHz`), with `nvidia-smi` fallback.
- **Battery Smart Charging & Peripherals**:
  - Surface SAM Smart Charging (`Adaptive 100%` vs `Custom 20–100%`, `TC=0x02/CID=0x09/0x0A`).
  - Direct Surface I2C-HID Keyboard Backlight (`045E:0CC7`, Reports `0xD5`/`0xD6`) and OLED display brightness.
  - Built-in **Raw SAM SSH Explorer** to issue live SAM EC diagnostic probes and view hex responses.

## Building with Visual Studio

### Option 1: PowerShell Script (Visual Studio 2026 ARM64)
```powershell
.\build.ps1 -Config Release -RunTests
```
Output binaries:
- `build\arm64-release\Release\SLUControl.exe` (Native Direct2D Desktop GUI Console)
- `build\arm64-release\Release\slu-ctl.exe` (Native Console CLI for PowerShell/scripts)

### Option 2: Open in Visual Studio
1. Open the `slu-control` folder in Visual Studio (`File -> Open -> Folder...`).
2. Select the `ARM64 Release (Visual Studio)` CMake preset (`CMakePresets.json`).
3. Build & Run (`SLUControl.exe`).

## Elevation & Permissions

- `SurfaceSerialHubDriver.sys` (`ACPI\MSHW0084`) restricts access to `Administrators` and `SYSTEM` (`D:P(A;;GA;;;BA)(A;;GA;;;SY)(A;;GA;;;UD)`).
- Running as a standard user still provides read-only telemetry (GPU via NVML, Windows Battery, CPU frequencies, USB4, Keyboard Backlight), and displays an **Elevate (Admin)** button in the header bar for one-click UAC elevation to unlock full SAM EC control.

## CLI Usage (`slu-ctl.exe`)

```powershell
# Print live telemetry summary
.\slu-ctl.exe status

# USB-C PD Status Monitor (add --ucsi for on-demand per-port UCSI PDO/RDO scan)
.\slu-ctl.exe pd
.\slu-ctl.exe pd --ucsi

# Apply one-click preset or individual controls (run elevated for SAM EC writes)
.\slu-ctl.exe preset performance
.\slu-ctl.exe profile balanced
.\slu-ctl.exe fan full
.\slu-ctl.exe fan rpm 5500
.\slu-ctl.exe fan rpm 0
.\slu-ctl.exe palm-target 25
.\slu-ctl.exe palm-target off
.\slu-ctl.exe battery limit 80
.\slu-ctl.exe battery adaptive
.\slu-ctl.exe kbd 2

# Raw SAM SSH command probe (TC TID IID CID [payload bytes...])
.\slu-ctl.exe raw-ssh 01 01 00 13

# Export full JSON diagnostics
.\slu-ctl.exe diag
```
