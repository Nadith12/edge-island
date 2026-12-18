#pragma once
#include <string>

struct SourceVolume {
    std::wstring instance;
    int level{-1};
    bool muted{};
    bool available() const { return level >= 0 && !instance.empty(); }
    bool operator==(const SourceVolume&) const = default;
};

namespace source_volume {
enum class Match { None, Name, Exact };
Match match(const std::wstring& source, const std::wstring& shortcutTarget,
            const std::wstring& appId, const std::wstring& image);

// Owned by the system worker. Cache the shell lookup, never an audio session
// that could have moved to a different output or been replaced since a read.
class Mixer {
    std::wstring lastSource, shortcutTarget;
public:
    SourceVolume sync(const std::wstring& source, const SourceVolume* request = nullptr, bool muteOnly = false);
};
}
