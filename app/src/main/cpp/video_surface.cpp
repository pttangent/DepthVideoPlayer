// The video surface: MediaPlayer (Kotlin) decodes straight into a SurfaceTexture the renderer shows.
// This file only tracks whether a video is on it and at what size; the renderer reads that through
// the small API in stream.h (named for the shared code it came from).
#include <jni.h>
#include <atomic>
#include "stream.h"

namespace stream {
namespace {
std::atomic<bool> gOn{false};
std::atomic<int> gW{0}, gH{0};
}  // namespace

bool active() { return gOn; }
bool external() { return gOn; }
int fps() { return 0; }
int width() { return gW; }
int height() { return gH; }
void sendGamepad(const Gamepad&) {}
void mouse(int, float, float) {}

}  // namespace stream

extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeSetExternalVideo(JNIEnv*, jclass, jboolean on,
                                                                                         jint w, jint h) {
    stream::gW = w;
    stream::gH = h;
    stream::gOn = on && w > 0 && h > 0;
}
