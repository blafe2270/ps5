#include <doctest/doctest.h>

#include <cmath>

#include "core/axis.hpp"
#include "core/stick_shape.hpp"

using namespace edgepad;

namespace {

StickConfig stock() {
    StickConfig c;
    c.enabled = true;
    c.profile = StickProfile::PlayStationStock;
    return c;
}

StickConfig xbox() {
    StickConfig c;
    c.enabled = true;
    c.profile = StickProfile::XboxFeel;
    return c;
}

StickConfig gameSir() {
    StickConfig c;
    c.enabled = true;
    c.profile = StickProfile::GameSirRaw;
    return c;
}

}  // namespace

TEST_CASE("feel profile: PlayStation stock is a direct pass-through") {
    const StickConfig c = stock();
    for (float v : {-1.0f, -0.6f, -0.0078125f, 0.0f, 0.007874f, 0.35f, 0.70710678f, 1.0f}) {
        const StickSample out = ProcessStick(c, {v, -0.5f * v});
        CHECK(out.x == v);
        CHECK(out.y == -0.5f * v);
    }
    CHECK_FALSE(changesStick(c));  // nothing to change: still exactly 1:1
    // The outgoing formats: a uint8_t report byte, or an int16_t thumb axis.
    CHECK(toReportByte(1.0f) == 255);
    CHECK(toReportByte(0.0f) == 128);
    CHECK(toReportByte(-1.0f) == 0);
    CHECK(toReportByte(-0.5f) == 64);
    CHECK(toThumbAxis(1.0f) == 32767);
    CHECK(toThumbAxis(0.0f) == 0);
    CHECK(toThumbAxis(-1.0f) == -32768);
    // A NaN sample can never reach a report.
    const StickSample nan = ProcessStick(c, {std::nanf(""), 0.5f});
    CHECK(nan.x == 0.0f);
    CHECK(nan.y == 0.0f);
    // A profile that is switched off changes nothing, even with every field filled in.
    StickConfig off = gameSir();
    off.enabled = false;
    CHECK_FALSE(changesStick(off));
    const StickSample unaffected = ProcessStick(off, {0.3f, -0.7f});
    CHECK(unaffected.x == 0.3f);
    CHECK(unaffected.y == -0.7f);
}

TEST_CASE("feel profile: a hand-filled config can never divide by zero or leave -1..1") {
    StickConfig c;
    c.enabled = true;
    c.profile = StickProfile::XboxFeel;
    c.axialDeadzone = 2.0f;        // far past the allowed range
    c.radialDeadzone = 2.0f;
    c.responseExponent = 0.0f;
    c.outerGain = 100.0f;
    for (int i = 0; i <= 16; ++i) {
        const float v = -1.0f + 0.125f * static_cast<float>(i);
        const StickSample out = ProcessStick(c, {v, -v});
        CHECK(std::fabs(out.x) <= 1.0f);
        CHECK(std::fabs(out.y) <= 1.0f);
        CHECK_FALSE(std::isnan(out.x));
        CHECK_FALSE(std::isnan(out.y));
    }
    CHECK(ProcessStick(c, {1.0f, 0.0f}).x == 1.0f);  // a full push still reaches full output
    c.profile = StickProfile::GameSirRaw;
    c.gameSirGain = 100.0f;
    CHECK(ProcessStick(c, {0.5f, 0.5f}).x == 1.0f);
    CHECK(ProcessStick(c, {0.0f, 0.0f}).x == 0.0f);  // the centre stays the centre
}

TEST_CASE("feel profile: Xbox feel dead zones, curve, gain and direction") {
    const StickConfig c = xbox();
    CHECK(changesStick(c));
    // The per-axis dead zone works on each axis on its own.
    CHECK(ProcessStick(c, {0.01f, 0.0f}).x == 0.0f);
    CHECK(ProcessStick(c, {0.0f, -0.019f}).y == 0.0f);
    // Inside the radial dead zone the whole stick is centred, even with both axes past the axial one.
    const StickSample inside = ProcessStick(c, {0.03f, 0.03f});
    CHECK(inside.x == 0.0f);
    CHECK(inside.y == 0.0f);
    // Leaving the dead zone starts from zero and never jumps or goes backwards.
    float previous = 0.0f;
    for (int i = 1; i <= 200; ++i) {
        const StickSample out = ProcessStick(c, {0.05f + 0.95f * static_cast<float>(i) / 200.0f, 0.0f});
        CHECK(out.x >= previous);
        CHECK(out.y == 0.0f);
        previous = out.x;
    }
    CHECK(previous == doctest::Approx(1.0f));  // the gain saturates full output
    // The response curve: pow(normalised magnitude, 1.15), then 1.06 of outer gain. Pick an input
    // whose normalised magnitude is exactly 0.5.
    const float norm = 0.5f;
    const float afterAxial = 0.05f + norm * 0.95f;  // radial: magnitude after the rescale
    const float input = 0.02f + afterAxial * 0.98f; // undo the axial dead zone
    CHECK(ProcessStick(c, {input, 0.0f}).x == doctest::Approx(std::pow(norm, 1.15f) * 1.06f));
    // A curve above 1 is slower near the centre than a linear one.
    StickConfig linear = c;
    linear.responseExponent = 1.0f;
    CHECK(ProcessStick(c, {0.3f, 0.0f}).x < ProcessStick(linear, {0.3f, 0.0f}).x);
    // The outer gain makes full deflection arrive a little before the physical gate.
    CHECK(ProcessStick(c, {0.98f, 0.0f}).x == 1.0f);
    // The radial stage keeps the direction: without the per-axis bias, a diagonal stays on its
    // own line. (The axial dead zone itself works per axis, so it does shift the angle a little.)
    StickConfig noAxial = c;
    noAxial.axialDeadzone = 0.0f;
    const StickSample diagonal = ProcessStick(noAxial, {0.6f, 0.8f});
    CHECK(diagonal.x / diagonal.y == doctest::Approx(0.6f / 0.8f));
    // A full diagonal sits a little past 0.707 per axis, inside the declared tolerance.
    const StickSample corner = ProcessStick(c, {0.70710678f, 0.70710678f});
    CHECK(corner.x == corner.y);
    CHECK(corner.x > 0.72f);
    CHECK(corner.x < 0.78f);
    // Both dead zones are configurable.
    StickConfig wide = c;
    wide.radialDeadzone = 0.2f;
    wide.axialDeadzone = 0.0f;
    CHECK(ProcessStick(wide, {0.1f, 0.0f}).x == 0.0f);
    CHECK(ProcessStick(wide, {0.25f, 0.0f}).x > 0.0f);
}

TEST_CASE("feel profile: GameSir raw pushes the circle out onto the square") {
    StickConfig c = gameSir();
    c.gameSirGain = 1.0f;  // exactly the range, no gain: the unit circle maps onto the square
    CHECK(changesStick(c));
    // A unit-circle point at 45 degrees lands on the corner.
    StickSample out = ProcessStick(c, {0.70710678f, 0.70710678f});
    CHECK(out.x == doctest::Approx(1.0f));
    CHECK(out.y == doctest::Approx(1.0f));
    // ... and so does every other point of the circle, on the square's edge.
    for (int i = 0; i < 360; ++i) {
        const float a = static_cast<float>(i) * 6.2831853f / 360.0f;
        const StickSample p = ProcessStick(c, {std::cos(a), std::sin(a)});
        CHECK(std::max(std::fabs(p.x), std::fabs(p.y)) == doctest::Approx(1.0f));
    }
    // Inside, the square radius follows the circle radius: half a push is half-way out.
    out = ProcessStick(c, {0.35355339f, 0.35355339f});
    CHECK(out.x == doctest::Approx(0.5f));
    CHECK(out.y == doctest::Approx(0.5f));
    // The gain lets a full diagonal saturate the corner slightly early.
    out = ProcessStick(gameSir(), {0.68f, 0.68f});
    CHECK(out.x == 1.0f);
    CHECK(out.y == 1.0f);
    // Directions are kept: this is a radial push, never an axis swap. (Below saturation, so the
    // per-axis clamp cannot skew the ratio.)
    out = ProcessStick(gameSir(), {0.3f, -0.4f});
    CHECK(out.x > 0.0f);
    CHECK(out.y < 0.0f);
    CHECK(out.x / -out.y == doctest::Approx(0.3f / 0.4f));
}

TEST_CASE("feel profile: the GameSir range combines with the other profiles") {
    StickConfig stockRaw = stock();
    stockRaw.gamesirRawMode = true;
    CHECK(changesStick(stockRaw));
    StickSample out = ProcessStick(stockRaw, {0.70710678f, 0.70710678f});
    CHECK(out.x == doctest::Approx(1.0f));  // pass-through, then the range expansion and gain
    CHECK(out.y == doctest::Approx(1.0f));

    StickConfig xboxRaw = xbox();
    xboxRaw.gamesirRawMode = true;
    out = ProcessStick(xboxRaw, {0.9f, 0.9f});
    CHECK(out.x == doctest::Approx(1.0f));  // Xbox feel, then the square expansion
    CHECK(out.y == doctest::Approx(1.0f));

    // The flag is not applied twice when the profile already is GameSir raw.
    StickConfig raw = gameSir();
    raw.gamesirRawMode = true;
    const StickSample a = ProcessStick(raw, {0.6f, 0.8f});
    const StickSample b = ProcessStick(gameSir(), {0.6f, 0.8f});
    CHECK(a.x == b.x);
    CHECK(a.y == b.y);
}

TEST_CASE("feel profile: every output stays inside -1..1 and keeps its direction") {
    for (int p = 0; p < static_cast<int>(StickProfile::Count); ++p) {
        for (bool raw : {false, true}) {
            CAPTURE(p);
            CAPTURE(raw);
            StickConfig c;
            c.enabled = true;
            c.profile = static_cast<StickProfile>(p);
            c.gamesirRawMode = raw;
            for (int i = 0; i <= 64; i += 4) {
                for (int j = 0; j <= 64; j += 4) {
                    const float x = -1.0f + 2.0f * static_cast<float>(i) / 64.0f;
                    const float y = -1.0f + 2.0f * static_cast<float>(j) / 64.0f;
                    const StickSample out = ProcessStick(c, {x, y});
                    CHECK(std::fabs(out.x) <= 1.0f);
                    CHECK(std::fabs(out.y) <= 1.0f);
                    if (std::fabs(x) > 0.2f && std::fabs(y) > 0.2f) {
                        // No axis is flipped or swapped.
                        CHECK((out.x > 0.0f) == (x > 0.0f));
                        CHECK((out.y > 0.0f) == (y > 0.0f));
                    }
                }
            }
        }
    }
}
