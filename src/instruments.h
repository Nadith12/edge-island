#pragma once
#include "paint.h"
#include "notice-actions.h"
#include "toasts.h"
#include <set>
#include <vector>
namespace instruments{
struct Stats{int cpu{-1},gpu{-1},ram{},cpuTemp{-1},gpuTemp{-1};double down{},up{};std::wstring network;};
Stats sample(bool gpu);void idleStats();
struct Weather{std::wstring city,description,range;int degrees{};bool available{},busy{};};
Weather weather();void fetchWeather(HWND,const std::wstring&);
void connectNotices(HWND,bool requestPermission=true);
std::wstring noticeStatus();
std::wstring suppressionStatus();
struct SystemNotice{std::wstring title,body;std::shared_ptr<Gdiplus::Bitmap> logo;notices::Info action;};
std::vector<SystemNotice> takeNotices();
std::vector<toasts::App> toastApps();
void setToastFilter(bool silence,const std::set<std::wstring>& allowed);
struct Calls {
    std::vector<std::wstring> speakers,mics;int speaker{},mic{};bool muted{},testing{};float level{};
};
Calls calls();void enumerateAudio();void cycleAudio(bool microphone);void muteMic();void testAudio(bool microphone);
void cameraCheck(HWND);std::shared_ptr<Gdiplus::Bitmap> cameraImage();std::wstring cameraStatus();void clearCamera();
void stop();
}

