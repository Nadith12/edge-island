# Edge Island

Open **Edge Island** from Start or double-click its desktop icon. To install on Windows 11 x64, double-click **EdgeIslandSetup.exe**. On a new PC, Windows asks **Edge Island Setup** for administrator approval once to register this local build. The everyday app opens as the current user. Setup keeps the executable under **%LOCALAPPDATA%\Programs\Edge Island**. Exit the original NotchPixel if it occupies the same screen edges.

Routine app updates use the same setup executable from the new release. Setup replaces the user-owned executable and reuses the existing registration. A release that changes the Windows registration or its permission helper can require a fresh approval. The application does not run at sign-in automatically.

## Windows app notifications

When Windows asks for notification access, choose **Allow** to display incoming app banners. You can change this later in **Settings → Privacy & security → Notifications**. Apps must publish a Windows notification for the island to receive it. Notifications from before launch are skipped.

## Dock

The taskbar collapses into a rounded pill at the center and drops out of sight while an app window is in front; it rises and expands back when the pointer reaches the center button at the bottom edge (with the Windows taskbar kept, the dock's own bottom edge). It stays open on the desktop, hides at once over a full-screen app, and opens again when you return to the desktop. Start and the app icons magnify around the pointer. Start opens the pinned launcher and searchable app list. App icons switch, minimize or launch their app. The art opens Music and the adjacent transport button controls playback.

The chevron opens Edge Island’s own hidden-icons drawer. Its buttons use Explorer's current accessibility entries. Edge Island recovers artwork from Windows’ notification-icon cache when the shell reports an empty icon rectangle. Click a button for the app's default action or right-click for its menu. Click outside or press Escape to close the drawer. Choose **Exit Edge Island** at the bottom to quit, including when Explorer has no tray icons to display. Icon availability follows the entries Explorer publishes on that Windows build.

**Replace Windows taskbar** is on by default. The helper restores the bars Edge Island hid if the app closes or terminates unexpectedly. Right-click the dock and select **Exit Edge Island** to quit.

## Top island

Move the pointer to the top edge at the center of the primary display to open the island; the rest of the top edge is left alone. Moving away closes it. Ten tabs switch in place. Incoming notices briefly show their app icon, title and message at the top. An open card stays available underneath its tab row.

| Tab | What you can do |
| --- | --- |
| Music | View the current track, crisp cover and player badge over a softly blurred album-art background. Play, pause, skip, seek and change volume. Click the palette to change the accent. Availability follows the active Windows media session. |
| Network | See the current network interface and transfer rates. |
| Notices | Read incoming Windows app notifications and island activity or clear the island’s history. Windows delivers new toasts after you grant notification access to the registered app. |
| Shelf | Drop files onto the island or use the add button. Drag a file back out, copy its file reference, or remove it. Removal affects the shelf entry only. |
| Clipboard | Browse text, image and file entries copied while Edge Island is running. Filter, scroll, switch the layout, click to copy, or clear local history. Entries remain in memory, with a 30-item and 64 MiB limit. Items marked by their source to exclude them from clipboard history are skipped. |
| Widgets | View the week, start or pause a focus timer, choose its duration, and check CPU, GPU, memory and network activity. CPU/GPU temperatures appear when Libre Hardware Monitor or Open Hardware Monitor exposes the matching sensors. Choose **Set city**, type a city and press Enter to fetch weather from Open-Meteo. |
| Controls | Adjust external-monitor brightness and volume, mute sound, check battery status, and change supported Wi-Fi, Bluetooth or power modes. Night light applies an Edge Island warm tint. Focus controls the island timer. |
| Capture | Take a screenshot, open Windows Snipping Tool for a native snip, or record the desktop and click **Stop** to finish. Six slots hold user-selected file or app shortcuts. Shift-click to replace one, or right-click to clear it. |
| Calls | Cycle available speakers and microphones, play a short speaker test, watch the five-second mic meter, or toggle the selected mic's mute state. **Check camera** takes an in-memory preview frame and releases the camera. |
| Settings | Toggle hover opening, dock magnification, 24-hour time or taskbar replacement. |

Full screenshots and recordings save under **Pictures\Edge Island**. Full screenshots also go to the clipboard. Windows Snipping Tool manages its own clipboard and save settings. MP4 desktop recording requires **ffmpeg.exe** on PATH. Recording starts when you click Record and has a red indicator on the capture tab. Camera and microphone tests require available devices and Windows access.

External brightness uses DDC/CI and excludes the built-in laptop panel. A disabled **DDC/CI** slider means the app could not access a supported external monitor. The device's own menus may have a DDC/CI switch. The hardware controls run on a worker thread.

## Build

Install Visual Studio's **Desktop development with C++** workload and a Windows SDK. Run **build.cmd** to produce **bin\EdgeIsland.exe**. Run **desktop-setup.ps1** after building to create **bin\EdgeIslandSetup.exe**. Run **package.cmd** for a self-contained MSIX. The source is in **src**. The app uses Windows system libraries, event-driven media and clipboard updates, and short-lived drawing timers.