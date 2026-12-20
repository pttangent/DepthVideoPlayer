#pragma once

#include <jni.h>
#include <GLES3/gl3.h>

#include <cstdint>
#include <vector>

#include "renderer.h"

// Live stereo tuning (from the page's controls).
struct StereoParams {
    // Defaults tuned in the headset: the whole scene sits behind the panel (no pop-out), soft depth.
    float strength = 0.7f;     // multiplier on the base disparity
    float convergence = 1.0f;  // depth value on the screen plane (higher = more of the scene behind the panel)
    float smooth = 4.0f;       // mip LOD bias when sampling depth
    float curve = 1.5f;        // gamma on depth (>1 compresses the nearest range)
    float edge = 0.02f;        // border fade width, fraction of the media size
};

// One visible <img>/<video> on the page and its latest depth map.
struct MediaItem {
    int id = 0;
    bool video = false;
    bool playing = false;
    float x = 0, y = 0, w = 0, h = 0;  // page pixels, top-left origin, clamped to the page
    GLuint depthTex = 0;
    bool hasDepth = false;
    float submittedW = 0, submittedH = 0;
    double lastSubmit = -1;
};

// Bridges the page's media list and the depth engine (Kotlin) to the renderer.
// setMedia/depthResult may be called from any thread; everything else runs on the render thread.
class DepthStage {
public:
    static constexpr int kInputW = 350, kInputH = 196;  // model input (DepthEngine.W/H), multiples of 14

    bool init(JNIEnv* env);
    void destroy(JNIEnv* env);

    // Per frame, GL context current.
    void update(JNIEnv* env, jclass activity, jmethodID submit, Renderer& renderer, GLuint pageTex,
                const float pageMatrix[16], int pagePxW, int pagePxH, double nowSeconds);

    const std::vector<MediaItem>& items() const { return items_; }

    static void setMedia(const float* data, int count);
    // Desktop stream: one full-frame video item replaces the page's media while on.
    static void setStreamOverride(bool on, int width, int height);
    static constexpr int kStreamId = 7;
    static void setStereo(const StereoParams& p);
    static StereoParams stereo();
    static void depthIdle();
    static void depthResult(int id, const uint8_t* depth, int width, int height);

private:
    void applyMedia(int pagePxW, int pagePxH);
    void applyResults();
    void deliver(JNIEnv* env, jclass activity, jmethodID method);
    bool submit(JNIEnv* env, jclass activity, jmethodID method, Renderer& renderer, GLuint pageTex,
                const float pageMatrix[16], int pagePxW, int pagePxH, MediaItem& item, double now);

    std::vector<MediaItem> items_;
    GLuint fbo_ = 0, colorTex_ = 0;
    std::vector<uint8_t> pixels_;
    jobject buffer_ = nullptr;  // direct ByteBuffer over pixels_, global ref
    size_t roundRobin_ = 0;
    GLuint pbo_ = 0;
    bool pending_ = false, pendingVideo_ = false;
    int pendingId_ = 0;
};
