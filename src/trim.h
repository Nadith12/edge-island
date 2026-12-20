#pragma once
#include <filesystem>
#include <windows.h>
namespace trim {
void open(const std::filesystem::path& source,HMONITOR monitor=nullptr);
void close();
void shutdown();
}
