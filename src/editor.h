#pragma once
#include <windows.h>
#include <memory>
#include <gdiplus.h>
namespace editor {
void openShot(std::shared_ptr<Gdiplus::Bitmap> image,HMONITOR monitor=nullptr);
void close();
}
