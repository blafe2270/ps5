#pragma once

// Stick shaping: what a stick's deflection means. One header, one pass, no state and no
// allocation - every function below is inline and only does arithmetic, so it runs on the input
// thread for every controller report without adding latency or buffering anything.
//
// Inputs and outputs use the pipeline's own convention: -1..+1 per axis, +y up, 0 at rest. The raw
// HID bytes (uint8_t, 0..255, 128 at rest) are turned into that by core/axis.hpp when a report is
// parsed, and the same header's exact conversions write the result back into the reports this
// project builds: a uint8_t byte (0..255, 128 = centre) for the DualSense / DualShock 4 reports
// that go out over USB/IP, and an int16_t thumb axis (-32768..32767) for the Xbox 360 report and
// the Linux uinput pad. toReportByte() / toThumbAxis() below are those two conversions, exposed
// here so a caller never has to guess the format.
//
// A stick is shaped by exactly one of two things: a profile (ProcessStick) or the Sticks tab's own
// dead zone / curve / outer dead zone chain. Never both - the pipeline picks one, which is what
// keeps axes from being processed twice.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string_view>

#include "core/axis.hpp"

namespace edgepad {

// The feel a stick is shaped to.
enum class StickProfile : uint8_t {
    PlayStationStock,  // direct pass-through: no dead zone, no curve, no boundary change
    XboxFeel,          // XInput-like dead zones, 1.15 curve and a slight outer gain
    GameSirRaw,        // GameSir Raw: the circle is pushed out onto the square
    Count
};

// The tuning limits of a profile, shared with core/settings.cpp (normalizeStick) so that config
// repair and the hot path clamp to one policy. ProcessStick still clamps defensively: a caller
// that fills a StickConfig directly can never divide by zero or blow the output up.
inline constexpr float kAxialDeadzoneMax = 0.5f;
inline constexpr float kRadialDeadzoneMax = 0.9f;
inline constexpr float kResponseExponentMin = 0.25f;
inline constexpr float kResponseExponentMax = 4.0f;
inline constexpr float kStickGainMin = 1.0f;
inline constexpr float kStickGainMax = 1.5f;

// Everything a profile needs, with the tuned defaults. `enabled` is off by default: the Sticks
// tab's own dead zone / curve / outer dead zone chain then stays in charge, so existing profiles
// and settings behave exactly as before.
struct StickConfig {
    bool enabled = false;
    StickProfile profile = StickProfile::PlayStationStock;
    // GameSir's Raw range (expansion to the square), on its own or on top of PlayStation stock or
    // Xbox feel. It is always on for the GameSirRaw profile.
    bool gamesirRawMode = false;
    float axialDeadzone = 0.02f;     // XboxFeel: per-axis (cardinal) dead zone
    float radialDeadzone = 0.05f;    // XboxFeel: radial dead zone, smoothly rescaled out of
    float responseExponent = 1.15f;  // XboxFeel: response curve, pow(normalised magnitude, this)
    float outerGain = 1.06f;         // XboxFeel: outer gain, applied before the per-axis clamp
    float gameSirGain = 1.08f;       // GameSirRaw: outer range gain before the per-axis clamp

    bool operator==(const StickConfig&) const = default;
};

struct StickSample {
    float x = 0.0f;
    float y = 0.0f;
};

inline constexpr std::string_view stickProfileId(StickProfile p) {
    switch (p) {
        case StickProfile::XboxFeel: return "xbox_feel";
        case StickProfile::GameSirRaw: return "gamesir_raw";
        case StickProfile::PlayStationStock:
        case StickProfile::Count: break;
    }
    return "playstation_stock";
}

// The label the Sticks tab shows, so the UI and the ids above stay in step.
inline constexpr const char* stickProfileLabel(StickProfile p) {
    switch (p) {
        case StickProfile::XboxFeel: return "Xbox feel (XInput-like)";
        case StickProfile::GameSirRaw: return "GameSir raw (square corners)";
        case StickProfile::PlayStationStock:
        case StickProfile::Count: break;
    }
    return "PlayStation stock (pass-through)";
}

// True when the profile changes the stick at all. A plain PlayStation stock pass-through with no
// GameSir range is exactly 1:1 and leaves every value alone.
inline bool changesStick(const StickConfig& c) {
    return c.enabled && (c.profile != StickProfile::PlayStationStock || c.gamesirRawMode);
}

// The dead zone a profile draws on the Sticks tab's stick view, as a fraction of full throw
// (0 = none). Only Xbox feel has one of its own; PlayStation stock and GameSir raw pass the
// stick's own values through, so nothing is drawn for them. A new profile declares its zone here.
struct StickDeadzone {
    float axial = 0.0f;
    float radial = 0.0f;
};

inline constexpr StickDeadzone stickDeadzone(const StickConfig& c) {
    if (!c.enabled || c.profile != StickProfile::XboxFeel) return {};
    return {std::clamp(c.axialDeadzone, 0.0f, kAxialDeadzoneMax),
            std::clamp(c.radialDeadzone, 0.0f, kRadialDeadzoneMax)};
}

// One axis of the Xbox feel axial dead zone: nothing inside it, then rescaled so the axis still
// reaches full deflection.
inline float axialDeadzoneAxis(float v, float deadzone) {
    const float dz = std::clamp(deadzone, 0.0f, kAxialDeadzoneMax);
    if (dz <= 0.0f) return v;
    const float magnitude = std::fabs(v);
    if (!(magnitude > dz)) return 0.0f;  // also keeps NaN out
    return std::copysign((magnitude - dz) / (1.0f - dz), v);
}

// The single stick pass: deterministic, stateless and allocation free. With the profile off it
// changes nothing, so calling it on every report is safe either way. The capital name keeps it
// distinct from Pipeline's processStick (core/processing.cpp), which applies invert and picks
// between this pass and the manual chain - there is never more than one of the two.
inline StickSample ProcessStick(const StickConfig& config, StickSample in) {
    if (std::isnan(in.x) || std::isnan(in.y)) return {};
    float x = std::clamp(in.x, -1.0f, 1.0f);
    float y = std::clamp(in.y, -1.0f, 1.0f);
    if (!config.enabled) return {x, y};

    if (config.profile == StickProfile::XboxFeel) {
        // 1. Per-axis (cardinal) dead zone: XInput's slight stability along the axes. Because it
        //    works per axis it can shift a diagonal's angle by a fraction of a degree; the radial
        //    stage below keeps the direction exactly.
        x = axialDeadzoneAxis(x, config.axialDeadzone);
        y = axialDeadzoneAxis(y, config.axialDeadzone);
        // 2. Radial dead zone, smoothly rescaled from its edge (0) to full deflection (1), then
        //    the Xbox response curve on the magnitude. The direction is untouched.
        const float magnitude = std::hypot(x, y);
        const float radial = std::clamp(config.radialDeadzone, 0.0f, kRadialDeadzoneMax);
        const float norm = (magnitude - radial) / (1.0f - radial);
        if (!(norm > 0.0f)) return {};
        const float shaped =
            std::pow(std::min(norm, 1.0f), std::clamp(config.responseExponent, kResponseExponentMin, kResponseExponentMax));
        const float scale = shaped / magnitude;
        x *= scale;
        y *= scale;
        // 3. Outer gain, then a per-axis clamp: full deflection a touch before the physical gate,
        //    which also gives the diagonals a little outer tolerance (~7-9%).
        const float gain = std::clamp(config.outerGain, kStickGainMin, kStickGainMax);
        x = std::clamp(x * gain, -1.0f, 1.0f);
        y = std::clamp(y * gain, -1.0f, 1.0f);
    }

    if (config.profile == StickProfile::GameSirRaw || config.gamesirRawMode) {
        // GameSir's Raw range. Every point is pushed radially out onto the square the stick's round
        // range fits in - scale = hypot(x, y) / max(|x|, |y|) maps the unit circle onto the square -
        // so a 45-degree push reaches the full corner (1, 1) instead of stopping at ~0.707. The
        // gain then lets full deflection arrive slightly before the physical gate.
        const float magnitude = std::hypot(x, y);
        const float chebyshev = std::max(std::fabs(x), std::fabs(y));
        if (magnitude > 0.0f && chebyshev > 0.0f) {
            const float scale = magnitude / chebyshev;
            const float gain = std::clamp(config.gameSirGain, kStickGainMin, kStickGainMax);
            x = std::clamp(x * scale * gain, -1.0f, 1.0f);
            y = std::clamp(y * scale * gain, -1.0f, 1.0f);
        }
    }
    return {x, y};
}

// The two stick formats the outgoing reports use, converted exactly like the report builders
// (core/axis.hpp): a uint8_t byte for DualSense / DualShock 4, an int16_t thumb axis for Xbox 360
// and uinput. Both round the same value, so a profile never shifts an endpoint or the centre.
inline uint8_t toReportByte(float v) { return stickToRaw(v); }
inline int16_t toThumbAxis(float v) { return stickToThumb(v); }

}  // namespace edgepad
