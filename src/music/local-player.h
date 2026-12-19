#pragma once
#include "downloads.h"

namespace music::local {
constexpr UINT ChangedMessage = WM_APP + 53;
constexpr UINT ReturnMessage = WM_APP + 54;

struct State {
    Track track;
    runtime::PlayerFlags flags;
    std::wstring art, error;
    bool active{}, video{}, visible{};
};

void initialize(HWND receiver);
void shutdown();
State state();

// Called from the source-switch worker. Preparation never starts audio or
// replaces the current queue. Commit only after the other source has stopped.
bool prepare(const Playlist& playlist, const std::vector<downloads::Item>& items,
             int volume, bool shuffle, int loop, std::wstring& error);
void cancelPrepare();
bool play();
bool pause();
// A failed source switch releases the input lock, preserving a manual pause.
void resumeAfterHandoff();
void stop();

// These enqueue work and never block the island's message pump.
void transport(Transport command);
void seek(double fraction);
void setVolume(int percent);
void toggleShuffle();
void cycleLoop();
void toggleVideo(HWND owner);
void showVideo(HWND owner);
}
