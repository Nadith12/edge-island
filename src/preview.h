#pragma once
#include <windows.h>
#include <gdiplus.h>
#include <memory>
#include <string>
#include <vector>

// Live taskbar previews. The island's own surface is a layered window painted
// with UpdateLayeredWindow; DWM will not composite a thumbnail into that surface,
// so the preview lives in a second, real top-level window that is painted like
// the island and hosts the live DWM thumbnails.
namespace preview {
// Placement and hit shapes are pure functions. The harness checks the geometry,
// the "+N more" limit and the separate close target on every display size.
struct Layout {
    RECT window{};          // screen pixels
    int width{}, height{};
    float scale{1};
    int total{}, shown{}, hidden{};
    bool below{};           // the button had no room above it
    std::vector<RECT> cards, thumbs, closes;
    RECT footer{};
};
Layout layoutFor(RECT anchor, RECT work, int total, float scale);

// A card body activates its window; the close square never does.
int cardAt(const Layout& layout, POINT client);
int closeAt(const Layout& layout, POINT client);

// hover: the pointer is on this app's dock button. left: it has left the button.
// The delay, the travel grace and the dismissal rules live in the module.
void hover(HWND owner, const std::wstring& key, const std::wstring& app,
           const std::shared_ptr<Gdiplus::Bitmap>& icon,
           const std::vector<HWND>& windows, RECT anchor, float scale);
void left();
void dismiss();
#ifdef EDGE_ISLAND_TEST_HOOKS
std::wstring testOpenAt(POINT pt);
#endif
}
