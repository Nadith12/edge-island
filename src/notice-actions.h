#pragma once
#include <string>

namespace notices {
enum class Kind { None, Link, File, Folder, App, Window, Clipboard };

// Resolved once, when the notification arrives. Nothing here is guessed from the
// foreground app or from a later click.
struct Info {
    Kind kind{Kind::None};
    std::wstring target;   // URL, existing path, or AUMID for App
    std::wstring appName;  // owning app's display name, when known
    bool external{};       // arrived through the Windows notification listener
    struct NativeCard {
        long long order{}, fileTime{};
        std::wstring title, body;
    } card;
    bool nativeToast{};    // Windows can handle the original activation in Notification Center
    bool actionable() const { return nativeToast || kind == Kind::Clipboard || (kind != Kind::None && !target.empty()); }

};

// Resolve a notification from the only per-notification data Windows exposes to a
// listener: its title/body text and owning app identity. Existing paths win over
// text links because a file notification's file is the more specific target.
Info resolve(const std::wstring& title,const std::wstring& body,const std::wstring& appName,const std::wstring& aumid);

Info windowsToast(const std::wstring& bodyProtocol, const std::wstring& appName);

using Executor = bool(*)(Kind,const std::wstring&,const std::wstring&,std::wstring*);
bool execute(const Info&,const Executor&,std::wstring* error=nullptr);
bool open(const Info&,std::wstring* error=nullptr);
}
