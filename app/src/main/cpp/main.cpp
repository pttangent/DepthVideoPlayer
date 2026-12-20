#include <android/log.h>
#include <android_native_app_glue.h>

#include "xr_app.h"

#define LOG_TAG "DepthVideoPlayer"
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {
struct AppState {
    bool resumed = false;
};

void onAppCmd(android_app* app, int32_t cmd) {
    auto* state = static_cast<AppState*>(app->userData);
    switch (cmd) {
        case APP_CMD_RESUME: state->resumed = true; break;
        case APP_CMD_PAUSE: state->resumed = false; break;
        default: break;
    }
}
}  // namespace

void android_main(android_app* app) {
    AppState state;
    app->userData = &state;
    app->onAppCmd = onAppCmd;

    XrApp xr;
    if (!xr.init(app)) {
        LOGE("XrApp init failed, exiting");
        xr.shutdown();
        ANativeActivity_finish(app->activity);
        return;
    }

    bool running = true;
    while (running && !app->destroyRequested) {
        // Block on Android events only when idle (paused and no running session).
        for (;;) {
            int events = 0;
            android_poll_source* source = nullptr;
            const int timeout = (!state.resumed && !xr.sessionRunning() && !app->destroyRequested) ? -1 : 0;
            if (ALooper_pollOnce(timeout, nullptr, &events, reinterpret_cast<void**>(&source)) < 0) break;
            if (source) source->process(app, source);
        }

        if (!xr.pollEvents()) {
            running = false;
            break;
        }
        if (xr.sessionRunning()) xr.renderFrame();
    }

    xr.shutdown();
    ANativeActivity_finish(app->activity);
}
