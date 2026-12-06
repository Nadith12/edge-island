#pragma once
#include <filesystem>
namespace trim {
void open(const std::filesystem::path& source);
void close();
void shutdown();
}
