#pragma once
#include <string>

struct ExternalBrightness {
    std::wstring targetPath, name;
    int percent{-1};
};
ExternalBrightness readExternalBrightness();
bool setExternalBrightness(const std::wstring& targetPath,int percent);
