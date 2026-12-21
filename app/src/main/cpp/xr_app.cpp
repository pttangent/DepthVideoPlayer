#include <chrono>
#include "xr_app.h"

#include "stream.h"

#include <android/log.h>
#include <android_native_app_glue.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

#define LOG_TAG "DepthVideoPlayer"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

#define XR_CHECK(call)                                                   \
    do {                                                                 \
        XrResult _r = (call);                                            \
        if (XR_FAILED(_r)) {                                             \
            LOGE("%s failed: %d (%s:%d)", #call, _r, __FILE__, __LINE__); \
            return false;                                                \
        }                                                                \
    } while (0)

namespace {

// Window layout in window-local metres (visionOS Safari style). Glass front face at z = 0.
constexpr int kPagePxW = 2560, kPagePxH = 1536;  // must match MainActivity.PAGE_W/H (2x supersampled)
constexpr int kBarPxW = 2048, kBarPxH = 208;     // must match MainActivity.BAR_W/H (tab row + nav row)
constexpr int kKbPxW = 2048, kKbPxH = 704;       // must match MainActivity.KB_W/H
// Page glass: the web page with a thin glass margin.
constexpr float kPageW = 1.12f;
constexpr float kPageH = kPageW * kPagePxH / kPagePxW;
constexpr float kPageY = 0.0f;
constexpr float kPad = 0.014f;
constexpr float kGlassW = kPageW + 2 * kPad;
constexpr float kGlassH = kPageH + 2 * kPad;
constexpr float kGlassRadius = 0.036f, kGlassDepth = 0.012f;
constexpr float kPageRadius = 0.024f;
// Toolbar: a separate glass pill floating above the page and slightly forward (visionOS ornament).
constexpr float kBarW = 0.96f;
constexpr float kBarH = kBarW * kBarPxH / kBarPxW;
constexpr float kBarPad = 0.008f;
constexpr float kBarGlassW = kBarW + 2 * kBarPad, kBarGlassH = kBarH + 2 * kBarPad;
constexpr float kBarY = kGlassH * 0.5f + 0.03f + kBarGlassH * 0.5f;
constexpr float kBarZ = 0.025f;
// Grab handle below the window.
constexpr float kGrabW = 0.15f, kGrabH = 0.011f;
// Hit area of the grab bar, much larger than the bar itself (≈ 13° x 2.5° at 1.35 m): spatial targets must be
// forgiving (visionOS / Meta guidance: generous, invisible hit regions around small visuals).
constexpr float kGrabHitW = 0.30f, kGrabHitH = 0.06f;
constexpr float kGrabY = -kGlassH * 0.5f - 0.03f;
constexpr float kSurfZ = 0.0008f;  // textures sit just in front of their glass
// Keyboard: below the window, nearer the user and tilted up like a laptop keyboard.
constexpr float kKbW = 0.66f, kKbH = kKbW * kKbPxH / kKbPxW, kKbPad = 0.012f;
constexpr float kKbTilt = -0.6f;  // radians about X (top leans away)
constexpr float kKbZ = 0.26f;

// Live page layout. The page surface changes size in cinema mode (panel takes the video's aspect ratio).
struct Layout {
    int pxW = kPagePxW, pxH = kPagePxH;
    bool theater = false;
    int format = 0;
    float viewSize = 1.0f;
    int rotate = 0;
    int mode = 0;
    float boxW = kPageW, boxH = kPageH;  // the screen frame: in Theater always 16:9, the picture letterboxed in it
    float pageW = kPageW, pageH = kPageH;
    float glassW = kGlassW, glassH = kGlassH;
    float barY = kBarY, grabY = kGrabY;
    float barS = 1.0f;  // toolbar scale: Focus / Theater put the window farther, so its toolbar grows to match
};
Layout gL;
std::atomic<int> gReqW{kPagePxW}, gReqH{kPagePxH};
std::atomic<bool> gReqTheater{false};
std::atomic<bool> gKeyboardVisible{false};
std::atomic<int> gEnvironment{0};  // 0 passthrough, 1 black, 2 panorama photo, 3 procedural valley
std::atomic<int> gDepthMode{1};    // 1 fullscreen video only, 2 off
std::atomic<bool> gDepthForce{false};  // the 3D tuning page: stereo regardless of the mode
std::atomic<int> gFormat{0};           // VideoFormat (Panels.kt): 0 2D, 1 2D->3D, 2 SBS, 3 TB, 4.. VR180/360
std::atomic<bool> gPlayerVisible{false};
std::atomic<int> gAdjustMode{0};
std::atomic<bool> gMenuVisible{false};   // toolbar "⋯" menu
std::atomic<bool> gArrangeRequest{false};
std::atomic<bool> gMicrogestures{true};
constexpr int kKindMenu = 7;
constexpr int kMenuPxW = 800, kMenuPxH = 1300;       // 0 hidden, 1 docked, 2 in front of the hand
std::atomic<float> gMoveRequest{0.0f};
// Cinema view (adjust panel / two-hand gesture): screen scale, SBS/TB disparity shift, VR zoom/yaw/pitch, eye swap.
std::atomic<float> gViewSize{1.0f}, gViewShift{0.0f}, gViewZoom{1.0f}, gViewYaw{0.0f}, gViewPitch{0.0f};
std::atomic<bool> gViewSwap{false};
std::atomic<int> gViewRotate{0};
// Cinema style (quick menu): curved screen, passthrough dimming while watching, picture brightness.
std::atomic<bool> gCurve{false}, gCinemaMenu{false};
std::atomic<float> gPassDim{0.6f}, gBright{1.0f};
constexpr int kKindCinemaMenu = 9;
constexpr int kCinemaMenuPxW = 900, kCinemaMenuPxH = 1100;
constexpr float kCinemaDot = 0.034f;
constexpr float kCinemaDotX = 0.195f;  // just outside the grab bar's 0.30 m hit area
// Window mode (⋯ menu, as in the Quest browser): 0 window, 1 Focus (big screen in passthrough), 2 Theater (the
// screen on the wall of a lit cinema room). Lamp brightness 0..1 for the room's sconces.
std::atomic<int> gWinMode{0};
// Depth Video Player has no toolbar: the library is the home screen and its hints live there.
constexpr bool kToolbar = false;
std::atomic<float> gDebugNudge{0.0f};
constexpr float kLampTrack = 0.30f;
constexpr float kBallR = 0.035f;  // VR drag ball radius
constexpr float kAdjGrabGap = 0.026f;  // adjust panel bottom edge -> its grab bar
std::atomic<float> gLamp{0.7f};
constexpr float kModeDist[3] = {1.35f, 2.1f, 4.5f};  // window distance per mode
// Page pixels per metre in Focus / Theater (2304 px across 2.4 m / 3.2 m: ~1.4x the window's angular text size).
constexpr float kModeDensity[3] = {0.0f, 960.0f, 720.0f};
// Multi-window space: requested open state and page size of each extra window (set from the UI thread).
std::atomic<bool> gSideOpen[4] = {false, false, false, false};
std::atomic<int> gSideW[4] = {1920, 1920, 1920, 1920}, gSideH[4] = {1200, 1200, 1200, 1200};
constexpr int kKindSide = 10;
constexpr int kKindPerf = 6;
constexpr int kPerfPxW = 1024, kPerfPxH = 320;
// Performance settings from the app (settings page): refresh rate (0 = automatic), foveation 0-3, overlay.
std::atomic<int> gRefreshPref{90}, gFoveationPref{2};
std::atomic<bool> gPerfVisible{false}, gPageLayerPref{true};
constexpr GLenum kTimeElapsed = 0x88BF;  // GL_TIME_ELAPSED_EXT
constexpr GLenum kGpuDisjoint = 0x8FBB;  // GL_GPU_DISJOINT_EXT
constexpr float kSideDot = 0.028f;
constexpr int kKindPlayer = 4, kKindAdjust = 5;
constexpr int kPlayerPxW = 2048, kPlayerPxH = 300, kAdjustPxW = 2400, kAdjustPxH = 1100;
// The adjust surface holds two layouts: one column 1536 x 1100 (VR, floating) and two columns 2400 x 860 (docked under
// the player bar, the same width). Must match AdjustPanel.
constexpr int kAdjNarrowPxW = 1536, kAdjWidePxH = 860;
bool immersiveFormat(int f) { return f >= 4; }
std::mutex gPanoMutex;
std::vector<uint8_t> gPanoPixels;
int gPanoW = 0, gPanoH = 0;
bool gPanoDirty = false;

void updateLayout() {
    const bool streaming = stream::active() && stream::width() > 0;
    const int w = streaming ? stream::width() : gReqW.load(), h = streaming ? stream::height() : gReqH.load();
    const bool theater = streaming || gReqTheater;
    const int format = gFormat;
    const float viewSize = gViewSize;
    const int rotate = theater && format < 4 ? gViewRotate.load() & 3 : 0;
    const int mode = gWinMode;
    if (w == gL.pxW && h == gL.pxH && theater == gL.theater && format == gL.format && viewSize == gL.viewSize &&
        rotate == gL.rotate && mode == gL.mode) return;
    gL.mode = mode;
    gL.rotate = rotate;
    gL.viewSize = viewSize;
    float aspect = w / float(h);
    // Full-width side-by-side / full-height top-bottom frames show one eye's view: halve that axis.
    if (theater && format == 2 && aspect >= 2.5f) aspect *= 0.5f;
    if (theater && format == 3 && aspect <= 1.2f) aspect *= 2.0f;
    if (rotate & 1) aspect = 1.0f / aspect;  // turned a quarter: the screen becomes portrait (or landscape)
    gL.format = format;
    // Pages keep a constant pixel density: a resized window gets more (or fewer) CSS pixels, so it reflows.
    float pw = kPageW * w / float(kPagePxW), ph = pw / aspect;
    if (mode == 2) {
        // Theater: one 16:9 screen for web pages and videos alike (3.6 m at 4.5 m, about 44 degrees across, times
        // the screen size the user set), so switching between them changes nothing. Letterboxed inside it.
        const float bw = 3.6f * viewSize, bh = bw * 9.0f / 16.0f;
        pw = bw; ph = pw / aspect;
        if (ph > bh) { ph = bh; pw = ph * aspect; }
    } else if (mode > 0 && !theater) {
        // Focus / Theater page: its own size (the user can drag the corners), at the mode's density.
        pw = w / kModeDensity[mode];
        ph = h / kModeDensity[mode];
    } else if (theater || mode > 0) {
        // Cinema: as large as fits 1.5 m x 0.9 m (Focus 2.4 x 1.4 at 2.1 m, Theater 3.2 x 1.8 on the wall at 3 m),
        // times the user's screen size.
        static const float kMaxW[3] = {1.5f, 2.4f, 3.2f}, kMaxH[3] = {0.9f, 1.4f, 1.8f};
        pw = kMaxW[mode] * viewSize;
        ph = pw / aspect;
        if (ph > kMaxH[mode] * viewSize) { ph = kMaxH[mode] * viewSize; pw = ph * aspect; }
    }
    gL.pxW = w; gL.pxH = h; gL.theater = theater;
    gL.pageW = pw; gL.pageH = ph;
    if (mode == 2) { gL.boxW = 3.6f * viewSize; gL.boxH = gL.boxW * 9.0f / 16.0f; }
    else { gL.boxW = pw; gL.boxH = ph; }
    gL.glassW = pw + 2 * kPad;
    gL.glassH = ph + 2 * kPad;
    gL.barS = kModeDist[mode] / kModeDist[0];
    gL.barY = gL.glassH * 0.5f + 0.03f * gL.barS + kBarGlassH * gL.barS * 0.5f;
    gL.grabY = -gL.glassH * 0.5f - 0.03f;
}

// Surface kinds, must match MainActivity.
constexpr int kKindPage = 0, kKindToolbar = 1, kKindKeyboard = 2, kKindStream = 3;
const float kIdentity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
// Pointer actions, must match MainActivity / Toolbar.
constexpr int kDown = 0, kMove = 1, kUp = 2, kHover = 3, kLeave = 4;

bool inRect(float x, float y, float cx, float cy, float w, float h) {
    return std::fabs(x - cx) <= w * 0.5f && std::fabs(y - cy) <= h * 0.5f;
}

bool hasExtension(const std::vector<XrExtensionProperties>& exts, const char* name) {
    for (const auto& e : exts)
        if (std::strcmp(e.extensionName, name) == 0) return true;
    return false;
}

}  // namespace

// ---------------------------------------------------------------------------
// Init

bool XrApp::init(android_app* app) {
    if (!initInstance(app)) return false;
    if (!initEgl()) return false;
    if (!initSession()) return false;
    if (!initActions()) return false;
    if (!initJni(app)) return false;
    if (!initSwapchains()) return false;
    initPassthrough();
    if (!renderer_.init()) return false;
    {
        auto get = [&](const char* n, PFN_xrVoidFunction* f) { xrGetInstanceProcAddr(instance_, n, f); };
        if (foveationSupported_) {
            get("xrCreateFoveationProfileFB", (PFN_xrVoidFunction*)&xrCreateFoveationProfileFB_);
            get("xrDestroyFoveationProfileFB", (PFN_xrVoidFunction*)&xrDestroyFoveationProfileFB_);
            get("xrUpdateSwapchainFB", (PFN_xrVoidFunction*)&xrUpdateSwapchainFB_);
        }
        if (refreshSupported_) {
            get("xrEnumerateDisplayRefreshRatesFB", (PFN_xrVoidFunction*)&xrEnumerateDisplayRefreshRatesFB_);
            get("xrRequestDisplayRefreshRateFB", (PFN_xrVoidFunction*)&xrRequestDisplayRefreshRateFB_);
            uint32_t n = 0;
            if (xrEnumerateDisplayRefreshRatesFB_ && XR_SUCCEEDED(xrEnumerateDisplayRefreshRatesFB_(session_, 0, &n, nullptr))) {
                refreshRates_.resize(n);
                xrEnumerateDisplayRefreshRatesFB_(session_, n, &n, refreshRates_.data());
                std::string list;
                for (float r : refreshRates_) list += std::to_string((int)r) + " ";
                LOGI("Refresh rates: %s", list.c_str());
            }
        }
        if (perfSettingsSupported_)
            get("xrPerfSettingsSetPerformanceLevelEXT", (PFN_xrVoidFunction*)&xrPerfSettingsSetPerformanceLevelEXT_);
        const char* exts = (const char*)glGetString(GL_EXTENSIONS);
        gpuTimers_ = exts && std::strstr(exts, "GL_EXT_disjoint_timer_query");
        if (gpuTimers_) glGenQueries(kRing * kStages * 2, &gpuQueries_[0][0][0]);
        LOGI("GPU timers %s", gpuTimers_ ? "on" : "unavailable");
    }
    if (!createSurfaceTex(page_, kPagePxW, kPagePxH, kKindPage)) return false;
    if (!createSurfaceTex(toolbar_, kBarPxW, kBarPxH, kKindToolbar)) return false;
    if (!createSurfaceTex(keyboard_, kKbPxW, kKbPxH, kKindKeyboard)) return false;
    if (!createSurfaceTex(stream_, 1920, 1080, kKindStream)) return false;
    panels_[0].kind = kKindPlayer; panels_[0].pxW = kPlayerPxW; panels_[0].pxH = kPlayerPxH;
    panels_[0].w = 0.96f; panels_[0].h = 0.96f * kPlayerPxH / kPlayerPxW;
    panels_[1].kind = kKindAdjust; panels_[1].pxW = kAdjustPxW; panels_[1].pxH = kAdjustPxH;
    panels_[2].kind = kKindMenu; panels_[2].pxW = kMenuPxW; panels_[2].pxH = kMenuPxH;
    panels_[2].w = 0.32f; panels_[2].h = 0.32f * kMenuPxH / kMenuPxW;
    panels_[3].kind = kKindCinemaMenu; panels_[3].pxW = kCinemaMenuPxW; panels_[3].pxH = kCinemaMenuPxH;
    panels_[3].w = 0.34f; panels_[3].h = 0.34f * kCinemaMenuPxH / kCinemaMenuPxW;
    for (auto& p : panels_)
        if (!createSurfaceTex(p.tex, p.pxW, p.pxH, p.kind)) return false;
    perfPanel_.kind = kKindPerf; perfPanel_.pxW = kPerfPxW; perfPanel_.pxH = kPerfPxH;
    perfPanel_.w = 0.34f; perfPanel_.h = 0.34f * kPerfPxH / kPerfPxW;
    if (!createSurfaceTex(perfPanel_.tex, kPerfPxW, kPerfPxH, kKindPerf)) return false;
    if (handTrackingSupported_) {
        for (int i = 0; i < 2; ++i) {
            XrHandTrackerCreateInfoEXT ci{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT};
            ci.hand = i == 0 ? XR_HAND_LEFT_EXT : XR_HAND_RIGHT_EXT;
            ci.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
            if (XR_FAILED(xrCreateHandTrackerEXT_(session_, &ci, &handTrackers_[i]))) handTrackers_[i] = XR_NULL_HANDLE;
            else loadHandMesh(i);
        }
    }
    renderer_.buildTerrain(-1.45f);
    if (!depth_.init(env_)) return false;
    LOGI("Init complete (passthrough %s)", passthrough_ ? "on" : "off");
    return true;
}

Mat4 XrApp::Window::model() const {
    return Mat4::translation(pos[0], pos[1], pos[2]) * Mat4::rotationY(yaw);
}

bool XrApp::initJni(android_app* app) {
    vm_ = app->activity->vm;
    if (vm_->AttachCurrentThread(&env_, nullptr) != JNI_OK) {
        LOGE("AttachCurrentThread failed");
        return false;
    }
    jclass cls = env_->GetObjectClass(app->activity->clazz);
    activityClass_ = static_cast<jclass>(env_->NewGlobalRef(cls));
    env_->DeleteLocalRef(cls);
    createSurfaceTexture_ = env_->GetStaticMethodID(activityClass_, "createSurfaceTexture",
                                                    "(IIII)Landroid/graphics/SurfaceTexture;");
    onPagePointer_ = env_->GetStaticMethodID(activityClass_, "onPagePointer", "(IFF)V");
    onToolbarPointer_ = env_->GetStaticMethodID(activityClass_, "onToolbarPointer", "(IFF)V");
    submitDepth_ = env_->GetStaticMethodID(activityClass_, "submitDepth", "(ILjava/nio/ByteBuffer;IIZ)Z");
    onKeyboardPointer_ = env_->GetStaticMethodID(activityClass_, "onKeyboardPointer", "(IFF)V");
    onPanelPointer_ = env_->GetStaticMethodID(activityClass_, "onPanelPointer", "(IIFF)V");
    onMicrogesture_ = env_->GetStaticMethodID(activityClass_, "onMicrogesture", "(I)V");
    jclass st = env_->FindClass("android/graphics/SurfaceTexture");
    updateTexImage_ = env_->GetMethodID(st, "updateTexImage", "()V");
    getTransformMatrix_ = env_->GetMethodID(st, "getTransformMatrix", "([F)V");
    getTimestamp_ = env_->GetMethodID(st, "getTimestamp", "()J");
    jmethodID scaleM = env_->GetStaticMethodID(activityClass_, "renderScale", "()F");
    if (scaleM) renderScale_ = std::min(std::max(env_->CallStaticFloatMethod(activityClass_, scaleM), 1.0f), 1.5f);
    if (env_->ExceptionCheck()) env_->ExceptionClear();
    LOGI("Render scale %.2f", renderScale_);
    env_->DeleteLocalRef(st);
    if (env_->ExceptionCheck() || !createSurfaceTexture_ || !onPagePointer_ || !onToolbarPointer_ || !submitDepth_ ||
        !onKeyboardPointer_ || !onPanelPointer_ || !onMicrogesture_ || !getTimestamp_ || !updateTexImage_ || !getTransformMatrix_) {
        env_->ExceptionDescribe();
        env_->ExceptionClear();
        LOGE("JNI method lookup failed");
        return false;
    }
    return true;
}

bool XrApp::createSurfaceTex(SurfaceTex& st, int width, int height, int kind) {
    glGenTextures(1, &st.texture);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, st.texture);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, 0);

    jobject obj = env_->CallStaticObjectMethod(activityClass_, createSurfaceTexture_, (jint)st.texture,
                                               (jint)width, (jint)height, (jint)kind);
    if (env_->ExceptionCheck() || !obj) {
        env_->ExceptionDescribe();
        env_->ExceptionClear();
        LOGE("createSurfaceTexture(kind=%d) failed", kind);
        return false;
    }
    st.surfaceTexture = env_->NewGlobalRef(obj);
    env_->DeleteLocalRef(obj);
    jfloatArray arr = env_->NewFloatArray(16);
    st.matrixArray = static_cast<jfloatArray>(env_->NewGlobalRef(arr));
    env_->DeleteLocalRef(arr);
    return true;
}

void XrApp::updateSurfaceTex(SurfaceTex& st, int width, int height) {
    if (!st.surfaceTexture) return;
    env_->CallVoidMethod(st.surfaceTexture, updateTexImage_);
    if (env_->ExceptionCheck()) {
        env_->ExceptionClear();
        return;
    }
    env_->CallVoidMethod(st.surfaceTexture, getTransformMatrix_, st.matrixArray);
    if (env_->ExceptionCheck()) {
        env_->ExceptionClear();
        return;
    }
    env_->GetFloatArrayRegion(st.matrixArray, 0, 16, st.matrix);
    const jlong ts = env_->CallLongMethod(st.surfaceTexture, getTimestamp_);
    if (env_->ExceptionCheck()) env_->ExceptionClear();

    // (Re)allocate the mipmapped copy when the surface size changes.
    if (!st.tex2d || st.width != width || st.height != height) {
        if (st.tex2d) glDeleteTextures(1, &st.tex2d);
        if (!st.fbo) glGenFramebuffers(1, &st.fbo);
        glGenTextures(1, &st.tex2d);
        glBindTexture(GL_TEXTURE_2D, st.tex2d);
        int levels = 1;
        while ((std::max(width, height) >> levels) > 0) ++levels;
        glTexStorage2D(GL_TEXTURE_2D, levels, GL_RGBA8, width, height);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 8.0f);
        glBindFramebuffer(GL_FRAMEBUFFER, st.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, st.tex2d, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        st.width = width;
        st.height = height;
        st.lastTimestamp = -1;
    }
    if (ts == st.lastTimestamp) return;  // no new frame
    st.lastTimestamp = ts;
    glBindFramebuffer(GL_FRAMEBUFFER, st.fbo);
    glViewport(0, 0, width, height);
    renderer_.blitExternal(st.texture, st.matrix);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, st.tex2d);
    glGenerateMipmap(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, 0);
}

bool XrApp::initInstance(android_app* app) {
    PFN_xrInitializeLoaderKHR initLoader = nullptr;
    XR_CHECK(xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR",
                                   reinterpret_cast<PFN_xrVoidFunction*>(&initLoader)));
    XrLoaderInitInfoAndroidKHR loaderInfo{XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR};
    loaderInfo.applicationVM = app->activity->vm;
    loaderInfo.applicationContext = app->activity->clazz;
    XR_CHECK(initLoader(reinterpret_cast<XrLoaderInitInfoBaseHeaderKHR*>(&loaderInfo)));

    uint32_t extCount = 0;
    XR_CHECK(xrEnumerateInstanceExtensionProperties(nullptr, 0, &extCount, nullptr));
    std::vector<XrExtensionProperties> exts(extCount, {XR_TYPE_EXTENSION_PROPERTIES});
    XR_CHECK(xrEnumerateInstanceExtensionProperties(nullptr, extCount, &extCount, exts.data()));

    std::vector<const char*> enabled = {
        XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME,
        XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME,
    };
    passthroughSupported_ = hasExtension(exts, XR_FB_PASSTHROUGH_EXTENSION_NAME);
    if (passthroughSupported_) enabled.push_back(XR_FB_PASSTHROUGH_EXTENSION_NAME);
    handInteractionSupported_ = hasExtension(exts, "XR_EXT_hand_interaction");
    if (handInteractionSupported_) enabled.push_back("XR_EXT_hand_interaction");
    handTrackingSupported_ = hasExtension(exts, XR_EXT_HAND_TRACKING_EXTENSION_NAME);
    if (handTrackingSupported_) enabled.push_back(XR_EXT_HAND_TRACKING_EXTENSION_NAME);
    handMeshSupported_ = handTrackingSupported_ && hasExtension(exts, XR_FB_HAND_TRACKING_MESH_EXTENSION_NAME);
    if (handMeshSupported_) enabled.push_back(XR_FB_HAND_TRACKING_MESH_EXTENSION_NAME);
    foveationSupported_ = hasExtension(exts, XR_FB_FOVEATION_EXTENSION_NAME) &&
                          hasExtension(exts, XR_FB_FOVEATION_CONFIGURATION_EXTENSION_NAME) &&
                          hasExtension(exts, XR_FB_SWAPCHAIN_UPDATE_STATE_EXTENSION_NAME);
    if (foveationSupported_) {
        enabled.push_back(XR_FB_FOVEATION_EXTENSION_NAME);
        enabled.push_back(XR_FB_FOVEATION_CONFIGURATION_EXTENSION_NAME);
        enabled.push_back(XR_FB_SWAPCHAIN_UPDATE_STATE_EXTENSION_NAME);
    }
    refreshSupported_ = hasExtension(exts, XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
    if (refreshSupported_) enabled.push_back(XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
    perfSettingsSupported_ = hasExtension(exts, XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME);
    if (perfSettingsSupported_) enabled.push_back(XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME);
    layerSettingsSupported_ = hasExtension(exts, XR_FB_COMPOSITION_LAYER_SETTINGS_EXTENSION_NAME);
    if (layerSettingsSupported_) enabled.push_back(XR_FB_COMPOSITION_LAYER_SETTINGS_EXTENSION_NAME);
    LOGI("perf extensions: foveation %d, refresh %d, perf settings %d, layer settings %d", foveationSupported_,
         refreshSupported_, perfSettingsSupported_, layerSettingsSupported_);
    microgesturesSupported_ = handInteractionSupported_ && hasExtension(exts, "XR_META_hand_tracking_microgestures");
    if (microgesturesSupported_) enabled.push_back("XR_META_hand_tracking_microgestures");
    LOGI("XR_FB_passthrough %s", passthroughSupported_ ? "available" : "NOT available");
    LOGI("XR_EXT_hand_interaction %s", handInteractionSupported_ ? "available" : "NOT available");
    for (const auto& e : exts)
        if (std::strstr(e.extensionName, "hand") || std::strstr(e.extensionName, "gesture"))
            LOGI("ext: %s v%u", e.extensionName, e.extensionVersion);
    LOGI("XR_META_virtual_keyboard %s",
         hasExtension(exts, "XR_META_virtual_keyboard") ? "available" : "NOT available");

    XrInstanceCreateInfoAndroidKHR androidInfo{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
    androidInfo.applicationVM = app->activity->vm;
    androidInfo.applicationActivity = app->activity->clazz;

    XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
    ci.next = &androidInfo;
    std::strncpy(ci.applicationInfo.applicationName, "DepthVideoPlayer", XR_MAX_APPLICATION_NAME_SIZE - 1);
    ci.applicationInfo.applicationVersion = 1;
    std::strncpy(ci.applicationInfo.engineName, "DepthVideoPlayer", XR_MAX_ENGINE_NAME_SIZE - 1);
    ci.applicationInfo.engineVersion = 1;
    ci.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    ci.enabledExtensionCount = static_cast<uint32_t>(enabled.size());
    ci.enabledExtensionNames = enabled.data();
    XR_CHECK(xrCreateInstance(&ci, &instance_));

    XrSystemGetInfo sysInfo{XR_TYPE_SYSTEM_GET_INFO};
    sysInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    XR_CHECK(xrGetSystem(instance_, &sysInfo, &systemId_));
    if (handTrackingSupported_) {
        xrGetInstanceProcAddr(instance_, "xrCreateHandTrackerEXT", (PFN_xrVoidFunction*)&xrCreateHandTrackerEXT_);
        xrGetInstanceProcAddr(instance_, "xrDestroyHandTrackerEXT", (PFN_xrVoidFunction*)&xrDestroyHandTrackerEXT_);
        xrGetInstanceProcAddr(instance_, "xrLocateHandJointsEXT", (PFN_xrVoidFunction*)&xrLocateHandJointsEXT_);
        handTrackingSupported_ = xrCreateHandTrackerEXT_ && xrLocateHandJointsEXT_;
        if (handMeshSupported_)
            xrGetInstanceProcAddr(instance_, "xrGetHandMeshFB", (PFN_xrVoidFunction*)&xrGetHandMeshFB_);
    }
    return true;
}

bool XrApp::initEgl() {
    eglDisplay_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(eglDisplay_, nullptr, nullptr)) {
        LOGE("eglInitialize failed");
        return false;
    }
    const EGLint configAttribs[] = {
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_DEPTH_SIZE, 0, EGL_STENCIL_SIZE, 0, EGL_SAMPLES, 0,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_NONE};
    EGLint numConfigs = 0;
    if (!eglChooseConfig(eglDisplay_, configAttribs, &eglConfig_, 1, &numConfigs) || numConfigs == 0) {
        LOGE("eglChooseConfig failed");
        return false;
    }
    const EGLint ctxAttribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    eglContext_ = eglCreateContext(eglDisplay_, eglConfig_, EGL_NO_CONTEXT, ctxAttribs);
    if (eglContext_ == EGL_NO_CONTEXT) {
        LOGE("eglCreateContext failed");
        return false;
    }
    const EGLint pbAttribs[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
    eglSurface_ = eglCreatePbufferSurface(eglDisplay_, eglConfig_, pbAttribs);
    if (!eglMakeCurrent(eglDisplay_, eglSurface_, eglSurface_, eglContext_)) {
        LOGE("eglMakeCurrent failed");
        return false;
    }
    return true;
}

bool XrApp::initSession() {
    PFN_xrGetOpenGLESGraphicsRequirementsKHR getReqs = nullptr;
    XR_CHECK(xrGetInstanceProcAddr(instance_, "xrGetOpenGLESGraphicsRequirementsKHR",
                                   reinterpret_cast<PFN_xrVoidFunction*>(&getReqs)));
    XrGraphicsRequirementsOpenGLESKHR reqs{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR};
    XR_CHECK(getReqs(instance_, systemId_, &reqs));

    XrGraphicsBindingOpenGLESAndroidKHR binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR};
    binding.display = eglDisplay_;
    binding.config = eglConfig_;
    binding.context = eglContext_;

    XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
    sci.next = &binding;
    sci.systemId = systemId_;
    XR_CHECK(xrCreateSession(instance_, &sci, &session_));

    XrReferenceSpaceCreateInfo rsci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    rsci.poseInReferenceSpace.orientation.w = 1.0f;
    XR_CHECK(xrCreateReferenceSpace(session_, &rsci, &appSpace_));
    return true;
}

bool XrApp::initActions() {
    XrActionSetCreateInfo asci{XR_TYPE_ACTION_SET_CREATE_INFO};
    std::strcpy(asci.actionSetName, "main");
    std::strcpy(asci.localizedActionSetName, "Main");
    XR_CHECK(xrCreateActionSet(instance_, &asci, &actionSet_));

    XR_CHECK(xrStringToPath(instance_, "/user/hand/left", &hands_[0].path));
    XR_CHECK(xrStringToPath(instance_, "/user/hand/right", &hands_[1].path));
    XrPath handPaths[2] = {hands_[0].path, hands_[1].path};

    XrActionCreateInfo aci{XR_TYPE_ACTION_CREATE_INFO};
    aci.countSubactionPaths = 2;
    aci.subactionPaths = handPaths;

    aci.actionType = XR_ACTION_TYPE_POSE_INPUT;
    std::strcpy(aci.actionName, "aim");
    std::strcpy(aci.localizedActionName, "Aim");
    XR_CHECK(xrCreateAction(actionSet_, &aci, &aimAction_));

    aci.actionType = XR_ACTION_TYPE_FLOAT_INPUT;
    std::strcpy(aci.actionName, "trigger");
    std::strcpy(aci.localizedActionName, "Trigger");
    XR_CHECK(xrCreateAction(actionSet_, &aci, &triggerAction_));

    auto mk = [&](XrAction& out, XrActionType type, const char* name) {
        aci.actionType = type;
        std::strcpy(aci.actionName, name);
        std::strcpy(aci.localizedActionName, name);
        return XR_SUCCEEDED(xrCreateAction(actionSet_, &aci, &out));
    };
    mk(stickAction_, XR_ACTION_TYPE_VECTOR2F_INPUT, "stick");
    mk(squeezeAction_, XR_ACTION_TYPE_FLOAT_INPUT, "squeeze");
    mk(stickClickAction_, XR_ACTION_TYPE_BOOLEAN_INPUT, "stick_click");
    aci.countSubactionPaths = 0;
    aci.subactionPaths = nullptr;
    mk(aAction_, XR_ACTION_TYPE_BOOLEAN_INPUT, "button_a");
    mk(bAction_, XR_ACTION_TYPE_BOOLEAN_INPUT, "button_b");
    mk(xAction_, XR_ACTION_TYPE_BOOLEAN_INPUT, "button_x");
    mk(yAction_, XR_ACTION_TYPE_BOOLEAN_INPUT, "button_y");
    mk(menuAction_, XR_ACTION_TYPE_BOOLEAN_INPUT, "menu");
    if (microgesturesSupported_) {
        aci.countSubactionPaths = 2;
        aci.subactionPaths = handPaths;
        const char* names[5] = {"swipe_left", "swipe_right", "swipe_forward", "swipe_backward", "tap_thumb"};
        for (int g = 0; g < 5; ++g) mk(gestureActions_[g], XR_ACTION_TYPE_BOOLEAN_INPUT, names[g]);
    }

    auto path = [&](const char* s) {
        XrPath p = XR_NULL_PATH;
        xrStringToPath(instance_, s, &p);
        return p;
    };
    std::vector<XrActionSuggestedBinding> bindings = {
        {aimAction_, path("/user/hand/left/input/aim/pose")},
        {aimAction_, path("/user/hand/right/input/aim/pose")},
        {triggerAction_, path("/user/hand/left/input/trigger/value")},
        {triggerAction_, path("/user/hand/right/input/trigger/value")},
        {stickAction_, path("/user/hand/left/input/thumbstick")},
        {stickAction_, path("/user/hand/right/input/thumbstick")},
        {squeezeAction_, path("/user/hand/left/input/squeeze/value")},
        {squeezeAction_, path("/user/hand/right/input/squeeze/value")},
        {stickClickAction_, path("/user/hand/left/input/thumbstick/click")},
        {stickClickAction_, path("/user/hand/right/input/thumbstick/click")},
        {aAction_, path("/user/hand/right/input/a/click")},
        {bAction_, path("/user/hand/right/input/b/click")},
        {xAction_, path("/user/hand/left/input/x/click")},
        {yAction_, path("/user/hand/left/input/y/click")},
        {menuAction_, path("/user/hand/left/input/menu/click")},
    };
    XrInteractionProfileSuggestedBinding suggested{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    suggested.interactionProfile = path("/interaction_profiles/oculus/touch_controller");
    suggested.countSuggestedBindings = static_cast<uint32_t>(bindings.size());
    suggested.suggestedBindings = bindings.data();
    XR_CHECK(xrSuggestInteractionProfileBindings(instance_, &suggested));

    // Hand tracking: aim ray from the hand, pinch acts as the trigger.
    if (handInteractionSupported_) {
        std::vector<XrActionSuggestedBinding> handBindings = {
            {aimAction_, path("/user/hand/left/input/aim/pose")},
            {aimAction_, path("/user/hand/right/input/aim/pose")},
            {triggerAction_, path("/user/hand/left/input/pinch_ext/value")},
            {triggerAction_, path("/user/hand/right/input/pinch_ext/value")},
        };
        if (microgesturesSupported_) {
            const char* comp[5] = {"swipe_left_meta", "swipe_right_meta", "swipe_forward_meta", "swipe_backward_meta",
                                   "tap_thumb_meta"};
            for (int g = 0; g < 5; ++g)
                for (const char* hand : {"left", "right"}) {
                    char p[128];
                    snprintf(p, sizeof(p), "/user/hand/%s/input/%s/click", hand, comp[g]);
                    handBindings.push_back({gestureActions_[g], path(p)});
                }
        }
        XrInteractionProfileSuggestedBinding handSuggested{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
        handProfile_ = path("/interaction_profiles/ext/hand_interaction_ext");
        handSuggested.interactionProfile = handProfile_;
        handSuggested.countSuggestedBindings = static_cast<uint32_t>(handBindings.size());
        handSuggested.suggestedBindings = handBindings.data();
        XrResult r = xrSuggestInteractionProfileBindings(instance_, &handSuggested);
        if (XR_FAILED(r)) LOGE("Hand interaction bindings rejected: %d", r);
    }

    for (auto& hand : hands_) {
        XrActionSpaceCreateInfo sci{XR_TYPE_ACTION_SPACE_CREATE_INFO};
        sci.action = aimAction_;
        sci.subactionPath = hand.path;
        sci.poseInActionSpace.orientation.w = 1.0f;
        XR_CHECK(xrCreateActionSpace(session_, &sci, &hand.aimSpace));
    }

    XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    attach.countActionSets = 1;
    attach.actionSets = &actionSet_;
    XR_CHECK(xrAttachSessionActionSets(session_, &attach));
    return true;
}

bool XrApp::initSwapchains() {
    uint32_t viewCount = 0;
    XR_CHECK(xrEnumerateViewConfigurationViews(instance_, systemId_, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                               0, &viewCount, nullptr));
    viewConfigs_.assign(viewCount, {XR_TYPE_VIEW_CONFIGURATION_VIEW});
    XR_CHECK(xrEnumerateViewConfigurationViews(instance_, systemId_, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                               viewCount, &viewCount, viewConfigs_.data()));
    views_.assign(viewCount, {XR_TYPE_VIEW});

    uint32_t formatCount = 0;
    XR_CHECK(xrEnumerateSwapchainFormats(session_, 0, &formatCount, nullptr));
    std::vector<int64_t> formats(formatCount);
    XR_CHECK(xrEnumerateSwapchainFormats(session_, formatCount, &formatCount, formats.data()));
    int64_t format = formats[0];
    for (int64_t preferred : {(int64_t)GL_SRGB8_ALPHA8, (int64_t)GL_RGBA8}) {
        if (std::find(formats.begin(), formats.end(), preferred) != formats.end()) {
            format = preferred;
            break;
        }
    }

    swapchains_.resize(viewCount);
    for (uint32_t i = 0; i < viewCount; ++i) {
        EyeSwapchain& sc = swapchains_[i];
        // Supersampled eye buffers (render scale from settings, default 1.2) for sharper text.
        sc.width = std::min((int32_t)(viewConfigs_[i].recommendedImageRectWidth * renderScale_),
                            (int32_t)viewConfigs_[i].maxImageRectWidth);
        sc.height = std::min((int32_t)(viewConfigs_[i].recommendedImageRectHeight * renderScale_),
                             (int32_t)viewConfigs_[i].maxImageRectHeight);

        XrSwapchainCreateInfo sci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        sci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        sci.format = format;
        sci.sampleCount = 1;
        sci.width = sc.width;
        sci.height = sc.height;
        sci.faceCount = 1;
        sci.arraySize = 1;
        sci.mipCount = 1;
        XR_CHECK(xrCreateSwapchain(session_, &sci, &sc.handle));

        uint32_t imageCount = 0;
        XR_CHECK(xrEnumerateSwapchainImages(sc.handle, 0, &imageCount, nullptr));
        sc.images.assign(imageCount, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR});
        XR_CHECK(xrEnumerateSwapchainImages(sc.handle, imageCount, &imageCount,
                                            reinterpret_cast<XrSwapchainImageBaseHeader*>(sc.images.data())));

        sc.framebuffers.resize(imageCount);
        sc.depthBuffers.resize(imageCount);
        glGenFramebuffers(imageCount, sc.framebuffers.data());
        glGenRenderbuffers(imageCount, sc.depthBuffers.data());
        // 4x MSAA resolved on tile (GL_EXT_multisampled_render_to_texture): smooth glass and window edges.
        static auto fbMs = reinterpret_cast<PFNGLFRAMEBUFFERTEXTURE2DMULTISAMPLEEXTPROC>(
            eglGetProcAddress("glFramebufferTexture2DMultisampleEXT"));
        static auto rbMs = reinterpret_cast<PFNGLRENDERBUFFERSTORAGEMULTISAMPLEEXTPROC>(
            eglGetProcAddress("glRenderbufferStorageMultisampleEXT"));
        const bool msaa = fbMs && rbMs;
        if (i == 0) LOGI("MSAA 4x %s", msaa ? "on" : "unavailable");
        for (uint32_t j = 0; j < imageCount; ++j) {
            glBindRenderbuffer(GL_RENDERBUFFER, sc.depthBuffers[j]);
            if (msaa)
                rbMs(GL_RENDERBUFFER, 4, GL_DEPTH_COMPONENT24, sc.width, sc.height);
            else
                glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, sc.width, sc.height);
            glBindFramebuffer(GL_FRAMEBUFFER, sc.framebuffers[j]);
            if (msaa)
                fbMs(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sc.images[j].image, 0, 4);
            else
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sc.images[j].image, 0);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, sc.depthBuffers[j]);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                LOGE("Framebuffer incomplete for eye %u image %u", i, j);
                return false;
            }
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    LOGI("Swapchains: %u views, %dx%d, format 0x%llx", viewCount, swapchains_[0].width, swapchains_[0].height,
         (long long)format);
    return true;
}

void XrApp::initPassthrough() {
    if (!passthroughSupported_) return;
    auto load = [&](const char* name, PFN_xrVoidFunction* fn) {
        return XR_SUCCEEDED(xrGetInstanceProcAddr(instance_, name, fn));
    };
    if (!load("xrCreatePassthroughFB", reinterpret_cast<PFN_xrVoidFunction*>(&xrCreatePassthroughFB_)) ||
        !load("xrDestroyPassthroughFB", reinterpret_cast<PFN_xrVoidFunction*>(&xrDestroyPassthroughFB_)) ||
        !load("xrCreatePassthroughLayerFB", reinterpret_cast<PFN_xrVoidFunction*>(&xrCreatePassthroughLayerFB_)) ||
        !load("xrDestroyPassthroughLayerFB", reinterpret_cast<PFN_xrVoidFunction*>(&xrDestroyPassthroughLayerFB_)) ||
        !load("xrPassthroughStartFB", reinterpret_cast<PFN_xrVoidFunction*>(&xrPassthroughStartFB_)) ||
        !load("xrPassthroughPauseFB", reinterpret_cast<PFN_xrVoidFunction*>(&xrPassthroughPauseFB_))) {
        LOGE("Failed to load passthrough functions");
        return;
    }

    XrPassthroughCreateInfoFB pci{XR_TYPE_PASSTHROUGH_CREATE_INFO_FB};
    pci.flags = XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB;
    XrResult r = xrCreatePassthroughFB_(session_, &pci, &passthrough_);
    if (XR_FAILED(r)) {
        LOGE("xrCreatePassthroughFB failed: %d", r);
        passthrough_ = XR_NULL_HANDLE;
        return;
    }

    XrPassthroughLayerCreateInfoFB lci{XR_TYPE_PASSTHROUGH_LAYER_CREATE_INFO_FB};
    lci.passthrough = passthrough_;
    lci.flags = XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB;
    lci.purpose = XR_PASSTHROUGH_LAYER_PURPOSE_RECONSTRUCTION_FB;
    r = xrCreatePassthroughLayerFB_(session_, &lci, &passthroughLayer_);
    if (XR_FAILED(r)) {
        LOGE("xrCreatePassthroughLayerFB failed: %d", r);
        xrDestroyPassthroughFB_(passthrough_);
        passthrough_ = XR_NULL_HANDLE;
        passthroughLayer_ = XR_NULL_HANDLE;
    }
}

void XrApp::shutdown() {
    if (env_) {
        depth_.destroy(env_);
        for (auto& h : handTrackers_)
            if (h && xrDestroyHandTrackerEXT_) xrDestroyHandTrackerEXT_(h);
        for (SurfaceTex* st : {&page_, &toolbar_, &keyboard_, &stream_, &panels_[0].tex, &panels_[1].tex, &panels_[2].tex, &panels_[3].tex}) {
            if (st->tex2d) glDeleteTextures(1, &st->tex2d);
            if (st->fbo) glDeleteFramebuffers(1, &st->fbo);
            if (st->surfaceTexture) env_->DeleteGlobalRef(st->surfaceTexture);
            if (st->matrixArray) env_->DeleteGlobalRef(st->matrixArray);
            if (st->texture) glDeleteTextures(1, &st->texture);
            *st = {};
        }
        if (activityClass_) env_->DeleteGlobalRef(activityClass_);
        activityClass_ = nullptr;
    }
    renderer_.destroy();
    for (auto& sc : swapchains_) {
        if (!sc.framebuffers.empty()) glDeleteFramebuffers((GLsizei)sc.framebuffers.size(), sc.framebuffers.data());
        if (!sc.depthBuffers.empty()) glDeleteRenderbuffers((GLsizei)sc.depthBuffers.size(), sc.depthBuffers.data());
        if (sc.handle) xrDestroySwapchain(sc.handle);
    }
    swapchains_.clear();
    if (passthroughLayer_) xrDestroyPassthroughLayerFB_(passthroughLayer_);
    if (passthrough_) xrDestroyPassthroughFB_(passthrough_);
    for (auto& hand : hands_)
        if (hand.aimSpace) xrDestroySpace(hand.aimSpace);
    if (actionSet_) xrDestroyActionSet(actionSet_);
    if (appSpace_) xrDestroySpace(appSpace_);
    if (session_) xrDestroySession(session_);
    if (instance_) xrDestroyInstance(instance_);
    if (eglDisplay_ != EGL_NO_DISPLAY) {
        eglMakeCurrent(eglDisplay_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (eglSurface_ != EGL_NO_SURFACE) eglDestroySurface(eglDisplay_, eglSurface_);
        if (eglContext_ != EGL_NO_CONTEXT) eglDestroyContext(eglDisplay_, eglContext_);
        eglTerminate(eglDisplay_);
    }
    if (vm_ && env_) vm_->DetachCurrentThread();
    env_ = nullptr;
}

// ---------------------------------------------------------------------------
// Events

bool XrApp::pollEvents() {
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(instance_, &event) == XR_SUCCESS) {
        switch (event.type) {
            case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED: {
                auto* e = reinterpret_cast<XrEventDataSessionStateChanged*>(&event);
                handleSessionState(e->state);
                break;
            }
            case XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED:
                for (auto& hand : hands_) {
                    XrInteractionProfileState ps{XR_TYPE_INTERACTION_PROFILE_STATE};
                    if (XR_SUCCEEDED(xrGetCurrentInteractionProfile(session_, hand.path, &ps)))
                        hand.isHand = handProfile_ != XR_NULL_PATH && ps.interactionProfile == handProfile_;
                }
                break;
            case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING:
                exitRequested_ = true;
                break;
            default:
                break;
        }
        event = {XR_TYPE_EVENT_DATA_BUFFER};
    }
    return !exitRequested_;
}

void XrApp::handleSessionState(XrSessionState state) {
    sessionState_ = state;
    LOGI("Session state -> %d", state);
    switch (state) {
        case XR_SESSION_STATE_READY: {
            XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};
            bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
            if (XR_SUCCEEDED(xrBeginSession(session_, &bi))) sessionRunning_ = true;
            break;
        }
        case XR_SESSION_STATE_STOPPING:
            xrEndSession(session_);
            sessionRunning_ = false;
            break;
        case XR_SESSION_STATE_EXITING:
        case XR_SESSION_STATE_LOSS_PENDING:
            sessionRunning_ = false;
            exitRequested_ = true;
            break;
        default:
            break;
    }
}

// ---------------------------------------------------------------------------
// Frame

void XrApp::updateInput(XrTime time) {
    XrActiveActionSet active{actionSet_, XR_NULL_PATH};
    XrActionsSyncInfo sync{XR_TYPE_ACTIONS_SYNC_INFO};
    sync.countActiveActionSets = 1;
    sync.activeActionSets = &active;
    if (XR_FAILED(xrSyncActions(session_, &sync))) return;

    for (auto& hand : hands_) {
        XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
        gi.action = triggerAction_;
        gi.subactionPath = hand.path;
        XrActionStateFloat trig{XR_TYPE_ACTION_STATE_FLOAT};
        hand.prevTrigger = hand.trigger;
        hand.trigger = XR_SUCCEEDED(xrGetActionStateFloat(session_, &gi, &trig)) && trig.isActive
                           ? trig.currentState
                           : 0.0f;

        if (microgesturesSupported_) {
            // Dwell: how long this hand has been raised and nearly still (palm under 0.25 m/s).
            const int hi = (int)(&hand - hands_);
            const double nowD = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
            bool steady = false;
            if (hand.jointsValid && handRaised(hand)) {
                const XrVector3f& palm = hand.joints[XR_HAND_JOINT_PALM_EXT].position;
                const float dt = (float)(nowD - lastPalmAt_[hi]);
                const float dx = palm.x - lastPalm_[hi][0], dy = palm.y - lastPalm_[hi][1], dz = palm.z - lastPalm_[hi][2];
                steady = dt > 0 && dt < 0.2f && std::sqrt(dx * dx + dy * dy + dz * dz) / dt < 0.25f;
                lastPalm_[hi][0] = palm.x; lastPalm_[hi][1] = palm.y; lastPalm_[hi][2] = palm.z;
                lastPalmAt_[hi] = nowD;
            }
            if (!steady) steadySince_[hi] = -1;
            else if (steadySince_[hi] < 0) steadySince_[hi] = nowD;
            const bool dwelled = steadySince_[hi] >= 0 && nowD - steadySince_[hi] >= 0.35;
            for (int g = 0; g < 5; ++g) {
                XrActionStateGetInfo mg{XR_TYPE_ACTION_STATE_GET_INFO};
                mg.action = gestureActions_[g];
                mg.subactionPath = hand.path;
                XrActionStateBoolean st{XR_TYPE_ACTION_STATE_BOOLEAN};
                // While the thumb is held (and just after), the system may also report a tap or swipe: ignore it.
                const double nowS = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
                const bool holdBusy = holdHand_ >= 0 || nowS - holdEndedAt_ < 0.4;
                if (XR_SUCCEEDED(xrGetActionStateBoolean(session_, &mg, &st)) && st.isActive && st.changedSinceLastSync &&
                    st.currentState && !holdBusy && handRaised(hand) && (g != 4 || dwelled)) {
                    lastGestureHand_ = (int)(&hand - hands_);
                    LOGI("Microgesture %d (hand %d)", g, lastGestureHand_);
                    env_->CallStaticVoidMethod(activityClass_, onMicrogesture_, (jint)g);
                    if (env_->ExceptionCheck()) env_->ExceptionClear();
                }
            }
        }
        XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
        hand.poseValid = false;
        if (XR_SUCCEEDED(xrLocateSpace(hand.aimSpace, appSpace_, time, &loc))) {
            const XrSpaceLocationFlags need =
                XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
            if ((loc.locationFlags & need) == need) {
                hand.poseValid = true;
                hand.aimPose = loc.pose;
            }
        }
    }
}

void XrApp::renderFrame() {
    XrFrameWaitInfo wi{XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState fs{XR_TYPE_FRAME_STATE};
    if (XR_FAILED(xrWaitFrame(session_, &wi, &fs))) return;
    XrFrameBeginInfo bi{XR_TYPE_FRAME_BEGIN_INFO};
    if (XR_FAILED(xrBeginFrame(session_, &bi))) return;

    std::vector<XrCompositionLayerBaseHeader*> layers;
    XrCompositionLayerPassthroughFB ptLayer{XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB};
    XrCompositionLayerProjection projLayer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    XrCompositionLayerQuad pageQuad{XR_TYPE_COMPOSITION_LAYER_QUAD};
    XrCompositionLayerSettingsFB pageQuadSettings{XR_TYPE_COMPOSITION_LAYER_SETTINGS_FB};
    std::vector<XrCompositionLayerProjectionView> projViews(views_.size(),
                                                            {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW});

    const auto cpuStart = std::chrono::steady_clock::now();
    if (lastDisplayTime_ && fs.predictedDisplayPeriod > 0) {
        const double gap = double(fs.predictedDisplayTime - lastDisplayTime_) / fs.predictedDisplayPeriod;
        if (gap > 1.5) perfDrops_ += (int)(gap - 0.5);
    }
    lastDisplayTime_ = fs.predictedDisplayTime;
    ++perfFrames_;
    ++frameNo_;
    if (fs.shouldRender) {
        collectGpu();
        applyPerformance();
        gpuMark(0, 0);
        // Focus-aware (VRC.Quest.Input.4): while the system menu is over the app (session
        // VISIBLE, not FOCUSED) keep rendering, but drop hand/controller input and hide them.
        const bool focused = sessionState_ == XR_SESSION_STATE_FOCUSED;
        if (focused) {
            updateInput(fs.predictedDisplayTime);
        } else {
            for (auto& h : hands_) {
                h.poseValid = false;
                h.trigger = h.prevTrigger = 0.0f;
                h.target = Target::None;
                h.jointsValid = h.tipValid = h.nearPoke = h.pokeDown = false;
            }
        }
        updateLayout();
        applyEnvironment();
        if (focused) {
            updateHands(fs.predictedDisplayTime);
            for (int i = 0; i < 2; ++i)
                if (handMesh_[i].ready && hands_[i].jointsValid) skinHand(i);
            updateThumbHold();
        }
        updateSurfaceTex(page_, gReqW, gReqH);
        updateSideWindows();
        for (auto& p : panels_)
            if (p.visible) updateSurfaceTex(p.tex, p.pxW, p.pxH);
        const bool streaming = stream::active() && stream::width() > 0;
        if (streaming) updateSurfaceTex(stream_, stream::width(), stream::height());
        if (streaming != wasStreaming_) {
            DepthStage::setStreamOverride(streaming, stream::width(), stream::height());
            wasStreaming_ = streaming;
        }
        const GLuint contentTex = streaming ? stream_.tex2d : page_.tex2d;
        updateSurfaceTex(toolbar_, kBarPxW, kBarPxH);
        if (gKeyboardVisible) updateSurfaceTex(keyboard_, kKbPxW, kKbPxH);
        if (gDepthForce || (gL.theater && gL.format == 1))
            depth_.update(env_, activityClass_, submitDepth_, renderer_, contentTex, kIdentity, gL.pxW, gL.pxH,
                          fs.predictedDisplayTime * 1e-9);

        if (gPerfVisible) updateSurfaceTex(perfPanel_.tex, kPerfPxW, kPerfPxH);
        {
            const bool streamingNow = stream::active() && stream::width() > 0;
            const bool styled = gL.mode == 1 && gCurve;
            pageLayerOn_ = gPageLayerPref && !gL.theater && !styled && !gDepthForce && !streamingNow &&
                           page_.tex2d && updatePageLayer();
        }
        gpuEnd();

        XrViewLocateInfo vli{XR_TYPE_VIEW_LOCATE_INFO};
        vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        vli.displayTime = fs.predictedDisplayTime;
        vli.space = appSpace_;
        XrViewState vs{XR_TYPE_VIEW_STATE};
        uint32_t viewCount = 0;
        if (XR_SUCCEEDED(xrLocateViews(session_, &vli, &vs, (uint32_t)views_.size(), &viewCount, views_.data())) &&
            (vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT)) {
            for (int k = 0; k < 3; ++k) {
                const float* a = &views_[0].pose.position.x;
                const float* b = &views_[viewCount > 1 ? 1 : 0].pose.position.x;
                headPos_[k] = 0.5f * (a[k] + b[k]);
            }
            applyWindowMode();
            updateLampSlider();
            layoutPanels();
            updatePoke();
            updatePointer();
            if (stream::active() && sessionState_ == XR_SESSION_STATE_FOCUSED) updateGamepad();
            // Performance overlay: lower left of the view, following the head lazily.
            perfPanel_.visible = gPerfVisible;
            if (perfPanel_.visible) {
                const XrQuaternionf& q = views_[0].pose.orientation;
                const float fx = -2.0f * (q.x * q.z + q.w * q.y), fz = -(1.0f - 2.0f * (q.x * q.x + q.y * q.y));
                const float yaw = std::atan2(-fx, -fz);
                float dy = yaw - perfYaw_;
                while (dy > 3.14159f) dy -= 6.28318f;
                while (dy < -3.14159f) dy += 6.28318f;
                perfYaw_ = perfPlaced_ ? perfYaw_ + dy * 0.05f : yaw;
                const float c = std::cos(perfYaw_), sn = std::sin(perfYaw_);
                const float lx = -0.30f, ly = -0.26f, lz = -0.85f;
                const float target[3] = {headPos_[0] + c * lx + sn * lz, headPos_[1] + ly, headPos_[2] - sn * lx + c * lz};
                for (int k = 0; k < 3; ++k) perfPos_[k] = perfPlaced_ ? perfPos_[k] + (target[k] - perfPos_[k]) * 0.1f : target[k];
                perfPlaced_ = true;
                perfPanel_.model = Mat4::translation(perfPos_[0], perfPos_[1], perfPos_[2]) * Mat4::rotationY(perfYaw_) *
                                   Mat4::rotationX(0.25f);
            } else {
                perfPlaced_ = false;
            }
            const auto renderStart = std::chrono::steady_clock::now();

            for (uint32_t i = 0; i < viewCount; ++i) {
                EyeSwapchain& sc = swapchains_[i];
                uint32_t imageIndex = 0;
                XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
                xrAcquireSwapchainImage(sc.handle, &ai, &imageIndex);
                XrSwapchainImageWaitInfo swi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
                swi.timeout = XR_INFINITE_DURATION;
                xrWaitSwapchainImage(sc.handle, &swi);

                renderEye(views_[i], sc, imageIndex, (int)i);

                XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                xrReleaseSwapchainImage(sc.handle, &ri);

                projViews[i].pose = views_[i].pose;
                projViews[i].fov = views_[i].fov;
                projViews[i].subImage.swapchain = sc.handle;
                projViews[i].subImage.imageRect = {{0, 0}, {sc.width, sc.height}};
            }

            const auto renderEnd = std::chrono::steady_clock::now();
            cpuRenderMs_ += std::chrono::duration<double, std::milli>(renderEnd - renderStart).count();
            cpuLogicMs_ += std::chrono::duration<double, std::milli>(renderStart - cpuStart).count();
            if (passthroughLayer_ && env_mode_ == 0 && !(gL.theater && immersiveFormat(gL.format))) {
                ptLayer.layerHandle = passthroughLayer_;
                ptLayer.flags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
                layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&ptLayer));
            }
            if (pageLayerOn_) {
                // Under the eye buffer, which has a rounded hole where the page is.
                const float c = std::cos(window_.yaw * 0.5f), sn = std::sin(window_.yaw * 0.5f);
                const Mat4 pm = window_.model() * Mat4::translation(0, kPageY, kSurfZ);
                pageQuad.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
                pageQuad.space = appSpace_;
                pageQuad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
                pageQuad.subImage.swapchain = pageSwap_;
                pageQuad.subImage.imageRect = {{0, 0}, {pageSwapW_, pageSwapH_}};
                pageQuad.pose.orientation = {0, sn, 0, c};
                pageQuad.pose.position = {pm.m[12], pm.m[13], pm.m[14]};
                pageQuad.size = {gL.pageW, gL.pageH};
                if (layerSettingsSupported_) {
                    pageQuadSettings.layerFlags = XR_COMPOSITION_LAYER_SETTINGS_QUALITY_SUPER_SAMPLING_BIT_FB;
                    pageQuad.next = &pageQuadSettings;
                }
                layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&pageQuad));
            }
            projLayer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            projLayer.space = appSpace_;
            projLayer.viewCount = viewCount;
            projLayer.views = projViews.data();
            layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&projLayer));
        }
    }

    XrFrameEndInfo ei{XR_TYPE_FRAME_END_INFO};
    ei.displayTime = fs.predictedDisplayTime;
    ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    ei.layerCount = static_cast<uint32_t>(layers.size());
    ei.layers = layers.data();
    xrEndFrame(session_, &ei);
    if (fs.predictedDisplayTime > 0) {
        const double now = fs.predictedDisplayTime * 1e-9;
        if (perfWindowStart_ == 0) perfWindowStart_ = now;
        if (now - perfWindowStart_ >= 1.0) {
            reportPerf(now, fs.predictedDisplayPeriod * 1e-6);
            perfWindowStart_ = now;
        }
    }
}


// ---------------------------------------------------------------------------
// Pointer: ray hit testing, page / toolbar events, window dragging

void XrApp::hitTest(Hand& hand) {
    hand.target = Target::None;
    hand.pageOk = hand.barOk = hand.kbOk = false;
    if (!hand.poseValid) return;

    const Mat4 aim = Mat4::fromPose(hand.aimPose);
    hand.origin[0] = aim.m[12]; hand.origin[1] = aim.m[13]; hand.origin[2] = aim.m[14];
    hand.dir[0] = -aim.m[8]; hand.dir[1] = -aim.m[9]; hand.dir[2] = -aim.m[10];

    // Ray in window-local space.
    const Mat4 inv = window_.model().rigidInverse();
    float o[3], d[3];
    for (int r = 0; r < 3; ++r) {
        o[r] = inv.m[r] * hand.origin[0] + inv.m[4 + r] * hand.origin[1] + inv.m[8 + r] * hand.origin[2] + inv.m[12 + r];
        d[r] = inv.m[r] * hand.dir[0] + inv.m[4 + r] * hand.dir[1] + inv.m[8 + r] * hand.dir[2];
    }
    auto plane = [&](float z, float& t, float& x, float& y) {
        if (d[2] > -1e-4f) return false;  // must point into the window's front
        t = (z - o[2]) / d[2];
        if (t <= 0) return false;
        x = o[0] + d[0] * t;
        y = o[1] + d[1] * t;
        return true;
    };

    // Theater lamp slider, shown while the user looks at a sconce.
    if (lampFade_ > 0.5f) {
        float lx, ly;
        if (lampRay(hand, lx, ly) && std::fabs(lx) < 0.08f && std::fabs(ly) < 0.21f) {
            hand.target = Target::LampSlider;
            hand.hitX = lx; hand.hitY = ly;
            return;
        }
    }

    float t, x, y;
    // The player/adjust stack's grab bar (in the adjust panel's frame).
    if (grabOnStack_ ? panels_[0].visible : panels_[1].visible) {
        const Mat4 ginv = panels_[1].model.rigidInverse();
        float go[3], gd[3];
        for (int r = 0; r < 3; ++r) {
            go[r] = ginv.m[r] * hand.origin[0] + ginv.m[4 + r] * hand.origin[1] + ginv.m[8 + r] * hand.origin[2] + ginv.m[12 + r];
            gd[r] = ginv.m[r] * hand.dir[0] + ginv.m[4 + r] * hand.dir[1] + ginv.m[8 + r] * hand.dir[2];
        }
        if (gd[2] < -1e-4f) {
            const float gt = (kSurfZ - go[2]) / gd[2];
            const float gx = go[0] + gd[0] * gt, gy = go[1] + gd[1] * gt;
            if (gt > 0 && inRect(gx, gy, 0, stackGrabY_, 0.20f, 0.05f)) {
                hand.target = Target::PanelGrab;
                hand.panel = 1;
                hand.hitX = gx; hand.hitY = gy; hand.hitZ = kSurfZ; hand.hitDist = gt;
                return;
            }
        }
    }
    // Floating panels (adjust panel, player bar) first: they sit in front of everything else.
    for (int pi : {3, 2, 1, 0}) {
        const FloatPanel& p = panels_[pi];
        if (!p.visible) continue;
        const Mat4 pinv = p.model.rigidInverse();
        float po[3], pd[3];
        for (int r = 0; r < 3; ++r) {
            po[r] = pinv.m[r] * hand.origin[0] + pinv.m[4 + r] * hand.origin[1] + pinv.m[8 + r] * hand.origin[2] +
                    pinv.m[12 + r];
            pd[r] = pinv.m[r] * hand.dir[0] + pinv.m[4 + r] * hand.dir[1] + pinv.m[8 + r] * hand.dir[2];
        }
        if (pd[2] >= -1e-4f) continue;
        const float pt = (kSurfZ - po[2]) / pd[2];
        if (pt <= 0) continue;
        const float px = po[0] + pd[0] * pt, py = po[1] + pd[1] * pt;
        if (inRect(px, py, 0, 0, p.w + 0.02f, p.h + 0.02f)) {
            hand.target = Target::Panel;
            hand.panel = pi;
            hand.hitX = px; hand.hitY = py; hand.hitZ = kSurfZ; hand.hitDist = pt;
            return;
        }
    }
    // VR drag ball (after the panels: it rides on the ray, so it must not cover them).
    if (ballVisible_) {
        float oc[3], b = 0, c = 0;
        for (int k = 0; k < 3; ++k) { oc[k] = hand.origin[k] - ballPos_[k]; b += oc[k] * hand.dir[k]; c += oc[k] * oc[k]; }
        const float r = kBallR * 1.6f, disc = b * b - (c - r * r);
        if (disc >= 0 && -b - std::sqrt(disc) > 0) {
            hand.target = Target::Ball;
            hand.hitDist = -b - std::sqrt(disc);
            return;
        }
    }
    // Keyboard (nearest the user) first.
    if (gKeyboardVisible) {
        const Mat4 kinv = keyboardModel().rigidInverse();
        float ko[3], kd[3];
        for (int r = 0; r < 3; ++r) {
            ko[r] = kinv.m[r] * hand.origin[0] + kinv.m[4 + r] * hand.origin[1] + kinv.m[8 + r] * hand.origin[2] +
                    kinv.m[12 + r];
            kd[r] = kinv.m[r] * hand.dir[0] + kinv.m[4 + r] * hand.dir[1] + kinv.m[8 + r] * hand.dir[2];
        }
        if (kd[2] < -1e-4f) {
            const float kt = (kSurfZ - ko[2]) / kd[2];
            if (kt > 0) {
                hand.kbOk = true;
                hand.kbX = ko[0] + kd[0] * kt;
                hand.kbY = ko[1] + kd[1] * kt;
                if (inRect(hand.kbX, hand.kbY, 0, 0, kbW() + 2 * kKbPad, kbH() + 2 * kKbPad)) {
                    hand.target = Target::Keyboard;
                    hand.hitX = hand.kbX; hand.hitY = hand.kbY; hand.hitZ = kSurfZ; hand.hitDist = kt;
                    return;
                }
            }
        }
    }
    // Toolbar pill (in front of the page). Not in the cinema: ✕ beside the grab bar leaves it.
    if (kToolbar && !gL.theater && plane(kBarZ + kSurfZ, t, x, y)) {
        hand.barOk = true;
        hand.barX = x;
        hand.barY = y;
        if (inRect(x, y, 0, gL.barY, kBarGlassW * gL.barS, kBarGlassH * gL.barS)) {
            hand.target = inRect(x, y, 0, gL.barY, kBarW * gL.barS, kBarH * gL.barS) ? Target::Toolbar : Target::Glass;
            hand.hitX = x; hand.hitY = y; hand.hitZ = kBarZ + kSurfZ; hand.hitDist = t;
        }
    }
    if (plane(kSurfZ, t, x, y)) {
        // A curved Focus screen bends toward the viewer: hit the cylinder it lies on and use the arc length, so the
        // page, its corners and taps match what is drawn (the flat plane missed the corners entirely).
        float sx = x, sy = y;
        if (const float R = screenCurve(); R > 0) {
            // Cylinder x^2 + (z - R)^2 = R^2 (axis vertical, through z = R); the screen is its far side.
            const float a = d[0] * d[0] + d[2] * d[2];
            const float b = 2 * (o[0] * d[0] + (o[2] - R) * d[2]);
            const float c = o[0] * o[0] + (o[2] - R) * (o[2] - R) - R * R;
            const float disc = b * b - 4 * a * c;
            if (a > 1e-6f && disc >= 0) {
                const float tc = (-b + std::sqrt(disc)) / (2 * a);
                if (tc > 0) {
                    const float px = o[0] + d[0] * tc, pz = o[2] + d[2] * tc;
                    sx = R * std::atan2(px, R - pz);
                    sy = o[1] + d[1] * tc;
                    t = tc;
                }
            }
        }
        hand.pageOk = true;
        hand.pageX = sx;
        hand.pageY = sy;
        if (hand.target == Target::None) {
            Target tg = Target::None;
            const bool vrNow = gL.theater && immersiveFormat(gL.format);
            // Corner handles (visionOS-style): a generous zone around each glass corner, mostly outside the page.
            const float ax = std::fabs(sx), ay = std::fabs(sy - kPageY);
            const float cx = gL.glassW * 0.5f, cy = gL.glassH * 0.5f;
            if (ax > cx - 0.03f && ax < cx + 0.06f && ay > cy - 0.03f && ay < cy + 0.06f &&
                !(gL.theater && panels_[0].visible && y < kPageY))  // bottom corners sit under the player bar
                tg = Target::Resize;
            else if (inRect(sx, sy, 0, kPageY, gL.pageW, gL.pageH)) tg = Target::Page;
            else if (vrNow) {
                // VR video: no window bar; the player bar carries adjust and back.
            } else if (inRect(x, y, -dotX(), grabY(), 0.08f * uiScale(), 0.07f * uiScale())) tg = Target::CinemaMenu;
            else if (gL.theater && inRect(x, y, dotX(), grabY(), 0.08f * uiScale(), 0.07f * uiScale()))
                tg = Target::CinemaExit;
            else if (inRect(x, y, 0, grabY(), kGrabHitW, kGrabHitH)) tg = Target::Grab;
            else if (inRect(x, y, 0, 0, gL.glassW + 0.02f, gL.glassH + 0.02f)) tg = Target::Grab;  // glass edge = handle
            if (tg != Target::None) {
                const bool onScreen = tg == Target::Page || tg == Target::Resize;
                hand.target = tg;
                hand.hitX = onScreen ? sx : x; hand.hitY = onScreen ? sy : y; hand.hitZ = kSurfZ; hand.hitDist = t;
            }
        }
    }
}

void XrApp::updateSideWindows() {
    if (gArrangeRequest.exchange(false))
        for (auto& sw : side_) sw.placed = false;  // re-placed on the arc below
    for (int i = 0; i < kMaxSide; ++i) {
        SideWindow& s = side_[i];
        s.open = gSideOpen[i];
        if (!s.open) { s.placed = false; continue; }
        s.pxW = gSideW[i]; s.pxH = gSideH[i];
        s.w = kPageW * s.pxW / float(kPagePxW);
        s.h = s.w * s.pxH / float(s.pxW);
        if (!s.tex.surfaceTexture && !createSurfaceTex(s.tex, s.pxW, s.pxH, kKindSide + i)) { gSideOpen[i] = false; continue; }
        if (!s.placed) {
            // Around the user beside the main window: right, left, further right, further left.
            static const float kAngles[kMaxSide] = {-0.85f, 0.85f, -1.7f, 1.7f};
            float d[3];
            for (int k = 0; k < 3; ++k) d[k] = window_.pos[k] - headPos_[k];
            const float c = std::cos(kAngles[i]), sn = std::sin(kAngles[i]);
            s.win.pos[0] = headPos_[0] + c * d[0] + sn * d[2];
            s.win.pos[1] = window_.pos[1];
            s.win.pos[2] = headPos_[2] - sn * d[0] + c * d[2];
            s.win.yaw = std::atan2(headPos_[0] - s.win.pos[0], headPos_[2] - s.win.pos[2]);
            s.placed = true;
        }
        updateSurfaceTex(s.tex, s.pxW, s.pxH);
    }
}

// Rays against the extra windows: the nearest hit wins over whatever the main window found.
void XrApp::hitTestSide(Hand& hand) {
    hand.side = -1;
    hand.sideOk = false;
    for (int i = 0; i < kMaxSide; ++i) {
        const SideWindow& s = side_[i];
        if (!s.open || !s.tex.tex2d) continue;
        const Mat4 inv = s.model().rigidInverse();
        float o[3], d[3];
        for (int r = 0; r < 3; ++r) {
            o[r] = inv.m[r] * hand.origin[0] + inv.m[4 + r] * hand.origin[1] + inv.m[8 + r] * hand.origin[2] + inv.m[12 + r];
            d[r] = inv.m[r] * hand.dir[0] + inv.m[4 + r] * hand.dir[1] + inv.m[8 + r] * hand.dir[2];
        }
        if (d[2] > -1e-4f) continue;
        const float t = (kSurfZ - o[2]) / d[2];
        if (t <= 0 || (hand.target != Target::None && t >= hand.hitDist)) continue;
        const float x = o[0] + d[0] * t, y = o[1] + d[1] * t;
        const float barY = -s.h * 0.5f - kPad - 0.035f;
        const float dotX = kGrabW * 0.5f + 0.035f;
        Target tg = Target::None;
        if (inRect(x, y, 0, 0, s.w, s.h)) tg = Target::Side;
        else if (inRect(x, y, -dotX, barY, 0.05f, 0.06f)) tg = Target::SideClose;
        else if (inRect(x, y, dotX, barY, 0.05f, 0.06f)) tg = Target::SideMain;
        else if (inRect(x, y, 0, barY, kGrabHitW, kGrabHitH) || inRect(x, y, 0, 0, s.w + 2 * kPad + 0.02f, s.h + 2 * kPad + 0.02f))
            tg = Target::SideGrab;
        if (tg == Target::None) continue;
        hand.target = tg;
        hand.side = i;
        hand.sideOk = true;
        hand.sideX = x; hand.sideY = y;
        hand.hitX = x; hand.hitY = y; hand.hitZ = kSurfZ; hand.hitDist = t;
    }
}

void XrApp::sendSide(int slot, int action, float lx, float ly) {
    const SideWindow& s = side_[slot];
    float px = (lx + s.w * 0.5f) / s.w * s.pxW;
    float py = (s.h * 0.5f - ly) / s.h * s.pxH;
    px = std::min(std::max(px, 0.0f), (float)s.pxW - 1);
    py = std::min(std::max(py, 0.0f), (float)s.pxH - 1);
    jmethodID m = env_->GetStaticMethodID(activityClass_, "onSidePointer", "(IIFF)V");
    if (m) env_->CallStaticVoidMethod(activityClass_, m, (jint)slot, (jint)action, (jfloat)px, (jfloat)py);
    if (env_->ExceptionCheck()) env_->ExceptionClear();
}

// cmd: 0 close, 1 swap into the main window.
void XrApp::sideCommand(int slot, int cmd) {
    jmethodID m = env_->GetStaticMethodID(activityClass_, "onSideCommand", "(II)V");
    if (m) env_->CallStaticVoidMethod(activityClass_, m, (jint)slot, (jint)cmd);
    if (env_->ExceptionCheck()) env_->ExceptionClear();
}

// ---------------------------------------------------------------------------
// Performance (docs/DESIGN.md §8)

void XrApp::gpuMark(int stage, int eye) {
    if (!gpuTimers_) return;
    gpuEnd();
    glBeginQuery(kTimeElapsed, gpuQueries_[frameNo_ % kRing][stage][eye]);
    gpuStage_ = stage;
    gpuEye_ = eye;
}

void XrApp::gpuEnd() {
    if (!gpuTimers_ || gpuStage_ < 0) return;
    glEndQuery(kTimeElapsed);
    gpuStage_ = -1;
}

// Reads the queries of the frame kRing-1 frames back (finished by now, so nothing stalls).
void XrApp::collectGpu() {
    if (!gpuTimers_ || frameNo_ < kRing) return;
    GLint disjoint = 0;
    glGetIntegerv(kGpuDisjoint, &disjoint);
    const int ring = (frameNo_ + 1) % kRing;
    for (int s = 0; s < kStages; ++s)
        for (int e = 0; e < 2; ++e) {
            const GLuint q = gpuQueries_[ring][s][e];
            if (!glIsQuery(q)) continue;
            GLuint avail = 0;
            glGetQueryObjectuiv(q, GL_QUERY_RESULT_AVAILABLE, &avail);
            if (!avail) continue;
            GLuint ns = 0;
            glGetQueryObjectuiv(q, GL_QUERY_RESULT, &ns);
            if (!disjoint) gpuMs_[s] += ns * 1e-6;
        }
}

void XrApp::reportPerf(double nowSec, double periodMs) {
    (void)nowSec;
    const int n = std::max(perfFrames_, 1);
    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "{\"hz\":%.0f,\"frames\":%d,\"drops\":%d,\"cpuLogic\":%.2f,\"cpuRender\":%.2f,"
                  "\"gpu\":[%.2f,%.2f,%.2f,%.2f,%.2f],\"timers\":%s,\"layer\":%s,\"fov\":%d,\"scale\":%.2f}",
                  periodMs > 0 ? 1000.0 / periodMs : 0.0, perfFrames_, perfDrops_, cpuLogicMs_ / n, cpuRenderMs_ / n,
                  gpuMs_[0] / n, gpuMs_[1] / n, gpuMs_[2] / n, gpuMs_[3] / n, gpuMs_[4] / n, gpuTimers_ ? "true" : "false",
                  pageLayerOn_ ? "true" : "false", appliedFoveation_, renderScale_);
    LOGI("perf %s", buf);
    jmethodID m = env_->GetStaticMethodID(activityClass_, "onPerfStats", "(Ljava/lang/String;)V");
    if (m) {
        jstring js = env_->NewStringUTF(buf);
        env_->CallStaticVoidMethod(activityClass_, m, js);
        env_->DeleteLocalRef(js);
    }
    if (env_->ExceptionCheck()) env_->ExceptionClear();
    perfFrames_ = perfDrops_ = 0;
    cpuLogicMs_ = cpuRenderMs_ = 0;
    for (double& g : gpuMs_) g = 0;
}

// Foveation, refresh rate and CPU/GPU levels, applied when what they depend on changes.
void XrApp::applyPerformance() {
    const int fov = std::min(std::max(gFoveationPref.load(), 0), 3);
    if (fov != appliedFoveation_ && xrCreateFoveationProfileFB_ && xrUpdateSwapchainFB_) {
        XrFoveationLevelProfileCreateInfoFB lvl{XR_TYPE_FOVEATION_LEVEL_PROFILE_CREATE_INFO_FB};
        lvl.level = (XrFoveationLevelFB)fov;  // NONE, LOW, MEDIUM, HIGH
        lvl.verticalOffset = 0;
        lvl.dynamic = fov > 0 ? XR_FOVEATION_DYNAMIC_LEVEL_ENABLED_FB : XR_FOVEATION_DYNAMIC_DISABLED_FB;
        XrFoveationProfileCreateInfoFB pci{XR_TYPE_FOVEATION_PROFILE_CREATE_INFO_FB};
        pci.next = &lvl;
        XrFoveationProfileFB profile = XR_NULL_HANDLE;
        if (XR_SUCCEEDED(xrCreateFoveationProfileFB_(session_, &pci, &profile))) {
            for (auto& sc : swapchains_) {
                XrSwapchainStateFoveationFB st{XR_TYPE_SWAPCHAIN_STATE_FOVEATION_FB};
                st.profile = profile;
                xrUpdateSwapchainFB_(sc.handle, reinterpret_cast<XrSwapchainStateBaseHeaderFB*>(&st));
            }
            if (foveationProfile_ && xrDestroyFoveationProfileFB_) xrDestroyFoveationProfileFB_(foveationProfile_);
            foveationProfile_ = profile;
            LOGI("Foveation level %d", fov);
        }
        appliedFoveation_ = fov;
    }
    const bool streaming = stream::active() && stream::width() > 0;
    if (xrRequestDisplayRefreshRateFB_ && !refreshRates_.empty()) {
        // Streaming at 90+ fps gets the panel's highest rate; otherwise the user's choice (0 = highest).
        float want = gRefreshPref.load();
        if (streaming && stream::fps() >= 90) want = 1000;
        float best = refreshRates_.front();
        for (float r : refreshRates_)
            if (want <= 0 || want >= 1000 ? r > best : std::fabs(r - want) < std::fabs(best - want)) best = r;
        if (best != currentRefresh_ && XR_SUCCEEDED(xrRequestDisplayRefreshRateFB_(session_, best))) {
            currentRefresh_ = best;
            LOGI("Refresh rate %.0f Hz", best);
        }
    }
    const int heavy = streaming || gDepthForce || (gL.theater && gL.format == 1) ? 1 : 0;
    if (heavy != appliedHeavy_ && xrPerfSettingsSetPerformanceLevelEXT_) {
        // Decoding and depth inference must not be throttled; plain browsing can save battery on the CPU.
        xrPerfSettingsSetPerformanceLevelEXT_(session_, XR_PERF_SETTINGS_DOMAIN_CPU_EXT,
                                              heavy ? XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT
                                                    : XR_PERF_SETTINGS_LEVEL_SUSTAINED_LOW_EXT);
        xrPerfSettingsSetPerformanceLevelEXT_(session_, XR_PERF_SETTINGS_DOMAIN_GPU_EXT,
                                              XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT);
        appliedHeavy_ = heavy;
    }
}

// Copies the page into the quad layer's swapchain when the page has a new frame. False: no layer this frame.
bool XrApp::updatePageLayer() {
    const int w = page_.width, h = page_.height;
    if (w <= 0 || h <= 0) return false;
    if (pageSwap_ == XR_NULL_HANDLE || w != pageSwapW_ || h != pageSwapH_) {
        if (pageSwap_ != XR_NULL_HANDLE) xrDestroySwapchain(pageSwap_);
        pageSwap_ = XR_NULL_HANDLE;
        pageSwapReady_ = false;
        int levels = 1;
        while ((std::max(w, h) >> levels) > 0 && levels < 8) ++levels;
        XrSwapchainCreateInfo sci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        sci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        sci.format = GL_SRGB8_ALPHA8;
        sci.sampleCount = 1;
        sci.width = w;
        sci.height = h;
        sci.faceCount = 1;
        sci.arraySize = 1;
        sci.mipCount = levels;
        if (XR_FAILED(xrCreateSwapchain(session_, &sci, &pageSwap_))) {
            LOGE("page layer swapchain failed: falling back to the eye buffer");
            gPageLayerPref = false;
            return false;
        }
        uint32_t n = 0;
        xrEnumerateSwapchainImages(pageSwap_, 0, &n, nullptr);
        pageSwapImages_.assign(n, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR});
        xrEnumerateSwapchainImages(pageSwap_, n, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(pageSwapImages_.data()));
        if (!pageSwapFbo_) glGenFramebuffers(1, &pageSwapFbo_);
        pageSwapW_ = w;
        pageSwapH_ = h;
        pageSwapTs_ = -2;
        LOGI("Page layer %dx%d, %d mip levels", w, h, levels);
    }
    if (page_.lastTimestamp != pageSwapTs_) {
        uint32_t idx = 0;
        XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        if (XR_FAILED(xrAcquireSwapchainImage(pageSwap_, &ai, &idx))) return pageSwapReady_;
        XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        wi.timeout = XR_INFINITE_DURATION;
        xrWaitSwapchainImage(pageSwap_, &wi);
        const GLuint img = pageSwapImages_[idx].image;
        glBindFramebuffer(GL_FRAMEBUFFER, pageSwapFbo_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, img, 0);
        glViewport(0, 0, w, h);
        renderer_.blitToLayer(page_.tex2d, w, h, kPageRadius / gL.pageW * w);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glBindTexture(GL_TEXTURE_2D, img);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glGenerateMipmap(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, 0);
        XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        xrReleaseSwapchainImage(pageSwap_, &ri);
        pageSwapTs_ = page_.lastTimestamp;
        pageSwapReady_ = true;
    }
    return pageSwapReady_;
}

void XrApp::sendPage(int action, float lx, float ly) {
    float px = (lx + gL.pageW * 0.5f) / gL.pageW * gL.pxW;
    float py = (kPageY + gL.pageH * 0.5f - ly) / gL.pageH * gL.pxH;
    px = std::min(std::max(px, 0.0f), (float)gL.pxW - 1);
    py = std::min(std::max(py, 0.0f), (float)gL.pxH - 1);
    if (stream::active() && !stream::external()) {
        stream::mouse(action, px, py);
        return;
    }
    env_->CallStaticVoidMethod(activityClass_, onPagePointer_, (jint)action, (jfloat)px, (jfloat)py);
    if (env_->ExceptionCheck()) env_->ExceptionClear();
}

void XrApp::sendPanel(int index, int action, float lx, float ly) {
    const FloatPanel& p = panels_[index];
    const float px = (lx + p.w * 0.5f) / p.w * p.pxW * p.uFrac;
    const float py = (p.h * 0.5f - ly) / p.h * p.pxH * p.vFrac;
    env_->CallStaticVoidMethod(activityClass_, onPanelPointer_, (jint)p.kind, (jint)action, (jfloat)px, (jfloat)py);
    if (env_->ExceptionCheck()) env_->ExceptionClear();
}

// Player bar under the window; adjust panel docked under it, or placed once in front of the hand (on pause).
void XrApp::layoutPanels() {
    // H1: the keyboard opens 0.45 m in front, 30° below eye level, toward the window, tilted to face the eyes,
    // where the fingertips reach it; it stays put until it closes.
    if (!gKeyboardVisible) {
        kbPlaced_ = false;
    } else if (!kbPlaced_) {
        float fx = window_.pos[0] - headPos_[0], fz = window_.pos[2] - headPos_[2];
        const float fl = std::max(std::sqrt(fx * fx + fz * fz), 1e-3f);
        fx /= fl; fz /= fl;
        const float p[3] = {headPos_[0] + fx * 0.39f, headPos_[1] - 0.26f, headPos_[2] + fz * 0.39f};
        const float yaw = std::atan2(headPos_[0] - p[0], headPos_[2] - p[2]);
        kbModel_ = Mat4::translation(p[0], p[1], p[2]) * Mat4::rotationY(yaw) * Mat4::rotationX(-0.55f);
        kbPlaced_ = true;
    }
    const Mat4 w = window_.model();
    {
        // "⋯" menu: under the right end of the toolbar, raised in front of the page like a popup.
        FloatPanel& menu = panels_[2];
        menu.visible = gMenuVisible && !gL.theater;
        menu.w = 0.32f * gL.barS;
        menu.h = menu.w * kMenuPxH / kMenuPxW;
        menu.model = w * Mat4::translation(gL.glassW * 0.5f - menu.w * 0.5f - 0.02f,
                                           gL.barY - kBarGlassH * gL.barS * 0.5f - 0.015f - menu.h * 0.5f, kBarZ + 0.04f);
    }
    {
        // Cinema quick menu: a popup above the ⋯ button, raised toward the viewer.
        FloatPanel& qm = panels_[3];
        qm.visible = gCinemaMenu;
        qm.w = 0.34f * uiScale();
        qm.h = qm.w * kCinemaMenuPxH / kCinemaMenuPxW;
        qm.model = w * Mat4::translation(-dotX() + qm.w * 0.3f, grabY() + 0.04f * uiScale() + qm.h * 0.5f, 0.12f * uiScale()) *
                   Mat4::rotationX(-0.12f);
    }
    const bool player = gPlayerVisible;
    FloatPanel& bar = panels_[0];
    FloatPanel& adj = panels_[1];
    // A panel that is fading out keeps its size and place: otherwise a hidden floating bar snaps to its docked
    // layout under the screen while it fades.
    const float barW0 = bar.w, barH0 = bar.h, adjW0 = adj.w, adjH0 = adj.h;
    const Mat4 barM0 = bar.model, adjM0 = adj.model;
    const int mode = player ? gAdjustMode.load() : 0;
    const bool handBar = mode >= 3;
    bar.w = handBar ? 0.38f : 0.96f;
    bar.h = bar.w * kPlayerPxH / kPlayerPxW;
    bar.visible = player;
    // VR: the drag ball comes and goes with the controls. It appears where the hand points and then stays put;
    // point at it again to drag the view.
    if (gL.theater && immersiveFormat(gL.format)) {
        if (player && !ballVisible_) {
            if (!rayAt(1.1f, ballPos_)) {
                const XrQuaternionf& q = views_[0].pose.orientation;
                const float fx = -2.0f * (q.x * q.z + q.w * q.y), fz = -(1.0f - 2.0f * (q.x * q.x + q.y * q.y));
                const float n = std::max(std::sqrt(fx * fx + fz * fz), 1e-3f);
                ballPos_[0] = headPos_[0] + fx / n; ballPos_[1] = headPos_[1] - 0.1f; ballPos_[2] = headPos_[2] + fz / n;
            }
            ballVisible_ = true;
            ballSeenAt_ = std::chrono::steady_clock::now();
        } else if (!player && ballVisible_ && captureTarget_ != Target::Ball) {
            ballVisible_ = false;
        }
    }
    playerY_ = -gL.glassH * 0.5f - 0.035f - bar.h * 0.5f;
    // H3: controls stay at a reachable 1.3 m on the line to the bottom of a far screen, so pushing the screen
    // away never makes the buttons smaller.
    Mat4 base = w * Mat4::translation(0, -gL.glassH * 0.5f, 0);
    {
        const float a[3] = {base.m[12], base.m[13], base.m[14]};
        float d[3], len = 0;
        for (int k = 0; k < 3; ++k) { d[k] = a[k] - headPos_[k]; len += d[k] * d[k]; }
        len = std::sqrt(len);
        barPulled_ = len > 1.6f;
        if (barPulled_) {
            float p[3];
            for (int k = 0; k < 3; ++k) p[k] = headPos_[k] + d[k] * (1.3f / len);
            const float yaw = std::atan2(headPos_[0] - p[0], headPos_[2] - p[2]);
            base = Mat4::translation(p[0], p[1], p[2]) * Mat4::rotationY(yaw);
        }
    }
    bar.model = base * Mat4::translation(0, -0.035f - bar.h * 0.5f, 0.03f);
    adj.visible = mode != 0 && mode != 3;
    if (handBar) barPulled_ = true;
    if (mode == 1) {
        // Docked: the adjustments open inside the player card, just below the playback rows.
        adj.w = bar.w;
        adj.uFrac = 1.0f;
        adj.vFrac = float(kAdjWidePxH) / kAdjustPxH;
        adj.h = adj.w * kAdjWidePxH / kAdjustPxW;
        adj.model = bar.model * Mat4::translation(0, -((bar.h + adj.h) * 0.5f + 0.012f), 0);
    } else if ((mode == 2 && lastAdjustMode_ != 2) || (handBar && lastAdjustMode_ < 3)) {
        // In front of the hand that paused, tilted to face the eyes; stays put afterwards.
        adj.w = handBar ? bar.w : 0.30f;  // floating: player and adjustments one column, one width
        adj.uFrac = float(kAdjNarrowPxW) / kAdjustPxW;
        adj.vFrac = 1.0f;
        adj.h = adj.w * kAdjustPxH / kAdjNarrowPxW;
        // Just in front of the thumb tip (PT's choice), along the head -> thumb line.
        const bool besideBall = ballVisible_ && gL.theater && immersiveFormat(gL.format);
        const Hand& h = hands_[lastGestureHand_];
        float tip[3];
        for (int k = 0; k < 3; ++k)
            tip[k] = h.jointsValid ? (&h.joints[XR_HAND_JOINT_THUMB_TIP_EXT].position.x)[k]
                   : h.tipValid ? h.tip[k]
                   : (h.poseValid ? (&h.aimPose.position.x)[k] : headPos_[k] + (k == 2 ? -0.45f : k == 1 ? -0.2f : 0.0f));
        float dir[3], len = 0;
        for (int k = 0; k < 3; ++k) { dir[k] = tip[k] - headPos_[k]; len += dir[k] * dir[k]; }
        len = std::max(std::sqrt(len), 1e-3f);
        float p[3];
        const float dist = handBar ? std::clamp(len + 0.06f, 0.42f, 0.75f) : len + 0.06f;
        for (int k = 0; k < 3; ++k) p[k] = headPos_[k] + dir[k] / len * dist;
        const float dx = headPos_[0] - p[0], dy = headPos_[1] - p[1], dz = headPos_[2] - p[2];
        const float yaw = std::atan2(dx, dz);
        const float pitch = std::atan2(dy, std::sqrt(dx * dx + dz * dz));
        adj.model = Mat4::translation(p[0], p[1], p[2]) * Mat4::rotationY(yaw) * Mat4::rotationX(-pitch);
        if (besideBall) {
            // VR: the first time, the controls open just to the right of the ball, facing the user; once moved
            // they come back where they were put (adjPlaced_).
            float d2[3];
            for (int k = 0; k < 3; ++k) d2[k] = ballPos_[k] - headPos_[k];
            const float fl = std::max(std::sqrt(d2[0] * d2[0] + d2[2] * d2[2]), 1e-3f);
            const float right[3] = {-d2[2] / fl, 0, d2[0] / fl};
            const float off = adj.w * 0.5f + kBallR + 0.06f;
            float q[3];
            for (int k = 0; k < 3; ++k) q[k] = ballPos_[k] + right[k] * off;
            const float ex = headPos_[0] - q[0], ey = headPos_[1] - q[1], ez = headPos_[2] - q[2];
            adj.model = Mat4::translation(q[0], q[1], q[2]) * Mat4::rotationY(std::atan2(ex, ez)) *
                        Mat4::rotationX(-std::atan2(ey, std::sqrt(ex * ex + ez * ez)));
        }
    }
    if (!gL.theater) adjPlaced_ = false;
    if (adjPlaced_ && (adj.visible || handBar)) adj.model = Mat4::fromArray(adjModel_);  // where the user dragged it
    if (adjPlaced_ && mode == 1) bar.model = adj.model * Mat4::translation(0, (adj.h + bar.h) * 0.5f + 0.012f, 0);
    if (handBar) {
        // Keep the playback row at thumb height, with adjustments above it.
        const float offset = (adj.h + bar.h) * 0.5f + 0.012f;
        if (lastAdjustMode_ < 3 && !adjPlaced_) adj.model = adj.model * Mat4::translation(0, offset, 0);
        bar.model = adj.model * Mat4::translation(0, -offset, 0);
    }
    // Grab bar for the floating stack sits under the player bar (the stack's bottom); docked, under the adjustments.
    if (handBar) {
        grabOnStack_ = true;
        stackGrabY_ = -((adj.h + bar.h) * 0.5f + 0.012f) - bar.h * 0.5f - kAdjGrabGap;
    } else if (adj.visible) {
        grabOnStack_ = false;
        stackGrabY_ = -adj.h * 0.5f - kAdjGrabGap;
    }
    // The player card grows to hold the adjustments (up when floating, down when docked) and shrinks back.
    expand_ += ((adj.visible ? 1.0f : 0.0f) - expand_) * 0.2f;
    if (std::fabs(expand_ - (adj.visible ? 1.0f : 0.0f)) < 0.005f) expand_ = adj.visible ? 1.0f : 0.0f;
    if (adj.visible) cardDir_ = handBar ? 1.0f : -1.0f;
    if (!bar.visible) { bar.w = barW0; bar.h = barH0; bar.model = barM0; }
    if (!adj.visible && !handBar) { adj.w = adjW0; adj.h = adjH0; adj.model = adjM0; }
    lastAdjustMode_ = mode;
    for (FloatPanel& p : panels_) {
        const float target = p.visible ? 1.0f : 0.0f;
        p.alpha += (target - p.alpha) * (p.visible ? 0.25f : 0.12f);  // ~0.1 s in, ~0.25 s out at 90 Hz
        if (std::fabs(target - p.alpha) < 0.01f) p.alpha = target;
    }

    // Microgesture forward/back: push the window along the head -> window direction.
    const float move = gMoveRequest.exchange(0.0f);
    if (move != 0.0f) {
        float d[3], len = 0;
        for (int k = 0; k < 3; ++k) { d[k] = window_.pos[k] - headPos_[k]; len += d[k] * d[k]; }
        len = std::sqrt(len);
        if (len > 1e-3f) {
            const float target = std::min(std::max(len + move, 0.5f), 5.0f);
            for (int k = 0; k < 3; ++k) window_.pos[k] = headPos_[k] + d[k] / len * target;
        }
        reportView();
    }
}

void XrApp::updateHands(XrTime time) {
    for (int i = 0; i < 2; ++i) {
        Hand& h = hands_[i];
        h.tipValid = false;
        if (!handTrackers_[i]) continue;
        XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT];
        XrHandJointLocationsEXT locs{XR_TYPE_HAND_JOINT_LOCATIONS_EXT};
        locs.jointCount = XR_HAND_JOINT_COUNT_EXT;
        locs.jointLocations = joints;
        XrHandJointsLocateInfoEXT li{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
        li.baseSpace = appSpace_;
        li.time = time;
        h.jointsValid = false;
        if (XR_FAILED(xrLocateHandJointsEXT_(handTrackers_[i], &li, &locs)) || !locs.isActive) continue;
        h.jointsValid = true;
        for (int j = 0; j < XR_HAND_JOINT_COUNT_EXT; ++j) {
            if (!(joints[j].locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) { h.jointsValid = false; break; }
            h.joints[j] = joints[j].pose;
        }
        const auto& tip = joints[XR_HAND_JOINT_INDEX_TIP_EXT];
        const auto& palm = joints[XR_HAND_JOINT_PALM_EXT];
        if (!(tip.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) continue;
        h.tipValid = true;
        h.tip[0] = tip.pose.position.x; h.tip[1] = tip.pose.position.y; h.tip[2] = tip.pose.position.z;
        h.palm[0] = palm.pose.position.x; h.palm[1] = palm.pose.position.y; h.palm[2] = palm.pose.position.z;
    }
}

// A hand held up in front of the user, not resting on a lap, a leg or the sofa: a relaxed hand curls its thumb
// against the index finger, which reads as a thumb hold (and the system as microgestures).
bool XrApp::handRaised(const Hand& h) const {
    float p[3];
    if (h.jointsValid) {
        const XrVector3f& palm = h.joints[XR_HAND_JOINT_PALM_EXT].position;
        p[0] = palm.x; p[1] = palm.y; p[2] = palm.z;
    } else if (h.poseValid) {
        p[0] = h.aimPose.position.x; p[1] = h.aimPose.position.y; p[2] = h.aimPose.position.z;
    } else {
        return false;
    }
    if (p[1] < headPos_[1] - 0.42f) return false;  // below the chest
    const XrQuaternionf& q = views_[0].pose.orientation;
    float fx = -2.0f * (q.x * q.z + q.w * q.y), fz = -(1.0f - 2.0f * (q.x * q.x + q.y * q.y));
    const float n = std::max(std::sqrt(fx * fx + fz * fz), 1e-3f);
    const float dx = p[0] - headPos_[0], dz = p[2] - headPos_[2];
    const float fwd = (dx * fx + dz * fz) / n;
    return fwd > 0.12f;  // in front of the body, where the user can see it
}

float XrApp::screenCurve() const {
    if (!(gCurve && gL.mode == 1)) return 0.0f;  // only Focus bends; the window and the cinema stay flat
    float d = 0;
    for (int k = 0; k < 3; ++k) d += (window_.pos[k] - headPos_[k]) * (window_.pos[k] - headPos_[k]);
    return std::min(std::max(std::sqrt(d), 1.2f), 8.0f);
}

int XrApp::rayHand() const {
    if (!hands_[0].poseValid) return 1;
    if (!hands_[1].poseValid) return 0;
    return hands_[0].trigger > hands_[1].trigger + 0.05f ? 0 : 1;
}

bool XrApp::rayAt(float dist, float out[3]) const {
    const Hand& h = hands_[rayHand()];
    if (!h.poseValid) return false;
    for (int k = 0; k < 3; ++k) out[k] = h.origin[k] + h.dir[k] * dist;
    return true;
}

bool XrApp::vrPaused() const {
    // In VR the player bar is shown only while paused.
    return gL.theater && immersiveFormat(gL.format) && panels_[0].visible;
}

void XrApp::startBallDrag(int i) {
    const Hand& h = hands_[i];
    float d[3], l = 0;
    for (int k = 0; k < 3; ++k) { d[k] = ballPos_[k] - headPos_[k]; l += d[k] * d[k]; }
    ballDist_ = std::max(std::sqrt(l), 0.3f);
    ballH0_ = std::atan2(d[0], -d[2]);
    ballE0_ = std::atan2(d[1], std::sqrt(d[0] * d[0] + d[2] * d[2]));
    ballYaw0_ = gViewYaw; ballPitch0_ = gViewPitch;
    grabDist_ = h.hitDist;
    for (int k = 0; k < 3; ++k) grabOffset_[k] = ballPos_[k] - (h.origin[k] + h.dir[k] * grabDist_);
    captureHand_ = i;
    captureTarget_ = Target::Ball;
    ballByThumb_ = false;
}

void XrApp::updateThumbHold() {
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    auto notify = [&](int code) {
        if (onMicrogesture_) env_->CallStaticVoidMethod(activityClass_, onMicrogesture_, (jint)code);
        if (env_->ExceptionCheck()) env_->ExceptionClear();
    };
    auto endHold = [&]() {
        if (holdHand_ < 0) return;
        holdHand_ = -1;
        holdEndedAt_ = now;
        reportView();
        notify(7);  // hold ended
    };
    // Thumb hold (PT 2026-12-21): only on the VR drag ball. Aim the ray at the ball, rest the thumb on the side of the
    // index finger, move the hand to turn the view, lift the thumb to let go. Anywhere else it does nothing (resting
    // hands triggered it when it moved the window).
    const bool enabled = gL.theater && immersiveFormat(gL.format);
    // Distance from a point to a segment.
    auto segDist = [](const XrVector3f& p, const XrVector3f& a, const XrVector3f& b) {
        const float ab[3] = {b.x - a.x, b.y - a.y, b.z - a.z}, ap[3] = {p.x - a.x, p.y - a.y, p.z - a.z};
        const float l2 = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
        float t = l2 > 0 ? (ap[0] * ab[0] + ap[1] * ab[1] + ap[2] * ab[2]) / l2 : 0;
        t = std::min(std::max(t, 0.0f), 1.0f);
        const float d[3] = {ap[0] - ab[0] * t, ap[1] - ab[1] * t, ap[2] - ab[2] * t};
        return std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    };
    for (int i = 0; i < 2; ++i) {
        const Hand& h = hands_[i];
        bool touching = false, released = true;
        if (enabled && h.jointsValid && (holdHand_ == i || (h.target == Target::Ball && captureHand_ < 0))) {
            const XrVector3f& thumb = h.joints[XR_HAND_JOINT_THUMB_TIP_EXT].position;
            const XrVector3f& prox = h.joints[XR_HAND_JOINT_INDEX_PROXIMAL_EXT].position;
            const XrVector3f& mid = h.joints[XR_HAND_JOINT_INDEX_INTERMEDIATE_EXT].position;
            const XrVector3f& dist = h.joints[XR_HAND_JOINT_INDEX_DISTAL_EXT].position;
            const XrVector3f& tip = h.joints[XR_HAND_JOINT_INDEX_TIP_EXT].position;
            const float side = std::min(segDist(thumb, prox, mid), segDist(thumb, mid, dist));
            const float dx = thumb.x - tip.x, dy = thumb.y - tip.y, dz = thumb.z - tip.z;
            const float toTip = std::sqrt(dx * dx + dy * dy + dz * dz);
            touching = side < 0.018f && toTip > 0.03f;  // on the side of the finger, not a pinch
            released = side > 0.028f;
        }
        if (holdHand_ == i) {
            if (!enabled || !h.jointsValid || released) endHold();
            continue;
        }
        if (!touching) { holdTouchSince_[i] = -1; continue; }
        if (holdTouchSince_[i] < 0) holdTouchSince_[i] = now;
        if (holdHand_ < 0 && now - holdTouchSince_[i] >= 0.35) {
            holdHand_ = i;
            holdFrames_ = 0;
            const XrVector3f& palm = h.joints[XR_HAND_JOINT_PALM_EXT].position;
            holdPalm0_[0] = palm.x; holdPalm0_[1] = palm.y; holdPalm0_[2] = palm.z;
            for (int k = 0; k < 3; ++k) holdWin0_[k] = window_.pos[k];
            float d = 0;
            for (int k = 0; k < 3; ++k) d += (window_.pos[k] - headPos_[k]) * (window_.pos[k] - headPos_[k]);
            holdDist0_ = std::sqrt(d);
            holdYaw0_ = gViewYaw; holdPitch0_ = gViewPitch; holdZoom0_ = gViewZoom;
            // Head-yaw frame at the start: right and forward on the floor plane.
            const XrQuaternionf& q = views_[0].pose.orientation;
            const float fx = -2.0f * (q.x * q.z + q.w * q.y), fz = -(1.0f - 2.0f * (q.x * q.x + q.y * q.y));
            const float fl = std::max(std::sqrt(fx * fx + fz * fz), 1e-3f);
            holdFwd_[0] = fx / fl; holdFwd_[1] = 0; holdFwd_[2] = fz / fl;
            holdRight_[0] = -holdFwd_[2]; holdRight_[1] = 0; holdRight_[2] = holdFwd_[0];
            // The ball is dragged exactly as with a pinch; the thumb lifting lets go.
            startBallDrag(i);
            ballByThumb_ = true;
        }
    }
    if (holdHand_ < 0 || ballByThumb_) return;
    const XrVector3f& palm = hands_[holdHand_].joints[XR_HAND_JOINT_PALM_EXT].position;
    const float d[3] = {palm.x - holdPalm0_[0], palm.y - holdPalm0_[1], palm.z - holdPalm0_[2]};
    const float dx = d[0] * holdRight_[0] + d[2] * holdRight_[2];
    const float dy = d[1];
    const float dz = d[0] * holdFwd_[0] + d[2] * holdFwd_[2];  // + = pushed away from the body
    if (immersiveFormat(gL.format)) {
        // The view follows the hand like dragging the picture: about 240° per metre of hand travel.
        float yaw = holdYaw0_ - dx * 240.0f;
        while (yaw > 180) yaw -= 360;
        while (yaw < -180) yaw += 360;
        gViewYaw = yaw;
        gViewPitch = std::min(std::max(holdPitch0_ + dy * 240.0f, -60.0f), 60.0f);
        // Push away = farther = wider view (same direction as the screen going farther in flat mode).
        gViewZoom = std::min(std::max(holdZoom0_ * std::exp(-dz * 3.0f), 0.5f), 2.0f);
    } else {
        // The screen follows the hand, scaled so a comfortable hand move covers the screen's distance.
        const float gain = std::min(std::max(holdDist0_ / 0.45f, 1.5f), 6.0f);
        float p[3];
        for (int k = 0; k < 3; ++k) p[k] = holdWin0_[k] + (holdRight_[k] * dx + (k == 1 ? dy : 0.0f)) * gain;
        float v[3], len = 0;
        for (int k = 0; k < 3; ++k) { v[k] = p[k] - headPos_[k]; len += v[k] * v[k]; }
        len = std::max(std::sqrt(len), 1e-3f);
        const float dist = std::min(std::max(holdDist0_ + dz * gain, 0.5f), 5.0f);
        for (int k = 0; k < 3; ++k) window_.pos[k] = headPos_[k] + v[k] / len * dist;
        window_.yaw = std::atan2(headPos_[0] - window_.pos[0], headPos_[2] - window_.pos[2]);
    }
    if (++holdFrames_ % 8 == 0) reportView();
}

void XrApp::loadHandMesh(int i) {
    if (!xrGetHandMeshFB_) return;
    HandMesh& m = handMesh_[i];
    XrHandTrackingMeshFB mesh{XR_TYPE_HAND_TRACKING_MESH_FB};
    if (XR_FAILED(xrGetHandMeshFB_(handTrackers_[i], &mesh))) return;  // first call: counts
    std::vector<XrPosef> bind(mesh.jointCountOutput);
    std::vector<float> radii(mesh.jointCountOutput);
    std::vector<XrHandJointEXT> parents(mesh.jointCountOutput);
    std::vector<XrVector3f> pos(mesh.vertexCountOutput), nrm(mesh.vertexCountOutput);
    std::vector<XrVector2f> uv(mesh.vertexCountOutput);
    std::vector<XrVector4sFB> bi(mesh.vertexCountOutput);
    std::vector<XrVector4f> bw(mesh.vertexCountOutput);
    m.indices.resize(mesh.indexCountOutput);
    mesh.jointCapacityInput = mesh.jointCountOutput;
    mesh.jointBindPoses = bind.data();
    mesh.jointRadii = radii.data();
    mesh.jointParents = parents.data();
    mesh.vertexCapacityInput = mesh.vertexCountOutput;
    mesh.vertexPositions = pos.data();
    mesh.vertexNormals = nrm.data();
    mesh.vertexUVs = uv.data();
    mesh.vertexBlendIndices = bi.data();
    mesh.vertexBlendWeights = bw.data();
    mesh.indexCapacityInput = mesh.indexCountOutput;
    mesh.indices = m.indices.data();
    if (XR_FAILED(xrGetHandMeshFB_(handTrackers_[i], &mesh))) return;
    const size_t n = pos.size();
    m.bindPos.resize(n * 3); m.bindNormal.resize(n * 3); m.blendIdx.resize(n * 4); m.blendW.resize(n * 4);
    for (size_t v = 0; v < n; ++v) {
        m.bindPos[v * 3] = pos[v].x; m.bindPos[v * 3 + 1] = pos[v].y; m.bindPos[v * 3 + 2] = pos[v].z;
        m.bindNormal[v * 3] = nrm[v].x; m.bindNormal[v * 3 + 1] = nrm[v].y; m.bindNormal[v * 3 + 2] = nrm[v].z;
        m.blendIdx[v * 4] = bi[v].x; m.blendIdx[v * 4 + 1] = bi[v].y; m.blendIdx[v * 4 + 2] = bi[v].z; m.blendIdx[v * 4 + 3] = bi[v].w;
        m.blendW[v * 4] = bw[v].x; m.blendW[v * 4 + 1] = bw[v].y; m.blendW[v * 4 + 2] = bw[v].z; m.blendW[v * 4 + 3] = bw[v].w;
    }
    for (int j = 0; j < XR_HAND_JOINT_COUNT_EXT && j < (int)bind.size(); ++j) m.invBind[j] = Mat4::fromPose(bind[j]).rigidInverse();
    m.skinned.resize(n * 6);
    glGenVertexArrays(1, &m.vao);
    glBindVertexArray(m.vao);
    glGenBuffers(1, &m.vbo);
    glBindBuffer(GL_ARRAY_BUFFER, m.vbo);
    glBufferData(GL_ARRAY_BUFFER, m.skinned.size() * sizeof(float), nullptr, GL_DYNAMIC_DRAW);
    glGenBuffers(1, &m.ibo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m.ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, m.indices.size() * sizeof(int16_t), m.indices.data(), GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)(3 * sizeof(float)));
    glBindVertexArray(0);
    m.ready = true;
    LOGI("Hand mesh %d: %zu vertices, %zu indices, %u joints", i, n, m.indices.size(), mesh.jointCountOutput);
}

// Linear blend skinning: vertex = sum(w * jointPose * inverse(bindPose) * bindVertex).
void XrApp::skinHand(int i) {
    HandMesh& m = handMesh_[i];
    const Hand& h = hands_[i];
    Mat4 skin[XR_HAND_JOINT_COUNT_EXT];
    for (int j = 0; j < XR_HAND_JOINT_COUNT_EXT; ++j) skin[j] = Mat4::fromPose(h.joints[j]) * m.invBind[j];
    const size_t n = m.bindPos.size() / 3;
    for (size_t v = 0; v < n; ++v) {
        float p[3] = {0, 0, 0}, q[3] = {0, 0, 0};
        const float* bp = &m.bindPos[v * 3];
        const float* bn = &m.bindNormal[v * 3];
        for (int k = 0; k < 4; ++k) {
            const float w = m.blendW[v * 4 + k];
            if (w <= 0) continue;
            const int j = std::min<int>(std::max<int>(m.blendIdx[v * 4 + k], 0), XR_HAND_JOINT_COUNT_EXT - 1);
            const float* s = skin[j].m;
            for (int r = 0; r < 3; ++r) {
                p[r] += w * (s[r] * bp[0] + s[4 + r] * bp[1] + s[8 + r] * bp[2] + s[12 + r]);
                q[r] += w * (s[r] * bn[0] + s[4 + r] * bn[1] + s[8 + r] * bn[2]);
            }
        }
        float* o = &m.skinned[v * 6];
        o[0] = p[0]; o[1] = p[1]; o[2] = p[2]; o[3] = q[0]; o[4] = q[1]; o[5] = q[2];
    }
    glBindBuffer(GL_ARRAY_BUFFER, m.vbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0, m.skinned.size() * sizeof(float), m.skinned.data());
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

void XrApp::pokeDispatch(int id, int action, float lx, float ly) {
    switch (id) {
        case 0: sendPage(action, lx, ly + kPageY); break;
        case 1: sendToolbar(action, lx, ly + gL.barY); break;
        case 2: sendKeyboard(action, lx, ly); break;
        case 3: sendPanel(0, action, lx, ly); break;
        case 4: sendPanel(1, action, lx, ly); break;
        case 5: sendPanel(2, action, lx, ly); break;
        case 6: sendPanel(3, action, lx, ly); break;
        default: break;
    }
}

// Fingertip touch: press when the index tip crosses a panel's surface from the front, release when it backs off.
void XrApp::updatePoke() {
    std::vector<PokePlane> planes;
    const Mat4 w = window_.model();
    if (panels_[3].visible) planes.push_back({panels_[3].model * Mat4::translation(0, 0, kSurfZ), panels_[3].w, panels_[3].h, 6});
    if (panels_[2].visible) planes.push_back({panels_[2].model * Mat4::translation(0, 0, kSurfZ), panels_[2].w, panels_[2].h, 5});
    if (panels_[1].visible) planes.push_back({panels_[1].model * Mat4::translation(0, 0, kSurfZ), panels_[1].w, panels_[1].h, 4});
    if (panels_[0].visible) planes.push_back({panels_[0].model * Mat4::translation(0, 0, kSurfZ), panels_[0].w, panels_[0].h, 3});
    if (gKeyboardVisible) planes.push_back({keyboardModel() * Mat4::translation(0, 0, kSurfZ), kbW(), kbH(), 2});
    const bool immersive = gL.theater && immersiveFormat(gL.format);
    if (!immersive) {
        if (!gL.theater) planes.push_back({w * Mat4::translation(0, gL.barY, kBarZ + kSurfZ), kBarW * gL.barS, kBarH * gL.barS, 1});
        planes.push_back({w * Mat4::translation(0, kPageY, kSurfZ), gL.pageW, gL.pageH, 0});
    }
    constexpr float kTouch = 0.006f, kRelease = 0.02f, kNear = 0.09f;
    for (auto& h : hands_) {
        h.nearPoke = false;
        if (!h.tipValid || !h.isHand) {
            if (h.pokeDown) { pokeDispatch(h.pokeId, kUp, h.pokeX, h.pokeY); h.pokeDown = false; }
            continue;
        }
        int best = -1;
        float bestZ = 1e9f, bx = 0, by = 0;
        Mat4 bestModel;
        for (const auto& pl : planes) {
            const Mat4 inv = pl.model.rigidInverse();
            float l[3];
            for (int r = 0; r < 3; ++r)
                l[r] = inv.m[r] * h.tip[0] + inv.m[4 + r] * h.tip[1] + inv.m[8 + r] * h.tip[2] + inv.m[12 + r];
            if (l[2] < -0.04f || l[2] > kNear || !inRect(l[0], l[1], 0, 0, pl.w + 0.02f, pl.h + 0.02f)) continue;
            if (l[2] < bestZ) { bestZ = l[2]; best = pl.id; bx = l[0]; by = l[1]; bestModel = pl.model; }
            break;  // planes are ordered front to back
        }
        if (h.pokeDown) {
            if (best != h.pokeId || bestZ > kRelease) {
                pokeDispatch(h.pokeId, kUp, h.pokeX, h.pokeY);
                h.pokeDown = false;
            } else {
                h.pokeX = bx; h.pokeY = by;
                pokeDispatch(h.pokeId, kMove, bx, by);
            }
        } else if (best >= 0 && bestZ < kTouch) {
            h.pokeDown = true;
            h.pokeId = best;
            h.pokeX = bx; h.pokeY = by;
            // A fingertip touch also puts away menus it is not on (poke ids -> onPress codes).
            static const int kPokeWhere[7] = {10, 11, 13, 0, 1, 2, 3};
            pressAt(best >= 0 && best < 7 ? kPokeWhere[best] : 13);
            pokeDispatch(best, kDown, bx, by);
        }
        if (best >= 0) {
            h.nearPoke = true;
            h.pokeModel = bestModel;
            if (!h.pokeDown) { h.pokeX = bx; h.pokeY = by; h.pokeId = best; }
        }
    }
}

// The new page size goes to the browser, which re-lays the page out at that many pixels.
void XrApp::finishResize() {
    if (gL.theater || gL.mode == 2) { reportView(); return; }
    const float pxPerM = gL.mode > 0 ? kModeDensity[gL.mode] : kPagePxW / kPageW;
    const int w = std::max(640, (int)std::lround(gL.pageW * pxPerM)) & ~1;
    const int h = gL.mode == 2 ? (w * 9 / 16) & ~1 : std::max(360, (int)std::lround(gL.pageH * pxPerM)) & ~1;
    jmethodID m = env_->GetStaticMethodID(activityClass_, "onPageResize", "(II)V");
    if (m) env_->CallStaticVoidMethod(activityClass_, m, (jint)w, (jint)h);
    if (env_->ExceptionCheck()) env_->ExceptionClear();
}

// A pinch began somewhere: the app closes menus and the player bar when it is not on them. where: panel index 0-3,
// 10 page, 11 toolbar, 12 the ⋯ beside the grab bar, 13 something else, 14 nothing.
void XrApp::notifyPress(const Hand& h) {
    int where = 13;
    switch (h.target) {
        case Target::Panel:
        case Target::PanelGrab: where = h.panel; break;
        case Target::Page: where = 10; break;
        case Target::Toolbar: where = 11; break;
        case Target::CinemaMenu: where = 12; break;
        case Target::None: where = 14; break;
        case Target::Ball: where = 15; break;
        default: break;
    }
    pressAt(where);
}

void XrApp::pressAt(int where) {
    jmethodID m = env_->GetStaticMethodID(activityClass_, "onPress", "(I)V");
    if (m) env_->CallStaticVoidMethod(activityClass_, m, (jint)where);
    if (env_->ExceptionCheck()) env_->ExceptionClear();
}

// cmd: 0 the ⋯ quick menu, 1 leave the cinema.
void XrApp::cinemaCommand(int cmd) {
    jmethodID m = env_->GetStaticMethodID(activityClass_, "onCinemaCommand", "(I)V");
    if (m) env_->CallStaticVoidMethod(activityClass_, m, (jint)cmd);
    if (env_->ExceptionCheck()) env_->ExceptionClear();
}

void XrApp::reportView() {
    float d = 0;
    for (int k = 0; k < 3; ++k) d += (window_.pos[k] - headPos_[k]) * (window_.pos[k] - headPos_[k]);
    jmethodID m = env_->GetStaticMethodID(activityClass_, "onViewChanged", "(FFFF)V");
    if (m) env_->CallStaticVoidMethod(activityClass_, m, (jfloat)gViewSize.load(), (jfloat)gViewZoom.load(),
                                      (jfloat)gViewYaw.load(), (jfloat)std::sqrt(d));
    if (env_->ExceptionCheck()) env_->ExceptionClear();
}

void XrApp::sendToolbar(int action, float lx, float ly) {
    const float bw = kBarW * gL.barS, bh = kBarH * gL.barS;
    const float px = (lx + bw * 0.5f) / bw * kBarPxW;
    const float py = (gL.barY + bh * 0.5f - ly) / bh * kBarPxH;
    env_->CallStaticVoidMethod(activityClass_, onToolbarPointer_, (jint)action, (jfloat)px, (jfloat)py);
    if (env_->ExceptionCheck()) env_->ExceptionClear();
}

// The grab bar sits under the window, or under the player bar when that is shown (hit test and drawing agree).
// Entering Focus / Theater moves the window out in front of the user (and back again on return to the window).
void XrApp::applyWindowMode() {
    if (const float n = gDebugNudge.exchange(0.0f)) window_.pos[1] += n;
    const int m = gWinMode;
    if (m == modeApplied_) return;
    if (modeApplied_ == 0) { savedPose_ = window_; savedPoseValid_ = true; }
    if (m == 0) {
        if (savedPoseValid_) window_ = savedPose_;
    } else {
        const XrQuaternionf& q = views_[0].pose.orientation;
        float fx = -2.0f * (q.x * q.z + q.w * q.y), fz = -(1.0f - 2.0f * (q.x * q.x + q.y * q.y));
        const float n = std::max(std::sqrt(fx * fx + fz * fz), 1e-3f);
        fx /= n; fz /= n;
        window_.pos[0] = headPos_[0] + fx * kModeDist[m];
        window_.pos[1] = headPos_[1] - (m == 2 ? 0.1f : 0.05f);
        window_.pos[2] = headPos_[2] + fz * kModeDist[m];
        window_.yaw = std::atan2(headPos_[0] - window_.pos[0], headPos_[2] - window_.pos[2]);
    }
    modeApplied_ = m;
    LOGI("Window mode -> %d", m);
}

// Looking at a sconce (within ~14 degrees) brings up its brightness slider beside it, facing the user.
void XrApp::updateLampSlider() {
    bool show = false;

    lampFade_ += ((show ? 1.0f : 0.0f) - lampFade_) * 0.15f;
}

bool XrApp::lampRay(const Hand& h, float& x, float& y) const {
    const Mat4 inv = Mat4::fromArray(lampModel_).rigidInverse();
    float o[3], d[3];
    for (int r = 0; r < 3; ++r) {
        o[r] = inv.m[r] * h.origin[0] + inv.m[4 + r] * h.origin[1] + inv.m[8 + r] * h.origin[2] + inv.m[12 + r];
        d[r] = inv.m[r] * h.dir[0] + inv.m[4 + r] * h.dir[1] + inv.m[8 + r] * h.dir[2];
    }
    if (d[2] > -1e-4f) return false;
    const float t = -o[2] / d[2];
    if (t <= 0) return false;
    x = o[0] + d[0] * t;
    y = o[1] + d[1] * t;
    return true;
}

// Window-bar controls grow with the window's distance, so they keep their angular size on a far screen.
float XrApp::uiScale() const {
    const float dx = window_.pos[0] - headPos_[0], dz = window_.pos[2] - headPos_[2];
    return std::min(std::max(std::sqrt(dx * dx + dz * dz) / 1.35f, 1.0f), 2.6f);
}
float XrApp::dotX() const { return 0.15f + 0.045f * uiScale(); }

float XrApp::grabY() const {
    return panels_[0].visible && !barPulled_ ? playerY_ - panels_[0].h * 0.5f - 0.035f : gL.grabY;
}

// Near the user (placed) the keyboard is 40 cm wide, about 3.3 cm per key: right for fingertips at 0.45 m.
float XrApp::kbW() const { return kbPlaced_ ? 0.40f : kKbW; }
float XrApp::kbH() const { return kbW() * kKbPxH / kKbPxW; }

Mat4 XrApp::keyboardModel() const {
    if (kbPlaced_) return kbModel_;
    return window_.model() * Mat4::translation(0, gL.grabY - 0.05f - kbH() * 0.5f, kKbZ) * Mat4::rotationX(kKbTilt);
}

void XrApp::sendKeyboard(int action, float lx, float ly) {
    const float px = (lx + kbW() * 0.5f) / kbW() * kKbPxW;
    const float py = (kbH() * 0.5f - ly) / kbH() * kKbPxH;
    env_->CallStaticVoidMethod(activityClass_, onKeyboardPointer_, (jint)action, (jfloat)px, (jfloat)py);
    if (env_->ExceptionCheck()) env_->ExceptionClear();
}

void XrApp::applyEnvironment() {
    // Theater mode is its own environment (4): the cinema room. VR video covers everything anyway.
    const int want = gWinMode == 2 && !(gL.theater && immersiveFormat(gL.format)) ? 4 : gEnvironment.load();
    if (want != env_mode_) {
        if (passthrough_ && xrPassthroughPauseFB_ && xrPassthroughStartFB_) {
            if (want == 0) xrPassthroughStartFB_(passthrough_);
            else if (env_mode_ == 0) xrPassthroughPauseFB_(passthrough_);
        }
        env_mode_ = want;
        LOGI("Environment -> %d", want);
    }
    std::lock_guard<std::mutex> lock(gPanoMutex);
    if (gPanoDirty) {
        gPanoDirty = false;
        if (!panoTex_) glGenTextures(1, &panoTex_);
        glBindTexture(GL_TEXTURE_2D, panoTex_);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, gPanoW, gPanoH, 0, GL_RGBA, GL_UNSIGNED_BYTE, gPanoPixels.data());
        glGenerateMipmap(GL_TEXTURE_2D);  // low mips = the glass's blurred backdrop
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D, 0);
        std::vector<uint8_t>().swap(gPanoPixels);
        LOGI("Panorama uploaded %dx%d", gPanoW, gPanoH);
    }
}

void XrApp::drawEnvironment() {
    renderer_.setEnvironment(env_mode_, panoTex_);
    if (env_mode_ == 2 && panoTex_) {
        renderer_.drawSky(0, panoTex_);
    } else if (env_mode_ == 3) {
        renderer_.drawSky(1, 0);
        renderer_.drawTerrain();
    }
}

void XrApp::updatePointer() {
    {
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        for (int i = 0; i < 2; ++i) {
            const Hand& h = hands_[i];
            if (!h.poseValid) continue;
            const float cur[6] = {h.aimPose.position.x, h.aimPose.position.y, h.aimPose.position.z,
                                  h.aimPose.orientation.x, h.aimPose.orientation.y, h.aimPose.orientation.z};
            float dp = 0, dq = 0;
            for (int k = 0; k < 3; ++k) {
                dp = std::max(dp, std::fabs(cur[k] - lastAim_[i][k]));
                dq = std::max(dq, std::fabs(cur[3 + k] - lastAim_[i][3 + k]));
            }
            if (dp > 0.015f || dq > 0.013f || h.trigger > 0.3f) {
                lastHandMove_ = now;
                for (int k = 0; k < 6; ++k) lastAim_[i][k] = cur[k];
            }
        }
        pointersIdle_ = gL.theater && !panels_[0].visible && now - lastHandMove_ > 3.0;
    }
    // Two hands pinching on nothing in cinema mode: spread = zoom (VR) / screen size (flat), turn = rotate (VR).
    {
        constexpr float kPinch = 0.65f;
        Hand& l = hands_[0];
        Hand& r = hands_[1];
        const bool both = gL.theater && l.poseValid && r.poseValid && l.trigger > kPinch && r.trigger > kPinch;
        auto uiTarget = [](const Hand& h) {
            return h.target == Target::Panel || h.target == Target::PanelGrab || h.target == Target::Toolbar || h.target == Target::Keyboard;
        };
        if (both && !manipulating_ && !uiTarget(l) && !uiTarget(r)) {
            if (captureHand_ >= 0 && captureTarget_ == Target::Page) sendPage(kUp, 0, kPageY);
            captureHand_ = -1;
            captureTarget_ = Target::None;
            manipulating_ = true;
            const float dx = r.aimPose.position.x - l.aimPose.position.x, dz = r.aimPose.position.z - l.aimPose.position.z;
            const float dy = r.aimPose.position.y - l.aimPose.position.y;
            manipDist0_ = std::max(std::sqrt(dx * dx + dy * dy + dz * dz), 0.05f);
            manipAngle0_ = std::atan2(dz, dx);
            manipSize0_ = gViewSize; manipZoom0_ = gViewZoom; manipYaw0_ = gViewYaw;
        }
        if (manipulating_) {
            if (!both) {
                manipulating_ = false;
            } else {
                const float dx = r.aimPose.position.x - l.aimPose.position.x, dz = r.aimPose.position.z - l.aimPose.position.z;
                const float dy = r.aimPose.position.y - l.aimPose.position.y;
                const float ratio = std::sqrt(dx * dx + dy * dy + dz * dz) / manipDist0_;
                if (immersiveFormat(gL.format)) {
                    gViewZoom = std::min(std::max(manipZoom0_ * ratio, 0.5f), 2.0f);
                    float yawDeg = manipYaw0_ + (manipAngle0_ - std::atan2(dz, dx)) * 57.2958f;
                    while (yawDeg > 180) yawDeg -= 360;
                    while (yawDeg < -180) yawDeg += 360;
                    gViewYaw = yawDeg;
                } else {
                    gViewSize = std::min(std::max(manipSize0_ * ratio, 0.5f), 2.0f);
                }
                if (++manipFrames_ % 4 == 0) reportView();
            }
            for (auto& h : hands_) hitTest(h);
            for (auto& h : hands_) h.target = Target::None;
            return;
        }
    }
    for (auto& h : hands_) {
        hitTest(h);
        hitTestSide(h);
        if (h.nearPoke) h.target = Target::None;  // touching with the fingertip: no ray
    }


    constexpr float kPress = 0.65f, kRelease = 0.35f;

    if (captureHand_ >= 0) {
        Hand& h = hands_[captureHand_];
        const bool released = ballByThumb_ ? (!h.poseValid || holdHand_ != captureHand_)
                                           : (!h.poseValid || h.trigger < kRelease);
        switch (captureTarget_) {
            case Target::Page:
                if (h.pageOk) sendPage(released ? kUp : kMove, h.pageX, h.pageY);
                else if (released) sendPage(kUp, 0, kPageY);
                break;
            case Target::Toolbar:
                if (released) sendToolbar(kUp, h.barX, h.barY);
                break;
            case Target::Keyboard:
                if (released) sendKeyboard(kUp, h.kbX, h.kbY);
                break;
            case Target::Panel: {
                // Keep tracking the drag on the captured panel's plane (sliders).
                const FloatPanel& p = panels_[capturePanel_];
                const Mat4 pinv = p.model.rigidInverse();
                float po[3], pd[3];
                for (int r = 0; r < 3; ++r) {
                    po[r] = pinv.m[r] * h.origin[0] + pinv.m[4 + r] * h.origin[1] + pinv.m[8 + r] * h.origin[2] + pinv.m[12 + r];
                    pd[r] = pinv.m[r] * h.dir[0] + pinv.m[4 + r] * h.dir[1] + pinv.m[8 + r] * h.dir[2];
                }
                if (pd[2] < -1e-4f) {
                    const float pt = (kSurfZ - po[2]) / pd[2];
                    sendPanel(capturePanel_, released ? kUp : kMove, po[0] + pd[0] * pt, po[1] + pd[1] * pt);
                } else if (released) {
                    sendPanel(capturePanel_, kUp, 0, 0);
                }
                break;
            }
            case Target::Side:
            case Target::SideGrab:
            case Target::SideClose:
            case Target::SideMain: {
                SideWindow& s = side_[captureSide_];
                const Mat4 inv = s.model().rigidInverse();
                float o[3], d[3];
                for (int r = 0; r < 3; ++r) {
                    o[r] = inv.m[r] * h.origin[0] + inv.m[4 + r] * h.origin[1] + inv.m[8 + r] * h.origin[2] + inv.m[12 + r];
                    d[r] = inv.m[r] * h.dir[0] + inv.m[4 + r] * h.dir[1] + inv.m[8 + r] * h.dir[2];
                }
                const bool onPlane = d[2] < -1e-4f;
                const float t = onPlane ? (kSurfZ - o[2]) / d[2] : 0;
                const float lx = o[0] + d[0] * t, ly = o[1] + d[1] * t;
                if (captureTarget_ == Target::Side) {
                    if (onPlane) sendSide(captureSide_, released ? kUp : kMove, lx, ly);
                    else if (released) sendSide(captureSide_, kUp, 0, 0);
                } else if (captureTarget_ == Target::SideGrab) {
                    if (!released) {
                        for (int k = 0; k < 3; ++k) s.win.pos[k] = h.origin[k] + h.dir[k] * grabDist_ + grabOffset_[k];
                        s.win.yaw = std::atan2(headPos_[0] - s.win.pos[0], headPos_[2] - s.win.pos[2]);
                    }
                } else if (released && h.target == captureTarget_ && h.side == captureSide_) {
                    sideCommand(captureSide_, captureTarget_ == Target::SideClose ? 0 : 1);
                }
                break;
            }
            case Target::CinemaMenu:
            case Target::CinemaExit:
                if (released && h.target == captureTarget_) cinemaCommand(captureTarget_ == Target::CinemaMenu ? 0 : 1);
                break;
            case Target::Ball: {
                // Like the grab bar, but the ball stays at its distance (no in/out: that is two hands or a thumb
                // push), and the picture turns so that what was under the ball stays under it.
                float p[3], d[3], l = 0;
                for (int k = 0; k < 3; ++k) {
                    p[k] = h.origin[k] + h.dir[k] * grabDist_ + grabOffset_[k];
                    d[k] = p[k] - headPos_[k];
                    l += d[k] * d[k];
                }
                l = std::max(std::sqrt(l), 1e-3f);
                for (int k = 0; k < 3; ++k) ballPos_[k] = headPos_[k] + d[k] / l * ballDist_;
                const float hh = std::atan2(d[0], -d[2]), ee = std::atan2(d[1], std::sqrt(d[0] * d[0] + d[2] * d[2]));
                float dh = hh - ballH0_;
                while (dh > 3.14159f) dh -= 6.28318f;
                while (dh < -3.14159f) dh += 6.28318f;
                float yaw = ballYaw0_ - dh * 57.2958f;
                while (yaw > 180) yaw -= 360;
                while (yaw < -180) yaw += 360;
                gViewYaw = yaw;
                gViewPitch = std::min(std::max(ballPitch0_ + (ee - ballE0_) * 57.2958f, -60.0f), 60.0f);
                ballSeenAt_ = std::chrono::steady_clock::now();
                if (released) reportView();
                break;
            }
            case Target::PanelGrab:
                if (!released) {
                    float p[3];
                    for (int k = 0; k < 3; ++k) p[k] = h.origin[k] + h.dir[k] * grabDist_ + grabOffset_[k];
                    const float dx = headPos_[0] - p[0], dy = headPos_[1] - p[1], dz = headPos_[2] - p[2];
                    const Mat4 m = Mat4::translation(p[0], p[1], p[2]) * Mat4::rotationY(std::atan2(dx, dz)) *
                                   Mat4::rotationX(-std::atan2(dy, std::sqrt(dx * dx + dz * dz)));
                    for (int k = 0; k < 16; ++k) adjModel_[k] = m.m[k];
                    adjPlaced_ = true;
                }
                break;
            case Target::LampSlider: {
                float lx, ly;
                if (lampRay(h, lx, ly)) gLamp = std::min(std::max((ly + kLampTrack * 0.5f) / kLampTrack, 0.0f), 1.0f);
                if (released) {
                    jmethodID m = env_->GetStaticMethodID(activityClass_, "onLampLevel", "(F)V");
                    if (m) env_->CallStaticVoidMethod(activityClass_, m, (jfloat)gLamp.load());
                    if (env_->ExceptionCheck()) env_->ExceptionClear();
                }
                break;
            }
            case Target::Resize:
                if (h.pageOk && !released) {
                    // Symmetric about the centre: the dragged corner follows the hand.
                    const float sx = std::max(std::fabs(h.pageX) / std::max(resizeX0_, 0.05f), 0.05f);
                    const float sy = std::max(std::fabs(h.pageY - kPageY) / std::max(resizeY0_, 0.05f), 0.05f);
                    if (gL.theater || gL.mode == 2) {
                        gViewSize = std::min(std::max(resizeSize0_ * std::sqrt(sx * sy), 0.4f), 2.5f);
                    } else {
                        const float maxW = gL.mode == 0 ? 2.8f : 4.6f, maxH = gL.mode == 0 ? 1.8f : 2.6f;
                        if (gL.mode == 2) {
                            // Theater stays 16:9: one scale for both sides.
                            const float k = std::sqrt(sx * sy);
                            gL.pageW = std::min(std::max(resizeW0_ * k, 1.2f), maxW);
                            gL.pageH = gL.pageW * 9.0f / 16.0f;
                        } else {
                            gL.pageW = std::min(std::max(resizeW0_ * sx, 0.5f), maxW);
                            gL.pageH = std::min(std::max(resizeH0_ * sy, 0.3f), maxH);
                        }
                        gL.glassW = gL.pageW + 2 * kPad;
                        gL.glassH = gL.pageH + 2 * kPad;
                        gL.barY = gL.glassH * 0.5f + 0.03f * gL.barS + kBarGlassH * gL.barS * 0.5f;
                        gL.grabY = -gL.glassH * 0.5f - 0.03f;
                    }
                }
                if (released) finishResize();
                break;
            case Target::Grab:
                if (!released) {
                    // Keep the grabbed point at the same distance along the ray; turn the window to face the head.
                    for (int k = 0; k < 3; ++k) window_.pos[k] = h.origin[k] + h.dir[k] * grabDist_ + grabOffset_[k];
                    window_.yaw = std::atan2(headPos_[0] - window_.pos[0], headPos_[2] - window_.pos[2]);
                }
                break;
            default:
                break;
        }
        if (released) {
            captureHand_ = -1;
            captureTarget_ = Target::None;
            ballByThumb_ = false;
        }
    } else {
        for (int i = 1; i >= 0; --i) {  // right hand first
            Hand& h = hands_[i];
            if (!h.poseValid || h.trigger <= kPress || h.prevTrigger > kPress) continue;
            notifyPress(h);
            const bool vr = gL.theater && immersiveFormat(gL.format);
            if (vr && h.target == Target::None) continue;  // the app shows / hides the controls (onPress 14)
            if (h.target == Target::Ball) {
                startBallDrag(i);
                continue;
            }
            if (h.target == Target::Page) {
                if (stream::active() && !h.isHand) continue;
                sendPage(kDown, h.hitX, h.hitY);
            } else if (h.target == Target::Toolbar) {
                sendToolbar(kDown, h.hitX, h.hitY);
            } else if (h.target == Target::Keyboard) {
                sendKeyboard(kDown, h.hitX, h.hitY);
            } else if (h.target == Target::Panel) {
                capturePanel_ = h.panel;
                sendPanel(h.panel, kDown, h.hitX, h.hitY);
            } else if (h.target == Target::Side || h.target == Target::SideGrab || h.target == Target::SideClose ||
                       h.target == Target::SideMain) {
                captureSide_ = h.side;
                const SideWindow& s = side_[h.side];
                if (h.target == Target::Side) sendSide(h.side, kDown, h.sideX, h.sideY);
                if (h.target == Target::SideGrab) {
                    grabDist_ = h.hitDist;
                    for (int k = 0; k < 3; ++k) grabOffset_[k] = s.win.pos[k] - (h.origin[k] + h.dir[k] * grabDist_);
                }
            } else if (h.target == Target::CinemaMenu || h.target == Target::CinemaExit || h.target == Target::LampSlider) {
                // acted on at release, if the ray is still on it
            } else if (h.target == Target::Resize) {
                resizeX0_ = std::fabs(h.hitX);
                resizeY0_ = std::fabs(h.hitY - kPageY);
                resizeW0_ = gL.pageW;
                resizeH0_ = gL.pageH;
                resizeSize0_ = gViewSize;
            } else if (h.target == Target::PanelGrab) {
                grabDist_ = h.hitDist;
                const Mat4& am = panels_[1].model;
                for (int k = 0; k < 3; ++k) grabOffset_[k] = am.m[12 + k] - (h.origin[k] + h.dir[k] * grabDist_);
            } else if (h.target == Target::Grab) {
                grabDist_ = h.hitDist;
                for (int k = 0; k < 3; ++k)
                    grabOffset_[k] = window_.pos[k] - (h.origin[k] + h.dir[k] * grabDist_);
            } else {
                continue;
            }
            captureHand_ = i;
            captureTarget_ = h.target;
            break;
        }
    }

    // Toolbar hover highlight.
    int hoverHand = -1;
    for (int i = 1; i >= 0; --i)
        if (hands_[i].target == Target::Toolbar) { hoverHand = i; break; }
    if (hoverHand >= 0 && captureTarget_ != Target::Toolbar) {
        sendToolbar(kHover, hands_[hoverHand].hitX, hands_[hoverHand].hitY);
        toolbarHovered_ = true;
    } else if (hoverHand < 0 && toolbarHovered_) {
        sendToolbar(kLeave, 0, 0);
        toolbarHovered_ = false;
    }
    for (int pi = 0; pi < kPanels; ++pi) {
        int ph = -1;
        for (int i = 1; i >= 0; --i)
            if (hands_[i].target == Target::Panel && hands_[i].panel == pi) { ph = i; break; }
        if (ph >= 0 && !(captureTarget_ == Target::Panel && capturePanel_ == pi)) {
            sendPanel(pi, kHover, hands_[ph].hitX, hands_[ph].hitY);
            panelHovered_[pi] = 1;
        } else if (ph < 0 && panelHovered_[pi]) {
            sendPanel(pi, kLeave, 0, 0);
            panelHovered_[pi] = 0;
        }
    }
    int kbHand = -1;
    for (int i = 1; i >= 0; --i)
        if (hands_[i].target == Target::Keyboard) { kbHand = i; break; }
    if (kbHand >= 0 && captureTarget_ != Target::Keyboard) {
        sendKeyboard(kHover, hands_[kbHand].hitX, hands_[kbHand].hitY);
        keyboardHovered_ = true;
    } else if (kbHand < 0 && keyboardHovered_) {
        sendKeyboard(kLeave, 0, 0);
        keyboardHovered_ = false;
    }
}

// ---------------------------------------------------------------------------
// Rendering

void XrApp::renderEye(const XrView& view, EyeSwapchain& sc, uint32_t imageIndex, int eyeIndex) {
    glBindFramebuffer(GL_FRAMEBUFFER, sc.framebuffers[imageIndex]);
    gpuMark(1, eyeIndex);
    glViewport(0, 0, sc.width, sc.height);
    if (passthroughLayer_ && env_mode_ == 0 && !(gL.theater && immersiveFormat(gL.format)))
        // Transparent: passthrough shows through. H7: dimmed 60% while watching in the cinema.
        glClearColor(0.0f, 0.0f, 0.0f, gL.theater || gL.mode == 1 ? gPassDim.load() : 0.0f);
    else
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClearDepthf(1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    const Mat4 proj = Mat4::projection(view.fov, 0.05f, 100.0f);
    const Mat4 viewMat = Mat4::fromPose(view.pose).rigidInverse();
    const float eye[3] = {view.pose.position.x, view.pose.position.y, view.pose.position.z};
    renderer_.beginEye(proj * viewMat, eye);
    drawEnvironment();
    const bool immersive = gL.theater && immersiveFormat(gL.format);

    const Color glassTint{0.13f, 0.135f, 0.15f, 0.62f};
    const Mat4 w = window_.model();

    const bool streamingNow = stream::active() && stream::width() > 0 && stream_.tex2d;
    const int viewEye = gViewSwap ? 1 - eyeIndex : eyeIndex;
    if (immersive) {
        renderer_.drawImmersive(streamingNow ? stream_.tex2d : page_.tex2d, gL.format, viewEye,
                                window_.yaw + gViewYaw * 0.0174533f, gViewPitch * 0.0174533f, gViewZoom);
    }
    gpuMark(2, eyeIndex);
    // Page glass + page. Cinema: curved screen (radius = viewing distance), and in 3D the glass frame goes and the
    // edges fade out, so the picture reads as an opening onto another world rather than a panel.
    // Feathered edges only over passthrough; on the theater wall the picture keeps a hard edge in its black frame.
    const bool screen3d = gL.theater && gL.format >= 1 && gL.format <= 3 && gL.mode != 2;
    const bool screenStyle = gL.theater || gL.mode > 0;
    const float curveR = screenCurve();  // same radius the ray hit test uses
    // Focus: every picture (2D too) fades out at its edges, along big rounded corners, so it reads as a soft
    // opening in the room rather than a rectangle.
    const float shortSide = std::min(gL.pageW, gL.pageH);
    const bool focusVideo = gL.mode == 1 && gL.theater;  // web pages keep a crisp edge
    const float feather = focusVideo ? 0.07f * shortSide : screen3d ? 0.08f * shortSide : 0.0f;
    const float pageRadius = focusVideo ? 0.10f * shortSide : kPageRadius;
    // Focus is frameless (the picture floats in the room); Theater has its black surround instead.
    if (!immersive && !screen3d && curveR == 0 && gL.mode == 0)
        renderer_.drawGlass(w, gL.glassW, gL.glassH, kGlassRadius, kGlassDepth, glassTint);
    const bool streaming = stream::active() && stream::width() > 0 && stream_.tex2d;
    const GLuint contentTex = streaming ? stream_.tex2d : page_.tex2d;
    // 3D side-by-side / top-bottom: each eye shows its half of the frame (left / top half = left eye).
    float eyeUv[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    // Disparity shift: the two halves slide against each other (positive pushes the picture back).
    const float shift = gViewShift * (eyeIndex == 0 ? 1.0f : -1.0f);
    if (gL.theater && gL.format == 2) { eyeUv[0] = 0.5f; eyeUv[12] = 0.5f * viewEye + 0.5f * shift; }
    if (gL.theater && gL.format == 3) { eyeUv[5] = 0.5f; eyeUv[13] = viewEye == 0 ? 0.5f : 0.0f; eyeUv[12] = shift; }
    if (gL.rotate) {
        // Rotate the sampling about the picture's centre: uv' = R (uv - 0.5) + 0.5, then the eye half.
        static const float cs[4][2] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};  // cos, sin of k * 90°
        const float c = cs[gL.rotate][0], s = cs[gL.rotate][1];
        Mat4 r = Mat4::identity();
        r.m[0] = c; r.m[1] = s; r.m[4] = -s; r.m[5] = c;
        r.m[12] = 0.5f - 0.5f * c + 0.5f * s;
        r.m[13] = 0.5f - 0.5f * s - 0.5f * c;
        Mat4 e = Mat4::identity();
        for (int k = 0; k < 16; ++k) e.m[k] = eyeUv[k];
        const Mat4 f = e * r;
        for (int k = 0; k < 16; ++k) eyeUv[k] = f.m[k];
    }
    if (!immersive && pageLayerOn_)
        renderer_.drawHole(w * Mat4::translation(0, kPageY, kSurfZ), gL.pageW, gL.pageH, kPageRadius);
    else if (!immersive) {
        if (screenStyle) renderer_.beginScreen(curveR, 0, feather, gBright);
        renderer_.drawTexturedQuad(w * Mat4::translation(0, kPageY, kSurfZ), gL.pageW, gL.pageH, pageRadius,
                                   contentTex, eyeUv, 1.0f);
        renderer_.endScreen();
    }

    // Media as stereo photos: flat on the page, each eye resampled horizontally by depth (Meta-style).
    // Left eye = view 0. Nearer content shifts right in the left eye and left in the right eye.
    const float eyeSign = eyeIndex == 0 ? 1.0f : -1.0f;
    const StereoParams sp = DepthStage::stereo();
    const int depthMode = gDepthMode;
    (void)depthMode;
    for (const MediaItem& m : depth_.items()) {
        if (!m.hasDepth || immersive || (!gDepthForce && !(gL.theater && gL.format == 1 && m.video))) continue;
        const float mw = m.w / gL.pxW * gL.pageW, mh = m.h / gL.pxH * gL.pageH;
        const float cx = -gL.pageW * 0.5f + (m.x + m.w * 0.5f) / gL.pxW * gL.pageW;
        const float cy = kPageY + gL.pageH * 0.5f - (m.y + m.h * 0.5f) / gL.pxH * gL.pageH;
        const float uv[4] = {m.x / gL.pxW, m.y / gL.pxH, (m.x + m.w) / gL.pxW, (m.y + m.h) / gL.pxH};
        // Per-eye shift over the full depth range, in metres on the panel (~0.4 deg at 1.35 m), as a fraction
        // of the media width. The screen plane sits at depth 0.35: most of the scene recedes behind the panel.
        const float shiftMetres = (m.video ? 0.0065f : 0.0055f) * sp.strength;
        const float clip[5] = {gL.pageW * 0.5f, gL.pageH * 0.5f, pageRadius, cx, cy - kPageY};
        if (screenStyle) renderer_.beginScreen(curveR, cx, feather, gBright);
        renderer_.drawStereoMedia(w * Mat4::translation(cx, cy, kSurfZ + 0.0002f), mw, mh, 0.0f, m.depthTex,
                                  contentTex, kIdentity, uv, eyeSign * shiftMetres / mw, sp.convergence, sp.smooth,
                                  sp.curve, sp.edge, clip);
        renderer_.endScreen();
    }

    gpuMark(3, eyeIndex);
    // Extra windows: glass, page, bar with a close dot on the left and a "to main window" dot on the right.
    for (int i = 0; i < kMaxSide; ++i) {
        const SideWindow& s = side_[i];
        if (!s.open || !s.tex.tex2d) continue;
        const Mat4 sm = s.model();
        renderer_.drawGlass(sm, s.w + 2 * kPad, s.h + 2 * kPad, kGlassRadius, kGlassDepth, glassTint);
        renderer_.drawTexturedQuad(sm * Mat4::translation(0, 0, kSurfZ), s.w, s.h, kPageRadius, s.tex.tex2d, kIdentity, 1.0f);
        bool grabHot = captureSide_ == i && captureTarget_ == Target::SideGrab, closeHot = false, mainHot = false;
        for (const auto& h : hands_) {
            if (h.side != i) continue;
            grabHot = grabHot || h.target == Target::SideGrab;
            closeHot = closeHot || h.target == Target::SideClose;
            mainHot = mainHot || h.target == Target::SideMain;
        }
        const float barY = -s.h * 0.5f - kPad - 0.035f;
        const float gw = grabHot ? kGrabW * 1.15f : kGrabW;
        renderer_.drawRoundedQuad(sm * Mat4::translation(0, barY, kSurfZ), gw, kGrabH, kGrabH * 0.5f,
                                  {1, 1, 1, grabHot ? 0.95f : 0.6f});
        const float dotX = kGrabW * 0.5f + 0.035f;
        for (int k = 0; k < 2; ++k) {
            const bool hot = k == 0 ? closeHot : mainHot;
            const float dx = k == 0 ? -dotX : dotX, r = hot ? kSideDot * 1.2f : kSideDot;
            const Mat4 dm = sm * Mat4::translation(dx, barY, kSurfZ);
            const float rr = r / uiScale();  // dm is already scaled
            renderer_.drawRoundedQuad(dm, rr, rr, rr * 0.5f, {0.12f, 0.13f, 0.15f, hot ? 0.95f : 0.75f});
            const Color ic{1, 1, 1, hot ? 1.0f : 0.8f};
            if (k == 0) {  // ×
                renderer_.drawRoundedQuad(dm * Mat4::translation(0, 0, 0.0005f) * Mat4::rotationZ(0.785f), r * 0.5f, 0.0028f, 0.0014f, ic);
                renderer_.drawRoundedQuad(dm * Mat4::translation(0, 0, 0.0005f) * Mat4::rotationZ(-0.785f), r * 0.5f, 0.0028f, 0.0014f, ic);
            } else {  // a small window outline: "make this the main window"
                renderer_.drawRoundedQuad(dm * Mat4::translation(0, 0, 0.0005f), r * 0.5f, r * 0.36f, 0.002f, ic);
                renderer_.drawRoundedQuad(dm * Mat4::translation(0, 0, 0.0008f), r * 0.5f - 0.005f, r * 0.36f - 0.005f, 0.001f,
                                          {0.12f, 0.13f, 0.15f, 1.0f});
            }
        }
    }

    // Player bar and adjust panel.
    // Player card: one glass behind the playback rows and, as it expands, the adjustments.
    if (panels_[0].alpha > 0.0f && panels_[0].tex.tex2d) {
        const FloatPanel& b = panels_[0];
        const float a = b.alpha, s = 0.96f + 0.04f * a;
        const float e = expand_ * expand_ * (3.0f - 2.0f * expand_);  // ease
        const float extra = e * (panels_[1].h + 0.012f);
        const Mat4 cm = b.model * Mat4::translation(0, cardDir_ * extra * 0.5f - 0.012f * (1.0f - a), 0);
        renderer_.drawGlass(cm, (b.w + 0.02f) * s, (b.h + 0.02f + extra) * s, 0.03f, 0.006f, glassTint, a);
    }
    for (const FloatPanel& p : panels_) {
        if (p.alpha <= 0.0f || !p.tex.tex2d) continue;
        // Fading: a touch smaller and lower as it goes, like a sheet settling away.
        float a = p.alpha, s = 0.96f + 0.04f * a;
        Mat4 pm = p.model * Mat4::translation(0, -0.012f * (1.0f - a), 0);
        if (&p == &panels_[1]) {
            // The adjustments come in once the card has mostly opened, sliding out from the playback rows.
            const float c = std::min(std::max((expand_ - 0.55f) / 0.45f, 0.0f), 1.0f);
            a = std::min(a, c);
            s = 0.97f + 0.03f * c;
            pm = p.model * Mat4::translation(0, -cardDir_ * 0.03f * (1.0f - c), 0);
            if (a <= 0.0f) continue;
        }
        // The window menu (3) draws its own popup card, sized to its rows.
        if (&p != &panels_[3] && &p != &panels_[0] && &p != &panels_[1])
            renderer_.drawGlass(pm, (p.w + 0.02f) * s, (p.h + 0.02f) * s, std::min(0.03f, (p.h + 0.02f) * 0.5f), 0.006f,
                                glassTint, a);
        // Only the part of the surface in use: u 0..uFrac, v from the top down by vFrac (v = 1 is the top row).
        const float sub[16] = {p.uFrac, 0, 0, 0, 0, p.vFrac, 0, 0, 0, 0, 1, 0, 0, 1.0f - p.vFrac, 0, 1};
        renderer_.drawTexturedQuad(pm * Mat4::translation(0, 0, kSurfZ), p.w * s, p.h * s, 0.02f, p.tex.tex2d, sub, a);
    }
    {
        const float ga = grabOnStack_ ? panels_[0].alpha : panels_[1].alpha;
        if (ga > 0.0f) {
            bool hot = captureTarget_ == Target::PanelGrab;
            for (const auto& h : hands_) hot = hot || h.target == Target::PanelGrab;
            const float gw = hot ? 0.13f : 0.11f;
            renderer_.drawRoundedQuad(panels_[1].model * Mat4::translation(0, stackGrabY_ - 0.012f * (1.0f - ga), kSurfZ),
                                      gw, 0.012f, 0.006f, {1, 1, 1, (hot ? 0.95f : 0.6f) * ga});
        }
    }

    // Toolbar ornament.
    const Mat4 bar = w * Mat4::translation(0, gL.barY, kBarZ);
    if (kToolbar && !immersive && !gL.theater)
        renderer_.drawGlass(bar, kBarGlassW * gL.barS, kBarGlassH * gL.barS, 0.032f * gL.barS, 0.008f, glassTint);
    if (kToolbar && !immersive && !gL.theater)
        renderer_.drawTexturedQuad(bar * Mat4::translation(0, 0, kSurfZ), kBarW * gL.barS, kBarH * gL.barS, 0.0f, toolbar_.tex2d, kIdentity,
                                   1.0f);

    // Keyboard.
    if (gKeyboardVisible && keyboard_.tex2d) {
        const Mat4 kb = keyboardModel();
        renderer_.drawGlass(kb, kbW() + 2 * kKbPad, kbH() + 2 * kKbPad, 0.03f, 0.01f, glassTint);
        renderer_.drawTexturedQuad(kb * Mat4::translation(0, 0, kSurfZ), kbW(), kbH(), 0.0f, keyboard_.tex2d, kIdentity,
                                   1.0f);
    }

    // Corner resize handles: appear as the ray nears a corner, bright while hovered or dragged.
    {
        bool near = captureTarget_ == Target::Resize, hot = near;
        for (const auto& h : hands_) {
            if (h.target == Target::Resize) hot = near = true;
            if (h.pageOk && std::fabs(std::fabs(h.pageX) - gL.glassW * 0.5f) < 0.2f &&
                std::fabs(std::fabs(h.pageY - kPageY) - gL.glassH * 0.5f) < 0.2f)
                near = true;
        }
        if (eyeIndex == 0) cornerHot_ += ((hot ? 1.0f : near ? 0.5f : 0.0f) - cornerHot_) * 0.25f;
        if (cornerHot_ > 0.02f) {
            const float cx = gL.glassW * 0.5f + 0.012f, cy = gL.glassH * 0.5f + 0.012f;
            const float len = 0.045f, th = 0.008f;
            const Color c{1, 1, 1, 0.9f * cornerHot_};
            for (int sx = -1; sx <= 1; sx += 2)
                for (int sy = -1; sy <= 1; sy += 2) {
                    if (gL.theater && panels_[0].visible && sy < 0) continue;
                    const float x = sx * cx, y = kPageY + sy * cy;
                    // On a curved screen the corner sits where the bend puts it, turned with the surface.
                    const float R = screenCurve();
                    const Mat4 at = R > 0 ? w * Mat4::translation(R * std::sin(x / R), y, R * (1 - std::cos(x / R)) + kSurfZ + 0.002f) *
                                                Mat4::rotationY(-x / R)
                                          : w * Mat4::translation(x, y, kSurfZ + 0.002f);
                    renderer_.drawRoundedQuad(at * Mat4::translation(-sx * len * 0.5f, 0, 0), len, th, th * 0.5f, c);
                    renderer_.drawRoundedQuad(at * Mat4::translation(0, -sy * len * 0.5f, 0), th, len, th * 0.5f, c);
                }
        }
    }

    // Grab handle (not around a VR video: the player bar carries adjust and back there).
    if (!(gL.theater && immersiveFormat(gL.format))) {
    bool grabHot = captureTarget_ == Target::Grab;
    for (const auto& h : hands_) grabHot = grabHot || h.target == Target::Grab;
    const float gw = grabHot ? kGrabW * 1.15f : kGrabW;
    renderer_.drawRoundedQuad(w * Mat4::translation(0, grabY(), kSurfZ), gw, kGrabH, kGrabH * 0.5f,
                              {1, 1, 1, grabHot ? 0.95f : 0.6f});
    {
        // ⋯ window menu (left) and ✕ leave the cinema / mode (right), Quest-browser window-bar style.
        bool menuHot = gCinemaMenu.load(), exitHot = false;
        for (const auto& h : hands_) {
            menuHot = menuHot || h.target == Target::CinemaMenu;
            exitHot = exitHot || h.target == Target::CinemaExit;
        }
        for (int k = 0; k < 2; ++k) {
            if (k == 1 && !gL.theater) continue;
            const bool hot = k == 0 ? menuHot : exitHot;
            const float rr = hot ? kCinemaDot * 1.2f : kCinemaDot;  // dm carries the distance scale
            const Mat4 dm = w * Mat4::translation(k == 0 ? -dotX() : dotX(), grabY(), kSurfZ) *
                            Mat4::scale(uiScale(), uiScale(), 1);
            renderer_.drawRoundedQuad(dm, rr, rr, rr * 0.5f,
                                      k == 1 && hot ? Color{1.0f, 0.27f, 0.23f, 0.95f} : Color{0.12f, 0.13f, 0.15f, hot ? 0.95f : 0.8f});
            const Color ic{1, 1, 1, hot ? 1.0f : 0.85f};
            if (k == 0) {
                for (int d = -1; d <= 1; ++d)
                    renderer_.drawRoundedQuad(dm * Mat4::translation(d * rr * 0.22f, 0, 0.0005f), 0.0042f, 0.0042f, 0.0021f, ic);
            } else {
                renderer_.drawRoundedQuad(dm * Mat4::translation(0, 0, 0.0005f) * Mat4::rotationZ(0.785f), rr * 0.5f, 0.0032f, 0.0016f, ic);
                renderer_.drawRoundedQuad(dm * Mat4::translation(0, 0, 0.0005f) * Mat4::rotationZ(-0.785f), rr * 0.5f, 0.0032f, 0.0016f, ic);
            }
        }
    }

    }

    // VR drag ball: a soft white disc that always faces the user. Shown while paused; otherwise gone 3 s after the
    // last touch.
    if (ballVisible_) {
        const bool vr = gL.theater && immersiveFormat(gL.format);
        const bool held = captureTarget_ == Target::Ball;
        if (!vr || (!held && !panels_[0].visible)) {
            ballVisible_ = false;
        } else {
            bool hot = held;
            for (const auto& h : hands_) hot = hot || h.target == Target::Ball;
            const float dx = eye[0] - ballPos_[0], dy = eye[1] - ballPos_[1], dz = eye[2] - ballPos_[2];
            const Mat4 bm = Mat4::translation(ballPos_[0], ballPos_[1], ballPos_[2]) * Mat4::rotationY(std::atan2(dx, dz)) *
                            Mat4::rotationX(-std::atan2(dy, std::sqrt(dx * dx + dz * dz)));
            // Same glass as the panels: a translucent disc with the bevel edge, a white dot in the middle.
            // Breathes slowly (2.4 s) until pointed at; then it holds, larger and brighter.
            const float tt = std::chrono::duration<float>(std::chrono::steady_clock::now() - ballSeenAt_).count();
            const float br = hot ? 1.0f : 0.5f + 0.5f * std::sin(tt * 6.2832f / 2.4f);
            const float r = kBallR * (hot ? 1.15f : 0.96f + 0.08f * br);
            renderer_.drawGlass(bm, r * 2, r * 2, r, 0.006f, {0.13f, 0.135f, 0.15f, 0.32f}, hot ? 0.9f : 0.55f + 0.2f * br);
            renderer_.drawRoundedQuad(bm * Mat4::translation(0, 0, 0.002f), r * 0.42f, r * 0.42f, r * 0.21f,
                                      {1, 1, 1, hot ? 0.95f : 0.45f + 0.35f * br});
        }
    }

    // Theater lamp slider: a warm fill on dark glass, knob at the current brightness.
    if (lampFade_ > 0.01f) {
        const Mat4 lm = Mat4::fromArray(lampModel_);
        bool hot = captureTarget_ == Target::LampSlider;
        for (const auto& h : hands_) hot = hot || h.target == Target::LampSlider;
        const float a = lampFade_, lvl = gLamp;
        renderer_.drawRoundedQuad(lm, 0.11f, kLampTrack + 0.08f, 0.055f, {0.08f, 0.08f, 0.09f, 0.78f * a});
        const float fillH = std::max(kLampTrack * lvl, 0.02f);
        renderer_.drawRoundedQuad(lm * Mat4::translation(0, -kLampTrack * 0.5f + fillH * 0.5f, 0.001f), 0.05f, fillH, 0.025f,
                                  {1.0f, 0.72f, 0.42f, 0.95f * a});
        const float kr = hot ? 0.066f : 0.056f;
        renderer_.drawRoundedQuad(lm * Mat4::translation(0, -kLampTrack * 0.5f + kLampTrack * lvl, 0.002f), kr, kr, kr * 0.5f,
                                  {1, 1, 1, a});
        // Sun mark above the track.
        renderer_.drawRoundedQuad(lm * Mat4::translation(0, kLampTrack * 0.5f + 0.075f, 0.001f), 0.03f, 0.03f, 0.015f,
                                  {1.0f, 0.85f, 0.6f, a});
    }

    // Performance overlay.
    if (perfPanel_.visible && perfPanel_.tex.tex2d) {
        renderer_.drawGlass(perfPanel_.model, perfPanel_.w + 0.016f, perfPanel_.h + 0.016f, 0.02f, 0.004f, glassTint);
        renderer_.drawTexturedQuad(perfPanel_.model * Mat4::translation(0, 0, kSurfZ), perfPanel_.w, perfPanel_.h, 0.014f,
                                   perfPanel_.tex.tex2d, kIdentity, 1.0f);
    }

    gpuMark(4, eyeIndex);
    // Pointers (H8: hidden while watching with still hands).
    // VR video with the controls away: no hands, no rays, just the picture.
    const bool hideHands = sessionState_ != XR_SESSION_STATE_FOCUSED || gL.theater && immersiveFormat(gL.format) && !panels_[0].visible && captureTarget_ != Target::Ball;
    for (int i = 0; i < 2 && !pointersIdle_ && !hideHands; ++i) {
        const Hand& h = hands_[i];
        if (h.nearPoke) {
            // Fingertip touch: a dot on the surface under the fingertip, solid while pressing.
            const float d = h.pokeDown ? 0.008f : 0.011f;
            const Color c = h.pokeDown ? Color{0.35f, 0.6f, 1.0f, 0.95f} : Color{1, 1, 1, 0.8f};
            renderer_.drawRoundedQuad(h.pokeModel * Mat4::translation(h.pokeX, h.pokeY, 0.0015f), d, d, d * 0.5f, c);
            continue;
        }
        if (!h.poseValid) continue;
        const Mat4 aim = Mat4::fromPose(h.aimPose);
        const bool pressed = (captureHand_ == i) || h.trigger > 0.65f;
        if (!h.isHand) renderer_.drawBox(aim * Mat4::scale(0.03f, 0.03f, 0.08f), {0.12f, 0.12f, 0.14f, 1.0f});

        const bool hit = h.target != Target::None;
        const float len = hit ? h.hitDist : (h.isHand ? 0.3f : 1.2f);
        renderer_.drawBox(aim * Mat4::translation(0, 0, -len * 0.5f) * Mat4::scale(0.0015f, 0.0015f, len),
                          {1, 1, 1, hit ? 0.55f : 0.25f});
        if (hit) {
            const float d = pressed ? 0.008f : 0.012f;
            const Color c = pressed ? Color{0.35f, 0.6f, 1.0f, 0.95f} : Color{1, 1, 1, 0.9f};
            const Mat4 base = h.target == Target::Keyboard ? keyboardModel()
                              : h.target == Target::Panel || h.target == Target::PanelGrab ? panels_[h.panel].model
                                                          : w;
            renderer_.drawRoundedQuad(base * Mat4::translation(h.hitX, h.hitY, h.hitZ + 0.0015f), d, d, d * 0.5f, c);
        }
    }

    // Hands (tracked): glass silhouettes on top of everything.
    for (int i = 0; i < 2 && !hideHands; ++i)
        if (handMesh_[i].ready && hands_[i].jointsValid)
            renderer_.drawHand(handMesh_[i].vao, (GLsizei)handMesh_[i].indices.size());

    gpuEnd();
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeSetPageLayout(JNIEnv*, jclass, jint width,
                                                                                       jint height, jboolean theater) {
    if (width <= 0 || height <= 0) return;
    gReqW = width;
    gReqH = height;
    gReqTheater = theater;
}

extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeSetKeyboardVisible(JNIEnv*, jclass,
                                                                                            jboolean visible) {
    gKeyboardVisible = visible;
}

extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeSetEnvironment(JNIEnv*, jclass, jint mode) {
    gEnvironment = std::min(std::max((int)mode, 0), 3);
}

extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeSetDepthMode(JNIEnv*, jclass, jint mode) {
    gDepthMode = std::min(std::max((int)mode, 1), 2);
}

extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeSetDepthForce(JNIEnv*, jclass, jboolean f) {
    gDepthForce = f;
}

extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeSetPanorama(JNIEnv* env, jclass,
                                                                                     jbyteArray rgba, jint width,
                                                                                     jint height) {
    std::lock_guard<std::mutex> lock(gPanoMutex);
    gPanoPixels.resize((size_t)width * height * 4);
    env->GetByteArrayRegion(rgba, 0, width * height * 4, reinterpret_cast<jbyte*>(gPanoPixels.data()));
    gPanoW = width;
    gPanoH = height;
    gPanoDirty = true;
}

// Touch controllers as an Xbox pad: sticks, triggers, grips = bumpers, A/B/X/Y, menu = Start, stick clicks.
void XrApp::updateGamepad() {
    auto getBool = [&](XrAction a, XrPath sub) {
        XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
        gi.action = a;
        gi.subactionPath = sub;
        XrActionStateBoolean st{XR_TYPE_ACTION_STATE_BOOLEAN};
        return XR_SUCCEEDED(xrGetActionStateBoolean(session_, &gi, &st)) && st.isActive && st.currentState;
    };
    auto getFloat = [&](XrAction a, XrPath sub) {
        XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
        gi.action = a;
        gi.subactionPath = sub;
        XrActionStateFloat st{XR_TYPE_ACTION_STATE_FLOAT};
        return XR_SUCCEEDED(xrGetActionStateFloat(session_, &gi, &st)) && st.isActive ? st.currentState : 0.0f;
    };
    auto getStick = [&](XrPath sub, int16_t& x, int16_t& y) {
        XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
        gi.action = stickAction_;
        gi.subactionPath = sub;
        XrActionStateVector2f st{XR_TYPE_ACTION_STATE_VECTOR2F};
        if (XR_SUCCEEDED(xrGetActionStateVector2f(session_, &gi, &st)) && st.isActive) {
            x = (int16_t)std::lround(std::clamp(st.currentState.x, -1.0f, 1.0f) * 32767);
            y = (int16_t)std::lround(std::clamp(st.currentState.y, -1.0f, 1.0f) * 32767);
        }
    };
    if (hands_[0].isHand && hands_[1].isHand) return;  // hand tracking: pointer is a mouse, no pad
    const XrPath L = hands_[0].path, R = hands_[1].path;
    stream::Gamepad g;
    if (getBool(aAction_, XR_NULL_PATH)) g.buttons |= 0x1000;      // A_FLAG
    if (getBool(bAction_, XR_NULL_PATH)) g.buttons |= 0x2000;      // B_FLAG
    if (getBool(xAction_, XR_NULL_PATH)) g.buttons |= 0x4000;      // X_FLAG
    if (getBool(yAction_, XR_NULL_PATH)) g.buttons |= 0x8000;      // Y_FLAG
    // H6: menu button. A short press is Start for the PC (sent on release); held 0.5 s it opens our controls and
    // nothing reaches the PC, so a controller always has a way out of a game.
    {
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        const bool menu = getBool(menuAction_, XR_NULL_PATH);
        if (menu) {
            if (menuDownAt_ < 0) { menuDownAt_ = now; menuLongFired_ = false; }
            if (!menuLongFired_ && now - menuDownAt_ >= 0.5) {
                menuLongFired_ = true;
                if (onMicrogesture_) env_->CallStaticVoidMethod(activityClass_, onMicrogesture_, (jint)5);
                if (env_->ExceptionCheck()) env_->ExceptionClear();
            }
        } else if (menuDownAt_ >= 0) {
            if (!menuLongFired_) startPulse_ = 4;
            menuDownAt_ = -1;
        }
        if (startPulse_ > 0) { --startPulse_; g.buttons |= 0x0010; }  // PLAY_FLAG (Start)
    }
    if (getBool(stickClickAction_, L)) g.buttons |= 0x0040;        // LS_CLK_FLAG
    if (getBool(stickClickAction_, R)) g.buttons |= 0x0080;        // RS_CLK_FLAG
    if (getFloat(squeezeAction_, L) > 0.6f) g.buttons |= 0x0100;  // LB_FLAG
    if (getFloat(squeezeAction_, R) > 0.6f) g.buttons |= 0x0200;  // RB_FLAG
    g.leftTrigger = (uint8_t)std::lround(std::clamp(hands_[0].trigger, 0.0f, 1.0f) * 255);
    g.rightTrigger = (uint8_t)std::lround(std::clamp(hands_[1].trigger, 0.0f, 1.0f) * 255);
    getStick(L, g.lx, g.ly);
    getStick(R, g.rx, g.ry);
    stream::sendGamepad(g);
}

extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeSetPlayerPanels(JNIEnv*, jclass, jboolean player,
                                                                                         jint adjustMode) {
    gPlayerVisible = player;
    gAdjustMode = adjustMode;
}

extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeSetVideoFormat(JNIEnv*, jclass, jint f) {
    gFormat = std::min(std::max((int)f, 0), 8);
}

extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeMoveWindow(JNIEnv*, jclass, jfloat delta) {
    gMoveRequest = gMoveRequest.load() + delta;
}

extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeSetView(JNIEnv*, jclass, jfloat size, jfloat shift,
                                                                                 jfloat zoom, jfloat yaw, jfloat pitch,
                                                                                 jboolean swap) {
    gViewSize = std::min(std::max((float)size, 0.3f), 3.0f);
    gViewShift = shift;
    gViewZoom = std::min(std::max((float)zoom, 0.3f), 4.0f);
    gViewYaw = yaw;
    gViewPitch = pitch;
    gViewSwap = swap;
}

extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeSetRotation(JNIEnv*, jclass, jint quarterTurns) {
    gViewRotate = quarterTurns & 3;
}

extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeSetSideWindow(JNIEnv*, jclass, jint slot, jboolean open,
                                                                                       jint width, jint height) {
    if (slot < 0 || slot >= 4) return;
    if (width > 0 && height > 0) { gSideW[slot] = width; gSideH[slot] = height; }
    gSideOpen[slot] = open;
}

extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeSetPerformance(JNIEnv*, jclass, jint refreshHz,
                                                                                       jint foveation, jboolean overlay,
                                                                                       jboolean pageLayer) {
    gRefreshPref = refreshHz;
    gFoveationPref = foveation;
    gPerfVisible = overlay;
    gPageLayerPref = pageLayer;
}

extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeSetMenuVisible(JNIEnv*, jclass, jboolean visible) {
    gMenuVisible = visible;
}

// Multi-window: lay the extra windows out on an arc around the user, evenly spaced, facing them.
extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeArrangeWindows(JNIEnv*, jclass) {
    gArrangeRequest = true;
}

extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeSetMicrogestures(JNIEnv*, jclass, jboolean on) {
    gMicrogestures = on;
}

extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeSetCinemaStyle(JNIEnv*, jclass, jboolean curve,
                                                                                        jfloat passDim, jfloat bright,
                                                                                        jboolean menu) {
    gCurve = curve;
    gPassDim = std::min(std::max((float)passDim, 0.0f), 0.95f);
    gBright = std::min(std::max((float)bright, 0.3f), 1.6f);
    gCinemaMenu = menu;
}

extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeSetWindowMode(JNIEnv*, jclass, jint mode,
                                                                                       jfloat lamp) {
    gWinMode = std::min(std::max((int)mode, 0), 2);
    gLamp = std::min(std::max((float)lamp, 0.0f), 1.0f);
}

// Debug: move the window (and the theater room with it) vertically.
extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeDebugNudge(JNIEnv*, jclass, jfloat dy) {
    gDebugNudge = gDebugNudge.load() + dy;
}
