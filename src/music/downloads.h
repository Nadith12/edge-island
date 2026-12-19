#pragma once
#include "music.h"

namespace music::downloads {
constexpr UINT ChangedMessage = WM_APP + 52;

struct Item {
    std::wstring path, id, title, artist, art;
    double duration{};
    bool video{};
};

struct Status {
    struct Issue { std::wstring title, reason; bool unavailable{}; };
    Playlist playlist;
    std::wstring folder, detail;
    int saved{}, total{}, progress{-1}, unavailable{};
    // Count occurrences. A usable local file always wins over source status.
    int missing() const { return total - saved - unavailable; }
    bool video{}, complete{}, update{}, busy{}, paused{}, failed{};
    std::vector<Issue> issues;
};

void initialize(HWND receiver);
void shutdown();
std::wstring root();
bool setRoot(const std::wstring& folder);
std::vector<Status> snapshot();
// Read from disk on the playback worker, never in the paint path.
std::vector<Item> resolve(const std::wstring& id, bool& complete);
void start(const Playlist& playlist, bool video);
void pause(const std::wstring& id, bool paused);
void cancel(const std::wstring& id);
void checkUpdates(const std::wstring& id = {});
}
