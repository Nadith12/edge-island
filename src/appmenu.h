#pragma once
#include "apps.h"
#include <windows.h>

// App destinations, window actions and Edge Island taskbar pins.
namespace appmenu {
constexpr UINT Closed = WM_APP + 63;
enum class Key { None, Close, Next, Previous, First, Last, Invoke, Remove };
Key keyCommand(WORD vk);
// Whether the low-level hook should swallow this key. System shortcuts such as
// Alt+Tab, Win+Tab and Ctrl+Escape always pass through to Windows.
bool hookHandles(int vk, bool ctrl, bool alt, bool win);
void close();
bool show(HWND owner, POINT anchor, const DockApp& app, void (*togglePin)(const DockApp&));
// Logical pixels available for the menu between the work-area edges.
int heightBudget(const RECT& work, float scale, int gap = 8);
// Pure placement, also used by the harness: the whole menu stays inside work.
POINT placedAt(POINT anchor, SIZE size, const RECT& work, int gap = 8);
}
