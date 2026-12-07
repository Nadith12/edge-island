#pragma once
#include "apps.h"
#include <windows.h>

// Edge Island's own version of a taskbar app's jump-list menu. Windows exposes
// the documented Recent/Frequent destination list (IApplicationDocumentLists)
// but no readable jump list and no pin verb for another app, so this menu only
// offers entries it can really perform: open a Windows-recorded destination,
// switch to a window, or close windows gracefully with WM_CLOSE.
namespace appmenu {
constexpr UINT Closed = WM_APP + 63;
enum class Key { None, Close, Next, Previous, First, Last, Invoke, Remove };
Key keyCommand(WORD vk);
// Whether the low-level hook should swallow this key. System shortcuts such as
// Alt+Tab, Win+Tab and Ctrl+Escape always pass through to Windows.
bool hookHandles(int vk, bool ctrl, bool alt, bool win);
void close();
bool show(HWND owner, POINT anchor, const DockApp& app);
// Logical pixels available for the menu between the work-area edges.
int heightBudget(const RECT& work, float scale, int gap = 8);
// Pure placement, also used by the harness: the whole menu stays inside work.
POINT placedAt(POINT anchor, SIZE size, const RECT& work, int gap = 8);
}
