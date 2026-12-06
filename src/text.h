#pragma once
#include <windows.h>
#include <gdiplus.h>
#include <cstdint>
#include <string>

// Notification and UI text goes through this module. Input is arbitrary UTF-16
// from Windows; output to every surface is safe, fallback-resolved, bidi-aware
// and truncated only on grapheme boundaries.
namespace text {
std::wstring sanitize(const std::wstring& value);

float measure(const std::wstring& value,float size,bool bold=false,
              const wchar_t* family=L"Segoe UI");
std::wstring truncate(const std::wstring& value,float maxWidth,float size,
                      bool bold=false,const wchar_t* family=L"Segoe UI");

struct FontReport {
    int missingGlyphs{};
    std::wstring firstFamily;
    int glyphRuns{};
};
FontReport fontReport(const std::wstring& value,float size,bool bold=false,
                      const wchar_t* family=L"Segoe UI");

void draw(Gdiplus::Graphics& g,const std::wstring& value,float x,float y,
          float width,float height,float size,unsigned color,bool bold=false,
          bool centered=false,const wchar_t* family=L"Segoe UI");

// Release the shared font/render objects before the process tears down COM.
void shutdown();
}
