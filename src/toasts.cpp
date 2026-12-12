#include "toasts.h"
#include "content.h"
#include "text.h"
#include "apps.h"

#include <UIAutomation.h>
#include <wrl/client.h>
#include <oleauto.h>
#include <shlobj.h>
#include <shellapi.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.UI.Notifications.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

// winsqlite3.dll is present on supported Windows 10/11 systems. Keeping the
// exports dynamic avoids a link-time sqlite3 dependency and lets the app report
// an honest unavailable state on a stripped OS image.
struct sqlite3;
struct sqlite3_stmt;
typedef long long sqlite3_int64;
typedef int (*SqlOpen16)(const void*, sqlite3**);
typedef int (*SqlBusy)(sqlite3*, int);
typedef int (*SqlPrepare)(sqlite3*, const char*, int, sqlite3_stmt**, const char**);
typedef int (*SqlBindInt64)(sqlite3_stmt*, int, sqlite3_int64);
typedef int (*SqlStep)(sqlite3_stmt*);
typedef sqlite3_int64 (*SqlColumnInt64)(sqlite3_stmt*, int);
typedef const unsigned char* (*SqlColumnText)(sqlite3_stmt*, int);
typedef const void* (*SqlColumnBlob)(sqlite3_stmt*, int);
typedef int (*SqlColumnBytes)(sqlite3_stmt*, int);
typedef int (*SqlFinalize)(sqlite3_stmt*);
typedef int (*SqlClose)(sqlite3*);
typedef const char* (*SqlErrmsg)(sqlite3*);

namespace toasts {
namespace {
    using namespace winrt::Windows::UI::Notifications;

    struct Sqlite {
        HMODULE module{};
        SqlOpen16 open{};
        SqlBusy busy{};
        SqlPrepare prepare{};
        SqlBindInt64 bindInt64{};
        SqlStep step{};
        SqlColumnInt64 columnInt64{};
        SqlColumnText columnText{};
        SqlColumnBlob columnBlob{};
        SqlColumnBytes columnBytes{};
        SqlFinalize finalize{};
        SqlClose close{};
        SqlErrmsg errmsg{};
        sqlite3* db{};

        bool load() {
            module = LoadLibraryW(L"winsqlite3.dll");
            if (!module) return false;
            open = reinterpret_cast<SqlOpen16>(GetProcAddress(module, "sqlite3_open16"));
            busy = reinterpret_cast<SqlBusy>(GetProcAddress(module, "sqlite3_busy_timeout"));
            prepare = reinterpret_cast<SqlPrepare>(GetProcAddress(module, "sqlite3_prepare_v2"));
            bindInt64 = reinterpret_cast<SqlBindInt64>(GetProcAddress(module, "sqlite3_bind_int64"));
            step = reinterpret_cast<SqlStep>(GetProcAddress(module, "sqlite3_step"));
            columnInt64 = reinterpret_cast<SqlColumnInt64>(GetProcAddress(module, "sqlite3_column_int64"));
            columnText = reinterpret_cast<SqlColumnText>(GetProcAddress(module, "sqlite3_column_text"));
            columnBlob = reinterpret_cast<SqlColumnBlob>(GetProcAddress(module, "sqlite3_column_blob"));
            columnBytes = reinterpret_cast<SqlColumnBytes>(GetProcAddress(module, "sqlite3_column_bytes"));
            finalize = reinterpret_cast<SqlFinalize>(GetProcAddress(module, "sqlite3_finalize"));
            close = reinterpret_cast<SqlClose>(GetProcAddress(module, "sqlite3_close"));
            errmsg = reinterpret_cast<SqlErrmsg>(GetProcAddress(module, "sqlite3_errmsg"));
            return open && busy && prepare && bindInt64 && step && columnInt64 && columnText &&
                   columnBlob && columnBytes && finalize && close && errmsg;
        }
        bool connect(const std::wstring& path) {
            disconnect();
            if (open(path.c_str(), &db) != 0) {
                if (db) { close(db); db = nullptr; }
                return false;
            }
            busy(db, 250);
            return true;
        }
        void disconnect() {
            if (db) { close(db); db = nullptr; }
        }
        ~Sqlite() {
            disconnect();
            if (module) FreeLibrary(module);
        }
    };

    std::mutex lock;
    std::condition_variable signal;
    std::thread worker;
    std::atomic<bool> ending{false};
    std::atomic<bool> active{false};
    HWND receiver{};
    std::wstring state = L"Starting";
    std::wstring filterState = L"Off";
    std::vector<Event> pending;
    std::map<std::wstring, App> known;
    std::set<std::wstring> allowedIds;
    bool silence{};
    std::wstring lastSuppress;
    sqlite3_int64 lastOrder{};

    void setState(const std::wstring& value) {
        { std::lock_guard guard(lock); state = value; }
        if (receiver) PostMessageW(receiver, content::Changed, 0, 0);
    }

    std::wstring widen(const unsigned char* text) {
        if (!text) return {};
        int count = MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(text), -1, nullptr, 0);
        if (count <= 1) return {};
        std::wstring value(count - 1, 0);
        MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(text), -1, value.data(), count);
        return value;
    }

    std::wstring trim(std::wstring value) {
        auto whitespace = [](wchar_t c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n'; };
        while (!value.empty() && whitespace(value.front())) value.erase(value.begin());
        while (!value.empty() && whitespace(value.back())) value.pop_back();
        return value;
    }

    std::wstring decode(std::wstring value) {
        struct Entity { const wchar_t* name; wchar_t value; };
        const Entity entities[] = {
            {L"&amp;", L'&'}, {L"&lt;", L'<'}, {L"&gt;", L'>'},
            {L"&quot;", L'"'}, {L"&apos;", L'\''}, {L"&#39;", L'\''}
        };
        for (const auto& entity : entities) {
            size_t at = 0;
            while ((at = value.find(entity.name, at)) != std::wstring::npos) {
                value.replace(at, wcslen(entity.name), 1, entity.value);
                ++at;
            }
        }
        return value;
    }

    std::wstring stripTags(const std::wstring& value) {
        std::wstring result;
        bool inside = false;
        for (wchar_t c : value) {
            if (c == L'<') { inside = true; continue; }
            if (c == L'>') { inside = false; continue; }
            if (!inside) result.push_back(c);
        }
        return result;
    }

    QUERY_USER_NOTIFICATION_STATE notificationState() {
        QUERY_USER_NOTIFICATION_STATE value{};
        if (FAILED(SHQueryUserNotificationState(&value))) return QUNS_NOT_PRESENT;
        return value;
    }
    bool acceptsNotifications() { return notificationState() == QUNS_ACCEPTS_NOTIFICATIONS; }
    const wchar_t* osLabel(QUERY_USER_NOTIFICATION_STATE value) {
        switch(value) {
        case QUNS_ACCEPTS_NOTIFICATIONS: return L"";
        case QUNS_QUIET_TIME: return L"Windows Do Not Disturb is on";
        case QUNS_BUSY: return L"a full-screen app is hiding banners";
        case QUNS_RUNNING_D3D_FULL_SCREEN: return L"a full-screen game is hiding banners";
        case QUNS_PRESENTATION_MODE: return L"presentation mode is hiding banners";
        case QUNS_NOT_PRESENT: return L"the screen is locked";
        default: return L"Windows is hiding banners";
        }
    }
    void refreshFilter() {
        auto os = notificationState();
        if (!silence) filterState = os == QUNS_ACCEPTS_NOTIFICATIONS ? L"Off" : std::wstring(L"Off · ") + osLabel(os);
        else if (os != QUNS_ACCEPTS_NOTIFICATIONS) filterState = std::wstring(L"On · ") + osLabel(os);
        else filterState = lastSuppress.empty() ? L"On" : L"On · " + lastSuppress;
    }

    bool hideToast(const std::wstring& tag, const std::wstring& group, const std::wstring& appId) {
        if (tag.empty() || appId.empty()) return false;
        try {
            auto history = ToastNotificationManager::History();
            auto notifier = ToastNotificationManager::CreateToastNotifier(winrt::hstring(appId));
            for (auto const& toast : history.GetHistory(winrt::hstring(appId))) {
                if (std::wstring(toast.Tag()) == tag && std::wstring(toast.Group()) == group) {
                    notifier.Hide(toast);
                    return true;
                }
            }
        } catch (...) {}
        return false;
    }
    std::wstring databasePath() {
        PWSTR local{};
        if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&local))) return {};
        auto path = std::wstring(local) + L"\\Microsoft\\Windows\\Notifications\\wpndatabase.db";
        CoTaskMemFree(local);
        return path;
    }

    // UI Automation exposes display text, not the database ID. Before
    // invoking, prove that the original still exists and no other retained
    // toast has the same text, even in a collapsed group or from another app.
    bool originalCardIsUnique(const notices::Info::NativeCard& card) {
        Sqlite sql;
        const auto path = databasePath();
        if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES ||
            !sql.load() || !sql.connect(path)) return false;
        sqlite3_stmt* statement{};
        if (sql.prepare(sql.db, "SELECT [Order], ArrivalTime, Payload FROM Notification WHERE Type='toast'",
                        -1, &statement, nullptr) != 0) return false;
        int result{}, visited = 0, matches = 0;
        bool original = false;
        while ((result = sql.step(statement)) == 100 && ++visited <= 2048) {
            auto data = static_cast<const char*>(sql.columnBlob(statement, 2));
            const int bytes = sql.columnBytes(statement, 2);
            if (!data || bytes <= 0) continue;
            std::wstring title, body;
            if (!parsePayload(std::string(data, data + bytes),title,body) ||
                title != card.title || body != card.body) continue;
            if (++matches > 1) break;
            original = sql.columnInt64(statement, 0) == card.order &&
                       sql.columnInt64(statement, 1) == card.fileTime;
        }
        sql.finalize(statement);
        return result == 101 && matches == 1 && original;
    }

    bool oneInt(Sqlite& sql, const char* query, sqlite3_int64& value) {
        sqlite3_stmt* statement{};
        if (sql.prepare(sql.db, query, -1, &statement, nullptr) != 0) return false;
        bool ok = sql.step(statement) == 100;
        if (ok) value = sql.columnInt64(statement, 0);
        sql.finalize(statement);
        return ok;
    }

    void loadApps(Sqlite& sql) {
        sqlite3_stmt* statement{};
        if (sql.prepare(sql.db, "SELECT DISTINCT PrimaryId FROM NotificationHandler WHERE PrimaryId IS NOT NULL",
                -1, &statement, nullptr) != 0) return;
        while (sql.step(statement) == 100) {
            auto id = widen(sql.columnText(statement, 0));
            if (!id.empty()) known[id] = App{id, appLabel(id)};
        }
        sql.finalize(statement);
    }
}

std::wstring appLabel(const std::wstring& aumid) {
    auto id = aumid;
    if (auto bang = id.find(L'!'); bang != std::wstring::npos) id.resize(bang);
    if (id.empty()) return L"Unknown app";
    if (id.size() > 42) id = id.substr(0, 39) + L"...";
    return id;
}

bool shouldSuppress(bool silenceWindows, bool appAllowed, bool osAccepts) {
    return silenceWindows && !appAllowed && osAccepts;
}

bool parsePayload(const std::string& utf8, std::wstring& title, std::wstring& body) {
    title.clear();
    body.clear();
    if (utf8.empty()) return false;
    int count = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), int(utf8.size()), nullptr, 0);
    if (count <= 0) return false;
    std::wstring xml(count, 0);
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), int(utf8.size()), xml.data(), count);
    size_t at = 0;
    while ((at = xml.find(L"<text", at)) != std::wstring::npos) {
        auto open = xml.find(L'>', at);
        if (open == std::wstring::npos) break;
        auto close = xml.find(L"</text>", open + 1);
        if (close == std::wstring::npos) break;
        auto value = decode(stripTags(xml.substr(open + 1, close - open - 1)));
        value = trim(value);
        if (!value.empty()) {
            if (title.empty()) title = std::move(value);
            else {
                if (!body.empty()) body += L" ";
                body += std::move(value);
            }
        }
        at = close + 7;
    }
    title = text::sanitize(title);
    body = text::sanitize(body);
    return !title.empty();
}

std::wstring bodyProtocol(const std::string& utf8) {
    if (utf8.empty() || utf8.size() > 256 * 1024) return {};
    try {
        using namespace winrt::Windows::Data::Xml::Dom;
        XmlDocument document;
        XmlLoadSettings settings;
        settings.ProhibitDtd(true);
        settings.ResolveExternals(false);
        document.LoadXml(winrt::to_hstring(utf8), settings);
        const auto root = document.DocumentElement();
        if (!root || root.TagName() != L"toast" || root.GetAttribute(L"activationType") != L"protocol" ||
            !root.GetAttribute(L"protocolActivationTargetApplicationPfn").empty()) return {};
        // Only the toast body's action matters. Button actions, visible URLs
        // and foreground launch arguments are independent of that action.
        return std::wstring(root.GetAttribute(L"launch"));
    } catch (...) {
        return {};
    }
}

bool nativeCardLabelMatches(const notices::Info::NativeCard& card, const std::wstring& name,
                            const std::wstring& time) {
    if (card.title.empty() || card.body.empty() || time.empty()) return false;
    return name == card.title + L". " + card.body + L". . Received at " + time;
}

bool invokeNativeCard(const notices::Info::NativeCard& card) {
    if (card.order <= 0 || card.fileTime <= 0 || card.title.empty() || card.body.empty() ||
        !notificationCentreVisible()) return false;
    const HWND shell = GetForegroundWindow();
    ULARGE_INTEGER stamp{};
    stamp.QuadPart = ULONGLONG(card.fileTime);
    const FILETIME utc{stamp.LowPart,stamp.HighPart};
    FILETIME local{};
    SYSTEMTIME clock{};
    wchar_t time[96]{};
    if (!FileTimeToLocalFileTime(&utc,&local) || !FileTimeToSystemTime(&local,&clock) ||
        !GetTimeFormatEx(nullptr,TIME_NOSECONDS,&clock,nullptr,time,ARRAYSIZE(time))) return false;

    using Microsoft::WRL::ComPtr;
    ComPtr<IUIAutomation> automation;
    ComPtr<IUIAutomationElement> root, list;
    ComPtr<IUIAutomationCondition> listId, listItem;
    ComPtr<IUIAutomationElementArray> rows;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&automation))) ||
        FAILED(automation->ElementFromHandle(shell,&root)) || !root) return false;
    VARIANT selector{};
    selector.vt = VT_BSTR;
    selector.bstrVal = SysAllocString(L"MainListView");
    const HRESULT condition = automation->CreatePropertyCondition(UIA_AutomationIdPropertyId,selector,&listId);
    VariantClear(&selector);
    if (FAILED(condition) || FAILED(root->FindFirst(TreeScope_Descendants,listId.Get(),&list)) || !list) return false;
    selector.vt = VT_I4;
    selector.lVal = UIA_ListItemControlTypeId;
    if (FAILED(automation->CreatePropertyCondition(UIA_ControlTypePropertyId,selector,&listItem)) ||
        FAILED(list->FindAll(TreeScope_Descendants,listItem.Get(),&rows)) || !rows) return false;
    int count{};
    if (FAILED(rows->get_Length(&count)) || count > 256) return false;
    ComPtr<IUIAutomationElement> match;
    for (int i = 0; i < count; ++i) {
        ComPtr<IUIAutomationElement> row;
        if (FAILED(rows->GetElement(i,&row)) || !row) return false;
        BSTR raw{};
        if (FAILED(row->get_CurrentName(&raw))) return false;
        const std::wstring name(raw ? raw : L"",SysStringLen(raw));
        SysFreeString(raw);
        if (!nativeCardLabelMatches(card,name,time)) continue;
        if (match) return false;
        match = row;
    }
    if (!match || !originalCardIsUnique(card) || GetForegroundWindow() != shell) return false;
    BOOL offscreen{}, enabled{};
    if (FAILED(match->get_CurrentIsOffscreen(&offscreen)) || offscreen ||
        FAILED(match->get_CurrentIsEnabled(&enabled)) || !enabled) return false;
    ComPtr<IUIAutomationInvokePattern> invoke;
    return SUCCEEDED(match->GetCurrentPatternAs(UIA_InvokePatternId,IID_PPV_ARGS(&invoke))) &&
           invoke && SUCCEEDED(invoke->Invoke());
}

void setFilter(bool silenceWindows, const std::set<std::wstring>& allowedApps) {
    std::lock_guard guard(lock);
    silence = silenceWindows;
    allowedIds = allowedApps;
    refreshFilter();
}

std::wstring status() {
    std::lock_guard guard(lock);
    return state;
}

std::wstring suppressionStatus() {
    std::lock_guard guard(lock);
    return filterState;
}

std::vector<Event> take() {
    std::lock_guard guard(lock);
    return std::exchange(pending, {});
}

std::vector<App> apps() {
    std::lock_guard guard(lock);
    std::vector<App> result;
    for (const auto& entry : known) result.push_back(entry.second);
    std::sort(result.begin(), result.end(), [](const App& a, const App& b) { return a.label < b.label; });
    return result;
}

void start(HWND target) {
    std::thread previous;
    {
        std::lock_guard guard(lock);
        if (worker.joinable()) {
            if (active) return;
            previous = std::move(worker);
        }
        receiver = target;
        ending = false;
        active = true;
    }
    if (previous.joinable()) previous.join();
    try {
    worker = std::thread([] {
        try { winrt::init_apartment(); }
        catch (...) {
            setState(L"Notification database unavailable");
            active = false;
            return;
        }
        Sqlite sql;
        if (!sql.load()) {
            setState(L"Notification database unavailable");
            active = false;
            winrt::uninit_apartment();
            return;
        }
        const auto path = databasePath();
        if (path.empty()) {
            setState(L"Notification database unavailable");
            active = false;
            winrt::uninit_apartment();
            return;
        }
        bool initialized = false;
        while (!ending) {
            if (!sql.db) {
                if (!sql.connect(path)) {
                    setState(L"Notification database unavailable");
                    std::unique_lock wait(lock);
                    signal.wait_for(wait, std::chrono::seconds(2), [] { return ending.load(); });
                    continue;
                }
                loadApps(sql);
                oneInt(sql, "SELECT COALESCE(MAX([Order]),0) FROM Notification", lastOrder);
                initialized = true;
            }
            if (!initialized) continue;
            {
                std::lock_guard read(lock);
                refreshFilter();
            }
            sqlite3_stmt* statement{};
            if (sql.prepare(sql.db,
                    "SELECT n.[Order], n.Tag, n.[Group], n.ArrivalTime, n.Payload, h.PrimaryId "
                    "FROM Notification n LEFT JOIN NotificationHandler h ON h.RecordId=n.HandlerId "
                    "WHERE n.[Order] > ? AND n.Type='toast' ORDER BY n.[Order] ASC",
                    -1, &statement, nullptr) != 0) {
                setState(L"Notification database unavailable");
                sql.disconnect();
                initialized = false;
                continue;
            }
            sql.bindInt64(statement, 1, lastOrder);
            while (!ending && sql.step(statement) == 100) {
                auto order = sql.columnInt64(statement, 0);
                auto tag = widen(sql.columnText(statement, 1));
                auto group = widen(sql.columnText(statement, 2));
                auto arrival = sql.columnInt64(statement, 3);
                const auto* payload = static_cast<const char*>(sql.columnBlob(statement, 4));
                auto payloadBytes = sql.columnBytes(statement, 4);
                auto appId = widen(sql.columnText(statement, 5));
                lastOrder = std::max(lastOrder, order);
                if (!payload || payloadBytes <= 0) continue;
                std::string xml(payload, payload + payloadBytes);
                std::wstring title, body;
                if (!parsePayload(xml, title, body)) continue;
                Event event;
                event.title = std::move(title);
                event.body = std::move(body);
                event.appId = appId;
                event.appName = appLabel(appId);
                event.tag = tag;
                event.group = group;
                event.order = order;
                event.fileTime = arrival;
                event.bodyProtocol = bodyProtocol(xml);
                event.arrival = ULONGLONG(arrival / 10000 - 11644473600000ull);
                bool allowed = false;
                bool silenceNow = false;
                {
                    std::lock_guard read(lock);
                    known[appId] = App{appId, event.appName};
                    allowed = allowedIds.count(appId) != 0;
                    silenceNow = silence;
                }
                if (shouldSuppress(silenceNow, allowed, acceptsNotifications())) {
                    auto started = GetTickCount64();
                    bool hidden = hideToast(tag, group, appId);
                    auto elapsed = GetTickCount64() - started;
                    std::lock_guard write(lock);
                    // Preserve the original card and its app activation in
                    // Windows Notification Center for later clicks.
                    lastSuppress = hidden ? L"banner hidden in " + std::to_wstring(elapsed) +
                                            L" ms · kept in Notification Center"
                                          : L"Windows kept the notification";
                    refreshFilter();
                }
                {
                    std::lock_guard write(lock);
                    pending.push_back(std::move(event));
                }
                if (receiver) PostMessageW(receiver, content::Changed, 0, 0);
            }
            sql.finalize(statement);
            if (!ending) {
                auto os = notificationState();
                std::lock_guard read(lock);
                if (os == QUNS_ACCEPTS_NOTIFICATIONS) state = L"Connected";
                else state = std::wstring(L"Connected · ") + osLabel(os);
            }
            std::unique_lock wait(lock);
            signal.wait_for(wait, std::chrono::milliseconds(250), [] { return ending.load(); });
        }
        sql.disconnect();
        active = false;
        winrt::uninit_apartment();
        setState(L"Stopped");
    });
    } catch (...) {
        active = false;
        throw;
    }
}

void stop() {
    {
        std::lock_guard guard(lock);
        ending = true;
    }
    signal.notify_all();
    if (worker.joinable()) worker.join();
}
}
