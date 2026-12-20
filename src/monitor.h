#pragma once
#include <string>

enum class BrightnessBackend { None, Wmi, Ddc, Gamma, Overlay };

struct BrightnessInfo {
    std::wstring source;
    std::wstring name;
    int percent{-1};
    bool internal{};
    bool dim{};
    BrightnessBackend backend{BrightnessBackend::None};
};

// Brightness is addressed by the GDI display source (MONITORINFOEXW::szDevice),
// never by an index, so a laptop panel and an external monitor cannot share a
// reading or a write. The returned backend is the one selected for this
// display; it is cached until the process exits.
// The per-display policy: a native internal panel uses WMI, a native external
// monitor uses DDC/CI, and gamma is the last resort when the native path is
// unavailable. Exposed so the harness can test the policy without hardware.
BrightnessBackend backendFor(bool internal, bool nativeAvailable);

BrightnessInfo readBrightness(const std::wstring& source);
bool setBrightness(const std::wstring& source, int percent);

// Text for the narrow slider chip. Gamma-ramp dimming is not backlight
// brightness, so it is labelled "Dim" rather than a percentage alone.
std::wstring brightnessLabel(int percent, bool dim);

// Restore every gamma ramp this process changed. Called once when the system
// worker is stopped, before the process exits.
void restoreBrightness();

// Drop cached identities/backends after a display topology change. Gamma ramps
// are restored first, then the next Controls refresh re-probes the new panels.
void resetBrightnessCache();
// The UI thread owns the click-through dimmer windows.
bool syncDisplayDimmer(const BrightnessInfo& info);
void clearDisplayDimmers();

#ifdef EDGE_ISLAND_TEST_HOOKS
// Test-only access to the gamma fallback: proves the saved ramp is applied and
// restored on the real display without exposing a second production API.
bool gammaTestApply(const std::wstring& source, int percent);
void gammaTestRestore();
#endif
