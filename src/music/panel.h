#pragma once
#include "music.h"

namespace music {
namespace panel {

bool create(HINSTANCE instance, bool mute);
void show(bool visible);
void toggle();
void destroy();
bool visible();
void repaint();

} // namespace panel
} // namespace music
