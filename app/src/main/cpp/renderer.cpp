#include "renderer.h"

#include <GLES2/gl2ext.h>
#include <android/log.h>

#include <cmath>
#include <vector>

#define LOG_TAG "DepthVideoPlayer"
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

// ---------------------------------------------------------------------------
// Shaders

const char* kBoxVs = R"(#version 300 es
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
uniform mat4 uMvp;
out float vShade;
void main() {
    vShade = 0.8 + 0.2 * dot(aNormal, normalize(vec3(0.3, 0.8, 0.5)));
    gl_Position = uMvp * vec4(aPos, 1.0);
}
)";

const char* kBoxFs = R"(#version 300 es
precision mediump float;
uniform vec4 uColor;
in float vShade;
out vec4 fragColor;
void main() {
    fragColor = vec4(uColor.rgb * vShade * uColor.a, uColor.a);
}
)";

const char* kQuadVs = R"(#version 300 es
layout(location = 0) in vec2 aPos;  // -0.5 .. 0.5
uniform mat4 uMvp;
uniform vec2 uSize;
uniform mat4 uTexMatrix;
uniform float uCurve;    // cinema screen: radius of the curve (m), 0 = flat
uniform float uCurveX0;  // this quad's centre, measured from the screen centre (m)
vec3 bend(vec2 p) {
    if (uCurve <= 0.0) return vec3(p, 0.0);
    float a = (uCurveX0 + p.x) / uCurve;  // arc length -> angle: edges wrap toward the viewer
    return vec3(uCurve * sin(a) - uCurveX0, p.y, uCurve * (1.0 - cos(a)));
}
out vec2 vLocal;
out vec2 vUv;
void main() {
    vLocal = aPos * uSize;
    vUv = (uTexMatrix * vec4(aPos + 0.5, 0.0, 1.0)).xy;
    gl_Position = uMvp * vec4(bend(vLocal), 1.0);
}
)";

const char* kQuadFs = R"(#version 300 es
precision highp float;
uniform sampler2D uTex;  // mipmapped copy of a SurfaceTexture (premultiplied, sRGB-encoded)
uniform int uMode;       // 0 solid, 1 texture, 2 hole (clears to transparent: a compositor layer shows through)
uniform vec4 uColor;     // solid: colour; texture: .a = opacity
uniform vec2 uSize;
uniform float uRadius;
uniform float uFeather;  // > 0: edges fade out over this many metres (3D cinema: a window into another world)
uniform float uBright;   // picture brightness
in vec2 vLocal;
in vec2 vUv;
out vec4 fragColor;

float sdRoundBox(vec2 p, vec2 b, float r) {
    vec2 q = abs(p) - b + r;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

void main() {
    float d = sdRoundBox(vLocal, uSize * 0.5, uRadius);
    float aa = max(fwidth(d), 1e-5);
    float cover = 1.0 - smoothstep(-aa, aa, d);
    if (uFeather > 0.0) cover *= smoothstep(0.0, uFeather, -d);
    if (cover <= 0.0) discard;
    if (uMode == 2) {
        fragColor = vec4(0.0, 0.0, 0.0, cover);  // blended with (ZERO, ONE_MINUS_SRC_ALPHA)
    } else if (uMode == 1) {
        vec4 t = texture(uTex, vUv);  // premultiplied, sRGB-encoded
        vec3 rgb = t.a > 0.0 ? t.rgb / t.a : vec3(0.0);
        rgb = pow(rgb, vec3(2.2)) * uBright;  // swapchain is sRGB: write linear values
        float a = t.a * uColor.a * cover;
        fragColor = vec4(rgb * a, a);
    } else {
        float a = uColor.a * cover;
        fragColor = vec4(uColor.rgb * a, a);
    }
}
)";

const char* kGlassVs = R"(#version 300 es
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
uniform mat4 uMvp;
uniform mat4 uModel;
out vec3 vWorld;
out vec3 vNormal;
out vec3 vLocal;
void main() {
    vLocal = aPos;
    vWorld = (uModel * vec4(aPos, 1.0)).xyz;
    vNormal = mat3(uModel) * aNormal;
    gl_Position = uMvp * vec4(aPos, 1.0);
}
)";

// Frosted glass. Body: a clean, even tint over a heavily blurred copy of what lies behind the panel (the
// panorama's low mip levels, or the procedural sky): real see-through blur at almost no cost, no noise.
// Passthrough cannot be sampled, so there it is a clean translucent tint. Edges: a polished bevel that
// catches a soft highlight on top and a thin bright rim.
const char* kGlassFs = R"(#version 300 es
precision highp float;
uniform vec3 uEye;
uniform vec4 uTint;
uniform float uOpacity;  // fades whole panels in and out
uniform vec2 uHalf;
uniform int uEnv;          // 0 passthrough/black (no backdrop), 2 panorama, 3 procedural sky
uniform sampler2D uPano;
in vec3 vWorld;
in vec3 vNormal;
in vec3 vLocal;
out vec4 fragColor;

vec3 skyAt(vec3 d) {  // stars-free version of the procedural sky: what a heavy blur of it looks like
    vec3 horizon = vec3(0.30, 0.18, 0.32), zenith = vec3(0.012, 0.016, 0.05);
    vec3 c = mix(horizon, zenith, pow(clamp(d.y, 0.0, 1.0), 0.45));
    return mix(c, vec3(0.06, 0.05, 0.09), smoothstep(0.0, -0.25, d.y));
}

void main() {
    vec3 n = normalize(vNormal);
    vec3 v = normalize(uEye - vWorld);
    float facing = clamp(dot(n, v), 0.0, 1.0);
    // Bevel = where the normal leaves the face direction (front face normal is exactly +z in window space).
    float bevel = 1.0 - smoothstep(0.92, 0.999, abs(n.z));
    vec3 l = normalize(vec3(-0.25, 0.9, 0.45));
    float spec = pow(max(dot(reflect(-l, n), v), 0.0), 40.0);
    float topLight = smoothstep(-uHalf.y, uHalf.y, vLocal.y);

    vec3 col = uTint.rgb;
    float a = uTint.a;
    if (uEnv == 2 || uEnv == 3) {
        vec3 dir = normalize(vWorld - uEye);
        vec3 bg = uEnv == 2
            ? pow(textureLod(uPano, vec2(atan(dir.x, -dir.z) / 6.2831853 + 0.5, acos(clamp(dir.y, -1.0, 1.0)) / 3.14159265), 6.5).rgb, vec3(2.2))
            : skyAt(dir);
        col = mix(bg, uTint.rgb, 0.55);  // frosted: blurred backdrop, softened by the tint
        a = 0.96;
    }
    col += 0.035 * topLight;                                // faint top-down sheen
    float rim = bevel * (0.18 + 0.55 * spec) + (1.0 - facing) * 0.05;
    col += vec3(rim);
    a = clamp(a + bevel * 0.35, 0.0, 1.0);
    fragColor = vec4(col * a, a) * uOpacity;
}
)";

// Crop: page region -> bound framebuffer (bottom row = bottom of the region).
const char* kCropVs = R"(#version 300 es
layout(location = 0) in vec2 aPos;  // -0.5 .. 0.5
uniform mat4 uTexMatrix;
uniform vec4 uRect;                 // u0, v0, u1, v1 (top-left origin)
out vec2 vUv;
void main() {
    vec2 st = aPos + 0.5;           // t = 0 at the bottom
    vec2 uv = vec2(mix(uRect.x, uRect.z, st.x), mix(uRect.w, uRect.y, st.y));
    vUv = (uTexMatrix * vec4(uv.x, 1.0 - uv.y, 0.0, 1.0)).xy;
    gl_Position = vec4(aPos * 2.0, 0.0, 1.0);
}
)";

const char* kCropFs = R"(#version 300 es
precision mediump float;
uniform sampler2D uTex;
in vec2 vUv;
out vec4 fragColor;
void main() { fragColor = vec4(texture(uTex, vUv).rgb, 1.0); }
)";

// Stereo photo (Meta-style 2D-to-3D): the media stays a flat quad on the page. Each eye samples the page
// with a horizontal offset proportional to depth (backward DIBR), so depth exists only as binocular
// disparity: correct from the front, and flat when seen from the side.
const char* kStereoVs = R"(#version 300 es
layout(location = 0) in vec2 aPos;  // -0.5 .. 0.5
uniform mat4 uMvp;
uniform vec2 uSize;
uniform float uCurve;    // cinema screen: radius of the curve (m), 0 = flat
uniform float uCurveX0;  // this quad's centre, measured from the screen centre (m)
vec3 bend(vec2 p) {
    if (uCurve <= 0.0) return vec3(p, 0.0);
    float a = (uCurveX0 + p.x) / uCurve;  // arc length -> angle: edges wrap toward the viewer
    return vec3(uCurve * sin(a) - uCurveX0, p.y, uCurve * (1.0 - cos(a)));
}
out vec2 vSt;                       // 0..1 over the media, t = 0 at the top
void main() {
    vSt = vec2(aPos.x + 0.5, 0.5 - aPos.y);
    gl_Position = uMvp * vec4(bend(aPos * uSize), 1.0);
}
)";

const char* kStereoFs = R"(#version 300 es
precision highp float;
uniform sampler2D uPage;
uniform sampler2D uDepth;
uniform mat4 uTexMatrix;
uniform vec4 uUv;          // media region on the page (u0, v0, u1, v1), top-left origin
uniform float uShift;      // signed per-eye shift at full depth range, in media-width units
uniform float uConv;       // depth value that sits exactly on the screen plane
uniform vec2 uSize;        // metres, for the rounded corners
uniform float uRadius;
uniform float uLod;        // depth smoothing (mip level)
uniform float uGamma;      // depth curve
uniform float uEdge;       // border fade width
uniform float uFeather;
uniform float uBright;
uniform vec2 uPageHalf;    // page half size (m): media is clipped to the page's rounded corners
uniform float uPageRadius;
uniform vec2 uOffset;      // media centre relative to the page centre (m)
in vec2 vSt;
out vec4 fragColor;

// Horizontal shift of the content at st for this eye; fades to zero near the border so nothing
// pokes out through the frame edge (window violation).
float shiftAt(vec2 st) {
    float d = pow(textureLod(uDepth, st, uLod).r, uGamma);
    float e = max(uEdge, 1e-3);
    float edge = smoothstep(0.0, e, st.x) * smoothstep(0.0, e, 1.0 - st.x)
               * smoothstep(0.0, e, st.y) * smoothstep(0.0, e, 1.0 - st.y);
    return uShift * (d - uConv) * edge;
}

float sdRoundBox(vec2 p, vec2 b, float r) {
    vec2 q = abs(p) - b + r;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

void main() {
    // Backward warp: find the source column s with s + shift(s) = x (fixed-point iteration).
    vec2 s = vSt;
    for (int i = 0; i < 9; ++i) s.x = vSt.x - shiftAt(s);  // more steps: strong 3D shifts converge too
    s = clamp(s, 0.0, 1.0);
    vec2 uv = vec2(mix(uUv.x, uUv.z, s.x), mix(uUv.y, uUv.w, s.y));
    vec2 tc = (uTexMatrix * vec4(uv.x, 1.0 - uv.y, 0.0, 1.0)).xy;
    vec3 rgb = pow(texture(uPage, tc).rgb, vec3(2.2));
    vec2 p = (vSt - 0.5) * uSize;
    float d = sdRoundBox(p, uSize * 0.5, uRadius);
    float aa = max(fwidth(d), 1e-5);
    float cover = 1.0 - smoothstep(-aa, aa, d);
    float dp = sdRoundBox(p + uOffset, uPageHalf, uPageRadius);
    cover *= 1.0 - smoothstep(-aa, aa, dp);
    if (uFeather > 0.0) cover *= smoothstep(0.0, uFeather, -dp);
    if (cover <= 0.0) discard;
    rgb *= uBright;
    fragColor = vec4(rgb * cover, cover);
}
)";

// Blit: SurfaceTexture (external) -> regular 2D texture, so it can be mipmapped (sharp, alias-free text).
const char* kBlitVs = R"(#version 300 es
layout(location = 0) in vec2 aPos;
uniform mat4 uTexMatrix;
out vec2 vUv;
void main() {
    vUv = (uTexMatrix * vec4(aPos + 0.5, 0.0, 1.0)).xy;
    gl_Position = vec4(aPos * 2.0, 0.0, 1.0);
}
)";
const char* kBlitFs = R"(#version 300 es
#extension GL_OES_EGL_image_external_essl3 : require
precision mediump float;
uniform samplerExternalOES uTex;
in vec2 vUv;
out vec4 fragColor;
void main() { fragColor = texture(uTex, vUv); }
)";

// Copy of the page into a compositor-layer swapchain (sRGB): rounded corners in alpha, premultiplied linear output.
const char* kLayerVs = R"(#version 300 es
layout(location = 0) in vec2 aPos;
out vec2 vUv;
void main() {
    vUv = aPos + 0.5;  // same orientation as the page copy (already flipped upright when it was made)
    gl_Position = vec4(aPos * 2.0, 0.0, 1.0);
}
)";
const char* kLayerFs = R"(#version 300 es
precision highp float;
uniform sampler2D uTex;
uniform vec2 uSize;     // pixels
uniform float uRadius;  // pixels
in vec2 vUv;
out vec4 fragColor;
void main() {
    vec2 p = (vUv - 0.5) * uSize;
    vec2 q = abs(p) - uSize * 0.5 + uRadius;
    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - uRadius;
    float cover = clamp(0.5 - d, 0.0, 1.0);
    vec4 t = textureLod(uTex, vUv, 0.0);
    vec3 rgb = t.a > 0.0 ? t.rgb / t.a : vec3(0.0);
    float a = t.a * cover;
    fragColor = vec4(pow(rgb, vec3(2.2)) * a, a);
}
)";

// Sky: a cube around the eye; colour from the view direction (panorama photo or procedural sky).
const char* kSkyVs = R"(#version 300 es
layout(location = 0) in vec3 aPos;
uniform mat4 uMvp;
uniform mat4 uModel;
out vec3 vWorld;
void main() {
    vWorld = (uModel * vec4(aPos, 1.0)).xyz;
    gl_Position = uMvp * vec4(aPos, 1.0);
}
)";
const char* kSkyFs = R"(#version 300 es
precision highp float;
uniform sampler2D uPano;
uniform int uMode;      // 0 panorama (equirectangular), 1 procedural night sky
uniform vec3 uEye;
in vec3 vWorld;
out vec4 fragColor;
float hash(vec3 p) { return fract(sin(dot(p, vec3(127.1, 311.7, 74.7))) * 43758.5453); }
void main() {
    vec3 d = normalize(vWorld - uEye);
    vec3 col;
    if (uMode == 0) {
        vec2 uv = vec2(atan(d.x, -d.z) / 6.2831853 + 0.5, acos(clamp(d.y, -1.0, 1.0)) / 3.14159265);
        col = pow(textureLod(uPano, uv, 0.0).rgb, vec3(2.2));
    } else {
        float h = d.y;
        vec3 horizon = vec3(0.30, 0.18, 0.32), zenith = vec3(0.012, 0.016, 0.05);
        col = mix(horizon, zenith, pow(clamp(h, 0.0, 1.0), 0.45));
        col = mix(col, vec3(0.02, 0.015, 0.03), smoothstep(0.0, -0.2, h));
        // Moon glow and stars.
        vec3 moon = normalize(vec3(-0.45, 0.35, -0.82));
        float m = max(dot(d, moon), 0.0);
        col += vec3(0.9, 0.85, 0.75) * (smoothstep(0.9993, 0.9996, m) + 0.06 * pow(m, 64.0));
        vec3 cell = floor(d * 260.0);
        float s = hash(cell);
        float twinkle = step(0.9965, s) * smoothstep(0.0, 0.15, h) * (0.5 + 0.5 * hash(cell + 7.0));
        col += vec3(twinkle);
    }
    fragColor = vec4(col, 1.0);
}
)";

// Terrain: vertex-coloured, lit, with distance fog and a glowing grid on the flat floor.
const char* kTerrainVs = R"(#version 300 es
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec3 aColor;
uniform mat4 uMvp;
out vec3 vPos;
out vec3 vNormal;
out vec3 vColor;
void main() {
    vPos = aPos; vNormal = aNormal; vColor = aColor;
    gl_Position = uMvp * vec4(aPos, 1.0);
}
)";
const char* kTerrainFs = R"(#version 300 es
precision highp float;
uniform vec3 uEye;
in vec3 vPos;
in vec3 vNormal;
in vec3 vColor;
out vec4 fragColor;
void main() {
    vec3 n = normalize(vNormal);
    float lit = 0.35 + 0.65 * max(dot(n, normalize(vec3(-0.45, 0.35, -0.82))), 0.0);
    vec3 col = vColor * lit;
    // Floor grid (1 m), fading with distance.
    vec2 g = abs(fract(vPos.xz + 0.5) - 0.5) / fwidth(vPos.xz);
    float line = 1.0 - clamp(min(g.x, g.y), 0.0, 1.0);
    float r = length(vPos.xz);
    col += vec3(0.25, 0.45, 1.0) * line * 0.35 * (1.0 - smoothstep(4.0, 14.0, r)) * step(n.y, 2.0) * smoothstep(0.98, 1.0, n.y);
    float fog = 1.0 - exp(-length(vPos - uEye) * 0.018);
    col = mix(col, vec3(0.30, 0.18, 0.32), fog);
    fragColor = vec4(col, 1.0);
}
)";

// Immersive video (VR180 / 360): the cinema-mode video texture wrapped around the eye as an equirectangular
// sphere. Stereo formats give each eye its half of the frame.
const char* kImmersiveFs = R"(#version 300 es
precision highp float;
uniform sampler2D uTex;
uniform int uFormat;    // 4 VR180 SBS, 5 360 mono, 6 360 TB, 7 360 SBS, 8 VR180 TB
uniform int uEye;       // 0 left, 1 right
uniform float uYaw;     // video centre direction (window yaw + user rotation)
uniform float uPitch;   // user tilt
uniform float uZoom;    // > 1 magnifies
uniform vec3 uEye3;
in vec3 vWorld;
out vec4 fragColor;
void main() {
    vec3 d = normalize(vWorld - uEye3);
    float c = cos(uYaw), s = sin(uYaw);
    d = vec3(c * d.x - s * d.z, d.y, s * d.x + c * d.z);   // into the video frame: window direction -> -z
    float cp = cos(uPitch), sp = sin(uPitch);
    d = vec3(d.x, cp * d.y + sp * d.z, -sp * d.y + cp * d.z);
    float lon = atan(d.x, -d.z) / uZoom;                    // 0 = towards the window
    float lat = asin(clamp(d.y, -1.0, 1.0)) / uZoom;
    bool hemi = uFormat == 4 || uFormat == 8;
    float u = hemi ? lon / 3.14159265 + 0.5 : lon / 6.2831853 + 0.5;
    float v = lat / 3.14159265 + 0.5;                       // v = 1 at the top of the frame
    if (hemi && (u < 0.0 || u > 1.0)) { fragColor = vec4(0.0, 0.0, 0.0, 1.0); return; }
    if (uFormat == 4 || uFormat == 7) u = u * 0.5 + 0.5 * float(uEye);
    if (uFormat == 6 || uFormat == 8) v = v * 0.5 + 0.5 * float(1 - uEye);   // top half = left eye
    vec3 col = pow(textureLod(uTex, vec2(u, v), 0.0).rgb, vec3(2.2));
    float edge = hemi ? smoothstep(0.0, 0.01, min(u, 1.0 - u) * (uFormat == 4 ? 2.0 : 1.0)) : 1.0;
    fragColor = vec4(col * edge, 1.0);
}
)";

// Hand: skinned mesh in world space, drawn as translucent glass with a bright silhouette rim.
const char* kHandVs = R"(#version 300 es
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
uniform mat4 uViewProj;
out vec3 vWorld;
out vec3 vNormal;
void main() {
    vWorld = aPos;
    vNormal = aNormal;
    gl_Position = uViewProj * vec4(aPos, 1.0);
}
)";
const char* kHandFs = R"(#version 300 es
precision highp float;
uniform vec3 uEye;
in vec3 vWorld;
in vec3 vNormal;
out vec4 fragColor;
void main() {
    vec3 n = normalize(vNormal);
    vec3 v = normalize(uEye - vWorld);
    float rim = pow(1.0 - abs(dot(n, v)), 2.2);
    float a = 0.10 + 0.70 * rim;
    vec3 col = mix(vec3(0.75, 0.82, 0.95), vec3(1.0), rim);
    fragColor = vec4(col * a, a);
}
)";

GLuint compile(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        LOGE("Shader compile failed: %s", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

GLuint link(const char* vsSrc, const char* fsSrc) {
    GLuint vs = compile(GL_VERTEX_SHADER, vsSrc);
    GLuint fs = compile(GL_FRAGMENT_SHADER, fsSrc);
    if (!vs || !fs) return 0;
    GLuint p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glLinkProgram(p);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        LOGE("Program link failed: %s", log);
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

const float kIdentity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

}  // namespace

GLuint linkProgram(const char* vs, const char* fs) { return link(vs, fs); }

bool Renderer::init() {
    boxProgram_ = link(kBoxVs, kBoxFs);
    quadProgram_ = link(kQuadVs, kQuadFs);
    glassProgram_ = link(kGlassVs, kGlassFs);
    cropProgram_ = link(kCropVs, kCropFs);
    stereoProgram_ = link(kStereoVs, kStereoFs);
    blitProgram_ = link(kBlitVs, kBlitFs);
    layerProgram_ = link(kLayerVs, kLayerFs);
    if (!layerProgram_) return false;
    layerTex_ = glGetUniformLocation(layerProgram_, "uTex");
    layerSize_ = glGetUniformLocation(layerProgram_, "uSize");
    layerRadius_ = glGetUniformLocation(layerProgram_, "uRadius");
    skyProgram_ = link(kSkyVs, kSkyFs);
    terrainProgram_ = link(kTerrainVs, kTerrainFs);
    handProgram_ = link(kHandVs, kHandFs);
    if (!handProgram_) return false;
    handViewProj_ = glGetUniformLocation(handProgram_, "uViewProj");
    handEye_ = glGetUniformLocation(handProgram_, "uEye");
    immersiveProgram_ = link(kSkyVs, kImmersiveFs);
    if (!immersiveProgram_) return false;
    imTex_ = glGetUniformLocation(immersiveProgram_, "uTex");
    imFormat_ = glGetUniformLocation(immersiveProgram_, "uFormat");
    imEye_ = glGetUniformLocation(immersiveProgram_, "uEye");
    imYaw_ = glGetUniformLocation(immersiveProgram_, "uYaw");
    imPitch_ = glGetUniformLocation(immersiveProgram_, "uPitch");
    imZoom_ = glGetUniformLocation(immersiveProgram_, "uZoom");
    imEye3_ = glGetUniformLocation(immersiveProgram_, "uEye3");
    imMvp_ = glGetUniformLocation(immersiveProgram_, "uMvp");
    imModel_ = glGetUniformLocation(immersiveProgram_, "uModel");
    if (!boxProgram_ || !quadProgram_ || !glassProgram_ || !cropProgram_ || !stereoProgram_ || !blitProgram_ ||
        !skyProgram_ || !terrainProgram_)
        return false;
    blitTexMatrix_ = glGetUniformLocation(blitProgram_, "uTexMatrix");
    blitTex_ = glGetUniformLocation(blitProgram_, "uTex");
    skyMvp_ = glGetUniformLocation(skyProgram_, "uMvp");
    skyModel_ = glGetUniformLocation(skyProgram_, "uModel");
    skyMode_ = glGetUniformLocation(skyProgram_, "uMode");
    skyEye_ = glGetUniformLocation(skyProgram_, "uEye");
    skyPano_ = glGetUniformLocation(skyProgram_, "uPano");
    terrainMvp_ = glGetUniformLocation(terrainProgram_, "uMvp");
    terrainEye_ = glGetUniformLocation(terrainProgram_, "uEye");

    cropTexMatrix_ = glGetUniformLocation(cropProgram_, "uTexMatrix");
    cropRect_ = glGetUniformLocation(cropProgram_, "uRect");
    cropTex_ = glGetUniformLocation(cropProgram_, "uTex");
    stMvp_ = glGetUniformLocation(stereoProgram_, "uMvp");
    stSize_ = glGetUniformLocation(stereoProgram_, "uSize");
    stPage_ = glGetUniformLocation(stereoProgram_, "uPage");
    stDepth_ = glGetUniformLocation(stereoProgram_, "uDepth");
    stTexMatrix_ = glGetUniformLocation(stereoProgram_, "uTexMatrix");
    stUv_ = glGetUniformLocation(stereoProgram_, "uUv");
    stShift_ = glGetUniformLocation(stereoProgram_, "uShift");
    stConv_ = glGetUniformLocation(stereoProgram_, "uConv");
    stRadius_ = glGetUniformLocation(stereoProgram_, "uRadius");
    stLod_ = glGetUniformLocation(stereoProgram_, "uLod");
    stGamma_ = glGetUniformLocation(stereoProgram_, "uGamma");
    stEdge_ = glGetUniformLocation(stereoProgram_, "uEdge");

    boxMvp_ = glGetUniformLocation(boxProgram_, "uMvp");
    boxColor_ = glGetUniformLocation(boxProgram_, "uColor");
    quadMvp_ = glGetUniformLocation(quadProgram_, "uMvp");
    quadSize_ = glGetUniformLocation(quadProgram_, "uSize");
    quadRadius_ = glGetUniformLocation(quadProgram_, "uRadius");
    quadColor_ = glGetUniformLocation(quadProgram_, "uColor");
    quadCurve_ = glGetUniformLocation(quadProgram_, "uCurve");
    quadCurveX0_ = glGetUniformLocation(quadProgram_, "uCurveX0");
    quadFeather_ = glGetUniformLocation(quadProgram_, "uFeather");
    quadBright_ = glGetUniformLocation(quadProgram_, "uBright");
    quadMode_ = glGetUniformLocation(quadProgram_, "uMode");
    quadTexMatrix_ = glGetUniformLocation(quadProgram_, "uTexMatrix");
    quadTex_ = glGetUniformLocation(quadProgram_, "uTex");
    glassMvp_ = glGetUniformLocation(glassProgram_, "uMvp");
    glassModel_ = glGetUniformLocation(glassProgram_, "uModel");
    glassEye_ = glGetUniformLocation(glassProgram_, "uEye");
    glassTint_ = glGetUniformLocation(glassProgram_, "uTint");
    glassOpacity_ = glGetUniformLocation(glassProgram_, "uOpacity");
    glassHalf_ = glGetUniformLocation(glassProgram_, "uHalf");
    glassEnv_ = glGetUniformLocation(glassProgram_, "uEnv");
    glassPano_ = glGetUniformLocation(glassProgram_, "uPano");
    stPageHalf_ = glGetUniformLocation(stereoProgram_, "uPageHalf");
    stCurve_ = glGetUniformLocation(stereoProgram_, "uCurve");
    stCurveX0_ = glGetUniformLocation(stereoProgram_, "uCurveX0");
    stFeather_ = glGetUniformLocation(stereoProgram_, "uFeather");
    stBright_ = glGetUniformLocation(stereoProgram_, "uBright");
    stPageRadius_ = glGetUniformLocation(stereoProgram_, "uPageRadius");
    stOffset_ = glGetUniformLocation(stereoProgram_, "uOffset");

    // Unit cube (-0.5..0.5), 4 vertices per face with normals.
    const float v[] = {
        0.5f,-0.5f,-0.5f, 1,0,0,  0.5f, 0.5f,-0.5f, 1,0,0,  0.5f, 0.5f, 0.5f, 1,0,0,  0.5f,-0.5f, 0.5f, 1,0,0,
        -0.5f,-0.5f, 0.5f, -1,0,0, -0.5f, 0.5f, 0.5f, -1,0,0, -0.5f, 0.5f,-0.5f, -1,0,0, -0.5f,-0.5f,-0.5f, -1,0,0,
        -0.5f, 0.5f,-0.5f, 0,1,0, -0.5f, 0.5f, 0.5f, 0,1,0,  0.5f, 0.5f, 0.5f, 0,1,0,  0.5f, 0.5f,-0.5f, 0,1,0,
        -0.5f,-0.5f, 0.5f, 0,-1,0, -0.5f,-0.5f,-0.5f, 0,-1,0,  0.5f,-0.5f,-0.5f, 0,-1,0,  0.5f,-0.5f, 0.5f, 0,-1,0,
        -0.5f,-0.5f, 0.5f, 0,0,1,  0.5f,-0.5f, 0.5f, 0,0,1,  0.5f, 0.5f, 0.5f, 0,0,1, -0.5f, 0.5f, 0.5f, 0,0,1,
        0.5f,-0.5f,-0.5f, 0,0,-1, -0.5f,-0.5f,-0.5f, 0,0,-1, -0.5f, 0.5f,-0.5f, 0,0,-1,  0.5f, 0.5f,-0.5f, 0,0,-1,
    };
    unsigned short idx[36];
    for (int f = 0; f < 6; ++f) {
        unsigned short b = f * 4;
        unsigned short* o = idx + f * 6;
        o[0] = b; o[1] = b + 1; o[2] = b + 2; o[3] = b; o[4] = b + 2; o[5] = b + 3;
    }
    glGenVertexArrays(1, &boxVao_);
    glBindVertexArray(boxVao_);
    glGenBuffers(1, &boxVbo_);
    glBindBuffer(GL_ARRAY_BUFFER, boxVbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, GL_STATIC_DRAW);
    glGenBuffers(1, &boxIbo_);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, boxIbo_);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(idx), idx, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)(3 * sizeof(float)));

    const float quad[] = {-0.5f, -0.5f, 0.5f, -0.5f, -0.5f, 0.5f, 0.5f, 0.5f};
    glGenVertexArrays(1, &quadVao_);
    glBindVertexArray(quadVao_);
    glGenBuffers(1, &quadVbo_);
    glBindBuffer(GL_ARRAY_BUFFER, quadVbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), (void*)0);
    // The same quad cut into 64 columns, so the cinema screen can bend.
    {
        float strip[(kCurveCols + 1) * 4];
        for (int i = 0; i <= kCurveCols; ++i) {
            const float x = -0.5f + float(i) / kCurveCols;
            strip[i * 4 + 0] = x; strip[i * 4 + 1] = -0.5f;
            strip[i * 4 + 2] = x; strip[i * 4 + 3] = 0.5f;
        }
        glGenVertexArrays(1, &curveVao_);
        glBindVertexArray(curveVao_);
        glGenBuffers(1, &curveVbo_);
        glBindBuffer(GL_ARRAY_BUFFER, curveVbo_);
        glBufferData(GL_ARRAY_BUFFER, sizeof(strip), strip, GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), (void*)0);
    }
    glBindVertexArray(0);
    return true;
}

void Renderer::beginScreen(float curveRadius, float curveX0, float feather, float bright) {
    screen_ = true;
    curve_ = curveRadius; curveX0_ = curveX0; feather_ = feather; bright_ = bright;
}

void Renderer::endScreen() { screen_ = false; }

void Renderer::destroy() {
    GLuint buffers[] = {boxVbo_, boxIbo_, quadVbo_};
    glDeleteBuffers(3, buffers);
    GLuint vaos[] = {boxVao_, quadVao_};
    glDeleteVertexArrays(2, vaos);
    for (auto& m : glassMeshes_) {
        glDeleteBuffers(1, &m.vbo);
        glDeleteBuffers(1, &m.ibo);
        glDeleteVertexArrays(1, &m.vao);
    }
    glassMeshes_.clear();
    glDeleteProgram(boxProgram_);
    glDeleteProgram(quadProgram_);
    glDeleteProgram(glassProgram_);
    glDeleteProgram(cropProgram_);
    glDeleteProgram(stereoProgram_);
    glDeleteProgram(blitProgram_);
    glDeleteProgram(skyProgram_);
    glDeleteProgram(terrainProgram_);
    if (terrainVao_) {
        glDeleteVertexArrays(1, &terrainVao_);
        glDeleteBuffers(1, &terrainVbo_);
        glDeleteBuffers(1, &terrainIbo_);
    }
}

void Renderer::beginEye(const Mat4& viewProj, const float eyePos[3]) {
    viewProj_ = viewProj;
    eye_[0] = eyePos[0];
    eye_[1] = eyePos[1];
    eye_[2] = eyePos[2];
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);  // premultiplied
}

void Renderer::drawBox(const Mat4& model, const Color& c) {
    glUseProgram(boxProgram_);
    glBindVertexArray(boxVao_);
    Mat4 mvp = viewProj_ * model;
    glUniformMatrix4fv(boxMvp_, 1, GL_FALSE, mvp.m);
    glUniform4f(boxColor_, c.r, c.g, c.b, c.a);
    glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
}

void Renderer::drawRoundedQuad(const Mat4& model, float w, float h, float radius, const Color& color) {
    drawQuad(model, w, h, radius, 0, 0, kIdentity, color);
}

void Renderer::drawHole(const Mat4& model, float w, float h, float radius) {
    glBlendFunc(GL_ZERO, GL_ONE_MINUS_SRC_ALPHA);
    drawQuad(model, w, h, radius, 2, 0, kIdentity, {0, 0, 0, 1});
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
}

void Renderer::blitToLayer(GLuint tex2d, int w, int h, float radiusPx) {
    glUseProgram(layerProgram_);
    glBindVertexArray(quadVao_);
    glUniform2f(layerSize_, (float)w, (float)h);
    glUniform1f(layerRadius_, radiusPx);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex2d);
    glUniform1i(layerTex_, 0);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void Renderer::drawTexturedQuad(const Mat4& model, float w, float h, float radius, GLuint tex,
                                const float texMatrix[16], float opacity) {
    drawQuad(model, w, h, radius, 1, tex, texMatrix, {1, 1, 1, opacity});
}

void Renderer::drawQuad(const Mat4& model, float w, float h, float radius, int mode, GLuint tex,
                        const float* texMatrix, const Color& c) {
    glUseProgram(quadProgram_);
    const bool bent = screen_ && curve_ > 0;
    glBindVertexArray(bent ? curveVao_ : quadVao_);
    glUniform1f(quadCurve_, bent ? curve_ : 0.0f);
    glUniform1f(quadCurveX0_, screen_ ? curveX0_ : 0.0f);
    glUniform1f(quadFeather_, screen_ ? feather_ : 0.0f);
    glUniform1f(quadBright_, screen_ ? bright_ : 1.0f);
    Mat4 mvp = viewProj_ * model;
    glUniformMatrix4fv(quadMvp_, 1, GL_FALSE, mvp.m);
    glUniform2f(quadSize_, w, h);
    glUniform1f(quadRadius_, radius);
    glUniform4f(quadColor_, c.r, c.g, c.b, c.a);
    glUniform1i(quadMode_, mode);
    glUniformMatrix4fv(quadTexMatrix_, 1, GL_FALSE, texMatrix);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex);
    glUniform1i(quadTex_, 0);
    glDisable(GL_CULL_FACE);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, bent ? (kCurveCols + 1) * 2 : 4);
    glEnable(GL_CULL_FACE);
}

// Rounded slab with a quarter-round bevel on front and back edges (after formosa-vr PanelGeometry).
const Renderer::GlassMesh& Renderer::glassMesh(float w, float h, float radius, float depth) {
    for (const auto& m : glassMeshes_)
        if (m.width == w && m.height == h && m.radius == radius && m.depth == depth) return m;
    GlassMesh glass_;
    const int kCornerSteps = 10;         // vertices per corner arc
    const int kRing = kCornerSteps * 4;  // vertices per ring
    const int kRows = 12;                // 6 rows front bevel, 6 rows back bevel
    const float bevel = std::fmin(0.004f, depth * 0.4f);
    const float kPi = 3.14159265f;

    std::vector<float> verts;
    std::vector<unsigned short> idx;
    auto push = [&](float x, float y, float z, float nx, float ny, float nz) {
        verts.insert(verts.end(), {x, y, z, nx, ny, nz});
    };

    for (int row = 0; row < kRows; ++row) {
        // phi: 0 = facing front (+z) ... pi/2 = facing outward ... pi = facing back.
        const bool front = row < kRows / 2;
        const int k = front ? row : row - kRows / 2;
        const float phi = (front ? 0.0f : kPi * 0.5f) + (kPi * 0.5f) * k / (kRows / 2 - 1);
        const float zc = front ? -bevel : -(depth - bevel);
        for (int j = 0; j < kRing; ++j) {
            const int corner = j / kCornerSteps;
            const float a = (corner + (j % kCornerSteps) / float(kCornerSteps - 1)) * kPi * 0.5f;
            const float ox = std::cos(a), oy = std::sin(a);
            const float cx = (corner == 0 || corner == 3 ? 1.0f : -1.0f) * (w * 0.5f - radius);
            const float cy = (corner < 2 ? 1.0f : -1.0f) * (h * 0.5f - radius);
            const float s = std::sin(phi), c = std::cos(phi);
            const float rOut = radius - bevel + bevel * s;
            push(cx + ox * rOut, cy + oy * rOut, zc + bevel * c, ox * s, oy * s, c);
            if (row > 0) {
                const unsigned short A = (row - 1) * kRing + j, B = (row - 1) * kRing + (j + 1) % kRing;
                const unsigned short C = row * kRing + (j + 1) % kRing, D = row * kRing + j;
                idx.insert(idx.end(), {A, D, C, A, C, B});
            }
        }
    }
    // Caps.
    const unsigned short frontCenter = verts.size() / 6;
    push(0, 0, 0, 0, 0, 1);
    const unsigned short backCenter = verts.size() / 6;
    push(0, 0, -depth, 0, 0, -1);
    const unsigned short lastRow = (kRows - 1) * kRing;
    for (int j = 0; j < kRing; ++j) {
        const unsigned short a = j, b = (j + 1) % kRing;
        idx.insert(idx.end(), {frontCenter, a, b});
        idx.insert(idx.end(), {backCenter, (unsigned short)(lastRow + b), (unsigned short)(lastRow + a)});
    }

    glGenVertexArrays(1, &glass_.vao);
    glBindVertexArray(glass_.vao);
    glGenBuffers(1, &glass_.vbo);
    glBindBuffer(GL_ARRAY_BUFFER, glass_.vbo);
    glBufferData(GL_ARRAY_BUFFER, verts.size() * sizeof(float), verts.data(), GL_STATIC_DRAW);
    glGenBuffers(1, &glass_.ibo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, glass_.ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, idx.size() * sizeof(unsigned short), idx.data(), GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)(3 * sizeof(float)));
    glBindVertexArray(0);
    glass_.width = w;
    glass_.height = h;
    glass_.radius = radius;
    glass_.depth = depth;
    glass_.indexCount = (GLsizei)idx.size();
    glassMeshes_.push_back(glass_);
    return glassMeshes_.back();
}

void Renderer::drawGlass(const Mat4& model, float w, float h, float radius, float depth, const Color& tint,
                         float opacity) {
    const GlassMesh& glass = glassMesh(w, h, radius, depth);
    glUseProgram(glassProgram_);
    glBindVertexArray(glass.vao);
    Mat4 mvp = viewProj_ * model;
    glUniformMatrix4fv(glassMvp_, 1, GL_FALSE, mvp.m);
    glUniformMatrix4fv(glassModel_, 1, GL_FALSE, model.m);
    glUniform3f(glassEye_, eye_[0], eye_[1], eye_[2]);
    glUniform4f(glassTint_, tint.r, tint.g, tint.b, tint.a);
    glUniform1f(glassOpacity_, opacity);
    glUniform2f(glassHalf_, w * 0.5f, h * 0.5f);
    glUniform1i(glassEnv_, envMode_ == 2 && envPano_ ? 2 : envMode_ == 3 ? 3 : 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, envPano_);
    glUniform1i(glassPano_, 0);
    glDrawElements(GL_TRIANGLES, glass.indexCount, GL_UNSIGNED_SHORT, nullptr);
}

void Renderer::drawCrop(GLuint texOES, const float texMatrix[16], float u0, float v0, float u1, float v1) {
    glUseProgram(cropProgram_);
    glBindVertexArray(quadVao_);
    glUniformMatrix4fv(cropTexMatrix_, 1, GL_FALSE, texMatrix);
    glUniform4f(cropRect_, u0, v0, u1, v1);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texOES);
    glUniform1i(cropTex_, 0);
    glDisable(GL_CULL_FACE);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glEnable(GL_CULL_FACE);
}

void Renderer::drawStereoMedia(const Mat4& model, float w, float h, float radius, GLuint depthTex,
                               GLuint pageTex, const float texMatrix[16], const float uvRect[4], float shift,
                               float convergence, float lod, float gamma, float edge, const float pageClip[5]) {
    glUseProgram(stereoProgram_);
    const bool bent = screen_ && curve_ > 0;
    glBindVertexArray(bent ? curveVao_ : quadVao_);
    glUniform1f(stCurve_, bent ? curve_ : 0.0f);
    glUniform1f(stCurveX0_, screen_ ? curveX0_ : 0.0f);
    glUniform1f(stFeather_, screen_ ? feather_ : 0.0f);
    glUniform1f(stBright_, screen_ ? bright_ : 1.0f);
    Mat4 mvp = viewProj_ * model;
    glUniformMatrix4fv(stMvp_, 1, GL_FALSE, mvp.m);
    glUniform2f(stSize_, w, h);
    glUniform1f(stRadius_, radius);
    glUniformMatrix4fv(stTexMatrix_, 1, GL_FALSE, texMatrix);
    glUniform4f(stUv_, uvRect[0], uvRect[1], uvRect[2], uvRect[3]);
    glUniform1f(stShift_, shift);
    glUniform1f(stConv_, convergence);
    glUniform1f(stLod_, lod);
    glUniform1f(stGamma_, gamma);
    glUniform1f(stEdge_, edge);
    glUniform2f(stPageHalf_, pageClip[0], pageClip[1]);
    glUniform1f(stPageRadius_, pageClip[2]);
    glUniform2f(stOffset_, pageClip[3], pageClip[4]);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, pageTex);
    glUniform1i(stPage_, 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, depthTex);
    glUniform1i(stDepth_, 1);
    glDisable(GL_CULL_FACE);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, bent ? (kCurveCols + 1) * 2 : 4);
    glEnable(GL_CULL_FACE);
    glActiveTexture(GL_TEXTURE0);
}

void Renderer::blitExternal(GLuint texOES, const float texMatrix[16]) {
    glUseProgram(blitProgram_);
    glBindVertexArray(quadVao_);
    glUniformMatrix4fv(blitTexMatrix_, 1, GL_FALSE, texMatrix);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, texOES);
    glUniform1i(blitTex_, 0);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, 0);
}

void Renderer::drawSky(int mode, GLuint panoTex) {
    glUseProgram(skyProgram_);
    glBindVertexArray(boxVao_);
    const Mat4 model = Mat4::translation(eye_[0], eye_[1], eye_[2]) * Mat4::scale(60, 60, 60);
    const Mat4 mvp = viewProj_ * model;
    glUniformMatrix4fv(skyMvp_, 1, GL_FALSE, mvp.m);
    glUniformMatrix4fv(skyModel_, 1, GL_FALSE, model.m);
    glUniform1i(skyMode_, mode);
    glUniform3f(skyEye_, eye_[0], eye_[1], eye_[2]);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, panoTex);
    glUniform1i(skyPano_, 0);
    glDisable(GL_CULL_FACE);  // we are inside the cube
    glDepthMask(GL_FALSE);
    glDisable(GL_BLEND);
    glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
    glDepthMask(GL_TRUE);
    glEnable(GL_BLEND);
    glEnable(GL_CULL_FACE);
}

namespace {
float hash2(float x, float y) {
    float h = std::sin(x * 127.1f + y * 311.7f) * 43758.5453f;
    return h - std::floor(h);
}
float vnoise(float x, float y) {
    float ix = std::floor(x), iy = std::floor(y), fx = x - ix, fy = y - iy;
    fx = fx * fx * (3 - 2 * fx);
    fy = fy * fy * (3 - 2 * fy);
    float a = hash2(ix, iy), b = hash2(ix + 1, iy), c = hash2(ix, iy + 1), d = hash2(ix + 1, iy + 1);
    return (a + (b - a) * fx) * (1 - fy) + (c + (d - c) * fx) * fy;
}
float fbm(float x, float y) {
    float s = 0, a = 0.5f;
    for (int i = 0; i < 5; ++i) { s += a * vnoise(x, y); x *= 2.03f; y *= 2.03f; a *= 0.5f; }
    return s;
}
}  // namespace

// Procedural valley: flat floor around the user, rising into a ring of ridged mountains, plus crystal pillars.
void Renderer::buildTerrain(float floorY) {
    const int kRings = 90, kSegs = 160;
    const float kRadius = 90.0f, kPi = 3.14159265f;
    auto height = [&](float x, float z) {
        const float r = std::sqrt(x * x + z * z);
        const float rise = std::fmin(std::fmax((r - 9.0f) / 30.0f, 0.0f), 1.0f);
        const float ridge = 1.0f - std::fabs(fbm(x * 0.035f, z * 0.035f) * 2 - 1);
        return floorY + rise * rise * (6.0f + 26.0f * ridge * ridge) + (r > 9 ? 0.4f * fbm(x * 0.3f, z * 0.3f) : 0.0f);
    };
    std::vector<float> v;
    std::vector<unsigned short> idx;
    for (int i = 0; i <= kRings; ++i) {
        const float r = kRadius * std::pow(i / float(kRings), 1.7f);
        for (int j = 0; j < kSegs; ++j) {
            const float a = 2 * kPi * j / kSegs;
            const float x = r * std::cos(a), z = r * std::sin(a);
            const float y = height(x, z);
            const float e = 0.25f;
            float nx = height(x - e, z) - height(x + e, z), nz = height(x, z - e) - height(x, z + e), ny = 2 * e;
            const float nl = std::sqrt(nx * nx + ny * ny + nz * nz);
            nx /= nl; ny /= nl; nz /= nl;
            const float t = std::fmin(std::fmax((y - floorY) / 25.0f, 0.0f), 1.0f);
            const float cr = 0.07f + 0.25f * t, cg = 0.07f + 0.20f * t, cb = 0.12f + 0.25f * t;
            const float snow = std::fmax(0.0f, (t - 0.7f) * 3.0f);
            v.insert(v.end(), {x, y, z, nx, ny, nz, cr + snow * 0.5f, cg + snow * 0.5f, cb + snow * 0.5f});
            if (i > 0) {
                const unsigned short A = (i - 1) * kSegs + j, B = (i - 1) * kSegs + (j + 1) % kSegs;
                const unsigned short C = i * kSegs + (j + 1) % kSegs, D = i * kSegs + j;
                idx.insert(idx.end(), {A, B, C, A, C, D});
            }
        }
    }
    terrainCount_ = (GLsizei)idx.size();
    glGenVertexArrays(1, &terrainVao_);
    glBindVertexArray(terrainVao_);
    glGenBuffers(1, &terrainVbo_);
    glBindBuffer(GL_ARRAY_BUFFER, terrainVbo_);
    glBufferData(GL_ARRAY_BUFFER, v.size() * sizeof(float), v.data(), GL_STATIC_DRAW);
    glGenBuffers(1, &terrainIbo_);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, terrainIbo_);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, idx.size() * sizeof(unsigned short), idx.data(), GL_STATIC_DRAW);
    for (int a = 0; a < 3; ++a) {
        glEnableVertexAttribArray(a);
        glVertexAttribPointer(a, 3, GL_FLOAT, GL_FALSE, 9 * sizeof(float), (void*)(a * 3 * sizeof(float)));
    }
    glBindVertexArray(0);

    // Crystal pillars scattered around the floor, 4..16 m away, never in front of the default window.
    pillars_.clear();
    for (int k = 0; k < 40 && pillars_.size() < 18; ++k) {
        const float a = 2 * kPi * hash2(k, 1.3f), r = 4.0f + 12.0f * hash2(k, 7.1f);
        const float x = r * std::cos(a), z = r * std::sin(a);
        if (z < 0 && std::fabs(x) < 3.0f) continue;
        const float hgt = 0.6f + 3.5f * hash2(k, 3.7f);
        pillars_.push_back({x, floorY + hgt * 0.5f, z, 0.25f + 0.35f * hash2(k, 9.9f), hgt, a});
    }
}

void Renderer::drawTerrain() {
    if (!terrainVao_) return;
    glUseProgram(terrainProgram_);
    glBindVertexArray(terrainVao_);
    glUniformMatrix4fv(terrainMvp_, 1, GL_FALSE, viewProj_.m);
    glUniform3f(terrainEye_, eye_[0], eye_[1], eye_[2]);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDrawElements(GL_TRIANGLES, terrainCount_, GL_UNSIGNED_SHORT, nullptr);
    glEnable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    for (const auto& p : pillars_)
        drawBox(Mat4::translation(p[0], p[1], p[2]) * Mat4::rotationY(p[5]) * Mat4::scale(p[3], p[4], p[3]),
                {0.35f, 0.55f, 1.0f, 1.0f});
}

void Renderer::drawImmersive(GLuint tex, int format, int eyeIndex, float yaw, float pitch, float zoom) {
    glUseProgram(immersiveProgram_);
    glBindVertexArray(boxVao_);
    const Mat4 model = Mat4::translation(eye_[0], eye_[1], eye_[2]) * Mat4::scale(50, 50, 50);
    const Mat4 mvp = viewProj_ * model;
    glUniformMatrix4fv(imMvp_, 1, GL_FALSE, mvp.m);
    glUniformMatrix4fv(imModel_, 1, GL_FALSE, model.m);
    glUniform1i(imFormat_, format);
    glUniform1i(imEye_, eyeIndex);
    glUniform1f(imYaw_, yaw);
    glUniform1f(imPitch_, pitch);
    glUniform1f(imZoom_, zoom);
    glUniform3f(imEye3_, eye_[0], eye_[1], eye_[2]);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex);
    glUniform1i(imTex_, 0);
    glDisable(GL_CULL_FACE);
    glDepthMask(GL_FALSE);
    glDisable(GL_BLEND);
    glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr);
    glDepthMask(GL_TRUE);
    glEnable(GL_BLEND);
    glEnable(GL_CULL_FACE);
}

void Renderer::drawHand(GLuint vao, GLsizei indexCount) {
    glUseProgram(handProgram_);
    glBindVertexArray(vao);
    glUniformMatrix4fv(handViewProj_, 1, GL_FALSE, viewProj_.m);
    glUniform3f(handEye_, eye_[0], eye_[1], eye_[2]);
    glDisable(GL_CULL_FACE);
    glDepthMask(GL_FALSE);
    glDrawElements(GL_TRIANGLES, indexCount, GL_UNSIGNED_SHORT, nullptr);
    glDepthMask(GL_TRUE);
    glEnable(GL_CULL_FACE);
    glBindVertexArray(0);
}
