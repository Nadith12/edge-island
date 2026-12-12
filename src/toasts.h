#pragma once
#include <windows.h>
#include "notice-actions.h"
#include <set>
#include <string>
#include <vector>

// Windows' own toast database is the only notification source that works for
// an unpackaged per-user app. The poller reads it through the OS winsqlite3
// library, so notifications keep arriving without a package identity.
namespace toasts {
struct Event {
    std::wstring title, body, appId, appName, tag, group, bodyProtocol;
    ULONGLONG arrival{};
    long long order{}, fileTime{};
};
struct App {
    std::wstring id, label;
};

void start(HWND receiver);
void stop();
std::wstring status();
std::wstring suppressionStatus();
std::vector<Event> take();
std::vector<App> apps();

// The filter is copied under the poller lock. Allowed ids are exact AUMIDs.
void setFilter(bool silenceWindows, const std::set<std::wstring>& allowedApps);

// Pure decisions used by the app and by the harness.
bool shouldSuppress(bool silenceWindows, bool appAllowed, bool osAccepts);
bool parsePayload(const std::string& utf8, std::wstring& title, std::wstring& body);
std::wstring bodyProtocol(const std::string& utf8);
bool invokeNativeCard(const notices::Info::NativeCard& card);
bool nativeCardLabelMatches(const notices::Info::NativeCard& card, const std::wstring& name, const std::wstring& time);
std::wstring appLabel(const std::wstring& aumid);
}
