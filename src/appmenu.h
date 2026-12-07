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
enum class Key { None, Close, Next, Previous, First, Last, Invoke };
Key keyCommand(WORD vk);
bool open();
void close();
bool show(HWND owner, POINT anchor, const DockApp& app);
// Pure placement, also used by the harness: the whole menu stays inside work.
POINT placedAt(POINT anchor, SIZE size, const RECT& work, int gap = 8);
}
