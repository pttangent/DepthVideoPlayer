#include "depth_stage.h"

#include <android/log.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>

#define LOG_TAG "DepthVideoPlayer"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

struct DepthResult {
    std::vector<uint8_t> data;
    int width = 0, height = 0;
};

std::mutex gMutex;
std::vector<float> gMedia;  // 7 floats per item
bool gMediaDirty = false;
std::map<int, DepthResult> gResults;
std::atomic<bool> gBusy{false};
std::atomic<double> gBusySince{0};
StereoParams gStereo;
bool gOverride = false;
int gOverrideW = 0, gOverrideH = 0;

double monotonicSeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

}  // namespace

void DepthStage::setMedia(const float* data, int count) {
    std::lock_guard<std::mutex> lock(gMutex);
    gMedia.assign(data, data + count * 7);
    if (!gOverride) gMediaDirty = true;
}

void DepthStage::setStreamOverride(bool on, int width, int height) {
    std::lock_guard<std::mutex> lock(gMutex);
    if (on == gOverride && width == gOverrideW && height == gOverrideH) return;
    gOverride = on;
    gOverrideW = width;
    gOverrideH = height;
    gMediaDirty = true;
}

void DepthStage::setStereo(const StereoParams& p) {
    std::lock_guard<std::mutex> lock(gMutex);
    gStereo = p;
}

StereoParams DepthStage::stereo() {
    std::lock_guard<std::mutex> lock(gMutex);
    return gStereo;
}

void DepthStage::depthIdle() { gBusy = false; }

void DepthStage::depthResult(int id, const uint8_t* depth, int width, int height) {
    {
        std::lock_guard<std::mutex> lock(gMutex);
        DepthResult& r = gResults[id];
        r.data.assign(depth, depth + width * height);
        r.width = width;
        r.height = height;
    }
    gBusy = false;
}

bool DepthStage::init(JNIEnv* env) {
    glGenTextures(1, &colorTex_);
    glBindTexture(GL_TEXTURE_2D, colorTex_);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, kInputW, kInputH);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glGenFramebuffers(1, &fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colorTex_, 0);
    const bool ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (!ok) {
        LOGE("Depth crop framebuffer incomplete");
        return false;
    }
    pixels_.resize(kInputW * kInputH * 4);
    glGenBuffers(1, &pbo_);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo_);
    glBufferData(GL_PIXEL_PACK_BUFFER, (GLsizeiptr)pixels_.size(), nullptr, GL_STREAM_READ);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    jobject buf = env->NewDirectByteBuffer(pixels_.data(), (jlong)pixels_.size());
    buffer_ = env->NewGlobalRef(buf);
    env->DeleteLocalRef(buf);
    return true;
}

void DepthStage::destroy(JNIEnv* env) {
    for (auto& it : items_)
        if (it.depthTex) glDeleteTextures(1, &it.depthTex);
    items_.clear();
    if (fbo_) glDeleteFramebuffers(1, &fbo_);
    if (colorTex_) glDeleteTextures(1, &colorTex_);
    fbo_ = colorTex_ = 0;
    if (buffer_ && env) env->DeleteGlobalRef(buffer_);
    buffer_ = nullptr;
}

void DepthStage::applyMedia(int pagePxW, int pagePxH) {
    std::vector<float> media;
    {
        std::lock_guard<std::mutex> lock(gMutex);
        if (!gMediaDirty) return;
        if (gOverride) {
            media = {(float)kStreamId, 1, 1, 0, 0, (float)gOverrideW, (float)gOverrideH};
        } else {
            media = gMedia;
        }
        gMediaDirty = false;
    }
    std::vector<MediaItem> next;
    for (size_t i = 0; i + 6 < media.size(); i += 7) {
        const int id = (int)media[i];
        float x0 = std::max(media[i + 3], 0.0f), y0 = std::max(media[i + 4], 0.0f);
        float x1 = std::min(media[i + 3] + media[i + 5], (float)pagePxW);
        float y1 = std::min(media[i + 4] + media[i + 6], (float)pagePxH);
        if (x1 - x0 < 32 || y1 - y0 < 32) continue;
        MediaItem item;
        auto old = std::find_if(items_.begin(), items_.end(), [&](const MediaItem& m) { return m.id == id; });
        if (old != items_.end()) {
            item = *old;
            old->depthTex = 0;  // ownership moves to `item`
        }
        item.id = id;
        item.video = media[i + 1] > 0.5f;
        item.playing = media[i + 2] > 0.5f;
        item.x = x0; item.y = y0; item.w = x1 - x0; item.h = y1 - y0;
        next.push_back(item);
    }
    for (auto& it : items_)
        if (it.depthTex) glDeleteTextures(1, &it.depthTex);
    items_.swap(next);
    int videos = 0, playing = 0, withDepth = 0;
    for (const auto& it : items_) {
        videos += it.video;
        playing += it.playing;
        withDepth += it.hasDepth;
    }
    LOGI("Media: %zu visible (%d video, %d playing), %d with depth", items_.size(), videos, playing, withDepth);
}

void DepthStage::applyResults() {
    std::map<int, DepthResult> results;
    {
        std::lock_guard<std::mutex> lock(gMutex);
        results.swap(gResults);
    }
    for (auto& [id, r] : results) {
        auto it = std::find_if(items_.begin(), items_.end(), [&](const MediaItem& m) { return m.id == id; });
        if (it == items_.end()) continue;
        if (!it->depthTex) {
            glGenTextures(1, &it->depthTex);
            glBindTexture(GL_TEXTURE_2D, it->depthTex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        glBindTexture(GL_TEXTURE_2D, it->depthTex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, r.width, r.height, 0, GL_RED, GL_UNSIGNED_BYTE, r.data.data());
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glGenerateMipmap(GL_TEXTURE_2D);  // mip levels = the "depth smoothing" control
        it->hasDepth = true;
    }
    glBindTexture(GL_TEXTURE_2D, 0);
}

void DepthStage::update(JNIEnv* env, jclass activity, jmethodID method, Renderer& renderer, GLuint pageTex,
                        const float pageMatrix[16], int pagePxW, int pagePxH, double now) {
    applyMedia(pagePxW, pagePxH);
    applyResults();
    if (pending_) {
        deliver(env, activity, method);
        return;
    }
    if (items_.empty()) return;

    // A lost result (inference error) must not stall the queue forever.
    if (gBusy && monotonicSeconds() - gBusySince.load() > 3.0) gBusy = false;
    if (gBusy) return;

    // 1) Anything without depth yet. 2) Rects whose size changed (scrolled into view, resized).
    // 3) Playing videos, round robin.
    MediaItem* pick = nullptr;
    for (auto& it : items_)
        if (!it.hasDepth && (it.lastSubmit < 0 || now - it.lastSubmit > 3.0)) { pick = &it; break; }
    if (!pick) {
        for (auto& it : items_) {
            if (std::fabs(it.w - it.submittedW) > 0.03f * it.w || std::fabs(it.h - it.submittedH) > 0.03f * it.h) {
                pick = &it;
                break;
            }
        }
    }
    if (!pick) {
        for (size_t k = 0; k < items_.size(); ++k) {
            MediaItem& it = items_[(roundRobin_ + k) % items_.size()];
            if (it.video && it.playing) {
                pick = &it;
                roundRobin_ = (roundRobin_ + k + 1) % items_.size();
                break;
            }
        }
    }
    if (pick) submit(env, activity, method, renderer, pageTex, pageMatrix, pagePxW, pagePxH, *pick, now);
}

bool DepthStage::submit(JNIEnv* env, jclass activity, jmethodID method, Renderer& renderer, GLuint pageTex,
                        const float pageMatrix[16], int pagePxW, int pagePxH, MediaItem& item, double now) {
    GLint prevFbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glViewport(0, 0, kInputW, kInputH);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    renderer.drawCrop(pageTex, pageMatrix, item.x / pagePxW, item.y / pagePxH, (item.x + item.w) / pagePxW,
                      (item.y + item.h) / pagePxH);
    // Asynchronous readback into a pixel buffer: mapped next frame, so the render thread never waits on the GPU.
    glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo_);
    glReadPixels(0, 0, kInputW, kInputH, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, prevFbo);
    gBusySince = monotonicSeconds();
    gBusy = true;
    pending_ = true;
    pendingId_ = item.id;
    pendingVideo_ = item.video;
    item.submittedW = item.w;
    item.submittedH = item.h;
    item.lastSubmit = now;
    return true;
}

void DepthStage::deliver(JNIEnv* env, jclass activity, jmethodID method) {
    pending_ = false;
    glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo_);
    void* p = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, (GLsizeiptr)pixels_.size(), GL_MAP_READ_BIT);
    if (p) {
        std::memcpy(pixels_.data(), p, pixels_.size());
        glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    if (!p) { gBusy = false; return; }
    const jboolean accepted =
        env->CallStaticBooleanMethod(activity, method, (jint)pendingId_, buffer_, (jint)kInputW, (jint)kInputH,
                                    (jboolean)pendingVideo_);
    if (env->ExceptionCheck()) {
        env->ExceptionDescribe();
        env->ExceptionClear();
    }
    if (!accepted) {
        gBusy = false;  // engine still loading or busy: let the item be picked again
        for (auto& it : items_)
            if (it.id == pendingId_) { it.submittedW = 0; it.lastSubmit = -1; }
    }
}

// ---------------------------------------------------------------------------
// JNI entry points (com.depthvideo.NativeBridge)

extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeSetMedia(JNIEnv* env, jclass,
                                                                                  jfloatArray data, jint count) {
    std::vector<float> buf((size_t)count * 7);
    if (count > 0) env->GetFloatArrayRegion(data, 0, count * 7, buf.data());
    DepthStage::setMedia(buf.data(), count);
}

extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeSetStereo(JNIEnv*, jclass, jfloat strength,
                                                                                   jfloat convergence, jfloat smooth,
                                                                                   jfloat curve, jfloat edge) {
    StereoParams p;
    p.strength = std::clamp((float)strength, 0.0f, 4.0f);
    p.convergence = std::clamp((float)convergence, 0.0f, 1.0f);
    p.smooth = std::clamp((float)smooth, 0.0f, 6.0f);
    p.curve = std::clamp((float)curve, 0.2f, 4.0f);
    p.edge = std::clamp((float)edge, 0.0f, 0.3f);
    DepthStage::setStereo(p);
}

extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeDepthIdle(JNIEnv*, jclass) {
    DepthStage::depthIdle();
}

extern "C" JNIEXPORT void JNICALL Java_com_depthvideo_NativeBridge_nativeDepthResult(JNIEnv* env, jclass, jint id,
                                                                                     jbyteArray depth, jint width,
                                                                                     jint height) {
    std::vector<uint8_t> buf((size_t)width * height);
    env->GetByteArrayRegion(depth, 0, width * height, reinterpret_cast<jbyte*>(buf.data()));
    DepthStage::depthResult(id, buf.data(), width, height);
}
