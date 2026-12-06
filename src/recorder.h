#pragma once
#include <filesystem>
#include <string>

namespace recorder {
using Path = std::filesystem::path;
bool start(int display=-1);
void stop();
bool active();
bool hasAudio();
void check();
Path last();
std::wstring error();
double duration(const Path& file);
bool trim(const Path& source,double start,double end,Path& output);
}
