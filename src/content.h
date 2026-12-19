#pragma once
#include "paint.h"
#include "notice-actions.h"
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
    size_t hash{};
};
struct Notice {std::wstring title,detail;ULONGLONG when;std::shared_ptr<Gdiplus::Bitmap> logo;unsigned serial;notices::Info action;};
extern std::deque<Clip> clips;
extern std::deque<Notice> notices;
extern std::vector<Path> shelf;
constexpr UINT Changed=WM_APP+40, DragShelf=WM_APP+41, NewNotice=WM_APP+42;
void init(HWND receiver);
void shutdown();
void notice(std::wstring title,std::wstring detail={},std::shared_ptr<Gdiplus::Bitmap> logo={},notices::Info action={});
void clipboardNotice(std::wstring title);
bool clipboardChanged();
bool restoreClip(size_t i);
bool copyText(const std::wstring& text);
bool copyFiles(const std::vector<Path>& files);
void addFiles(const std::vector<Path>& files);
void dragFile(const Path& path);
std::vector<Path> pickFiles(HWND owner,bool multiple);
Path pickFolder(HWND owner,const Path& current,const wchar_t* title=L"Choose a capture folder");
std::shared_ptr<Gdiplus::Bitmap> captureScreen(int display=-1);
bool copyImage(std::shared_ptr<Gdiplus::Bitmap> image);
Path saveImage(std::shared_ptr<Gdiplus::Bitmap> image);
Path newCapturePath(const wchar_t* ext);
void toggleRecording(int display=-1);
bool recording();
bool recordingAudio();
void checkRecording();
Path lastRecording();
Path screenshotFolder();
Path videoFolder();
Path defaultVideoFolder();
Path legacyVideoFolder();
void setSaveFolders(const Path& screenshots,const Path& videos);
}

