#pragma once
#include <GLES3/gl3.h>

#include <array>
#include <vector>

#include "xmath.h"

struct Color {
    float r, g, b, a;  // linear RGB, straight (non-premultiplied) alpha
};

// All draw calls output premultiplied alpha; the projection layer is blended over passthrough.
class Renderer {
public:
    bool init();
    void destroy();

    // Called once per eye after binding the eye's framebuffer.
    void beginEye(const Mat4& viewProj, const float eyePos[3]);

    // Unit cube scaled by `model` (rays, debug).
    void drawBox(const Mat4& model, const Color& color);

    // Frosted-glass slab: rounded rectangle, front face at z=0, extends to z=-depth (window space, metres).
    void drawGlass(const Mat4& model, float width, float height, float radius, float depth, const Color& tint,
                   float opacity = 1.0f);

    // Flat rounded rectangle centred at the model origin in its XY plane.
    void drawRoundedQuad(const Mat4& model, float width, float height, float radius, const Color& color);

    // Same, sampling an external (SurfaceTexture) texture. texMatrix is SurfaceTexture.getTransformMatrix().
    void drawTexturedQuad(const Mat4& model, float width, float height, float radius, GLuint texOES,
                          const float texMatrix[16], float opacity);

    // Copies an external SurfaceTexture into the bound framebuffer (full viewport), unchanged.
    void blitExternal(GLuint texOES, const float texMatrix[16]);
    // Page -> compositor layer image (bound framebuffer, viewport set by the caller).
    void blitToLayer(GLuint tex2d, int w, int h, float radiusPx);
    // Clears a rounded rectangle to transparent so a compositor layer behind the eye buffer shows through.
    void drawHole(const Mat4& model, float w, float h, float radius);
    const Mat4& viewProj() const { return viewProj_; }
    const float* eye() const { return eye_; }
    // Cinema screen style for the textured/stereo quads drawn until endScreen(): curve radius (0 flat), this
    // quad's centre offset from the screen centre, edge feather (m), brightness.
    void beginScreen(float curveRadius, float curveX0, float feather, float bright);
    void endScreen();

    // Environment: sky around the eye (mode 0 = equirectangular panorama in panoTex, 1 = procedural night sky),
    // and a procedural valley with a floor at floorY.
    void drawSky(int mode, GLuint panoTex);
    void buildTerrain(float floorY);
    // VR180 / 360 video around the eye. format = VideoFormat (4..8), yaw = direction of the video's centre.
    void drawImmersive(GLuint tex, int format, int eyeIndex, float yaw, float pitch, float zoom);
    // Skinned hand mesh (world-space positions/normals in the bound VAO), translucent with a silhouette rim.
    void drawHand(GLuint vao, GLsizei indexCount);
    void drawTerrain();

    // Copies the page region (u0,v0)-(u1,v1) (top-left origin, 0..1) into the bound framebuffer, unscaled colour.
    void drawCrop(GLuint texOES, const float texMatrix[16], float u0, float v0, float u1, float v1);

    // Media region drawn flat with a per-eye depth-based horizontal resampling (Meta-style stereo photo).
    // shift: signed per-eye offset in media-width units at full depth range (+ for the left eye).
    // convergence: depth value (0..1) that lies exactly on the screen plane; nearer pops out, farther recedes.
    void drawStereoMedia(const Mat4& model, float width, float height, float radius, GLuint depthTex,
                         GLuint pageTex, const float texMatrix[16], const float uvRect[4], float shift,
                         float convergence, float lod, float gamma, float edge, const float pageClip[5]);

    // Environment the glass blurs: mode 2 = panorama texture (mipmapped), 3 = procedural sky, else none.
    void setEnvironment(int mode, GLuint panoTex) { envMode_ = mode; envPano_ = panoTex; }

private:
    struct GlassMesh {
        float width = 0, height = 0, radius = 0, depth = 0;
        GLuint vao = 0, vbo = 0, ibo = 0;
        GLsizei indexCount = 0;
    };
    const GlassMesh& glassMesh(float width, float height, float radius, float depth);
    void drawQuad(const Mat4& model, float width, float height, float radius, int mode, GLuint tex,
                  const float* texMatrix, const Color& color);

    Mat4 viewProj_ = Mat4::identity();
    float eye_[3] = {0, 0, 0};

    // Box
    GLuint boxProgram_ = 0, boxVao_ = 0, boxVbo_ = 0, boxIbo_ = 0;
    GLint boxMvp_ = -1, boxColor_ = -1;

    // Rounded quad (solid or external texture)
    GLuint quadProgram_ = 0, quadVao_ = 0, quadVbo_ = 0;
    static constexpr int kCurveCols = 64;
    GLuint curveVao_ = 0, curveVbo_ = 0;
    GLint quadCurve_ = -1, quadCurveX0_ = -1, quadFeather_ = -1, quadBright_ = -1;
    GLint stCurve_ = -1, stCurveX0_ = -1, stFeather_ = -1, stBright_ = -1;
    bool screen_ = false;
    float curve_ = 0, curveX0_ = 0, feather_ = 0, bright_ = 1;
    GLint quadMvp_ = -1, quadSize_ = -1, quadRadius_ = -1, quadColor_ = -1, quadMode_ = -1, quadTexMatrix_ = -1,
          quadTex_ = -1;

    // Glass
    GLuint glassProgram_ = 0;
    GLint glassMvp_ = -1, glassModel_ = -1, glassEye_ = -1, glassTint_ = -1, glassHalf_ = -1, glassOpacity_ = -1;
    std::vector<GlassMesh> glassMeshes_;  // cached per size

    // Crop
    GLuint cropProgram_ = 0;
    GLint cropTexMatrix_ = -1, cropRect_ = -1, cropTex_ = -1;

    // Blit / sky / terrain
    GLuint blitProgram_ = 0, skyProgram_ = 0, terrainProgram_ = 0, layerProgram_ = 0;
    GLint layerTex_ = -1, layerSize_ = -1, layerRadius_ = -1;
    GLint blitTexMatrix_ = -1, blitTex_ = -1;
    GLint skyMvp_ = -1, skyModel_ = -1, skyMode_ = -1, skyEye_ = -1, skyPano_ = -1;
    GLint terrainMvp_ = -1, terrainEye_ = -1;
    GLuint immersiveProgram_ = 0;
    GLint imPitch_ = -1, imZoom_ = -1;
    GLuint handProgram_ = 0;
    GLint handViewProj_ = -1, handEye_ = -1;
    GLint imTex_ = -1, imFormat_ = -1, imEye_ = -1, imYaw_ = -1, imEye3_ = -1, imMvp_ = -1, imModel_ = -1;
    GLuint terrainVao_ = 0, terrainVbo_ = 0, terrainIbo_ = 0;
    GLsizei terrainCount_ = 0;
    std::vector<std::array<float, 6>> pillars_;  // x, y, z, width, height, yaw

    // Stereo media
    GLuint stereoProgram_ = 0;
    GLint stMvp_ = -1, stSize_ = -1, stPage_ = -1, stDepth_ = -1, stTexMatrix_ = -1, stUv_ = -1, stShift_ = -1,
          stConv_ = -1, stRadius_ = -1, stLod_ = -1, stGamma_ = -1, stEdge_ = -1, stPageHalf_ = -1,
          stPageRadius_ = -1, stOffset_ = -1;
    GLint glassEnv_ = -1, glassPano_ = -1;
    int envMode_ = 0;
    GLuint envPano_ = 0;
};
