#pragma once

#include <d2d1.h>

namespace slu::ui {

inline D2D1_COLOR_F HexColor(uint32_t rgb, float a = 1.0f) {
    return D2D1::ColorF(
        ((rgb >> 16) & 0xFF) / 255.0f,
        ((rgb >> 8) & 0xFF) / 255.0f,
        (rgb & 0xFF) / 255.0f,
        a);
}

// Windows 11 Dark Fluent palette tailored for Surface Laptop Ultra OLED
namespace colors {
    inline const D2D1_COLOR_F kBgCanvas      = HexColor(0x0F1117);
    inline const D2D1_COLOR_F kBgSidebar     = HexColor(0x141720);
    inline const D2D1_COLOR_F kBgHeader      = HexColor(0x141720);
    inline const D2D1_COLOR_F kBgCard        = HexColor(0x1A1E2A);
    inline const D2D1_COLOR_F kBgCardHover   = HexColor(0x212636);
    inline const D2D1_COLOR_F kBgControl     = HexColor(0x242A3B);
    inline const D2D1_COLOR_F kBgControlHov  = HexColor(0x2D354A);
    inline const D2D1_COLOR_F kBorder        = HexColor(0x2B3144);
    inline const D2D1_COLOR_F kBorderBright  = HexColor(0x3D4660);

    inline const D2D1_COLOR_F kTextPrimary   = HexColor(0xF1F5F9);
    inline const D2D1_COLOR_F kTextSecondary = HexColor(0x94A3B8);
    inline const D2D1_COLOR_F kTextMuted     = HexColor(0x64748B);

    inline const D2D1_COLOR_F kAccent        = HexColor(0x3B82F6);
    inline const D2D1_COLOR_F kAccentHover   = HexColor(0x60A5FA);
    inline const D2D1_COLOR_F kAccentSoft    = HexColor(0x3B82F6, 0.18f);

    inline const D2D1_COLOR_F kGreen         = HexColor(0x10B981);
    inline const D2D1_COLOR_F kGreenSoft     = HexColor(0x10B981, 0.18f);
    inline const D2D1_COLOR_F kAmber         = HexColor(0xF59E0B);
    inline const D2D1_COLOR_F kAmberSoft     = HexColor(0xF59E0B, 0.20f);
    inline const D2D1_COLOR_F kRed           = HexColor(0xEF4444);
    inline const D2D1_COLOR_F kRedSoft       = HexColor(0xEF4444, 0.20f);
    inline const D2D1_COLOR_F kOrange        = HexColor(0xF97316);
}

} // namespace slu::ui
