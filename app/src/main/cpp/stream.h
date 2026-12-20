#pragma once
#include <cstdint>

// The video surface: MediaPlayer decodes into a SurfaceTexture the renderer shows as the big screen (or the VR
// sphere). video_surface.cpp tracks whether a video is on it and its size. The input functions are no-ops kept for
// the shared renderer code.
namespace stream {

bool active();          // a video is on the surface
int width();
int height();
int fps();
bool external();        // same as active() in this app

struct Gamepad {
    int buttons = 0;
    uint8_t leftTrigger = 0, rightTrigger = 0;
    int16_t lx = 0, ly = 0, rx = 0, ry = 0;
    bool operator==(const Gamepad& o) const {
        return buttons == o.buttons && leftTrigger == o.leftTrigger && rightTrigger == o.rightTrigger && lx == o.lx &&
               ly == o.ly && rx == o.rx && ry == o.ry;
    }
};

void sendGamepad(const Gamepad& g);
void mouse(int action, float x, float y);

}  // namespace stream
