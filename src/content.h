#pragma once
#include "paint.h"
#include <vector>
#include <deque>
#include <filesystem>
namespace content {
using Path=std::filesystem::path;
enum class Kind { Text,Image,Files };
struct Clip {
    Kind kind=Kind::Text;
    std::wstring title,text;
    std::vector<Path> files;
    std::shared_ptr<Gdiplus::Bitmap> image;
    ULONGLONG when{};
    size_t bytes{};
};
struct Notice {std::wstring title,detail;ULONGLONG when;std::shared_ptr<Gdiplus::Bitmap> logo;unsigned serial;};
extern std::deque<Clip> clips;
extern std::deque<Notice> notices;
extern std::vector<Path> shelf;
constexpr UINT Changed=WM_APP+40, DragShelf=WM_APP+41, NewNotice=WM_APP+42;
void init(HWND receiver);
void shutdown();
void notice(std::wstring title,std::wstring detail={},std::shared_ptr<Gdiplus::Bitmap> logo={});
bool clipboardChanged();
void restoreClip(size_t i);
bool copyText(const std::wstring& text);
void copyFiles(const std::vector<Path>& files);
void addFiles(const std::vector<Path>& files);
void dragFile(const Path& path);
std::vector<Path> pickFiles(HWND owner,bool multiple);
void takeShot();
void toggleRecording();
bool recording();
void checkRecording();
Path saveFolder();
}

