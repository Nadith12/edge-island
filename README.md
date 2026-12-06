# Edge Island

Edge Island is a Windows shell replacement that turns the taskbar into a rounded island at the top of the screen and a compact dock at the bottom. It brings media playback, notifications, network status, clipboard history, a file shelf, widgets, display and audio controls, and screen capture together in one place.

![Edge Island settings](docs/edge-island-settings.png)

## Supported Windows

- **Windows 10 version 2004 (build 19041) or later**, and **Windows 11**.
- **x64 only.** There is no 32-bit or ARM64 build.
- Windows **N** editions need the [Media Feature Pack](https://support.microsoft.com/windows/media-feature-pack-for-windows-10-n-editions) before starting Edge Island. The executable imports the Windows Media Foundation libraries (`MFPlat.dll`, `MFReadWrite.dll` and `MF.dll`), which the N editions omit.

## Install

1. Download **`EdgeIsland-1.3.2-win64.zip`** from the release.
2. Extract **`EdgeIslandSetup.exe`** anywhere and run it.
3. Edge Island opens on the taskbar. That is the whole install.

The zip contains only the setup executable. Setup carries the app, the notification helper and all artwork inside itself. It installs for the current Windows account under **`%LOCALAPPDATA%\Programs\Edge Island`**, creates an **Edge Island** shortcut on the desktop, and starts the app.

There is **no administrator prompt**, no Visual C++ redistributable to download, no PATH change and no manual DLL copy. The executable is linked against the static C++ runtime (`/MT`); its imports are Windows system DLLs only.

Windows may show **“Windows protected your PC”** because this community build is not signed by a commercial certificate authority. Choose **More info → Run anyway**, or use the **Unblock** checkbox in the file's Properties before running it.

### Upgrade

Download the newer release, run its **`EdgeIslandSetup.exe`**, and let it replace the installed copy. Setup stops the running copy, stages the complete new installation next to it, swaps it into place, and starts the new version. Settings live in **`%LOCALAPPDATA%\EdgeIsland\settings.ini`** and survive upgrades.

### Uninstall

Run **`EdgeIslandSetup.exe --uninstall`** (the same setup executable). It stops Edge Island, removes any registered Edge Island notification identity, removes the desktop shortcut, removes the per-user startup entry and deletes the installed folder. It does not need administrator rights. This removes the app and its registration, but leaves saved settings in **`%LOCALAPPDATA%\EdgeIsland`**; delete that folder if you also want to erase settings. If Setup itself was deleted and a notification identity had been registered, re-download Setup and run `--uninstall`; deleting the install folder by hand does not remove that registration.

If the setup executable is already gone, turn off **Start at sign-in** in Island settings, delete the **Edge Island** desktop shortcut, and delete **`%LOCALAPPDATA%\Programs\Edge Island`**. Delete **`%LOCALAPPDATA%\EdgeIsland`** too if you also want to erase saved settings and clipboard/shelf history.

## Optional features

Open **Island settings** from the island's gear button, the dock's right-click menu, or the tray icon.

| Feature | Where to turn it on | What it does |
| --- | --- | --- |
| Island opens on hover | **Island settings → Open island on hover** (on by default) | Opens the top island when the pointer reaches the top centre. Turn it off if you only want the click/touch gesture. |
| Island on all displays | **Island settings → Top island on all displays** | Gives every display its own independently opening island. Off by default. |
| Per-display brightness | **Controls** tab → brightness slider | Changes the display that owns the open island, the settings panel or the quick-controls panel. |
| Replace the Windows taskbar | **Island settings → Replace Windows taskbar** (on by default) | Hides the Windows taskbar and draws Edge Island's dock on every display. The helper restores the Windows taskbar if Edge Island closes or crashes. |
| Start at sign-in | **Island settings → Start at sign-in** | Adds or removes the current user's startup entry. |
| 24-hour clock | **Island settings → 24-hour clock** | Switches the dock clock and date. |
| Dock magnification | **Island settings → Magnify taskbar icons** | Magnifies dock icons around the pointer. |

### Notification access, plainly

**Windows notification-listener access is not available in this unsigned release.** Windows grants that access only to an app with a trusted package identity. Setup creates a per-user sparse identity package and signs it with a locally generated certificate. A clean Windows account does not trust that certificate's root, and adding a root certificate requires administrator rights, so Setup does not change the machine trust store. Windows therefore refuses the identity with error `0x800B0109`; Setup records that reason in **`%LOCALAPPDATA%\Programs\Edge Island\notification-access.txt`** and continues. **Edge Island still installs, runs and draws its island and dock**; the Notices tab keeps showing island activity, but Windows toasts are not read. A future build signed by a certificate chain Windows already trusts can enable the listener without this limitation.

Windows never exposes a notification's inline buttons or reply arguments through the listener API. Edge Island does not invent those; use the source app or Windows' own Notification Center for them.

## Permissions

- **No administrator rights** are needed to install, upgrade, run or uninstall Edge Island.
- **Notification listener access** is not available in this unsigned release; see **Notification access, plainly** above.
- **Camera and microphone** are used only when you choose **Check camera**, **Test speaker** or the microphone meter.
- **Network access** is used for the optional weather widget (Open-Meteo) and for album artwork supplied by the active media session.
- **Screen capture and recording** read the selected display and system audio locally. Files are written only to your chosen Screenshots and Capture folders.

## What is in the release

| File | Contents |
| --- | --- |
| `EdgeIsland-1.3.2-win64.zip` | **`EdgeIslandSetup.exe`** only. This is the complete per-user installer. |
| `EdgeIsland-1.3.2-source.zip` | Source, package assets, build scripts and this README. |
| `SHA256SUMS.txt` | SHA-256 of both release archives. |

The app reports its version in **Island settings** (next to the title) and in the tray icon tooltip: **Edge Island 1.3.2**. Setup reports **1.3.2** in its file properties.

## Build from source

Requirements:

- Windows 10 2004 or later, x64.
- Visual Studio 2022 (or newer) with the **Desktop development with C++** workload.
- A Windows 10/11 SDK, including **MakeAppx.exe** and **SignTool.exe** (installed with the SDK).
- PowerShell 5.1 or later.

From a source checkout:

```bat
build.cmd
```

This produces **`bin\EdgeIsland.exe`** and **`bin\NotificationAccess.exe`**. The app is compiled with **`/MT`**, so it has no Visual C++ redistributable dependency.

Then build the one-step installer:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File desktop-setup.ps1
```

This packs the sparse identity package, signs it with a locally generated code-signing certificate, and embeds the app, helper, artwork and identity package into **`bin\EdgeIslandSetup.exe`**. The certificate's private key remains in the build folder and is not part of the release.

To build the release archives and `SHA256SUMS.txt` from the finished binaries:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File release.ps1
```

`release.ps1` builds the app and installer first, so the hashes always describe the files that are actually shipped.

The source archive excludes build output, `.obj` files, logs, `release/` and the private signing key. The full MSIX packaging path in **`package.cmd`** is for local testing only; the distributed installer uses the signed sparse identity package described above.

## Troubleshooting

**Setup shows “Windows protected your PC”.** Use **More info → Run anyway**, or unblock the downloaded file in its Properties. The build is not commercially signed.

**Setup fails.** The error dialog names the failed step. Setup also writes a timestamped log to **`%TEMP%\EdgeIslandSetup.log`**. Check that `%LOCALAPPDATA%\Programs` is writable and that no other copy of Edge Island is running from the same install folder. Setup never leaves a half-installed folder: it stages the complete install first and restores the previous copy if the swap fails.

**The app starts but there is no dock or island.** Right-click the tray icon and choose **Island settings**; make sure **Replace Windows taskbar** is on. If the Windows taskbar is still visible, another shell replacement may be running. Exit it and start Edge Island again.

**The Windows taskbar is missing after Edge Island exits.** Start Edge Island again; its helper restores the Windows taskbar when the app exits normally. If the helper was also killed, sign out and back in, or restart **explorer.exe** from Task Manager.

**No notifications appear in Notices.** This unsigned release cannot enable the Windows notification listener; see **Notification access, plainly** above and **`%LOCALAPPDATA%\Programs\Edge Island\notification-access.txt`**. The rest of Edge Island is unaffected.

**Edge Island does not start on Windows N.** Install the Media Feature Pack. The executable imports the system Media Foundation components (`MFPlat.dll`, `MFReadWrite.dll` and `MF.dll`) and does not bundle a media runtime; Windows loads imports before the app starts.

**The brightness slider says “No control”.** The selected display exposes neither the internal-panel brightness API nor DDC/CI. Check the monitor's own menu for a DDC/CI switch; Edge Island will not redirect the change to another display.

**A recording has no sound.** Recording captures the current default output device. Switch the default output to the device that is actually playing, then record again.

## Source layout

- `src/` — the app (`main.cpp`, dock, island, cards, content, clipboard, capture, text and system integration).
- `package/` — `NotificationAccess.cpp`, the sparse identity manifest and artwork.
- `build.cmd` — app and notification-helper build.
- `desktop-setup.ps1` — signed sparse package and one-step setup build.
- `package.cmd` — full MSIX build for local testing.
- `release.ps1` — app-only and source release archives plus checksums.
- `docs/` — README screenshots.

Edge Island is a local Windows utility; it has no installer service, background updater or telemetry.
