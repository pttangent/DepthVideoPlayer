#pragma once

#include <jni.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <vector>

#include "depth_stage.h"
#include <chrono>

#include "renderer.h"

struct android_app;

// A texture fed by an Android SurfaceTexture created on the Java side.
struct SurfaceTex {
    GLuint texture = 0;
    jobject surfaceTexture = nullptr;  // global ref
    jfloatArray matrixArray = nullptr;  // global ref
    float matrix[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    // Mipmapped copy, refreshed when the producer posts a new frame: sharp, alias-free text at any distance.
    GLuint tex2d = 0, fbo = 0;
    int width = 0, height = 0;
    jlong lastTimestamp = -1;
};

// Owns the EGL context, OpenXR instance/session, passthrough, the browser window and the frame loop.
class XrApp {
public:
    bool init(android_app* app);
    void shutdown();

    // Handles OpenXR events. Returns false when the app should exit.
    bool pollEvents();
    bool sessionRunning() const { return sessionRunning_; }
    void renderFrame();

private:
    struct EyeSwapchain {
        XrSwapchain handle = XR_NULL_HANDLE;
        int32_t width = 0;
        int32_t height = 0;
        std::vector<XrSwapchainImageOpenGLESKHR> images;
        std::vector<GLuint> framebuffers;
        std::vector<GLuint> depthBuffers;
    };

    enum class Target { None, Page, Toolbar, Grab, Glass, Keyboard, Panel, Resize, Side, SideGrab, SideClose, SideMain,
                        CinemaMenu, CinemaExit, LampSlider, PanelGrab, Ball };
    void cinemaCommand(int cmd);

    // A canvas panel floating in space (player bar, adjust panel). Pose is rigid; size in metres.
    struct FloatPanel {
        SurfaceTex tex;
        int kind = 0;
        int pxW = 0, pxH = 0;
        float w = 0, h = 0;
        Mat4 model = Mat4::identity();
        bool visible = false;
        float alpha = 0;  // fades toward visible: panels ease in and fade out rather than pop
        float uFrac = 1, vFrac = 1;  // the part of the surface in use (from its top-left), e.g. the adjust layouts
    };

    // Direct touch with the index fingertip (hand tracking).
    struct PokePlane {
        Mat4 model;
        float w, h;
        int id;  // 0 page, 1 toolbar, 2 keyboard, 3 player, 4 adjust
    };

    struct Hand {
        XrPath path = XR_NULL_PATH;
        XrSpace aimSpace = XR_NULL_HANDLE;
        bool poseValid = false;
        bool isHand = false;  // hand tracking (vs controller)
        XrPosef aimPose{};
        float trigger = 0.0f;
        float prevTrigger = 0.0f;
        // Ray hit on the window this frame.
        Target target = Target::None;
        float hitX = 0, hitY = 0, hitZ = 0;  // window-local metres
        float hitDist = 0;
        // Intersections with the page and toolbar planes, valid even outside their rectangles (for drags).
        bool pageOk = false, barOk = false;
        float pageX = 0, pageY = 0, barX = 0, barY = 0;
        bool kbOk = false;
        float kbX = 0, kbY = 0;
        int panel = -1;  // Target::Panel: index into panels
        int side = -1;   // Target::Side*: index into side windows
        float sideX = 0, sideY = 0;
        bool sideOk = false;
        // Fingertip (hand tracking).
        bool tipValid = false;
        float tip[3] = {0, 0, 0}, palm[3] = {0, 0, 0};
        bool nearPoke = false;   // fingertip close to a panel: the ray is off
        int pokeId = -1;         // plane being touched
        bool pokeDown = false;
        float pokeX = 0, pokeY = 0;
        Mat4 pokeModel = Mat4::identity();
        bool jointsValid = false;
        XrPosef joints[XR_HAND_JOINT_COUNT_EXT];
        // Ray in world space.
        float origin[3] = {0, 0, 0}, dir[3] = {0, 0, -1};
    };

    // Browser window: pose in the LOCAL space; layout in window-local metres.
    struct Window {
        float pos[3] = {0.0f, -0.08f, -1.35f};
        float yaw = 0.0f;
        Mat4 model() const;
    };

    bool initEgl();
    bool initInstance(android_app* app);
    bool initSession();
    bool initActions();
    bool initSwapchains();
    void initPassthrough();
    bool initJni(android_app* app);
    bool createSurfaceTex(SurfaceTex& st, int width, int height, int kind);
    void updateSurfaceTex(SurfaceTex& st, int width, int height);
    Mat4 keyboardModel() const;
    float kbW() const;
    float kbH() const;
    float grabY() const;
    float uiScale() const;
    bool handRaised(const Hand& h) const;
    void notifyPress(const Hand& h);
    void pressAt(int where);
    // VR drag ball (tap the picture in VR to show it; drag it to turn the view).
    bool ballVisible_ = false;
    bool ballByThumb_ = false;   // the ball is being dragged by a thumb hold (aim at it, thumb on the index finger)
    void startBallDrag(int hand);
    bool vrPaused() const;
    float screenCurve() const;
    int rayHand() const;          // the hand that points (the one pinching harder; right on a tie)
    bool rayAt(float dist, float out[3]) const;  // Focus curve radius (m), 0 = flat
    float ballPos_[3] = {}, ballDist_ = 1.1f, ballH0_ = 0, ballE0_ = 0, ballYaw0_ = 0, ballPitch0_ = 0;
    std::chrono::steady_clock::time_point ballSeenAt_;
    bool adjPlaced_ = false;
    bool grabOnStack_ = false;
    float expand_ = 0;      // player card: 0 playback rows only, 1 grown to hold the adjustments
    float cardDir_ = -1;    // +1 grows up (floating), -1 down (docked)  // floating: the grab bar sits under the player bar
    float stackGrabY_ = 0;      // its y in the adjust panel's frame   // the user dragged the adjust panel by its grab bar
    float adjModel_[16] = {};
    float dotX() const;
    void applyWindowMode();
    void updateLampSlider();
    bool lampRay(const Hand& h, float& x, float& y) const;
    int modeApplied_ = 0;
    bool savedPoseValid_ = false;
    Window savedPose_;
    // Theater lamp slider: shown when the user looks at a sconce.
    int lampFocus_ = -1;      // which sconce
    float lampFade_ = 0;      // 0..1
    float lampModel_[16] = {};
    void sendKeyboard(int action, float lx, float ly);
    void applyEnvironment();
    void layoutPanels();
    void sendPanel(int kind, int action, float lx, float ly);
    void updateHands(XrTime time);
    void updatePoke();
    void pokeDispatch(int id, int action, float lx, float ly);
    void drawEnvironment();
    void handleSessionState(XrSessionState state);
    void updateInput(XrTime time);
    void updatePointer();
    void hitTest(Hand& hand);
    void sendPage(int action, float lx, float ly);
    void sendToolbar(int action, float lx, float ly);
    void renderEye(const XrView& view, EyeSwapchain& sc, uint32_t imageIndex, int eyeIndex);

    // EGL
    EGLDisplay eglDisplay_ = EGL_NO_DISPLAY;
    EGLConfig eglConfig_ = nullptr;
    EGLContext eglContext_ = EGL_NO_CONTEXT;
    EGLSurface eglSurface_ = EGL_NO_SURFACE;

    // OpenXR
    XrInstance instance_ = XR_NULL_HANDLE;
    XrSystemId systemId_ = XR_NULL_SYSTEM_ID;
    XrSession session_ = XR_NULL_HANDLE;
    XrSpace appSpace_ = XR_NULL_HANDLE;
    XrSessionState sessionState_ = XR_SESSION_STATE_UNKNOWN;
    bool sessionRunning_ = false;
    bool exitRequested_ = false;
    std::vector<XrViewConfigurationView> viewConfigs_;
    std::vector<XrView> views_;
    std::vector<EyeSwapchain> swapchains_;
    float headPos_[3] = {0, 0, 0};

    // Input
    XrActionSet actionSet_ = XR_NULL_HANDLE;
    XrAction aimAction_ = XR_NULL_HANDLE;
    XrAction triggerAction_ = XR_NULL_HANDLE;
    XrPath handProfile_ = XR_NULL_PATH;
    Hand hands_[2];
    int captureHand_ = -1;
    Target captureTarget_ = Target::None;
    float grabDist_ = 0;
    float grabOffset_[3] = {0, 0, 0};
    bool toolbarHovered_ = false;

    // Passthrough (XR_FB_passthrough)
    bool passthroughSupported_ = false;
    bool handInteractionSupported_ = false;
    XrPassthroughFB passthrough_ = XR_NULL_HANDLE;
    XrPassthroughLayerFB passthroughLayer_ = XR_NULL_HANDLE;
    PFN_xrCreatePassthroughFB xrCreatePassthroughFB_ = nullptr;
    PFN_xrDestroyPassthroughFB xrDestroyPassthroughFB_ = nullptr;
    PFN_xrCreatePassthroughLayerFB xrCreatePassthroughLayerFB_ = nullptr;
    PFN_xrDestroyPassthroughLayerFB xrDestroyPassthroughLayerFB_ = nullptr;

    // JNI (render thread)
    JavaVM* vm_ = nullptr;
    JNIEnv* env_ = nullptr;
    jclass activityClass_ = nullptr;  // global ref
    jmethodID createSurfaceTexture_ = nullptr;
    jmethodID onPagePointer_ = nullptr;
    jmethodID onToolbarPointer_ = nullptr;
    jmethodID updateTexImage_ = nullptr;
    jmethodID getTransformMatrix_ = nullptr;
    jmethodID submitDepth_ = nullptr;
    jmethodID onKeyboardPointer_ = nullptr;
    jmethodID getTimestamp_ = nullptr;
    bool keyboardHovered_ = false;
    int env_mode_ = 0;      // applied environment
    GLuint panoTex_ = 0;
    float renderScale_ = 1.2f;

    Window window_;
    SurfaceTex page_;
    SurfaceTex toolbar_;
    SurfaceTex keyboard_;
    SurfaceTex stream_;
    static constexpr int kPanels = 4;
    FloatPanel panels_[kPanels];   // 0 player bar, 1 adjust panel, 2 toolbar "⋯" menu, 3 cinema quick menu
    jmethodID onPanelPointer_ = nullptr;
    jmethodID onMicrogesture_ = nullptr;
    int panelHovered_[kPanels] = {0, 0, 0, 0};
    int lastAdjustMode_ = 0;
    int capturePanel_ = 0;
    // Extra windows of the multi-window space: each shows its own tab, moved by its own bar.
    struct SideWindow {
        Window win;
        SurfaceTex tex;
        int pxW = 1920, pxH = 1200;
        float w = 0, h = 0;
        bool open = false, placed = false;
        Mat4 model() const { return win.model(); }
    };
    static constexpr int kMaxSide = 4;
    SideWindow side_[kMaxSide];
    int captureSide_ = -1;
    void updateSideWindows();
    void hitTestSide(Hand& hand);
    void sendSide(int slot, int action, float lx, float ly);
    void sideCommand(int slot, int cmd);
    bool manipulating_ = false;
    float resizeX0_ = 0, resizeY0_ = 0, resizeW0_ = 0, resizeH0_ = 0, resizeSize0_ = 1;
    float cornerHot_ = 0;  // 0..1 fade of the corner handles
    void finishResize();
    float manipDist0_ = 1, manipAngle0_ = 0, manipSize0_ = 1, manipZoom0_ = 1, manipYaw0_ = 0;
    int manipFrames_ = 0;
    void reportView();
    int lastGestureHand_ = 1;
    // Thumb tap dwell: the hand must be up and still this long before a tap counts (fewer accidental taps).
    double steadySince_[2] = {-1, -1};
    float lastPalm_[2][3] = {};
    double lastPalmAt_[2] = {0, 0};
    // H1: keyboard placed once near the user (poke distance) when it opens.
    Mat4 kbModel_ = Mat4::identity();
    bool kbPlaced_ = false;
    // H3: player bar pulled to a reachable distance when the screen is far.
    bool barPulled_ = false;
    // H6: controller menu button: short press = Start for the PC, long press = our controls.
    double menuDownAt_ = -1;
    bool menuLongFired_ = false;
    int startPulse_ = 0;
    // Thumb press-and-hold (thumb resting on the side of the index finger), detected from the hand joints:
    // the system microgestures only report a tap after the thumb lifts. Flat video: the screen follows the
    // hand. VR180/360: the hand turns the view and pushes/pulls the field of view.
    int holdHand_ = -1;
    double holdTouchSince_[2] = {-1, -1};
    double holdEndedAt_ = -10;
    float holdPalm0_[3] = {}, holdWin0_[3] = {}, holdDist0_ = 1, holdYaw0_ = 0, holdPitch0_ = 0, holdZoom0_ = 1;
    float holdRight_[3] = {1, 0, 0}, holdFwd_[3] = {0, 0, -1};
    int holdFrames_ = 0;
    void updateThumbHold();
    // H8: pointers hide while watching and the hands are still.
    double lastHandMove_ = 0;
    float lastAim_[2][6] = {};
    bool pointersIdle_ = false;
    float playerY_ = 0;
    // Hand tracking (XR_EXT_hand_tracking) for fingertip touch, microgestures (XR_META_hand_tracking_microgestures).
    bool handTrackingSupported_ = false, microgesturesSupported_ = false;
    XrHandTrackerEXT handTrackers_[2] = {XR_NULL_HANDLE, XR_NULL_HANDLE};
    PFN_xrCreateHandTrackerEXT xrCreateHandTrackerEXT_ = nullptr;
    PFN_xrDestroyHandTrackerEXT xrDestroyHandTrackerEXT_ = nullptr;
    PFN_xrLocateHandJointsEXT xrLocateHandJointsEXT_ = nullptr;
    XrAction gestureActions_[5] = {};
    // Hand mesh (XR_FB_hand_tracking_mesh), skinned on the CPU each frame.
    struct HandMesh {
        std::vector<float> bindPos, bindNormal;       // 3 per vertex
        std::vector<int16_t> blendIdx;                // 4 per vertex
        std::vector<float> blendW;                    // 4 per vertex
        std::vector<int16_t> indices;
        Mat4 invBind[XR_HAND_JOINT_COUNT_EXT];
        std::vector<float> skinned;                   // pos + normal interleaved
        GLuint vao = 0, vbo = 0, ibo = 0;
        bool ready = false;
    };
    HandMesh handMesh_[2];
    bool handMeshSupported_ = false;
    PFN_xrGetHandMeshFB xrGetHandMeshFB_ = nullptr;

    // ---- Performance (docs/DESIGN.md §8)
    bool foveationSupported_ = false, refreshSupported_ = false, perfSettingsSupported_ = false;
    bool layerSettingsSupported_ = false;
    PFN_xrCreateFoveationProfileFB xrCreateFoveationProfileFB_ = nullptr;
    PFN_xrDestroyFoveationProfileFB xrDestroyFoveationProfileFB_ = nullptr;
    PFN_xrUpdateSwapchainFB xrUpdateSwapchainFB_ = nullptr;
    PFN_xrEnumerateDisplayRefreshRatesFB xrEnumerateDisplayRefreshRatesFB_ = nullptr;
    PFN_xrRequestDisplayRefreshRateFB xrRequestDisplayRefreshRateFB_ = nullptr;
    PFN_xrPerfSettingsSetPerformanceLevelEXT xrPerfSettingsSetPerformanceLevelEXT_ = nullptr;
    std::vector<float> refreshRates_;
    float currentRefresh_ = 0;
    int appliedFoveation_ = -1;
    XrFoveationProfileFB foveationProfile_ = XR_NULL_HANDLE;
    int appliedHeavy_ = -1;
    void applyPerformance();
    // The web page as a compositor quad layer: sharpest text, sampled once by the compositor.
    XrSwapchain pageSwap_ = XR_NULL_HANDLE;
    std::vector<XrSwapchainImageOpenGLESKHR> pageSwapImages_;
    int pageSwapW_ = 0, pageSwapH_ = 0;
    GLuint pageSwapFbo_ = 0;
    bool pageSwapReady_ = false;
    jlong pageSwapTs_ = -2;
    bool pageLayerOn_ = false;  // this frame: page drawn by the compositor, eye buffer has a hole
    bool updatePageLayer();
    // GPU timer queries per stage and eye, ring of 4 frames.
    static constexpr int kStages = 5, kRing = 4;
    GLuint gpuQueries_[kRing][kStages][2] = {};
    bool gpuTimers_ = false;
    int gpuStage_ = -1, gpuEye_ = 0;
    uint32_t frameNo_ = 0;
    double gpuMs_[kStages] = {};
    double cpuLogicMs_ = 0, cpuRenderMs_ = 0;
    int perfFrames_ = 0, perfDrops_ = 0;
    XrTime lastDisplayTime_ = 0;
    double perfWindowStart_ = 0;
    void gpuMark(int stage, int eye);
    void gpuEnd();
    void collectGpu();
    void reportPerf(double nowSec, double periodMs);
    FloatPanel perfPanel_;
    float perfYaw_ = 0;
    float perfPos_[3] = {0, 0, 0};
    bool perfPlaced_ = false;
    void loadHandMesh(int hand);
    void skinHand(int hand);
    bool wasStreaming_ = false;
    // Gamepad (Touch controllers -> Xbox pad while streaming).
    XrAction stickAction_ = XR_NULL_HANDLE, squeezeAction_ = XR_NULL_HANDLE, menuAction_ = XR_NULL_HANDLE;
    XrAction aAction_ = XR_NULL_HANDLE, bAction_ = XR_NULL_HANDLE, xAction_ = XR_NULL_HANDLE, yAction_ = XR_NULL_HANDLE;
    XrAction stickClickAction_ = XR_NULL_HANDLE;
    void updateGamepad();
    PFN_xrPassthroughStartFB xrPassthroughStartFB_ = nullptr;
    PFN_xrPassthroughPauseFB xrPassthroughPauseFB_ = nullptr;
    Renderer renderer_;
    DepthStage depth_;
};
