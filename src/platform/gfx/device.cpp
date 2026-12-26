// device.cpp - the OpenGL 3.3 core backend (see device.h). New platform code.
#include "platform/gfx/device.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include "platform/cell/videoout.h"
#include "platform/config.h"
#include "platform/gfx/cg_program.h"
#include "platform/gfx/gl.h"
#include "platform/gfx/gpuprof.h"
#include "platform/gfx/mesh.h"
#include "platform/gfx/perf.h"
#include "platform/gfx/png.h"
#include "platform/gfx/texture_transcode.h"
#include "platform/gfx/touch_overlay.h"
#include "platform/log.h"
#include "platform/net/coop_session.h"
#include "platform/sdl/app.h"

using namespace dotd::gfx::gl;

namespace dotd::gfx {

namespace {
// The internal target: g_baseWidth x g_baseHeight is the size the game knows (InternalWidth / InternalHeight: the
// PS3's 1280x720, or the game's size for --resolution, device.h ScreenSize), g_pixelBaseWidth x g_pixelBaseHeight its
// pixels at the resolution scale 1, g_width x g_height its pixels now (fewer under a resolution scale,
// SetResolutionScale).
ScreenSize g_screen;  // ConfigureScreen
int g_width = 0;
int g_height = 0;
int g_baseWidth = 1280;
int g_baseHeight = 720;
int g_pixelBaseWidth = 1280;
int g_pixelBaseHeight = 720;
int g_pixelLimit = 0;  // the most pixels per side the driver makes (Init; 0: not known yet)
float g_scale = 1.0f;
GLuint g_fbo = 0;
GLuint g_colorTex = 0;
GLuint g_depthRb = 0;
// Anti-aliasing (SetAntialiasing). With samples, the internal target and every target sharing its depth buffer draw into a
// multisampled surface of their own (g_msFbo / RenderTarget::msFbo: a colour render buffer and the internal depth buffer,
// which then has as many samples), and the colour is resolved into the target's texture (its frame buffer then holds
// only the texture) before anything reads it: a pass sampling the target (RenderTargetTexture), the present, a
// screenshot. "Dirty": drawn into since the last resolve (BindCurrent).
int g_msaaWanted = 0;    // the samples asked for (0 / 2 / 4 / 8 / 16)
int g_msaaSamples = 0;   // the samples the surfaces have (0: none; the targets' own frame buffers are drawn into)
int g_maxMsaaSamples = 0;
bool g_msaaRenderToTex = false;  // GL_EXT_multisampled_render_to_texture (in-tile MSAA, zero resolve blit/RAM spill)
bool g_directFbo0Allowed = false;       // DOTD_DIRECT_FBO0 (default on on Android): render Target 0 straight into FBO 0
bool g_directFbo0 = false;              // true for the current frame when 1:1 native fullscreen, no FXAA, gamma == 1.0
bool g_fbo0InvalidatedThisFrame = false;// invalidated FBO 0 color+depth+stencil on first bind this frame
bool g_sceneDepthWritten = false;       // true once an offscreen screenShift==0 target writes g_depthRb, cleared by Target 0 depth clear
bool g_discardSceneDepthAllowed = false;// DOTD_DISCARD_SCENE_DEPTH (default on on Android): invalidate 73.7 MB 4x MSAA depth before unbinding scene FBO
bool g_capPostFxCopyAllowed = false;    // DOTD_CAP_POSTFX_COPY (default on on Android): cap pure-2D screenShift==0 post-FX copies (m_spaSharedRasters[0]) at base 720p
bool g_blitCopyAllowed = false;         // DOTD_BLIT_COPY (default off on Android): hardware glBlitFramebuffer for 1:1 fullscreen render-target copies
GLuint g_blitReadFbo = 0;               // single-sampled read FBO (GLES 3.0 forbids Y-flipped blits from multisampled FBOs)
GLuint g_blitReadTex = 0;
bool g_vrsSupported = false;            // GL_QCOM_shading_rate (Adreno hardware VRS)
uint32_t g_particleVrsRate = GL_SHADING_RATE_1X1_PIXELS_QCOM;  // DOTD_PARTICLE_VRS: 0/1x1, 2x1, 1x2, 2x2
uint32_t g_shadingRate = GL_SHADING_RATE_1X1_PIXELS_QCOM;      // shadowed current GL shading rate
int g_needSceneDepthFrames = 0;         // >0 when Stage 16 distortion recently read g_depthRb (keeps depth intact)
GLuint g_msFbo = 0;      // the internal target's multisampled surface
GLuint g_msColor = 0;
bool g_msDirty = false;
bool g_fxaa = false;     // FXAA on the 3D picture (AntialiasScene)
// Alpha-to-coverage under MSAA (SetAlphaToCoverage): a draw with an alpha test of the "greater" or "less" kind and no
// blending takes its samples' coverage from the alpha, sharpened in the shader to the test's edge, instead of discarding
// below the reference: cut-out leaves and grass get MSAA's smooth edges with the alpha test's shape. Decided per draw by
// SetAlphaTest / DrawPrimitive (g_coverageNext), set in GL by ApplyAlphaCoverage just before the draw call.
bool g_alphaToCoverage = true;
bool g_coverageNext = false;
int8_t g_coverageOn = -1;  // GL_SAMPLE_ALPHA_TO_COVERAGE as last set (-1: not known)
GLuint g_fxaaProgram = 0;
GLint g_fxaaTex = -1;
GLint g_fxaaTexel = -1;
GLuint g_fxaaTempTex = 0;  // FXAA without samples: the pass's output, copied back into the internal target
GLuint g_fxaaTempFbo = 0;
int g_fxaaTempWidth = 0;
int g_fxaaTempHeight = 0;
GLuint g_whiteTex = 0;
GLuint g_quadProgram = 0;
GLint g_quadRect = -1;
GLint g_quadColor = -1;
GLint g_quadTex = -1;
GLuint g_blitProgram = 0;
GLint g_blitGamma = -1;
GLint g_blitTex = -1;
GLint g_blitTaps = -1;
GLint g_blitTapStep = -1;
int g_blitTapsSet = 1;  // the present filter's uniforms as last set (a new program has 0 = one tap)
float g_blitTapStepSet[2] = {0.0f, 0.0f};
GLuint g_vao = 0;  // attribute-less draws (quads, blit)
bool g_ready = false;
bool g_s3tc = false;
std::atomic<bool> g_transcodeAstc{false};
std::atomic<bool> g_astcBench{false};  // TranscodeDxtToAstc (device.h): set by Init, read by the loader thread
uint32_t g_frames = 0;

// The immediate-geometry program.
GLuint g_imProgram = 0;
GLint g_imViewProj = -1;
GLint g_imModel = -1;
GLint g_imColorScale = -1;
GLint g_imTex = -1;
GLint g_imUseTex = -1;
GLint g_imAlphaTest = -1;  // x: function (Compare, 7 = off), y: reference
GLuint g_imVao = 0;
GLuint g_imVbo = 0;
GLuint g_imIbo = 0;
GLuint g_imBoundVbo = 0;
GLuint g_imBoundIbo = 0;
size_t g_imAttribOffset = 0;

// Persistent-mapped coherent ring buffers (GL_EXT_buffer_storage / GL 4.4) for zero-allocation per-frame streaming draws.
// Both VBO and IBO rings advance on one shared slice/fence per frame (1 fence/frame, placed before SwapWindow and outside
// perf::BeginQuery/EndQuery so GPU timer queries stay unperturbed).
constexpr int kRingSlices = 4;
int g_ringSlice = 0;
GLsync g_ringFences[kRingSlices] = {};

struct PersistentRing {
    GLenum target = 0;
    GLuint buffer = 0;
    uint8_t* mapped = nullptr;
    size_t sliceSize = 0;
    size_t cursor = 0;

    bool Init(GLenum bufTarget, size_t perSliceBytes) {
        if (gl::glBufferStorageEXT == nullptr || gl::glMapBufferRange == nullptr ||
            gl::glFenceSync == nullptr || gl::glClientWaitSync == nullptr || gl::glDeleteSync == nullptr) {
            return false;
        }
        target = bufTarget;
        sliceSize = perSliceBytes;
        const size_t total = sliceSize * kRingSlices;
        glGenBuffers(1, &buffer);
        glBindBuffer(target, buffer);
        const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT_EXT | GL_MAP_COHERENT_BIT_EXT;
        gl::glBufferStorageEXT(target, static_cast<GLsizeiptr>(total), nullptr, flags);
        void* ptr = gl::glMapBufferRange(target, 0, static_cast<GLsizeiptr>(total), flags);
        glBindBuffer(target, 0);
        if (ptr == nullptr) {
            glDeleteBuffers(1, &buffer);
            buffer = 0;
            return false;
        }
        mapped = static_cast<uint8_t*>(ptr);
        cursor = 0;
        return true;
    }

    void* Alloc(size_t bytes, size_t align, size_t* outOffset) {
        if (mapped == nullptr || bytes == 0) return nullptr;
        const size_t a = align > 0 ? align : 1;
        const size_t aligned = ((cursor + a - 1) / a) * a;
        if (aligned + bytes > sliceSize) return nullptr;
        const size_t totalOffset = static_cast<size_t>(g_ringSlice) * sliceSize + aligned;
        cursor = aligned + bytes;
        *outOffset = totalOffset;
        return mapped + totalOffset;
    }

    void Destroy() {
        if (buffer != 0) glDeleteBuffers(1, &buffer);
        buffer = 0;
        mapped = nullptr;
        sliceSize = 0;
        cursor = 0;
    }
};
PersistentRing g_vboRing;
PersistentRing g_iboRing;

void DestroyRings() {
    for (GLsync& f : g_ringFences) {
        if (f != nullptr && gl::glDeleteSync != nullptr) gl::glDeleteSync(f);
        f = nullptr;
    }
    g_ringSlice = 0;
    g_vboRing.Destroy();
    g_iboRing.Destroy();
}

void FenceRingSlice() {
    if (g_vboRing.mapped == nullptr) return;
    if (g_vboRing.cursor == 0 && g_iboRing.cursor == 0) return;
    if (g_ringFences[g_ringSlice] != nullptr) {
        gl::glDeleteSync(g_ringFences[g_ringSlice]);
        g_ringFences[g_ringSlice] = nullptr;
    }
    g_ringFences[g_ringSlice] = gl::glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
}

void AdvanceRingSlice() {
    if (g_vboRing.mapped == nullptr) return;
    g_ringSlice = (g_ringSlice + 1) % kRingSlices;
    g_vboRing.cursor = 0;
    g_iboRing.cursor = 0;
    GLsync f = g_ringFences[g_ringSlice];
    if (f != nullptr) {
        if (gl::glClientWaitSync(f, 0, 0) == GL_TIMEOUT_EXPIRED) {
            gl::glClientWaitSync(f, GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ULL);
        }
        gl::glDeleteSync(f);
        g_ringFences[g_ringSlice] = nullptr;
    }
}
float g_viewProj[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

// Render targets (device.h): index + 1 is the id; a destroyed slot has fbo 0.
struct RenderTarget {
    GLuint fbo = 0;
    GLuint texture = 0;
    int width = 0;   // pixels
    int height = 0;
    // k when the target was asked for at the game's size >> k (ScreenShiftOf): its pixels are the internal target's >> k,
    // and follow the resolution scale; 0 shares the internal depth buffer. -1: any other size, its pixels as asked.
    int screenShift = -1;
    // Screen shift 0 under multisampling: the surface draws and clears go to, resolved into `texture` before it is read.
    // Created lazily once the target receives a 3D mesh draw or depth clear/test, so pure 2D copy targets
    // (such as CKPBuffer's bloom copy m_spaSharedRasters[0]) never allocate or resolve a 4x MSAA surface.
    GLuint msFbo = 0;
    GLuint msColor = 0;
    bool msDirty = false;
    bool msaaImplicit = false;  // attached via glFramebufferTexture2DMultisampleEXT
    bool needsFullRes = false;  // promoted to full g_width x g_height once target uses depth or 3D meshes
    bool needsMsaa = false;
    bool msaaFailed = false;
};

// A render target's screen shift (RenderTarget::screenShift) from the size the game asks for: the screen itself and
// the post effects' rasters, CameraContext_RecreateFrameBuffers_maybe's quarter (width / 4) and CKPBuffer's half,
// quarter and eighth (width >> k).
int ScreenShiftOf(int width, int height) {
    for (int k = 0; k <= 3; ++k) {
        if (width == (g_baseWidth >> k) && height == (g_baseHeight >> k)) return k;
    }
    return -1;
}

// Pixels for a screen-relative render target (shift 0 = full scene copy/DOF at full resolution;
// shift 1..3 = 1/2, 1/4, 1/8 Gaussian blur/bloom post-FX buffers). On Android, cap shift >= 1 (and pure-2D
// shift 0 post-FX copy targets like m_spaSharedRasters[0] when capAtBase is true) at base 720p (g_baseWidth >> shift),
// while shrinking naturally below 720p when fullW < g_baseWidth.
void TargetPixelsForShift(int shift, int fullW, int fullH, int* outW, int* outH, bool capAtBase = false) {
    int w = std::max(1, fullW >> shift);
    int h = std::max(1, fullH >> shift);
#ifdef __ANDROID__
    if (shift >= 1 || (shift == 0 && capAtBase && g_capPostFxCopyAllowed)) {
        w = std::min(w, std::max(1, g_baseWidth >> shift));
        h = std::min(h, std::max(1, g_baseHeight >> shift));
    }
#else
    if (shift == 0 && capAtBase && g_capPostFxCopyAllowed) {
        w = std::min(w, std::max(1, g_baseWidth));
        h = std::min(h, std::max(1, g_baseHeight));
    }
#endif
    *outW = w;
    *outH = h;
}

// The pixels of the internal target at the scale `scale` (rounded, at least 1).
void ScaledPixels(float scale, int* width, int* height) {
    *width = std::max(1, static_cast<int>(g_pixelBaseWidth * scale + 0.5f));
    *height = std::max(1, static_cast<int>(g_pixelBaseHeight * scale + 0.5f));
}

// Pixels the driver cannot make (a texture or render buffer side above its limit, g_pixelLimit): the largest picture of
// the same aspect it can.
void FitPixelsToLimit(int* width, int* height) {
    const int side = std::max(*width, *height);
    if (g_pixelLimit <= 0 || side <= g_pixelLimit) return;
    const double fit = static_cast<double>(g_pixelLimit) / side;
    const int w = std::max(1, static_cast<int>(*width * fit)), h = std::max(1, static_cast<int>(*height * fit));
    DOTD_LOG("gfx: %dx%d pixels are more than the driver's %d per side: %dx%d instead", *width, *height, g_pixelLimit, w, h);
    *width = w;
    *height = h;
}
std::vector<RenderTarget> g_targets;
uint32_t g_currentTarget = 0;
bool g_frontCW = false;

// The frame buffer binding and the viewport as the backend last set them (perf, like the texture state shadow below:
// every glBindFramebuffer / glViewport / glDeleteFramebuffers of the backend goes through these three).
bool g_fboKnown = false;
GLuint g_boundFbo = 0;
bool g_viewportKnown = false;
GLint g_viewport[4] = {};

void GlBindFramebuffer(GLuint fbo) {
    if (g_fboKnown && g_boundFbo == fbo) return;
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    perf::Add(perf::kTargetBinds);
    g_boundFbo = fbo;
    g_fboKnown = true;
}

void GlViewport(GLint x, GLint y, GLsizei w, GLsizei h) {
    if (g_viewportKnown && g_viewport[0] == x && g_viewport[1] == y && g_viewport[2] == w && g_viewport[3] == h) return;
    glViewport(x, y, w, h);
    g_viewport[0] = x;
    g_viewport[1] = y;
    g_viewport[2] = w;
    g_viewport[3] = h;
    g_viewportKnown = true;
}

void GlDeleteFramebuffer(GLuint fbo) {
    glDeleteFramebuffers(1, &fbo);
    if (g_fboKnown && g_boundFbo == fbo) g_boundFbo = 0;  // GL: deleting the bound frame buffer binds 0
}

// The GL state shadow (perf; mesh.h "GL state shadow"): the active unit, the GL_TEXTURE_2D binding of the units
// 0..kShadowUnits-1, the min / mag filter and S / T wrap of the textures, and the blend / depth / cull states, as the
// backend last set them. Every call of the backend that sets one of them goes through the Gl* functions below (mesh.h),
// so a call that would set what GL already has is skipped and ActiveTextureUnit needs no glGetIntegerv. Unknown (before
// Init, a unit above the shadowed ones, a texture name above kShadowTextureNames) means: call GL.
constexpr int kShadowUnits = 32;
// The active texture unit is set lazily (perf): g_activeUnit is the unit the backend asked for (what ActiveTextureUnit
// answers), g_glActiveUnit the one GL has. glActiveTexture is only called when a call that depends on the unit follows
// (FlushActiveUnit: before glBindTexture, glTexParameter and, through GlFlushActiveTexture, the texture image calls), so
// selecting a unit whose texture and sampler state are already what the draw wants costs no GL call.
int g_activeUnit = -1;    // -1: unknown
int g_glActiveUnit = -1;  // -1: unknown
GLuint g_unitTexture[kShadowUnits] = {};
uint32_t g_unitKnown = 0;  // bit u: g_unitTexture[u] is what unit u has
struct TextureParams {
    GLint value[4] = {};  // min filter, mag filter, wrap S, wrap T
    uint8_t known = 0;    // bit i: value[i] is the texture's
    // perf: the sampler state BindTextureUnit last applied in full (SamplerKey; 0: none, or changed since by another
    // call): the same key again needs no parameter call at all.
    uint32_t samplerKey = 0;
};
constexpr GLuint kShadowTextureNames = 1u << 20;
std::vector<TextureParams> g_textureParams;  // by texture name
struct FixedState {
    int8_t blend = -1, depthTest = -1, cullFace = -1, depthMask = -1;  // -1: unknown
    GLenum blendSrc = 0, blendDst = 0, depthFunc = 0, frontFace = 0, cullMode = 0;
    bool blendFuncKnown = false, depthFuncKnown = false, frontFaceKnown = false, cullModeKnown = false;
};
FixedState g_fixed;

// The program and vertex array object bindings as the backend last set them (perf; mesh.h GlUseProgram /
// GlBindVertexArray). They are never set back to 0 between draws: every draw path binds its own program and vertex
// array first, so an unbind followed by the next draw's bind is two calls for nothing.
bool g_programKnown = false;
GLuint g_program = 0;
bool g_vaoKnown = false;
GLuint g_boundVao = 0;

// The alpha test uniforms of the uber-shader programs (mesh.h SetAlphaTest), by GL program.
struct AlphaTestUniforms {
    GLint funcLocation = -1;
    GLint refLocation = -1;
    GLint coverageLocation = -1;  // dotd_alphaCoverage (cg_to_glsl.cpp): 1 / -1 = alpha-to-coverage, 0 = the test
    int func = 0;
    float ref = 0.0f;
    int coverage = 0;
    bool funcKnown = false;
    bool refKnown = false;
    bool coverageKnown = false;
};
std::unordered_map<GLuint, AlphaTestUniforms> g_alphaTest;  // (node-based: entries never move)
GLuint g_alphaTestLastProgram = 0;
AlphaTestUniforms* g_alphaTestLast = nullptr;

// The device's immediate-geometry program's uniforms as last uploaded (perf: DrawPrimitive uploads only what changed;
// nothing else writes them).
struct ImUniforms {
    float viewProj[16];
    float model[16];
    float colorScale[4];
    float alphaTest[3];  // function, reference, alpha-to-coverage sign
    int useTex = -1;
    bool known = false;
};
ImUniforms g_imUniforms;

void ForgetGlState() {
    g_coverageOn = -1;
    g_fboKnown = false;
    g_viewportKnown = false;
    g_activeUnit = -1;
    g_glActiveUnit = -1;
    g_unitKnown = 0;
    g_textureParams.clear();
    g_fixed = FixedState();
    g_programKnown = false;
    g_program = 0;
    g_vaoKnown = false;
    g_boundVao = 0;
    g_alphaTest.clear();
    g_alphaTestLast = nullptr;
    g_alphaTestLastProgram = 0;
    g_imUniforms = ImUniforms();
}

// glActiveTexture, when GL's unit is not the one the backend selected (see g_activeUnit).
void FlushActiveUnit() {
    if (g_activeUnit < 0 || g_glActiveUnit == g_activeUnit) return;
    glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(g_activeUnit));
    g_glActiveUnit = g_activeUnit;
}

// Binds the frame buffer of the current target with its viewport. PERF: the binding is made by what draws or clears
void RefreshDirectFbo0() {
    g_directFbo0 = false;
    if (!g_directFbo0Allowed || !g_ready || g_fxaa) return;
    if (std::fabs(platform::GetVideoOutGamma() - 1.0f) >= 1e-4f) return;
    int ww = 0, wh = 0;
    platform::sdl::GetDrawableSize(&ww, &wh);
    if (ww <= 0 || wh <= 0 || ww != g_width || wh != g_height) return;
    int vw = ww, vh = ww * g_baseHeight / g_baseWidth;
    if (vh > wh) {
        vh = wh;
        vw = wh * g_baseWidth / g_baseHeight;
    }
    if (vw == ww && vh == wh) g_directFbo0 = true;
}

// Called if Target 0 needs the shared 3D scene depth buffer (e.g. Stage 16 distortion meshes before Stage 17 clears depth)
// or if something samples Target 0 as a texture while Direct-to-FBO-0 is active: copies FBO 0 into g_fbo seamlessly.
void FallbackDirectFbo0ToOffscreen() {
    if (!g_directFbo0) return;
    g_needSceneDepthFrames = 60;
    const GLuint dstFbo = g_msFbo != 0 ? g_msFbo : g_fbo;
    if (g_fbo0InvalidatedThisFrame) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dstFbo);
        glBlitFramebuffer(0, 0, g_width, g_height, 0, 0, g_width, g_height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        if (g_msFbo != 0) g_msDirty = true;
        perf::Add(perf::kTargetBinds, 2);
    }
    g_directFbo0 = false;
    GlBindFramebuffer(dstFbo);
    g_boundFbo = dstFbo;
    g_fboKnown = true;
}

// (DrawPrimitive, BindTarget, ClearTarget, DrawQuad, the video planes), not when the target is chosen: a camera's end
// selects the internal target again and the next camera's begin often another one at once, and a frame buffer bound
// without a draw into it is a switch for nothing (costly on tile-based GPUs).
void BindCurrent() {
    if (g_currentTarget != 0 && g_currentTarget <= g_targets.size() && g_targets[g_currentTarget - 1].fbo != 0) {
        RenderTarget& t = g_targets[g_currentTarget - 1];
        if (t.msFbo != 0) {  // (multisampled: drawn into, to be resolved before it is read)
            GlBindFramebuffer(t.msFbo);
            t.msDirty = true;
        } else {
            GlBindFramebuffer(t.fbo);
        }
        GlViewport(0, 0, t.width, t.height);
        return;
    }
    if (g_directFbo0) {
        // Before ending the offscreen 3D scene pass (m_pSceneColorRaster) to switch to FBO 0, discard its
        // 4x MSAA depth+stencil attachment (73.7 MB at 3200x1440!) so Adreno GMEM never spills it to DRAM.
        if (g_discardSceneDepthAllowed && g_sceneDepthWritten && g_needSceneDepthFrames == 0 &&
            g_fboKnown && g_boundFbo != 0 && g_boundFbo != g_fbo && gl::glInvalidateFramebuffer != nullptr) {
            for (const RenderTarget& t : g_targets) {
                if (t.screenShift == 0 && (t.fbo == g_boundFbo || (t.msFbo != 0 && t.msFbo == g_boundFbo))) {
                    static const GLenum kDepthStencil = GL_DEPTH_STENCIL_ATTACHMENT;
                    gl::glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &kDepthStencil);
                    break;
                }
            }
        }
        GlBindFramebuffer(0);
        if (!g_fbo0InvalidatedThisFrame && gl::glInvalidateFramebuffer != nullptr) {
            static const GLenum kDefaultAtts[3] = {GL_COLOR, GL_DEPTH, GL_STENCIL};
            gl::glInvalidateFramebuffer(GL_FRAMEBUFFER, 3, kDefaultAtts);
        }
        g_fbo0InvalidatedThisFrame = true;
        GlViewport(0, 0, g_width, g_height);
        return;
    }
    if (g_msFbo != 0) {
        GlBindFramebuffer(g_msFbo);
        g_msDirty = true;
    } else {
        GlBindFramebuffer(g_fbo);
    }
    GlViewport(0, 0, g_width, g_height);
}

// The draw target BindCurrent binds is a multisampled surface.
bool CurrentTargetMultisampled() {
    if (g_currentTarget != 0 && g_currentTarget <= g_targets.size() && g_targets[g_currentTarget - 1].fbo != 0) {
        const RenderTarget& t = g_targets[g_currentTarget - 1];
        return t.msFbo != 0 || t.msaaImplicit;
    }
    if (g_directFbo0) return false;
    return g_msFbo != 0 || (g_msaaRenderToTex && g_msaaSamples > 0);
}

// Alpha-to-coverage for a draw now: +1 for a test that keeps the alpha above the reference, -1 for one that keeps it
// below, 0 when it does not apply (off, no samples, blending, an equal / not-equal / never / always test).
int CoverageSign(bool blending, bool keepsAbove, bool keepsBelow) {
    if (!g_alphaToCoverage || g_msaaSamples == 0 || blending || !CurrentTargetMultisampled()) return 0;
    return keepsAbove ? 1 : keepsBelow ? -1 : 0;
}

// The colour of a multisampled surface into its texture's frame buffer (the driver averages the samples); the frame
// buffer binding is left as it was. (A blit is not affected by the colour mask; the game never enables the scissor.)
void ResolveSurface(GLuint msFbo, GLuint fbo, int width, int height, bool discardSource = false) {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, msFbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    if (discardSource && gl::glInvalidateFramebuffer != nullptr) {
        // Tell tile-based GPUs (Adreno/Mali) not to write the MSAA renderbuffers out to RAM after resolving.
        static const GLenum kMsAtts[2] = {GL_COLOR_ATTACHMENT0, GL_DEPTH_STENCIL_ATTACHMENT};
        gl::glInvalidateFramebuffer(GL_READ_FRAMEBUFFER, 2, kMsAtts);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, g_fboKnown ? g_boundFbo : 0);
    g_boundFbo = g_fboKnown ? g_boundFbo : 0;
    g_fboKnown = true;
    perf::Add(perf::kTargetBinds, 3);
}

// The internal target's picture in g_colorTex (and g_fbo) for whatever reads it next.
void ResolveInternal(bool endOfFrame = false) {
    if (g_msFbo == 0 || !g_msDirty) return;
    ResolveSurface(g_msFbo, g_fbo, g_width, g_height, endOfFrame);
    g_msDirty = false;
}

void DropMsSurface(GLuint* fbo, GLuint* color) {
    if (*fbo != 0) GlDeleteFramebuffer(*fbo);
    if (*color != 0) glDeleteRenderbuffers(1, color);
    *fbo = 0;
    *color = 0;
}

// A multisampled surface of width x height: a colour render buffer and the internal depth buffer (which has `samples`
// samples already), cleared. False when the driver cannot complete it.
bool MakeMsSurface(GLuint* fbo, GLuint* color, int width, int height, int samples) {
    glGenRenderbuffers(1, color);
    glBindRenderbuffer(GL_RENDERBUFFER, *color);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_RGBA8, width, height);
    glGenFramebuffers(1, fbo);
    GlBindFramebuffer(*fbo);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, *color);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, g_depthRb);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return false;
    GlViewport(0, 0, width, height);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    GlDepthMask(true);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    return true;
}

// The draw surfaces for `samples` (0: none). The internal depth buffer gets that many samples; with samples the internal
// target and every target of screen shift 0 get a multisampled surface, and their texture frame buffers lose the depth
// buffer (attachments of one frame buffer must have the same samples); without, the depth buffer is attached to them
// again. False (and the single-sampled set-up back) when the driver cannot complete one. The pictures are lost (black
// for a frame).
bool MakeMsSurface(GLuint* fbo, GLuint* color, int width, int height, int samples);
void SetDefaultSampler(GLint filter);

// Lazily promotes a screen-shift-0 render target to full resolution (+ depth / MSAA) once it actually receives
// 3D geometry or depth-tested rendering (skips pure 2D post-FX copy targets like m_spaSharedRasters[0]).
void EnsureCurrentTargetMsaa() {
    if (g_currentTarget == 0 || g_currentTarget > g_targets.size()) return;
    RenderTarget& t = g_targets[g_currentTarget - 1];
    if (t.fbo == 0 || t.screenShift != 0) return;
    if (!t.needsFullRes) {
        t.needsFullRes = true;
        if (t.width != g_width || t.height != g_height) {
            t.width = g_width;
            t.height = g_height;
            if (t.texture != 0 && t.texture == g_blitReadTex) g_blitReadTex = 0;
            GlDeleteFramebuffer(t.fbo);
            GlDeleteTexture(t.texture);
            glGenTextures(1, &t.texture);
            GlBindTexture2D(t.texture);
            GlFlushActiveTexture();
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, t.width, t.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
            SetDefaultSampler(GL_LINEAR);
            glGenFramebuffers(1, &t.fbo);
            GlBindFramebuffer(t.fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.texture, 0);
        }
        if (g_msaaSamples <= 0) {
            GlBindFramebuffer(t.fbo);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, g_depthRb);
        }
    }
    if (g_msaaSamples <= 0 || t.msFbo != 0 || t.msaaImplicit || t.msaaFailed) return;
    t.needsMsaa = true;
    if (g_msaaRenderToTex) {
        // Recreate FBO + texture fresh before attaching glFramebufferTexture2DMultisampleEXT so Adreno resets UBWC state.
        if (t.texture != 0 && t.texture == g_blitReadTex) g_blitReadTex = 0;
        GlDeleteFramebuffer(t.fbo);
        GlDeleteTexture(t.texture);
        glGenTextures(1, &t.texture);
        GlBindTexture2D(t.texture);
        GlFlushActiveTexture();
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, t.width, t.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        SetDefaultSampler(GL_LINEAR);
        glGenFramebuffers(1, &t.fbo);
        GlBindFramebuffer(t.fbo);
        gl::glFramebufferTexture2DMultisampleEXT(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.texture, 0, g_msaaSamples);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, g_depthRb);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
            t.msaaImplicit = true;
            return;
        }
        // Fallback if this attachment fails completeness: revert to single-sampled without depth.
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.texture, 0);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, 0);
        DOTD_LOG("gfx: render target %dx%d: EXT_multisampled_render_to_texture %dx incomplete", t.width, t.height, g_msaaSamples);
        t.msaaFailed = true;
        return;
    }
    if (!MakeMsSurface(&t.msFbo, &t.msColor, t.width, t.height, g_msaaSamples)) {
        DOTD_LOG("gfx: render target %dx%d: no %dx multisampled surface", t.width, t.height, g_msaaSamples);
        DropMsSurface(&t.msFbo, &t.msColor);
        t.msaaFailed = true;
    }
}

// Recreates g_depthRb, g_fbo, g_colorTex, and every screenShift==0 target's FBO+texture with fresh GL handles.
// On Qualcomm Adreno 7xx, switching an existing handle between glRenderbufferStorageMultisampleEXT /
// glFramebufferTexture2DMultisampleEXT and single-sampled storage (or resizing it) corrupts UBWC/LRZ tile metadata.
void RecreateScreen0Handles() {
    if (g_depthRb != 0) glDeleteRenderbuffers(1, &g_depthRb);
    glGenRenderbuffers(1, &g_depthRb);
    if (g_fbo != 0) GlDeleteFramebuffer(g_fbo);
    if (g_colorTex != 0) GlDeleteTexture(g_colorTex);
    glGenTextures(1, &g_colorTex);
    GlBindTexture2D(g_colorTex);
    GlFlushActiveTexture();
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, g_width, g_height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    SetDefaultSampler(GL_LINEAR);
    glGenFramebuffers(1, &g_fbo);
    for (RenderTarget& t : g_targets) {
        if (t.fbo == 0 || t.screenShift != 0) continue;
        if (t.texture != 0 && t.texture == g_blitReadTex) g_blitReadTex = 0;
        GlDeleteFramebuffer(t.fbo);
        GlDeleteTexture(t.texture);
        glGenTextures(1, &t.texture);
        GlBindTexture2D(t.texture);
        GlFlushActiveTexture();
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, t.width, t.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        SetDefaultSampler(GL_LINEAR);
        glGenFramebuffers(1, &t.fbo);
    }
}

bool BuildSurfaces(int samples) {
    DropMsSurface(&g_msFbo, &g_msColor);
    g_msDirty = false;
    for (RenderTarget& t : g_targets) {
        DropMsSurface(&t.msFbo, &t.msColor);
        t.msDirty = false;
        t.msaaImplicit = false;
        t.msaaFailed = false;
    }
    RecreateScreen0Handles();
    // Mobile fast path: GL_EXT_multisampled_render_to_texture keeps 4x MSAA strictly in on-chip tile SRAM
    // and resolves straight into the bound GL_TEXTURE_2D on tile writeout (zero MSAA color RAM, zero blit resolve).
    if (samples > 0 && g_msaaRenderToTex) {
        glBindRenderbuffer(GL_RENDERBUFFER, g_depthRb);
        gl::glRenderbufferStorageMultisampleEXT(GL_RENDERBUFFER, samples, GL_DEPTH24_STENCIL8, g_width, g_height);
        GlBindFramebuffer(g_fbo);
        gl::glFramebufferTexture2DMultisampleEXT(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_colorTex, 0, samples);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, g_depthRb);
        bool ok = (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        if (ok) {
            GlViewport(0, 0, g_width, g_height);
            glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
            GlDepthMask(true);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        }
        for (RenderTarget& t : g_targets) {
            if (!ok) break;
            if (t.fbo == 0 || t.screenShift != 0) continue;
            GlBindFramebuffer(t.fbo);
            if (t.needsMsaa) {
                gl::glFramebufferTexture2DMultisampleEXT(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.texture, 0, samples);
                glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, g_depthRb);
                ok = (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
                t.msaaImplicit = ok;
            } else {
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.texture, 0);
                glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, 0);
            }
            if (ok) {
                GlViewport(0, 0, t.width, t.height);
                glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
                glClear(GL_COLOR_BUFFER_BIT);
            }
        }
        if (ok) return true;
        DOTD_LOG("gfx: EXT_multisampled_render_to_texture %dx incomplete: falling back to explicit MSAA", samples);
        g_msaaRenderToTex = false;
        for (RenderTarget& t : g_targets) t.msaaImplicit = false;
        RecreateScreen0Handles();
    }

    glBindRenderbuffer(GL_RENDERBUFFER, g_depthRb);
    if (samples > 0) glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_DEPTH24_STENCIL8, g_width, g_height);
    else glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, g_width, g_height);
    const GLuint textureDepth = samples > 0 ? 0 : g_depthRb;
    GlBindFramebuffer(g_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_colorTex, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, textureDepth);
    GlViewport(0, 0, g_width, g_height);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    GlDepthMask(true);
    glClear(GL_COLOR_BUFFER_BIT | (textureDepth ? (GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT) : 0));
    for (RenderTarget& t : g_targets) {
        if (t.fbo == 0 || t.screenShift != 0) continue;
        GlBindFramebuffer(t.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.texture, 0);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER,
                                  t.needsFullRes ? textureDepth : 0);
        GlViewport(0, 0, t.width, t.height);
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    if (samples <= 0) return true;
    bool ok = MakeMsSurface(&g_msFbo, &g_msColor, g_width, g_height, samples);
    for (RenderTarget& t : g_targets) {
        if (!ok) break;
        if (t.fbo != 0 && t.screenShift == 0 && t.needsMsaa)
            ok = MakeMsSurface(&t.msFbo, &t.msColor, t.width, t.height, samples);
    }
    if (ok) return true;
    BuildSurfaces(0);
    return false;
}

// GLSL 3.30 core; written so it ports to GLSL ES 3.00 by changing the version line.
const char* kQuadVS =
    "#version 330 core\n"
    "uniform vec4 uRect;\n"  // x0, y0, x1, y1 in normalised device coordinates
    "out vec2 vUV;\n"
    "void main() {\n"
    "  vec2 c = vec2(float(gl_VertexID & 1), float((gl_VertexID >> 1) & 1));\n"
    "  vUV = vec2(c.x, c.y);\n"
    "  gl_Position = vec4(mix(uRect.x, uRect.z, c.x), mix(uRect.y, uRect.w, c.y), 0.0, 1.0);\n"
    "}\n";
const char* kQuadFS =
    "#version 330 core\n"
    "uniform sampler2D uTex;\n"
    "uniform vec4 uColor;\n"
    "in vec2 vUV;\n"
    "out vec4 oColor;\n"
    "void main() { oColor = texture(uTex, vUV) * uColor; }\n";
const char* kBlitVS =
    "#version 330 core\n"
    "out vec2 vUV;\n"
    "void main() {\n"
    "  vec2 c = vec2(float(gl_VertexID & 1), float((gl_VertexID >> 1) & 1));\n"
    "  vUV = c;\n"
    "  gl_Position = vec4(c * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";
// The present: one bilinear tap per window pixel while the picture is shown at most twice smaller than its pixels
// (uTaps 1: the 720p path as before), else uTaps x uTaps taps uTapStep apart, a box over the window pixel's footprint
// (a 4K picture in a 1080p window: 2 x 2 taps two texels apart, each the mean of 2 x 2 texels).
const char* kBlitFS =
    "#version 330 core\n"
    "uniform sampler2D uTex;\n"
    "uniform float uGamma;\n"
    "uniform int uTaps;\n"
    "uniform vec2 uTapStep;\n"
    "in vec2 vUV;\n"
    "out vec4 oColor;\n"
    "void main() {\n"
    "  vec4 c;\n"
    "  if (uTaps <= 1) {\n"
    "    c = texture(uTex, vUV);\n"
    "  } else {\n"
    "    c = vec4(0.0);\n"
    "    vec2 first = vUV - uTapStep * (float(uTaps - 1) * 0.5);\n"
    "    for (int y = 0; y < uTaps; ++y)\n"
    "      for (int x = 0; x < uTaps; ++x) c += texture(uTex, first + uTapStep * vec2(float(x), float(y)));\n"
    "    c /= float(uTaps * uTaps);\n"
    "  }\n"
    "  if (abs(uGamma - 1.0) < 1e-4) {\n"
    "    oColor = vec4(c.rgb, 1.0);\n"
    "  } else {\n"
    "    oColor = vec4(pow(c.rgb, vec3(1.0 / uGamma)), 1.0);\n"
    "  }\n"
    "}\n";

// RenderWare Im3D / atomic geometry: vertex colour x colour scale x texture (RW's modulate).
const char* kImVS =
    "#version 330 core\n"
    "layout(location = 0) in vec3 aPos;\n"
    "layout(location = 1) in vec4 aColor;\n"
    "layout(location = 2) in vec2 aUV;\n"
    "uniform mat4 uViewProj;\n"
    "uniform mat4 uModel;\n"
    "out vec4 vColor;\n"
    "out vec2 vUV;\n"
    "void main() {\n"
    "  vColor = aColor;\n"
    "  vUV = aUV;\n"
    "  gl_Position = uViewProj * (uModel * vec4(aPos, 1.0));\n"
    "}\n";
const char* kImFS =
    "#version 330 core\n"
    "uniform sampler2D uTex;\n"
    "uniform int uUseTex;\n"
    "uniform vec4 uColorScale;\n"
    "uniform vec4 uAlphaTest;\n"
    "in vec4 vColor;\n"
    "in vec2 vUV;\n"
    "out vec4 oColor;\n"
    "void main() {\n"
    "  vec4 c = vColor * uColorScale;\n"
    "  if (uUseTex != 0) c *= texture(uTex, vUV);\n"
    "  int f = int(uAlphaTest.x);\n"
    "  float r = uAlphaTest.y;\n"
    "  if (uAlphaTest.z != 0.0) {\n"  // alpha-to-coverage (device.cpp g_alphaToCoverage)
    "    c.a = clamp(uAlphaTest.z * (c.a - r) / max(fwidth(c.a), 1e-4) + 0.5, 0.0, 1.0);\n"
    "    oColor = c;\n"
    "    return;\n"
    "  }\n"
    "  bool pass = true;\n"
    "  if (f == 0) pass = false;\n"
    "  else if (f == 1) pass = c.a < r;\n"
    "  else if (f == 2) pass = abs(c.a - r) < (0.5 / 255.0);\n"
    "  else if (f == 3) pass = c.a <= r;\n"
    "  else if (f == 4) pass = c.a > r;\n"
    "  else if (f == 5) pass = abs(c.a - r) >= (0.5 / 255.0);\n"
    "  else if (f == 6) pass = c.a >= r;\n"
    "  if (!pass) discard;\n"
    "  oColor = c;\n"
    "}\n";

GLuint Compile(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    const std::string text = gl::ShaderSourceForContext(src);
    src = text.c_str();
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        DOTD_LOG("gfx: shader compile failed: %s", log);
    }
    return s;
}

GLuint Link(const char* vs, const char* fs) {
    GLuint p = glCreateProgram();
    GLuint v = Compile(GL_VERTEX_SHADER, vs);
    GLuint f = Compile(GL_FRAGMENT_SHADER, fs);
    glAttachShader(p, v);
    glAttachShader(p, f);
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        DOTD_LOG("gfx: program link failed: %s", log);
    }
    return p;
}

void ToNdc(float x, float y, float* nx, float* ny) {  // (x, y in the game's pixels: DrawQuad)
    *nx = x / static_cast<float>(g_baseWidth) * 2.0f - 1.0f;
    *ny = 1.0f - y / static_cast<float>(g_baseHeight) * 2.0f;
}

bool HasExtension(const char* name) {
    GLint count = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    for (GLint i = 0; i < count; ++i) {
        const char* ext = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i)));
        if (ext != nullptr && std::strcmp(ext, name) == 0) return true;
    }
    return false;
}

GLenum GlBlend(Blend b) {
    switch (b) {
        case Blend::kZero: return GL_ZERO;
        case Blend::kOne: return GL_ONE;
        case Blend::kSrcColor: return GL_SRC_COLOR;
        case Blend::kInvSrcColor: return GL_ONE_MINUS_SRC_COLOR;
        case Blend::kSrcAlpha: return GL_SRC_ALPHA;
        case Blend::kInvSrcAlpha: return GL_ONE_MINUS_SRC_ALPHA;
        case Blend::kDestAlpha: return GL_DST_ALPHA;
        case Blend::kInvDestAlpha: return GL_ONE_MINUS_DST_ALPHA;
        case Blend::kDestColor: return GL_DST_COLOR;
        case Blend::kInvDestColor: return GL_ONE_MINUS_DST_COLOR;
        case Blend::kSrcAlphaSat: return GL_SRC_ALPHA_SATURATE;
    }
    return GL_ONE;
}

GLint GlAddress(Address a) {
    switch (a) {
        case Address::kWrap: return GL_REPEAT;
        case Address::kMirror: return GL_MIRRORED_REPEAT;
        case Address::kClamp: return GL_CLAMP_TO_EDGE;
    }
    return GL_REPEAT;
}

GLenum GlPrimitive(Primitive p) {
    switch (p) {
        case Primitive::kLines: return GL_LINES;
        case Primitive::kLineStrip: return GL_LINE_STRIP;
        case Primitive::kTriangles: return GL_TRIANGLES;
        case Primitive::kTriangleStrip: return GL_TRIANGLE_STRIP;
        case Primitive::kTriangleFan: return GL_TRIANGLE_FAN;
    }
    return GL_TRIANGLES;
}

// ---- S3TC decoding (when the driver lacks EXT_texture_compression_s3tc, e.g. GLES/WebGL) ----------
void SetDefaultSampler(GLint filter) {
    GlTexParameter2D(GL_TEXTURE_MIN_FILTER, filter);
    GlTexParameter2D(GL_TEXTURE_MAG_FILTER, filter);
    GlTexParameter2D(GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    GlTexParameter2D(GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

// DOTD_SCREENSHOT=path:frame[,frame...]
struct ScreenshotRequest {
    std::string path;
    std::vector<uint32_t> frames;
};
ScreenshotRequest g_shots;
bool g_shotsParsed = false;

void ParseScreenshotRequest() {
    g_shotsParsed = true;
    const char* env = std::getenv("DOTD_SCREENSHOT");
    if (env == nullptr || *env == 0) return;
    std::string spec = env;
    const size_t colon = spec.rfind(':');
    if (colon == std::string::npos || colon == 1) {  // "C:\..." alone has no frame list
        DOTD_LOG("gfx: DOTD_SCREENSHOT=%s: expected path:frame[,frame...]", env);
        return;
    }
    g_shots.path = spec.substr(0, colon);
    const char* p = spec.c_str() + colon + 1;
    while (*p != 0) {
        char* end = nullptr;
        const unsigned long frame = std::strtoul(p, &end, 10);
        if (end == p) break;
        g_shots.frames.push_back(static_cast<uint32_t>(frame));
        p = *end == ',' ? end + 1 : end;
    }
}

void MaybeScreenshot() {
    if (!g_shotsParsed) ParseScreenshotRequest();
    for (uint32_t frame : g_shots.frames) {
        if (frame != g_frames) continue;
        std::string path = g_shots.path;
        const size_t pos = path.find("%d");
        if (pos != std::string::npos) path.replace(pos, 2, std::to_string(frame));
        if (SaveScreenshot(path.c_str())) DOTD_LOG("gfx: frame %u saved to %s", frame, path.c_str());
    }
}

}  // namespace

void ApplySamplerState(uint32_t texture, const DrawState& state);  // below

ScreenSize ScreenSizeFor(int width, int height) {
    ScreenSize size;  // 1280x720, both
    if (width <= 0 || height <= 0) return size;
    size.pixelWidth = width;
    size.pixelHeight = height;
    const double aspect = static_cast<double>(width) / static_cast<double>(height);
    if (std::fabs(aspect / (16.0 / 9.0) - 1.0) <= 0.005) return size;  // 16:9: the game keeps 1280x720
    size.gameHeight = 720;
    size.gameWidth = std::max(1, static_cast<int>(std::lround(720.0 * aspect)));
    return size;
}

void ConfigureScreen(const ScreenSize& size) {
    g_screen = size;
    if (g_ready) return;  // (the device keeps the sizes it was made with)
    g_baseWidth = size.gameWidth;
    g_baseHeight = size.gameHeight;
}

bool Init(int internalWidth, int internalHeight) {
    if (!gl::Load(platform::sdl::GetGLProcAddress)) return false;
    DOTD_LOG("gfx: %s / %s", reinterpret_cast<const char*>(glGetString(GL_RENDERER)),
             reinterpret_cast<const char*>(glGetString(GL_VERSION)));
    g_baseWidth = internalWidth;
    g_baseHeight = internalHeight;
    g_pixelBaseWidth = internalWidth;
    g_pixelBaseHeight = internalHeight;
    if (internalWidth == g_screen.gameWidth && internalHeight == g_screen.gameHeight) {  // ConfigureScreen's pixels
        g_pixelBaseWidth = g_screen.pixelWidth;
        g_pixelBaseHeight = g_screen.pixelHeight;
    }
    {
        GLint maxTexture = 0, maxRenderbuffer = 0;
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTexture);
        glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &maxRenderbuffer);
        g_pixelLimit = std::min(maxTexture > 0 ? maxTexture : 4096, maxRenderbuffer > 0 ? maxRenderbuffer : 4096);
        FitPixelsToLimit(&g_pixelBaseWidth, &g_pixelBaseHeight);
    }
    g_scale = 1.0f;
    if (const char* scale = std::getenv("DOTD_RES_SCALE")) {  // the resolution scale from the start (device.h)
        g_scale = std::min(1.0f, std::max(0.25f, static_cast<float>(std::atof(scale))));
    }
    ScaledPixels(g_scale, &g_width, &g_height);
    gpuprof::Init();
    // (WebGL2 names the same formats WEBGL_compressed_texture_s3tc.)
    g_s3tc = HasExtension("GL_EXT_texture_compression_s3tc") || HasExtension("GL_WEBGL_compressed_texture_s3tc");
    {
        GLint most = 0;
        glGetIntegerv(GL_MAX_SAMPLES, &most);
        g_maxMsaaSamples = static_cast<int>(most);
        DOTD_LOG("gfx: GL_MAX_SAMPLES = %d", g_maxMsaaSamples);
    }
#if defined(__EMSCRIPTEN__) || defined(__ANDROID__)
    {
        // No S3TC (a phone): the DXT textures as ASTC 4x4 where the driver/browser has it (texture_transcode.h).
        const char* astc = std::getenv("DOTD_ASTC");
        const bool wanted = astc == nullptr || std::strcmp(astc, "0") != 0;
        const bool astcThere = HasExtension("GL_WEBGL_compressed_texture_astc") ||
                               HasExtension("GL_KHR_texture_compression_astc_ldr") ||
                               HasExtension("GL_OES_texture_compression_astc_ldr");
        g_transcodeAstc = !g_s3tc && wanted && astcThere && AstcTranscodeReady();
        g_astcBench = g_s3tc && astc != nullptr && std::strcmp(astc, "bench") == 0 && AstcTranscodeReady();
        if (g_astcBench) {
            g_transcodeAstc = true;
            DOTD_LOG("gfx: DOTD_ASTC=bench: the DXT textures are transcoded to ASTC and timed, the DXT kept");
        }
        if (!g_s3tc) {
            DOTD_LOG("gfx: no S3TC: the DXT textures go to the GPU %s",
                     g_transcodeAstc ? "as ASTC 4x4, transcoded on the loader thread"
                                     : !astcThere ? "as RGBA8 (no ASTC either)" : !wanted ? "as RGBA8 (DOTD_ASTC=0)"
                                                                                           : "as RGBA8 (no transcoder in this build)");
        }
    }
#endif
#ifdef __ANDROID__
    {
        const char* env = std::getenv("DOTD_MSAA_RTT");
        const bool wantRtt = (env == nullptr || std::strcmp(env, "0") != 0);
        g_msaaRenderToTex = wantRtt && HasExtension("GL_EXT_multisampled_render_to_texture") &&
                            gl::glFramebufferTexture2DMultisampleEXT != nullptr &&
                            gl::glRenderbufferStorageMultisampleEXT != nullptr;
        if (g_msaaRenderToTex) {
            DOTD_LOG("gfx: GL_EXT_multisampled_render_to_texture enabled (in-tile MSAA)");
        }
    }
#endif
    ForgetGlState();
    ForgetVertexAttribDefaults(~0u);
    perf::Init(platform::sdl::GetGLProcAddress);
    {
        GLint unit = GL_TEXTURE0;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
        g_activeUnit = static_cast<int>(unit - GL_TEXTURE0);
        g_glActiveUnit = g_activeUnit;
    }

    glGenTextures(1, &g_colorTex);
    GlBindTexture2D(g_colorTex);
    GlFlushActiveTexture();
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, g_width, g_height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    SetDefaultSampler(GL_LINEAR);
    glGenRenderbuffers(1, &g_depthRb);
    glBindRenderbuffer(GL_RENDERBUFFER, g_depthRb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, g_width, g_height);
    glGenFramebuffers(1, &g_fbo);
    GlBindFramebuffer(g_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_colorTex, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, g_depthRb);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        DOTD_LOG("gfx: internal target incomplete");
        return false;
    }
    GlBindFramebuffer(0);

    const uint32_t white = 0xffffffffu;
    g_whiteTex = CreateTextureRGBA8(1, 1, &white, false);

    g_quadProgram = Link(kQuadVS, kQuadFS);
    g_quadRect = glGetUniformLocation(g_quadProgram, "uRect");
    g_quadColor = glGetUniformLocation(g_quadProgram, "uColor");
    g_quadTex = glGetUniformLocation(g_quadProgram, "uTex");
    g_blitProgram = Link(kBlitVS, kBlitFS);
    g_blitGamma = glGetUniformLocation(g_blitProgram, "uGamma");
    g_blitTex = glGetUniformLocation(g_blitProgram, "uTex");
    g_blitTaps = glGetUniformLocation(g_blitProgram, "uTaps");
    g_blitTapStep = glGetUniformLocation(g_blitProgram, "uTapStep");
    g_blitTapsSet = 1;
    g_blitTapStepSet[0] = g_blitTapStepSet[1] = 0.0f;
    glGenVertexArrays(1, &g_vao);  // core profile needs a bound VAO even without attributes

    g_imProgram = Link(kImVS, kImFS);
    g_imViewProj = glGetUniformLocation(g_imProgram, "uViewProj");
    g_imModel = glGetUniformLocation(g_imProgram, "uModel");
    g_imColorScale = glGetUniformLocation(g_imProgram, "uColorScale");
    g_imTex = glGetUniformLocation(g_imProgram, "uTex");
    g_imUseTex = glGetUniformLocation(g_imProgram, "uUseTex");
    g_imAlphaTest = glGetUniformLocation(g_imProgram, "uAlphaTest");
    glGenVertexArrays(1, &g_imVao);
    GlBindVertexArray(g_imVao);
    glGenBuffers(1, &g_imVbo);
    glGenBuffers(1, &g_imIbo);
    glBindBuffer(GL_ARRAY_BUFFER, g_imVbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_imIbo);
    glVertexAttribPointer(0, 3, GL_FLOAT, 0, sizeof(Vertex), reinterpret_cast<const void*>(0));
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, 1, sizeof(Vertex), reinterpret_cast<const void*>(12));
    glVertexAttribPointer(2, 2, GL_FLOAT, 0, sizeof(Vertex), reinterpret_cast<const void*>(16));
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glEnableVertexAttribArray(2);
    g_imBoundVbo = g_imVbo;
    g_imBoundIbo = g_imIbo;
    g_imAttribOffset = 0;
    GlBindVertexArray(0);  // do not clobber g_imVao's GL_ELEMENT_ARRAY_BUFFER during g_iboRing.Init
    {
        const char* ringEnv = std::getenv("DOTD_RING_VBO");
        const bool wantRing = (ringEnv == nullptr || std::strcmp(ringEnv, "0") != 0);
        if (wantRing && HasExtension("GL_EXT_buffer_storage")) {
            // 2304 KB/slice = 98,304 * sizeof(Vertex) (exact multiple of 24 and 4096); 4 slices = 9 MB VBO + 2 MB IBO.
            if (g_vboRing.Init(GL_ARRAY_BUFFER, 2304 * 1024) && g_iboRing.Init(GL_ELEMENT_ARRAY_BUFFER, 512 * 1024)) {
                DOTD_LOG("gfx: persistent ring VBO/IBO enabled (GL_EXT_buffer_storage coherent, 9 MB + 2 MB)");
            } else {
                DestroyRings();
            }
        }
    }
    GlUseProgram(g_imProgram);
    glUniform1i(g_imTex, 0);  // the sampler's unit: set once

    DOTD_LOG("gfx: internal target %dx%d (%dx%d pixels), S3TC %s", g_baseWidth, g_baseHeight, g_width, g_height,
             g_s3tc ? "native" : TranscodeDxtToAstc() ? "absent (ASTC 4x4 instead)" : "decoded on the CPU");
    g_ready = glGetError() == GL_NO_ERROR;
    if (g_ready) {
        // --msaa N / --fxaa (platform/config.h); the PS3 game had neither (its PSGL device: no multisampling).
        const platform::Config& cfg = platform::GetConfig();
        g_alphaToCoverage = cfg.alphaToCoverage;
        if (cfg.msaa != 0 || cfg.fxaa) SetAntialiasing(cfg.msaa, cfg.fxaa);
        const char* directEnv = std::getenv("DOTD_DIRECT_FBO0");
        const char* discardDepthEnv = std::getenv("DOTD_DISCARD_SCENE_DEPTH");
        const char* capPostFxEnv = std::getenv("DOTD_CAP_POSTFX_COPY");
        const char* blitCopyEnv = std::getenv("DOTD_BLIT_COPY");
#ifdef __ANDROID__
        g_directFbo0Allowed = (directEnv == nullptr || std::strcmp(directEnv, "0") != 0);
        g_discardSceneDepthAllowed = (discardDepthEnv == nullptr || std::strcmp(discardDepthEnv, "0") != 0);
        g_capPostFxCopyAllowed = (capPostFxEnv == nullptr || std::strcmp(capPostFxEnv, "0") != 0);
        // Hardware glBlitFramebuffer onto FBO 0 splits Adreno's GMEM tile pass before bloom/HUD (+0.25 ms wall); opt-in only.
        g_blitCopyAllowed = (blitCopyEnv != nullptr && std::strcmp(blitCopyEnv, "1") == 0);
#else
        g_directFbo0Allowed = (directEnv != nullptr && std::strcmp(directEnv, "1") == 0);
        g_discardSceneDepthAllowed = (discardDepthEnv != nullptr && std::strcmp(discardDepthEnv, "1") == 0);
        g_capPostFxCopyAllowed = (capPostFxEnv != nullptr && std::strcmp(capPostFxEnv, "1") == 0);
        g_blitCopyAllowed = (blitCopyEnv != nullptr && std::strcmp(blitCopyEnv, "1") == 0);
#endif
        RefreshDirectFbo0();
        if (g_directFbo0Allowed || g_capPostFxCopyAllowed || g_blitCopyAllowed) {
            DOTD_LOG("gfx: direct-to-FBO-0 %s, scene depth discard %s, post-FX copy cap %s, hw blit copy %s",
                     g_directFbo0 ? "active" : "standby", g_discardSceneDepthAllowed ? "on" : "off",
                     g_capPostFxCopyAllowed ? "720p" : "off", g_blitCopyAllowed ? "on" : "off");
        }
        g_vrsSupported = HasExtension("GL_QCOM_shading_rate") && gl::glShadingRateQCOM != nullptr;
        g_shadingRate = GL_SHADING_RATE_1X1_PIXELS_QCOM;
        g_particleVrsRate = GL_SHADING_RATE_1X1_PIXELS_QCOM;
        if (g_vrsSupported) {
            const char* vrsEnv = std::getenv("DOTD_PARTICLE_VRS");
            const char* mode = vrsEnv != nullptr ? vrsEnv : "2x2";
            if (std::strcmp(mode, "2x2") == 0) g_particleVrsRate = GL_SHADING_RATE_2X2_PIXELS_QCOM;
            else if (std::strcmp(mode, "2x1") == 0) g_particleVrsRate = GL_SHADING_RATE_2X1_PIXELS_QCOM;
            else if (std::strcmp(mode, "1x2") == 0) g_particleVrsRate = GL_SHADING_RATE_1X2_PIXELS_QCOM;
            else g_particleVrsRate = GL_SHADING_RATE_1X1_PIXELS_QCOM;
            DOTD_LOG("gfx: GL_QCOM_shading_rate particle VRS %s",
                     g_particleVrsRate == GL_SHADING_RATE_2X2_PIXELS_QCOM ? "2x2" :
                     g_particleVrsRate == GL_SHADING_RATE_2X1_PIXELS_QCOM ? "2x1" :
                     g_particleVrsRate == GL_SHADING_RATE_1X2_PIXELS_QCOM ? "1x2" : "off");
        }
    }
    return g_ready;
}

bool IsReady() { return g_ready; }
bool TranscodeDxtToAstc() { return g_transcodeAstc.load(std::memory_order_acquire); }
bool AstcBenchOnly() { return g_astcBench.load(std::memory_order_acquire); }

int InternalWidth() { return g_baseWidth; }
int InternalHeight() { return g_baseHeight; }
int PixelWidth() { return g_width; }
int PixelHeight() { return g_height; }

float ResolutionScale() { return g_scale; }

void SetColorWrite(bool on) {
    if (g_ready) glColorMask(on ? 1 : 0, on ? 1 : 0, on ? 1 : 0, on ? 1 : 0);
}

namespace {
int g_drawExperiment = 0;  // DEV: device.h SetDrawExperiment
}  // namespace

void SetDrawExperiment(int bits) {
    if (!g_ready || bits == g_drawExperiment) return;
    if (((bits ^ g_drawExperiment) & 1) != 0) {
        if ((bits & 1) != 0) {
            glEnable(GL_SCISSOR_TEST);
            glScissor(0, 0, 1, 1);
        } else {
            glDisable(GL_SCISSOR_TEST);
        }
    }
    g_drawExperiment = bits;
}

namespace {
// The internal target and every screen-sized target with width x height pixels (at the shift's fraction) from now on.
void ResizePixels(int width, int height, bool force = false) {
    if (!force && width == g_width && height == g_height) return;  // [spyro port] force: SetScreenSize
    g_width = width;
    g_height = height;
    // The storage of the internal target, its depth buffer and every screen-sized target made again at the new size
    // (the ids, textures and frame buffers stay: the game does not notice; the contents are lost for one frame).
    // Detach shared depth & implicit MSAA attachments before resizing textures so glClear never sees mismatched dimensions.
    GlBindFramebuffer(g_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_colorTex, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, 0);
    for (RenderTarget& t : g_targets) {
        if (t.fbo == 0 || t.screenShift != 0) continue;
        GlBindFramebuffer(t.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.texture, 0);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, 0);
    }
    auto resize = [&](GLuint texture, GLuint fbo, int w, int h) {
        GlBindTexture2D(texture);
        GlFlushActiveTexture();
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        GlBindFramebuffer(fbo);
        GlViewport(0, 0, w, h);
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);
    };
    resize(g_colorTex, g_fbo, width, height);
    for (RenderTarget& t : g_targets) {
        if (t.fbo == 0 || t.screenShift < 0) continue;
        TargetPixelsForShift(t.screenShift, width, height, &t.width, &t.height, !t.needsFullRes);
        resize(t.texture, t.fbo, t.width, t.height);
    }
    // The depth buffer and the multisampled surfaces at the new size.
    if (!BuildSurfaces(g_msaaSamples)) {
        DOTD_LOG("gfx: MSAA %dx at %dx%d pixels failed: off", g_msaaSamples, width, height);
        g_msaaSamples = 0;
    }
    RefreshDirectFbo0();
    BindCurrent();
}
}  // namespace

void SetResolutionScale(float scale) {
    if (!g_ready) return;
    scale = std::min(1.0f, std::max(0.25f, scale));
    int width = 0, height = 0;
    ScaledPixels(scale, &width, &height);
    g_scale = scale;
    if (width == g_width && height == g_height) return;
    ResizePixels(width, height);
    DOTD_LOG("gfx: resolution scale %.2f: %dx%d pixels", scale, width, height);
}

bool SetPixelSize(int width, int height) {
    if (!g_ready) return false;
    const ScreenSize size = ScreenSizeFor(width, height);
    if (size.gameWidth != g_baseWidth || size.gameHeight != g_baseHeight) {
        DOTD_LOG("gfx: %dx%d pixels need a frame buffer of %dx%d, the game has %dx%d: only at the start (--resolution)",
                 size.pixelWidth, size.pixelHeight, size.gameWidth, size.gameHeight, g_baseWidth, g_baseHeight);
        return false;
    }
    int w = size.pixelWidth, h = size.pixelHeight;
    FitPixelsToLimit(&w, &h);
    g_pixelBaseWidth = w;
    g_pixelBaseHeight = h;
    g_screen.pixelWidth = w;
    g_screen.pixelHeight = h;
    int scaledW = 0, scaledH = 0;
    ScaledPixels(g_scale, &scaledW, &scaledH);
    ResizePixels(scaledW, scaledH);
    DOTD_LOG("gfx: %dx%d pixels (the game's frame buffer %dx%d)", scaledW, scaledH, g_baseWidth, g_baseHeight);
    return true;
}

// [spyro port] (device.h) The targets the game asked for at the old size keep their screen shift until the game destroys
// them (they follow the new pixels meanwhile); the ones it makes at the new size are screen-sized again (ScreenShiftOf).
bool SetScreenSize(const ScreenSize& size) {
    if (!g_ready) return false;
    if (size.gameWidth == g_baseWidth && size.gameHeight == g_baseHeight) return SetPixelSize(size.pixelWidth, size.pixelHeight);
    int w = size.pixelWidth, h = size.pixelHeight;
    FitPixelsToLimit(&w, &h);
    const int oldWidth = g_baseWidth, oldHeight = g_baseHeight;
    g_baseWidth = size.gameWidth;
    g_baseHeight = size.gameHeight;
    g_pixelBaseWidth = w;
    g_pixelBaseHeight = h;
    g_screen = size;
    g_screen.pixelWidth = w;
    g_screen.pixelHeight = h;
    int scaledW = 0, scaledH = 0;
    ScaledPixels(g_scale, &scaledW, &scaledH);
    ResizePixels(scaledW, scaledH, true);
    DOTD_LOG("gfx: %dx%d pixels, the game's frame buffer %dx%d (was %dx%d)", scaledW, scaledH, g_baseWidth, g_baseHeight,
             oldWidth, oldHeight);
    return true;
}

// ---- anti-aliasing (device.h SetAntialiasing) -----------------------------------------------------------------------
namespace {
// FXAA (the method of T. Lottes' FXAA 3.11 "quality" path, written for this backend): the luma contrast of each pixel
// with its four neighbours; where it is over the threshold, the edge's direction (horizontal or vertical, from the
// second differences of the 3 x 3 block), its two ends searched along it (up to 11 steps, longer ones further out), and
// the pixel sampled again moved across the edge by how far it is from the nearer end (a staircase becomes a slope), or
// by the sub-pixel amount for a contrast inside one pixel (thin lines, single bright texels), whichever is larger.
const char* kFxaaFS =
    "#version 330 core\n"
    "uniform sampler2D uTex;\n"
    "uniform vec2 uTexel;\n"  // 1 / the picture's size in pixels
    "in vec2 vUV;\n"
    "out vec4 oColor;\n"
    "float Luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }\n"
    "float LumaAt(vec2 uv) { return Luma(textureLod(uTex, uv, 0.0).rgb); }\n"
    "void main() {\n"
    "  vec4 center = textureLod(uTex, vUV, 0.0);\n"
    "  float lM = Luma(center.rgb);\n"
    "  float lS = Luma(textureLodOffset(uTex, vUV, 0.0, ivec2(0, -1)).rgb);\n"
    "  float lN = Luma(textureLodOffset(uTex, vUV, 0.0, ivec2(0, 1)).rgb);\n"
    "  float lW = Luma(textureLodOffset(uTex, vUV, 0.0, ivec2(-1, 0)).rgb);\n"
    "  float lE = Luma(textureLodOffset(uTex, vUV, 0.0, ivec2(1, 0)).rgb);\n"
    "  float lMin = min(lM, min(min(lS, lN), min(lW, lE)));\n"
    "  float lMax = max(lM, max(max(lS, lN), max(lW, lE)));\n"
    "  float range = lMax - lMin;\n"
    "  if (range < max(0.0312, lMax * 0.125)) { oColor = center; return; }\n"  // no edge here
    "  float lSW = Luma(textureLodOffset(uTex, vUV, 0.0, ivec2(-1, -1)).rgb);\n"
    "  float lNE = Luma(textureLodOffset(uTex, vUV, 0.0, ivec2(1, 1)).rgb);\n"
    "  float lNW = Luma(textureLodOffset(uTex, vUV, 0.0, ivec2(-1, 1)).rgb);\n"
    "  float lSE = Luma(textureLodOffset(uTex, vUV, 0.0, ivec2(1, -1)).rgb);\n"
    "  float lSN = lS + lN;\n"
    "  float lWE = lW + lE;\n"
    "  float edgeH = abs(-2.0 * lW + lNW + lSW) + abs(-2.0 * lM + lSN) * 2.0 + abs(-2.0 * lE + lNE + lSE);\n"
    "  float edgeV = abs(-2.0 * lS + lSW + lSE) + abs(-2.0 * lM + lWE) * 2.0 + abs(-2.0 * lN + lNW + lNE);\n"
    "  bool horizontal = edgeH >= edgeV;\n"
    "  float l1 = horizontal ? lS : lW;\n"
    "  float l2 = horizontal ? lN : lE;\n"
    "  float g1 = l1 - lM;\n"
    "  float g2 = l2 - lM;\n"
    "  bool steeper1 = abs(g1) >= abs(g2);\n"
    "  float gScaled = 0.25 * max(abs(g1), abs(g2));\n"
    "  float stepLength = horizontal ? uTexel.y : uTexel.x;\n"
    "  float lLocal;\n"
    "  if (steeper1) { stepLength = -stepLength; lLocal = 0.5 * (l1 + lM); } else { lLocal = 0.5 * (l2 + lM); }\n"
    "  vec2 uv = vUV;\n"
    "  if (horizontal) uv.y += stepLength * 0.5; else uv.x += stepLength * 0.5;\n"
    "  vec2 along = horizontal ? vec2(uTexel.x, 0.0) : vec2(0.0, uTexel.y);\n"
    "  vec2 uv1 = uv - along;\n"
    "  vec2 uv2 = uv + along;\n"
    "  float e1 = LumaAt(uv1) - lLocal;\n"
    "  float e2 = LumaAt(uv2) - lLocal;\n"
    "  bool done1 = abs(e1) >= gScaled;\n"
    "  bool done2 = abs(e2) >= gScaled;\n"
    "  if (!done1) uv1 -= along;\n"
    "  if (!done2) uv2 += along;\n"
    "  const float kStep[11] = float[11](1.0, 1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 2.0, 2.0, 4.0, 8.0);\n"
    "  for (int i = 0; i < 11; ++i) {\n"
    "    if (done1 && done2) break;\n"
    "    if (!done1) e1 = LumaAt(uv1) - lLocal;\n"
    "    if (!done2) e2 = LumaAt(uv2) - lLocal;\n"
    "    done1 = abs(e1) >= gScaled;\n"
    "    done2 = abs(e2) >= gScaled;\n"
    "    if (!done1) uv1 -= along * kStep[i];\n"
    "    if (!done2) uv2 += along * kStep[i];\n"
    "  }\n"
    "  float d1 = horizontal ? vUV.x - uv1.x : vUV.y - uv1.y;\n"
    "  float d2 = horizontal ? uv2.x - vUV.x : uv2.y - vUV.y;\n"
    "  bool nearer1 = d1 < d2;\n"
    "  float pixelOffset = 0.5 - min(d1, d2) / (d1 + d2);\n"
    "  bool centerSmaller = lM < lLocal;\n"
    "  bool slope = ((nearer1 ? e1 : e2) < 0.0) != centerSmaller;\n"
    "  float offset = slope ? pixelOffset : 0.0;\n"
    "  float lAverage = (1.0 / 12.0) * (2.0 * (lSN + lWE) + lNW + lNE + lSW + lSE);\n"
    "  float sub = clamp(abs(lAverage - lM) / range, 0.0, 1.0);\n"
    "  sub = (-2.0 * sub + 3.0) * sub * sub;\n"
    "  offset = max(offset, sub * sub * 0.75);\n"
    "  vec2 uvOut = vUV;\n"
    "  if (horizontal) uvOut.y += offset * stepLength; else uvOut.x += offset * stepLength;\n"
    "  oColor = vec4(textureLod(uTex, uvOut, 0.0).rgb, center.a);\n"
    "}\n";

// The FXAA pass's output without samples: a texture of the picture's pixels (made again when they change).
bool EnsureFxaaTemp() {
    if (g_fxaaTempFbo != 0 && g_fxaaTempWidth == g_width && g_fxaaTempHeight == g_height) return true;
    if (g_fxaaTempFbo != 0) GlDeleteFramebuffer(g_fxaaTempFbo);
    if (g_fxaaTempTex != 0) GlDeleteTexture(g_fxaaTempTex);
    glGenTextures(1, &g_fxaaTempTex);
    GlBindTexture2D(g_fxaaTempTex);
    GlFlushActiveTexture();
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, g_width, g_height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    SetDefaultSampler(GL_NEAREST);
    glGenFramebuffers(1, &g_fxaaTempFbo);
    GlBindFramebuffer(g_fxaaTempFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_fxaaTempTex, 0);
    g_fxaaTempWidth = g_width;
    g_fxaaTempHeight = g_height;
    return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}
}  // namespace

int SetAntialiasing(int samples, bool fxaa) {
    g_msaaWanted = std::max(0, samples);
    g_fxaa = fxaa;
    if (!g_ready) return 0;
    // The samples: a power of two from 2, at most what the driver has (GL_MAX_SAMPLES: 8 on AMD's OpenGL, more on some
    // NVIDIA drivers; WebGL 2: 4 or more), fewer while it cannot complete the surfaces (memory).
    GLint most = 0;
    glGetIntegerv(GL_MAX_SAMPLES, &most);
    int wanted = 0;
    if (g_msaaWanted >= 2) {
        wanted = 2;
        while (wanted * 2 <= g_msaaWanted && wanted < 16) wanted *= 2;
    }
    int use = std::min(wanted, static_cast<int>(most));
    if (use < 2) use = 0;
    if (wanted > use) DOTD_LOG("gfx: MSAA %dx: the driver has at most %d samples", wanted, static_cast<int>(most));
    if (use != g_msaaSamples) {
        while (use >= 2 && !BuildSurfaces(use)) {
            DOTD_LOG("gfx: MSAA %dx: the surfaces could not be made (%dx%d pixels)", use, g_width, g_height);
            use /= 2;
        }
        if (use < 2) {
            use = 0;
            BuildSurfaces(0);
        }
        g_msaaSamples = use;
        BindCurrent();
    }
    RefreshDirectFbo0();
    DOTD_LOG("gfx: anti-aliasing %s", AntialiasingName());
    return g_msaaSamples;
}

int MsaaSamples() { return g_msaaSamples; }
int MaxMsaaSamples() { return g_maxMsaaSamples; }
bool FxaaEnabled() { return g_fxaa; }

const char* AntialiasingName() {
    static char name[40];
    if (g_msaaSamples > 0) {
        std::snprintf(name, sizeof(name), "MSAA %dx%s%s", g_msaaSamples, g_alphaToCoverage ? " + A2C" : "", g_fxaa ? " + FXAA" : "");
        return name;
    }
    return g_fxaa ? "FXAA" : "off";
}

void SetAlphaToCoverage(bool on) {
    if (g_alphaToCoverage == on) return;
    g_alphaToCoverage = on;
    if (g_ready) DOTD_LOG("gfx: alpha-to-coverage %s%s", on ? "on" : "off", g_msaaSamples == 0 ? " (with MSAA only)" : "");
}

bool AlphaToCoverageEnabled() { return g_alphaToCoverage; }

void AntialiasScene() {
    if (!g_ready || !g_fxaa) return;
    if (g_fxaaProgram == 0) {
        g_fxaaProgram = Link(kBlitVS, kFxaaFS);
        GLint linked = 0;
        glGetProgramiv(g_fxaaProgram, GL_LINK_STATUS, &linked);
        if (!linked) {
            DOTD_LOG("gfx: FXAA unavailable (its program did not link)");
            glDeleteProgram(g_fxaaProgram);
            g_fxaaProgram = 0;
            g_fxaa = false;
            return;
        }
        g_fxaaTex = glGetUniformLocation(g_fxaaProgram, "uTex");
        g_fxaaTexel = glGetUniformLocation(g_fxaaProgram, "uTexel");
    }
    // The picture to read: g_colorTex (resolved first under multisampling). The output: the multisampled surface itself
    // (every sample of a pixel gets the pass's colour; nothing reads g_colorTex meanwhile), or without samples a texture
    // of its own, copied back into the internal target (the pass cannot write the texture it reads).
    ResolveInternal();
    const bool multisampled = g_msFbo != 0;
    if (!multisampled && !EnsureFxaaTemp()) {
        DOTD_LOG("gfx: FXAA unavailable (no frame buffer for its output)");
        g_fxaa = false;
        return;
    }
    GlBindFramebuffer(multisampled ? g_msFbo : g_fxaaTempFbo);
    GlViewport(0, 0, g_width, g_height);
    GlCap(GL_BLEND, false);
    GlCap(GL_DEPTH_TEST, false);
    GlCap(GL_CULL_FACE, false);
    GlUseProgram(g_fxaaProgram);
    glUniform1i(g_fxaaTex, 0);
    const float texel[2] = {1.0f / static_cast<float>(g_width), 1.0f / static_cast<float>(g_height)};
    glUniform2fv(g_fxaaTexel, 1, texel);
    GlActiveTexture(0);
    GlBindTexture2D(g_colorTex);
    GlBindVertexArray(g_vao);
    perf::Add(perf::kDraws);
    ApplyAlphaCoverage();
    GlShadingRate(GL_SHADING_RATE_1X1_PIXELS_QCOM);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    if (multisampled) {
        g_msDirty = true;
    } else if (g_msaaRenderToTex && g_msaaSamples > 0) {
        // g_fbo uses EXT_multisampled_render_to_texture (multisampled color): glBlitFramebuffer from single-sampled
        // g_fxaaTempFbo into a multisampled FBO is illegal in GLES. Copy back via a fullscreen quad instead.
        GlBindFramebuffer(g_fbo);
        GlViewport(0, 0, g_width, g_height);
        GlUseProgram(g_quadProgram);
        glUniform4f(g_quadRect, -1.0f, -1.0f, 1.0f, 1.0f);
        glUniform4f(g_quadColor, 1.0f, 1.0f, 1.0f, 1.0f);
        glUniform1i(g_quadTex, 0);
        GlActiveTexture(0);
        GlBindTexture2D(g_fxaaTempTex);
        GlBindVertexArray(g_vao);
        perf::Add(perf::kDraws);
        ApplyAlphaCoverage();
        GlShadingRate(GL_SHADING_RATE_1X1_PIXELS_QCOM);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    } else {
        ResolveSurface(g_fxaaTempFbo, g_fbo, g_width, g_height);  // (a plain copy: both single-sampled)
    }
    BindCurrent();
}

void Shutdown() {
    if (!g_ready) return;
    cg::StopPrebuild();  // (its threads use contexts that share this one's objects)
    perf::Shutdown();
    touch_overlay::Shutdown();
    ReleaseStreamMeshes();  // mesh.h: while the context and IsReady() are still there
    g_ready = false;
    if (g_vao) GlDeleteVertexArray(g_vao);
    if (g_imVao) GlDeleteVertexArray(g_imVao);
    if (g_imVbo) glDeleteBuffers(1, &g_imVbo);
    if (g_imIbo) glDeleteBuffers(1, &g_imIbo);
    DestroyRings();
    g_imBoundVbo = 0;
    g_imBoundIbo = 0;
    g_imAttribOffset = 0;
    if (g_quadProgram) glDeleteProgram(g_quadProgram);
    if (g_blitProgram) glDeleteProgram(g_blitProgram);
    if (g_imProgram) glDeleteProgram(g_imProgram);
    if (g_whiteTex) GlDeleteTexture(g_whiteTex);
    if (g_colorTex) GlDeleteTexture(g_colorTex);
    if (g_depthRb) glDeleteRenderbuffers(1, &g_depthRb);
    if (g_fbo) GlDeleteFramebuffer(g_fbo);
    DropMsSurface(&g_msFbo, &g_msColor);
    if (g_fxaaProgram) glDeleteProgram(g_fxaaProgram);
    if (g_fxaaTempFbo) GlDeleteFramebuffer(g_fxaaTempFbo);
    if (g_fxaaTempTex) GlDeleteTexture(g_fxaaTempTex);
    g_fxaaProgram = g_fxaaTempFbo = g_fxaaTempTex = 0;
    g_fxaaTempWidth = g_fxaaTempHeight = 0;
    g_msaaSamples = 0;
    for (RenderTarget& t : g_targets) {
        if (t.fbo) GlDeleteFramebuffer(t.fbo);
        if (t.texture) GlDeleteTexture(t.texture);
        DropMsSurface(&t.msFbo, &t.msColor);
    }
    g_targets.clear();
    ForgetGlState();
    ForgetVertexAttribDefaults(~0u);
    g_currentTarget = 0;
    g_directFbo0 = false;
    g_fbo0InvalidatedThisFrame = false;
    g_sceneDepthWritten = false;
    if (g_blitReadFbo != 0) GlDeleteFramebuffer(g_blitReadFbo);
    g_blitReadFbo = 0;
    g_blitReadTex = 0;
    g_vrsSupported = false;
    g_particleVrsRate = GL_SHADING_RATE_1X1_PIXELS_QCOM;
    g_shadingRate = GL_SHADING_RATE_1X1_PIXELS_QCOM;
    g_vao = g_imVao = g_imVbo = g_imIbo = 0;
    g_quadProgram = g_blitProgram = g_imProgram = g_whiteTex = g_colorTex = g_depthRb = g_fbo = 0;
}

void BeginFrame() {
    if (!g_ready) return;
    GlCap(GL_DEPTH_TEST, false);
    GlCap(GL_CULL_FACE, false);
}

void Clear(float r, float g, float b, float a) { ClearTarget(true, true, r, g, b, a); }

uint32_t CreateRenderTarget(int width, int height) {
    if (!g_ready || width <= 0 || height <= 0) return 0;
    RenderTarget t;
    t.screenShift = ScreenShiftOf(width, height);
    t.needsFullRes = (t.screenShift == 0 && !g_capPostFxCopyAllowed);
    if (t.screenShift >= 0) {  // (the pixel size and the resolution scale)
        TargetPixelsForShift(t.screenShift, g_width, g_height, &width, &height, !t.needsFullRes);
    }
    t.width = width;
    t.height = height;
    glGenTextures(1, &t.texture);
    GlBindTexture2D(t.texture);
    GlFlushActiveTexture();
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    SetDefaultSampler(GL_LINEAR);
    glGenFramebuffers(1, &t.fbo);
    GlBindFramebuffer(t.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.texture, 0);
    if (t.screenShift == 0 && g_msaaSamples == 0 && t.needsFullRes)
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, g_depthRb);
    const bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (complete) {
        // A new camera texture starts black (the PS3's video memory is not cleared either; black keeps the first
        // frames deterministic).
        GlViewport(0, 0, width, height);
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    if (!complete) {
        DOTD_LOG("gfx: render target %dx%d incomplete", width, height);
        GlDeleteFramebuffer(t.fbo);
        GlDeleteTexture(t.texture);
        return 0;
    }
    // Multisampled surface (t.msFbo) is created lazily by EnsureCurrentTargetMsaa() when 3D/depth work targets it.
    for (size_t i = 0; i < g_targets.size(); ++i) {
        if (g_targets[i].fbo == 0) {
            g_targets[i] = t;
            return static_cast<uint32_t>(i + 1);
        }
    }
    g_targets.push_back(t);
    return static_cast<uint32_t>(g_targets.size());
}

void DestroyRenderTarget(uint32_t target) {
    if (!g_ready || target == 0 || target > g_targets.size()) return;
    RenderTarget& t = g_targets[target - 1];
    if (t.texture != 0 && t.texture == g_blitReadTex) g_blitReadTex = 0;
    if (t.fbo != 0) GlDeleteFramebuffer(t.fbo);
    if (t.texture != 0) GlDeleteTexture(t.texture);
    DropMsSurface(&t.msFbo, &t.msColor);
    t = RenderTarget();
    if (g_currentTarget == target) g_currentTarget = 0;
}

uint32_t RenderTargetTexture(uint32_t target) {
    if (target == 0) {
        if (g_directFbo0) FallbackDirectFbo0ToOffscreen();
        ResolveInternal();
        return g_colorTex;
    }
    if (target > g_targets.size()) return 0;
    RenderTarget& t = g_targets[target - 1];
    if (t.msFbo != 0 && t.msDirty) {  // (the pass about to sample it sees what was drawn: SetAntialiasing)
        ResolveSurface(t.msFbo, t.fbo, t.width, t.height);
        t.msDirty = false;
    }
    return t.texture;
}

void SetRenderTarget(uint32_t target) {
    if (target > g_targets.size() || (target != 0 && g_targets[target - 1].fbo == 0)) target = 0;
    g_currentTarget = target;  // (bound by the next draw or clear: BindCurrent)
}

uint32_t CurrentRenderTarget() { return g_currentTarget; }

void SetFrontFaceClockwise(bool clockwise) { g_frontCW = clockwise; }

void ClearTarget(bool color, bool depth, float r, float g, float b, float a) {
    if (!g_ready) return;
    if (depth) {
        EnsureCurrentTargetMsaa();
        if (g_currentTarget == 0) {
            g_sceneDepthWritten = false;
        } else if (g_currentTarget <= g_targets.size() && g_targets[g_currentTarget - 1].screenShift == 0) {
            g_sceneDepthWritten = true;
        }
    }
    BindCurrent();
    GLbitfield mask = 0;
    if (color) {
        glClearColor(r, g, b, a);
        mask |= GL_COLOR_BUFFER_BIT;
    }
    if (depth) {
        GlDepthMask(true);
        mask |= GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT;
    }
    if (mask != 0) glClear(mask);
}

uint32_t CreateTexture(TextureFormat format, int width, int height, int levelCount, const TextureLevel* levels) {
    if (!g_ready || width <= 0 || height <= 0 || levelCount <= 0) return 0;
    GLuint t = 0;
    glGenTextures(1, &t);
    GlBindTexture2D(t);
    GlFlushActiveTexture();
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    int w = width, h = height;
#if defined(__EMSCRIPTEN__) || defined(__ANDROID__)
    // WebGL / GLES take a compressed image only when its top level's sides are multiples of 4; the others are decoded.
    const bool s3tc = g_s3tc && (width & 3) == 0 && (height & 3) == 0;
#else
    const bool s3tc = g_s3tc;
#endif
    for (int level = 0; level < levelCount; ++level) {
        const auto* data = static_cast<const uint8_t*>(levels[level].data);
        switch (format) {
            case TextureFormat::kRGBA8:
                glTexImage2D(GL_TEXTURE_2D, level, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
                break;
            case TextureFormat::kR8:
                glTexImage2D(GL_TEXTURE_2D, level, GL_R8, w, h, 0, GL_RED, GL_UNSIGNED_BYTE, data);
                break;
            case TextureFormat::kASTC4x4:  // (GL_COMPRESSED_RGBA_ASTC_4x4_KHR)
                glCompressedTexImage2D(GL_TEXTURE_2D, level, 0x93B0, w, h, 0, static_cast<GLsizei>(levels[level].size), data);
                break;
            case TextureFormat::kBC1:
            case TextureFormat::kBC2:
            case TextureFormat::kBC3:
                if (s3tc) {
                    const GLenum ifmt = format == TextureFormat::kBC1   ? GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
                                        : format == TextureFormat::kBC2 ? GL_COMPRESSED_RGBA_S3TC_DXT3_EXT
                                                                        : GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
                    glCompressedTexImage2D(GL_TEXTURE_2D, level, ifmt, w, h, 0, static_cast<GLsizei>(levels[level].size),
                                           data);
                } else {
                    const std::vector<uint8_t> rgba = DecodeS3tc(format, w, h, data);
                    glTexImage2D(GL_TEXTURE_2D, level, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
                }
                break;
        }
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levelCount - 1);
#if !defined(__EMSCRIPTEN__) && !defined(__ANDROID__)
    // (GLES 3.0 / WebGL 2 has no LOD bias parameter: there the translated pixel shaders' lookups carry it, cg_to_glsl.cpp.)
    if (levelCount > 1) glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_LOD_BIAS, kPsglLodBias);
#endif
    SetDefaultSampler(GL_LINEAR);
    return t;
}

uint32_t CreateTextureRGBA8(int width, int height, const void* pixels, bool linearFilter) {
    GLuint t = 0;
    glGenTextures(1, &t);
    GlBindTexture2D(t);
    GlFlushActiveTexture();
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    SetDefaultSampler(linearFilter ? GL_LINEAR : GL_NEAREST);
    return t;
}

void SetTextureMaxLod(uint32_t texture, float lod) {
    if (!g_ready || texture == 0) return;
    GlBindTexture2D(texture);
    GlFlushActiveTexture();
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_LOD, lod);
}

void DestroyTexture(uint32_t texture) {
    GLuint t = texture;
    if (t && g_ready) GlDeleteTexture(t);
}

// The bound texture's min / mag filters for a state (see DrawState::filterMode).
void SetTextureFilter(const DrawState& state) {
    static const GLint kMin[7] = {0, GL_NEAREST, GL_LINEAR, GL_NEAREST_MIPMAP_NEAREST, GL_LINEAR_MIPMAP_NEAREST,
                                  GL_NEAREST_MIPMAP_LINEAR, GL_LINEAR_MIPMAP_LINEAR};
    static const GLint kMag[7] = {0, GL_NEAREST, GL_LINEAR, GL_NEAREST, GL_LINEAR, GL_NEAREST, GL_LINEAR};
    if (state.filterMode >= 1 && state.filterMode <= 6) {
        GlTexParameter2D(GL_TEXTURE_MIN_FILTER, kMin[state.filterMode]);
        GlTexParameter2D(GL_TEXTURE_MAG_FILTER, kMag[state.filterMode]);
        return;
    }
    GLint minFilter = state.linear ? GL_LINEAR : GL_NEAREST;
    if (state.mipmaps) minFilter = state.linear ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST;
    GlTexParameter2D(GL_TEXTURE_MIN_FILTER, minFilter);
    GlTexParameter2D(GL_TEXTURE_MAG_FILTER, state.linear ? GL_LINEAR : GL_NEAREST);
}

// The sampler part of a state (filter, mips, addressing) as one word, never 0.
uint32_t SamplerKey(const DrawState& state) {
    return 0x80000000u | static_cast<uint32_t>(state.filterMode) | (state.linear ? 0x100u : 0u) |
           (state.mipmaps ? 0x200u : 0u) | (static_cast<uint32_t>(state.addressU) << 12) |
           (static_cast<uint32_t>(state.addressV) << 16);
}

// The sampler state of `state` on `texture`, bound on the active unit: the filters and the addressing (GlTexParameter2D
// skips what the texture already has); nothing at all when the texture's last full sampler state was this one.
void ApplySamplerState(uint32_t texture, const DrawState& state) {
    const uint32_t key = SamplerKey(state);
    const bool shadowed = texture < kShadowTextureNames;
    if (shadowed && texture < g_textureParams.size() && g_textureParams[texture].samplerKey == key) return;
    SetTextureFilter(state);
    GlTexParameter2D(GL_TEXTURE_WRAP_S, GlAddress(state.addressU));
    GlTexParameter2D(GL_TEXTURE_WRAP_T, GlAddress(state.addressV));
    // (GlTexParameter2D made the entry when the unit's binding is known; a change clears the key, so it is set last)
    if (shadowed && texture < g_textureParams.size() && g_activeUnit >= 0 && g_activeUnit < kShadowUnits &&
        (g_unitKnown & (1u << g_activeUnit)) != 0 && g_unitTexture[g_activeUnit] == texture &&
        g_textureParams[texture].known == 0xf) {
        g_textureParams[texture].samplerKey = key;
    }
}

void ApplyState(const DrawState& state) {
    if (!g_ready) return;
    if (g_currentTarget == 0 && g_directFbo0 && g_sceneDepthWritten && (state.depthTest || state.depthWrite)) {
        FallbackDirectFbo0ToOffscreen();
    }
    if (state.blend) {
        GlCap(GL_BLEND, true);
        GlBlendFunc(GlBlend(state.srcBlend), GlBlend(state.dstBlend));
    } else {
        GlCap(GL_BLEND, false);
    }
    if (state.depthTest) {
        GlCap(GL_DEPTH_TEST, true);
        GlDepthFunc((g_drawExperiment & 2) != 0 ? GL_NEVER : GL_LEQUAL);  // (DEV: SetDrawExperiment)
    } else {
        GlCap(GL_DEPTH_TEST, false);
    }
    GlDepthMask(state.depthWrite);
    if (state.cull == 0) {
        GlCap(GL_CULL_FACE, false);
    } else {
        GlCap(GL_CULL_FACE, true);
        GlFrontFace(g_frontCW ? GL_CW : GL_CCW);
        GlCullFace(state.cull == 1 ? GL_BACK : GL_FRONT);
    }
}

void SetViewProjection(const float matrix[16]) { std::memcpy(g_viewProj, matrix, sizeof(g_viewProj)); }

// mesh.h: a draw outside DrawPrimitive goes into the current render target.
void BindTarget() {
    if (!g_ready) return;
    if (g_currentTarget != 0 && g_currentTarget <= g_targets.size() && g_targets[g_currentTarget - 1].screenShift == 0) {
        g_sceneDepthWritten = true;
    }
    EnsureCurrentTargetMsaa();
    BindCurrent();
}

// mesh.h: a texture unit's texture and sampler state (the shader's samplers sit on the units of their registers).
void BindTextureUnit(int unit, uint32_t texture, const DrawState& state) {
    if (!g_ready) return;
    if ((g_drawExperiment & 4) != 0) texture = 0;  // (DEV: SetDrawExperiment, every texture a 1x1 one)
    GlActiveTexture(unit);
    GlBindTexture2D(texture != 0 ? texture : g_whiteTex);
    if (texture != 0) ApplySamplerState(texture, state);
}

int ActiveTextureUnit() {
    if (!g_ready) return 0;
    if (g_activeUnit >= 0) return g_activeUnit;  // the shadow (GlActiveTexture)
    GLint unit = GL_TEXTURE0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
    g_activeUnit = static_cast<int>(unit - GL_TEXTURE0);
    g_glActiveUnit = g_activeUnit;
    return g_activeUnit;
}

void SetActiveTextureUnit(int unit) {
    if (!g_ready) return;
    GlActiveTexture(unit);
}

void GlActiveTexture(int unit) { g_activeUnit = unit; }  // lazily: FlushActiveUnit

void GlFlushActiveTexture() { FlushActiveUnit(); }

void GlUseProgram(uint32_t program) {
    if (g_programKnown && g_program == program) return;
    glUseProgram(program);
    perf::Add(perf::kPrograms);
    g_program = program;
    g_programKnown = true;
}

uint32_t GlBoundProgram() { return g_programKnown ? g_program : 0; }

void GlBindVertexArray(uint32_t vao) {
    if (g_vaoKnown && g_boundVao == vao) return;
    glBindVertexArray(vao);
    perf::Add(perf::kVaoBinds);
    g_boundVao = vao;
    g_vaoKnown = true;
}

void GlDeleteVertexArray(uint32_t vao) {
    GLuint name = vao;
    glDeleteVertexArrays(1, &name);
    if (g_vaoKnown && g_boundVao == vao) g_boundVao = 0;  // GL: deleting the bound vertex array object binds 0
}

void ForgetPrograms() {
    if (!g_ready) return;
    // The programs are being deleted: their names may be given out again. GL keeps a deleted program that is current
    // alive until another one is bound, so the binding is given up here.
    glUseProgram(0);
    g_program = 0;
    g_programKnown = true;
    g_alphaTest.clear();
    g_alphaTestLast = nullptr;
    g_alphaTestLastProgram = 0;
}

void SetAlphaTest(uint32_t program, int func, float ref) {
    if (!g_ready || program == 0) return;
    AlphaTestUniforms* u = g_alphaTestLast;
    if (u == nullptr || g_alphaTestLastProgram != program) {
        auto found = g_alphaTest.find(program);
        if (found == g_alphaTest.end()) {
            AlphaTestUniforms entry;
            entry.funcLocation = glGetUniformLocation(program, "dotd_alphaFunc");
            entry.refLocation = glGetUniformLocation(program, "dotd_alphaRef");
            entry.coverageLocation = glGetUniformLocation(program, "dotd_alphaCoverage");
            found = g_alphaTest.emplace(program, entry).first;
        }
        u = &found->second;
        g_alphaTestLast = u;
        g_alphaTestLastProgram = program;
    }
    if (u->funcLocation >= 0 && !(u->funcKnown && u->func == func)) {
        GlUseProgram(program);
        glUniform1i(u->funcLocation, func);
        perf::Add(perf::kUniforms);
        u->func = func;
        u->funcKnown = true;
    }
    if (u->refLocation >= 0 && !(u->refKnown && std::memcmp(&u->ref, &ref, sizeof ref) == 0)) {
        GlUseProgram(program);
        glUniform1f(u->refLocation, ref);
        perf::Add(perf::kUniforms);
        u->ref = ref;
        u->refKnown = true;
    }
    // Alpha-to-coverage: RenderWare's tests 5 / 7 (greater, greater-equal) keep the alpha above the reference, 2 / 4
    // (less, less-equal) below it. (ApplyState came first: the blend cap is this draw's.)
    const int sign = u->coverageLocation < 0 ? 0 : CoverageSign(g_fixed.blend != 0, func == 5 || func == 7, func == 2 || func == 4);
    if (u->coverageLocation >= 0 && !(u->coverageKnown && u->coverage == sign)) {
        GlUseProgram(program);
        glUniform1i(u->coverageLocation, sign);
        perf::Add(perf::kUniforms);
        u->coverage = sign;
        u->coverageKnown = true;
    }
    g_coverageNext = sign != 0;
}

void ApplyAlphaCoverage() {
    const bool on = g_coverageNext;
    g_coverageNext = false;  // (one draw: a draw that did not ask for it has it off)
    if (g_coverageOn == (on ? 1 : 0)) return;
    if (on) glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    else glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    g_coverageOn = on ? 1 : 0;
}

void GlBindTexture2D(uint32_t texture) {
    const int unit = g_activeUnit;
    if (unit < 0 || unit >= kShadowUnits) {
        FlushActiveUnit();
        glBindTexture(GL_TEXTURE_2D, texture);
        perf::Add(perf::kTextureBinds);
        if (unit < 0) g_unitKnown = 0;  // an unknown unit: any of them may have changed
        return;
    }
    const uint32_t bit = 1u << unit;
    if ((g_unitKnown & bit) != 0 && g_unitTexture[unit] == texture) return;
    FlushActiveUnit();
    glBindTexture(GL_TEXTURE_2D, texture);
    perf::Add(perf::kTextureBinds);
    g_unitTexture[unit] = texture;
    g_unitKnown |= bit;
}

void GlTexParameter2D(uint32_t pname, int value) {
    int index = -1;
    switch (pname) {
        case GL_TEXTURE_MIN_FILTER: index = 0; break;
        case GL_TEXTURE_MAG_FILTER: index = 1; break;
        case GL_TEXTURE_WRAP_S: index = 2; break;
        case GL_TEXTURE_WRAP_T: index = 3; break;
        default: break;
    }
    const int unit = g_activeUnit;
    const bool bound = unit >= 0 && unit < kShadowUnits && (g_unitKnown & (1u << unit)) != 0;
    if (index < 0 || !bound) {
        FlushActiveUnit();
        glTexParameteri(GL_TEXTURE_2D, pname, value);
        if (index >= 0) g_textureParams.clear();  // a texture the shadow cannot name changed
        return;
    }
    const GLuint texture = g_unitTexture[unit];
    if (texture >= kShadowTextureNames) {
        FlushActiveUnit();
        glTexParameteri(GL_TEXTURE_2D, pname, value);
        return;
    }
    if (texture >= g_textureParams.size()) g_textureParams.resize(texture + 1);
    TextureParams& params = g_textureParams[texture];
    const uint8_t bit = static_cast<uint8_t>(1u << index);
    if ((params.known & bit) != 0 && params.value[index] == value) return;
    FlushActiveUnit();
    glTexParameteri(GL_TEXTURE_2D, pname, value);
    perf::Add(perf::kSamplerParams);
    params.value[index] = value;
    params.known |= bit;
    params.samplerKey = 0;  // (ApplySamplerState sets it again after a full state)
}

void GlDeleteTexture(uint32_t texture) {
    GLuint name = texture;
    glDeleteTextures(1, &name);
    // GL: a deleted texture bound to a unit of the context leaves that unit bound to 0.
    for (int unit = 0; unit < kShadowUnits; ++unit) {
        if ((g_unitKnown & (1u << unit)) != 0 && g_unitTexture[unit] == texture) g_unitTexture[unit] = 0;
    }
    if (texture < g_textureParams.size()) g_textureParams[texture] = TextureParams();
}

void GlCap(uint32_t cap, bool on) {
    int8_t* known = cap == GL_BLEND ? &g_fixed.blend : cap == GL_DEPTH_TEST ? &g_fixed.depthTest : cap == GL_CULL_FACE ? &g_fixed.cullFace : nullptr;
    if (known != nullptr && *known == (on ? 1 : 0)) return;
    if (on) glEnable(cap);
    else glDisable(cap);
    if (known != nullptr) *known = on ? 1 : 0;
}

void GlBlendFunc(uint32_t src, uint32_t dst) {
    if (g_fixed.blendFuncKnown && g_fixed.blendSrc == src && g_fixed.blendDst == dst) return;
    glBlendFunc(src, dst);
    g_fixed.blendSrc = src;
    g_fixed.blendDst = dst;
    g_fixed.blendFuncKnown = true;
}

void GlDepthFunc(uint32_t func) {
    if (g_fixed.depthFuncKnown && g_fixed.depthFunc == func) return;
    glDepthFunc(func);
    g_fixed.depthFunc = func;
    g_fixed.depthFuncKnown = true;
}

void GlDepthMask(bool write) {
    if (g_fixed.depthMask == (write ? 1 : 0)) return;
    glDepthMask(write ? 1 : 0);
    g_fixed.depthMask = write ? 1 : 0;
}

void GlFrontFace(uint32_t mode) {
    if (g_fixed.frontFaceKnown && g_fixed.frontFace == mode) return;
    glFrontFace(mode);
    g_fixed.frontFace = mode;
    g_fixed.frontFaceKnown = true;
}

void GlCullFace(uint32_t mode) {
    if (g_fixed.cullModeKnown && g_fixed.cullMode == mode) return;
    glCullFace(mode);
    g_fixed.cullMode = mode;
    g_fixed.cullModeKnown = true;
}

void* AllocStreamRingVbo(size_t bytes, size_t alignment, uint32_t* outVbo, size_t* outOffset) {
    if (!g_ready || g_vboRing.mapped == nullptr) return nullptr;
    size_t off = 0;
    void* ptr = g_vboRing.Alloc(bytes, alignment, &off);
    if (ptr == nullptr) return nullptr;
    *outVbo = g_vboRing.buffer;
    *outOffset = off;
    return ptr;
}

void* AllocStreamRingIbo(size_t bytes, size_t alignment, uint32_t* outIbo, size_t* outOffset) {
    if (!g_ready || g_iboRing.mapped == nullptr) return nullptr;
    size_t off = 0;
    void* ptr = g_iboRing.Alloc(bytes, alignment, &off);
    if (ptr == nullptr) return nullptr;
    *outIbo = g_iboRing.buffer;
    *outOffset = off;
    return ptr;
}

void GlShadingRate(uint32_t rate) {
    if (!g_vrsSupported || g_shadingRate == rate) return;
    gl::glShadingRateQCOM(static_cast<GLenum>(rate));
    g_shadingRate = rate;
}

uint32_t ParticleShadingRate() { return g_particleVrsRate; }

bool GlBlendAndNoDepthWrite() { return g_fixed.blend == 1 && g_fixed.depthMask == 0 && g_coverageOn != 1; }

void DrawPrimitive(Primitive primitive, const Vertex* vertices, int count, const uint16_t* indices, int indexCount,
                   const float* model, const float* colorScale, const DrawState& state) {
    if (!g_ready || count <= 0) return;
    if (indices != nullptr && indexCount <= 0) return;
    static const float kIdentity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    static const float kOne[4] = {1, 1, 1, 1};
    if (state.depthTest || state.depthWrite) {
        EnsureCurrentTargetMsaa();
        if (g_currentTarget == 0 && g_directFbo0 && g_sceneDepthWritten) {
            FallbackDirectFbo0ToOffscreen();
        }
    }
    BindCurrent();
    // Fast path for unblended fullscreen quads in DrawPrimitive:
    //  (a) 1:1 same-size untinted copy of another render target -> hardware glBlitFramebuffer (bit-exact, skips g_imProgram).
    //  (b) Otherwise on an offscreen target -> invalidate GL_COLOR_ATTACHMENT0 to skip useless GMEM load on tile GPUs.
    if (!state.blend && !state.alphaTest && !state.depthTest && !state.depthWrite &&
        model == nullptr && count == 4 && indices == nullptr && primitive == Primitive::kTriangleStrip) {
        float nx[4], ny[4];
        float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
        bool valid = true;
        for (int i = 0; i < 4; ++i) {
            const float x = vertices[i].x, y = vertices[i].y, z = vertices[i].z;
            const float w = g_viewProj[3] * x + g_viewProj[7] * y + g_viewProj[11] * z + g_viewProj[15];
            if (std::fabs(w) < 1e-6f) { valid = false; break; }
            nx[i] = (g_viewProj[0] * x + g_viewProj[4] * y + g_viewProj[8] * z + g_viewProj[12]) / w;
            ny[i] = (g_viewProj[1] * x + g_viewProj[5] * y + g_viewProj[9] * z + g_viewProj[13]) / w;
            if (nx[i] < minX) minX = nx[i];
            if (nx[i] > maxX) maxX = nx[i];
            if (ny[i] < minY) minY = ny[i];
            if (ny[i] > maxY) maxY = ny[i];
        }
        const bool fullQuad = valid && minX <= -0.999f && maxX >= 0.999f && minY <= -0.999f && maxY >= 0.999f;
        if (fullQuad && g_blitCopyAllowed && state.texture != 0 && !CurrentTargetMultisampled()) {
            const bool unitScale = (colorScale == nullptr) ||
                (colorScale[0] == 1.0f && colorScale[1] == 1.0f && colorScale[2] == 1.0f && colorScale[3] == 1.0f);
            bool whiteVerts = unitScale;
            for (int i = 0; i < 4 && whiteVerts; ++i) {
                whiteVerts = (vertices[i].rgba[0] == 255 && vertices[i].rgba[1] == 255 &&
                              vertices[i].rgba[2] == 255 && vertices[i].rgba[3] == 255);
            }
            if (whiteVerts) {
                // Verify exact axis-aligned UV mapping (either unflipped or Y-flipped).
                bool matchNormal = true, matchFlipY = true;
                for (int i = 0; i < 4; ++i) {
                    const float expectU = nx[i] < 0.0f ? 0.0f : 1.0f;
                    const float expectVNormal = ny[i] < 0.0f ? 0.0f : 1.0f;
                    const float expectVFlip = ny[i] < 0.0f ? 1.0f : 0.0f;
                    if (std::fabs(vertices[i].u - expectU) > 1e-3f) { matchNormal = matchFlipY = false; break; }
                    if (std::fabs(vertices[i].v - expectVNormal) > 1e-3f) matchNormal = false;
                    if (std::fabs(vertices[i].v - expectVFlip) > 1e-3f) matchFlipY = false;
                }
                if (matchNormal || matchFlipY) {
                    const int dstW = g_currentTarget != 0 ? g_targets[g_currentTarget - 1].width : g_width;
                    const int dstH = g_currentTarget != 0 ? g_targets[g_currentTarget - 1].height : g_height;
                    for (size_t i = 0; i < g_targets.size(); ++i) {
                        const RenderTarget& src = g_targets[i];
                        if (src.fbo == 0 || src.texture != state.texture || (i + 1) == g_currentTarget) continue;
                        if (src.width == dstW && src.height == dstH) {
                            const GLuint dstFbo = g_fboKnown ? g_boundFbo : 0;
                            if (g_currentTarget != 0 && gl::glInvalidateFramebuffer != nullptr) {
                                static const GLenum kColorAtt = GL_COLOR_ATTACHMENT0;
                                gl::glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &kColorAtt);
                            }
                            if (g_blitReadFbo == 0) glGenFramebuffers(1, &g_blitReadFbo);
                            glBindFramebuffer(GL_READ_FRAMEBUFFER, g_blitReadFbo);
                            if (g_blitReadTex != src.texture) {
                                glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, src.texture, 0);
                                g_blitReadTex = src.texture;
                            }
                            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dstFbo);
                            const GLint sy0 = matchFlipY ? src.height : 0;
                            const GLint sy1 = matchFlipY ? 0 : src.height;
                            glBlitFramebuffer(0, sy0, src.width, sy1, 0, 0, dstW, dstH, GL_COLOR_BUFFER_BIT, GL_NEAREST);
                            glBindFramebuffer(GL_FRAMEBUFFER, dstFbo);
                            g_boundFbo = dstFbo;
                            g_fboKnown = true;
                            perf::Add(perf::kDraws);
                            GlDepthMask(true);
                            return;
                        }
                        break;
                    }
                }
            }
        }
        if (fullQuad && g_currentTarget != 0 && gl::glInvalidateFramebuffer != nullptr) {
            static const GLenum kColorAtt = GL_COLOR_ATTACHMENT0;
            gl::glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &kColorAtt);
        }
    }
    GlUseProgram(g_imProgram);
    // The uniforms: only what differs from the last upload (g_imUniforms; the sampler's unit was set at Init).
    ImUniforms& u = g_imUniforms;
    const float* modelMatrix = model != nullptr ? model : kIdentity;
    const float* scale = colorScale != nullptr ? colorScale : kOne;
    const bool test = state.alphaTest;
    const int coverage = CoverageSign(state.blend, test && (state.alphaFunc == Compare::kGreater || state.alphaFunc == Compare::kGreaterEqual),
                                      test && (state.alphaFunc == Compare::kLess || state.alphaFunc == Compare::kLessEqual));
    const float alphaTest[3] = {test ? static_cast<float>(state.alphaFunc) : 7.0f, state.alphaRef, static_cast<float>(coverage)};
    const int useTex = state.texture != 0 ? 1 : 0;
    if (!u.known || std::memcmp(u.viewProj, g_viewProj, sizeof u.viewProj) != 0) {
        glUniformMatrix4fv(g_imViewProj, 1, 0, g_viewProj);
        std::memcpy(u.viewProj, g_viewProj, sizeof u.viewProj);
        perf::Add(perf::kUniforms);
    }
    if (!u.known || std::memcmp(u.model, modelMatrix, sizeof u.model) != 0) {
        glUniformMatrix4fv(g_imModel, 1, 0, modelMatrix);
        std::memcpy(u.model, modelMatrix, sizeof u.model);
        perf::Add(perf::kUniforms);
    }
    if (!u.known || std::memcmp(u.colorScale, scale, sizeof u.colorScale) != 0) {
        glUniform4fv(g_imColorScale, 1, scale);
        std::memcpy(u.colorScale, scale, sizeof u.colorScale);
        perf::Add(perf::kUniforms);
    }
    if (!u.known || u.useTex != useTex) {
        glUniform1i(g_imUseTex, useTex);
        u.useTex = useTex;
        perf::Add(perf::kUniforms);
    }
    if (!u.known || std::memcmp(u.alphaTest, alphaTest, sizeof u.alphaTest) != 0) {
        glUniform4f(g_imAlphaTest, alphaTest[0], alphaTest[1], alphaTest[2], 0);
        std::memcpy(u.alphaTest, alphaTest, sizeof u.alphaTest);
        perf::Add(perf::kUniforms);
    }
    u.known = true;
    GlActiveTexture(0);
    GlBindTexture2D(state.texture != 0 ? state.texture : g_whiteTex);
    if (state.texture != 0) ApplySamplerState(state.texture, state);
    ApplyState(state);
    GlBindVertexArray(g_imVao);
    const size_t vBytes = static_cast<size_t>(count) * sizeof(Vertex);
    const size_t iBytes = indices != nullptr ? static_cast<size_t>(indexCount) * sizeof(uint16_t) : 0;
    size_t vOff = 0, iOff = 0;
    void* vDst = g_vboRing.Alloc(vBytes, sizeof(Vertex), &vOff);
    void* iDst = (vDst != nullptr && indices != nullptr) ? g_iboRing.Alloc(iBytes, 4, &iOff) : nullptr;
    const bool useRing = (vDst != nullptr && (indices == nullptr || iDst != nullptr));

    perf::Add(perf::kDraws);
    g_coverageNext = coverage != 0;
    ApplyAlphaCoverage();
    {
        const int stage = gpuprof::CurrentStage();
        const bool particleVrs = state.blend && !state.depthWrite && !state.alphaTest &&
                                 (stage == 10 || (stage >= 13 && stage <= 15));
        GlShadingRate(particleVrs ? g_particleVrsRate : GL_SHADING_RATE_1X1_PIXELS_QCOM);
    }

    if (useRing) {
        std::memcpy(vDst, vertices, vBytes);
        perf::Add(perf::kBufferBytes, vBytes + iBytes);
        if (indices != nullptr) {
            std::memcpy(iDst, indices, iBytes);
            if (g_imBoundIbo != g_iboRing.buffer) {
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_iboRing.buffer);
                g_imBoundIbo = g_iboRing.buffer;
            }
            if (g_imBoundVbo != g_vboRing.buffer || g_imAttribOffset != vOff) {
                glBindBuffer(GL_ARRAY_BUFFER, g_vboRing.buffer);
                glVertexAttribPointer(0, 3, GL_FLOAT, 0, sizeof(Vertex), reinterpret_cast<const void*>(vOff + 0));
                glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, 1, sizeof(Vertex), reinterpret_cast<const void*>(vOff + 12));
                glVertexAttribPointer(2, 2, GL_FLOAT, 0, sizeof(Vertex), reinterpret_cast<const void*>(vOff + 16));
                g_imBoundVbo = g_vboRing.buffer;
                g_imAttribOffset = vOff;
            }
            glDrawElements(GlPrimitive(primitive), indexCount, GL_UNSIGNED_SHORT, reinterpret_cast<const void*>(iOff));
        } else {
            if (g_imBoundVbo != g_vboRing.buffer || g_imAttribOffset != 0) {
                glBindBuffer(GL_ARRAY_BUFFER, g_vboRing.buffer);
                glVertexAttribPointer(0, 3, GL_FLOAT, 0, sizeof(Vertex), reinterpret_cast<const void*>(0));
                glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, 1, sizeof(Vertex), reinterpret_cast<const void*>(12));
                glVertexAttribPointer(2, 2, GL_FLOAT, 0, sizeof(Vertex), reinterpret_cast<const void*>(16));
                g_imBoundVbo = g_vboRing.buffer;
                g_imAttribOffset = 0;
            }
            glDrawArrays(GlPrimitive(primitive), static_cast<GLint>(vOff / sizeof(Vertex)), count);
        }
    } else {
        glBindBuffer(GL_ARRAY_BUFFER, g_imVbo);
        if (g_imBoundVbo != g_imVbo || g_imAttribOffset != 0) {
            glVertexAttribPointer(0, 3, GL_FLOAT, 0, sizeof(Vertex), reinterpret_cast<const void*>(0));
            glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, 1, sizeof(Vertex), reinterpret_cast<const void*>(12));
            glVertexAttribPointer(2, 2, GL_FLOAT, 0, sizeof(Vertex), reinterpret_cast<const void*>(16));
            g_imBoundVbo = g_imVbo;
            g_imAttribOffset = 0;
        }
        glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vBytes), vertices, GL_STREAM_DRAW);
        perf::Add(perf::kBufferUploads, indices != nullptr ? 2 : 1);
        perf::Add(perf::kBufferBytes, vBytes + iBytes);
        if (indices != nullptr) {
            if (g_imBoundIbo != g_imIbo) {
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_imIbo);
                g_imBoundIbo = g_imIbo;
            }
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(iBytes), indices, GL_STREAM_DRAW);
            glDrawElements(GlPrimitive(primitive), indexCount, GL_UNSIGNED_SHORT, nullptr);
        } else {
            glDrawArrays(GlPrimitive(primitive), 0, count);
        }
    }
    ForgetVertexAttribDefaults(0x7u);  // g_imVao's arrays (slots 0..2): see DrawMesh
    GlDepthMask(true);
}

void DrawQuad(uint32_t texture, float x0, float y0, float x1, float y1, uint32_t rgba) {
    if (!g_ready) return;
    float nx0, ny0, nx1, ny1;
    ToNdc(x0, y1, &nx0, &ny0);  // bottom-left
    ToNdc(x1, y0, &nx1, &ny1);  // top-right
    BindCurrent();
    GlCap(GL_BLEND, true);
    GlBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    GlUseProgram(g_quadProgram);
    perf::Add(perf::kUniforms, 3);
    perf::Add(perf::kDraws);
    glUniform4f(g_quadRect, nx0, ny0, nx1, ny1);
    glUniform4f(g_quadColor, ((rgba >> 24) & 0xff) / 255.0f, ((rgba >> 16) & 0xff) / 255.0f,
                ((rgba >> 8) & 0xff) / 255.0f, (rgba & 0xff) / 255.0f);
    glUniform1i(g_quadTex, 0);
    GlActiveTexture(0);
    GlBindTexture2D(texture ? texture : g_whiteTex);
    GlBindVertexArray(g_vao);
    ApplyAlphaCoverage();
    GlShadingRate(GL_SHADING_RATE_1X1_PIXELS_QCOM);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

bool ReadTarget(uint8_t* rgba) {
    if (!g_ready) return false;
    std::vector<uint8_t> rows(static_cast<size_t>(g_width) * g_height * 4);
    if (!g_directFbo0) ResolveInternal();
    GlBindFramebuffer(g_directFbo0 ? 0 : g_fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, g_width, g_height, GL_RGBA, GL_UNSIGNED_BYTE, rows.data());
    const size_t stride = static_cast<size_t>(g_width) * 4;
    if (g_width == g_baseWidth && g_height == g_baseHeight) {
        for (int y = 0; y < g_height; ++y)  // GL's row 0 is the bottom
            std::memcpy(rgba + static_cast<size_t>(y) * stride, rows.data() + static_cast<size_t>(g_height - 1 - y) * stride, stride);
        return true;
    }
    for (int y = 0; y < g_baseHeight; ++y) {  // under a resolution scale: the nearest pixel, at the size the game knows
        const int sy = g_height - 1 - y * g_height / g_baseHeight;
        for (int x = 0; x < g_baseWidth; ++x) {
            const int sx = x * g_width / g_baseWidth;
            std::memcpy(rgba + (static_cast<size_t>(y) * g_baseWidth + x) * 4, rows.data() + sy * stride + sx * 4, 4);
        }
    }
    return true;
}

bool SaveScreenshot(const char* path) {
    if (!g_ready) return false;
    if (g_scale == 1.0f && (g_width != g_baseWidth || g_height != g_baseHeight)) {
        // Other pixels than the game's size (--resolution): the picture as it is, every pixel.
        const size_t pixels = static_cast<size_t>(g_width) * g_height;
        std::vector<uint8_t> rows(pixels * 4);
        if (!g_directFbo0) ResolveInternal();
        GlBindFramebuffer(g_directFbo0 ? 0 : g_fbo);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, g_width, g_height, GL_RGBA, GL_UNSIGNED_BYTE, rows.data());
        perf::CaptureNextFrame();  // DOTD_RDOC_ON_SHOT (perf.h)
        std::vector<uint8_t> rgb(pixels * 3);
        for (int y = 0; y < g_height; ++y) {  // GL's row 0 is the bottom
            const uint8_t* src = rows.data() + static_cast<size_t>(g_height - 1 - y) * g_width * 4;
            uint8_t* dst = rgb.data() + static_cast<size_t>(y) * g_width * 3;
            for (int x = 0; x < g_width; ++x) std::memcpy(dst + x * 3, src + x * 4, 3);
        }
        return WritePngRgb(path, g_width, g_height, rgb.data());
    }
    const size_t n = static_cast<size_t>(g_baseWidth) * g_baseHeight;
    std::vector<uint8_t> rgba(n * 4);
    if (!ReadTarget(rgba.data())) return false;
    perf::CaptureNextFrame();  // DOTD_RDOC_ON_SHOT (perf.h)
    std::vector<uint8_t> rgb(n * 3);
    for (size_t i = 0; i < n; ++i) std::memcpy(&rgb[i * 3], &rgba[i * 4], 3);
    return WritePngRgb(path, g_baseWidth, g_baseHeight, rgb.data());
}

uint32_t FrameCount() { return g_frames; }

void EndFrame() {
    if (!g_ready) return;
    cg::PollBuilds();  // (the web build: the shader programs the browser finished building; nothing natively)
    ++g_frames;
    if (platform::coop::IsFastForwarding()) return;
    MaybeScreenshot();
    int ww = 0, wh = 0;
    platform::sdl::GetDrawableSize(&ww, &wh);
    // letterbox: keep the internal aspect ratio
    int vw = ww, vh = ww * g_baseHeight / g_baseWidth;
    if (vh > wh) {
        vh = wh;
        vw = wh * g_baseWidth / g_baseHeight;
    }
    const int vx = (ww - vw) / 2;
    const int vy = (wh - vh) / 2;
    const bool fullScreen = (vx == 0 && vy == 0 && vw == ww && vh == wh);
    const float gamma = platform::GetVideoOutGamma();
    const float ratio = std::max(static_cast<float>(g_width) / std::max(1, vw), static_cast<float>(g_height) / std::max(1, vh));
    const int taps = ratio > 2.0f ? std::min(4, static_cast<int>(std::ceil(ratio * 0.5f))) : 1;

    // Direct 1-pass MSAA resolve from g_msFbo -> FBO 0 (skips writing & re-reading 18.4 MB g_colorTex at native 1440p).
    static bool s_directMsaaChecked = false;
    static bool s_directMsaaOk = true;
    bool presented = false;
    if (g_directFbo0) {
        // Target 0 already rendered straight into FBO 0: discard FBO 0 depth+stencil and skip the final blit completely.
        GlBindFramebuffer(0);
        if (gl::glInvalidateFramebuffer != nullptr) {
            static const GLenum kDefaultDepthStencil[2] = {GL_DEPTH, GL_STENCIL};
            gl::glInvalidateFramebuffer(GL_FRAMEBUFFER, 2, kDefaultDepthStencil);
        }
        presented = true;
    }
    if (!presented && s_directMsaaOk && g_msFbo != 0 && g_msDirty && fullScreen && taps == 1 &&
        g_width == vw && g_height == vh && std::fabs(gamma - 1.0f) < 1e-4f) {
        if (gl::glInvalidateFramebuffer != nullptr) {
            GlBindFramebuffer(0);
            static const GLenum kDefaultAtts[3] = {GL_COLOR, GL_DEPTH, GL_STENCIL};
            gl::glInvalidateFramebuffer(GL_FRAMEBUFFER, 3, kDefaultAtts);
        }
        glBindFramebuffer(GL_READ_FRAMEBUFFER, g_msFbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        if (!s_directMsaaChecked) {
            while (glGetError() != GL_NO_ERROR) {}
        }
        glBlitFramebuffer(0, 0, g_width, g_height, 0, 0, vw, vh, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        if (!s_directMsaaChecked) {
            s_directMsaaChecked = true;
            if (glGetError() != GL_NO_ERROR) {
                s_directMsaaOk = false;
                DOTD_LOG("gfx: direct MSAA resolve to default framebuffer unsupported (falling back to 2-pass)");
            }
        }
        if (s_directMsaaOk) {
            if (gl::glInvalidateFramebuffer != nullptr) {
                static const GLenum kMsAtts[2] = {GL_COLOR_ATTACHMENT0, GL_DEPTH_STENCIL_ATTACHMENT};
                gl::glInvalidateFramebuffer(GL_READ_FRAMEBUFFER, 2, kMsAtts);
            }
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            g_boundFbo = 0;
            g_fboKnown = true;
            g_msDirty = false;
            perf::Add(perf::kTargetBinds, 2);
            perf::Add(perf::kDraws);
            presented = true;
        }
    }

    if (!presented) {
        ResolveInternal(/*endOfFrame=*/true);  // (multisampled: the picture into g_colorTex)
        // Discard internal depth+stencil before switching to the default framebuffer so tile-based GPUs
        // (Adreno/Mali) never spill the 18+ MB depth buffer from on-chip tile memory to RAM.
        if (gl::glInvalidateFramebuffer != nullptr && g_msFbo == 0) {
            GlBindFramebuffer(g_fbo);
            static const GLenum kDepthStencil = GL_DEPTH_STENCIL_ATTACHMENT;
            gl::glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &kDepthStencil);
        }

        // Restrict hardware glBlitFramebuffer present to exact 1:1 (GL_NEAREST) blits:
        // Qualcomm Adreno 7xx corrupts right-edge UBWC tiles (x >= 3072 on 3200x1440) during scaled GL_LINEAR
        // glBlitFramebuffer into FBO 0. Scaled presents use kBlitFS (single bilinear fetch, skips pow() at gamma 1.0).
        const bool canBlitFbo = (taps == 1 && std::fabs(gamma - 1.0f) < 1e-4f && g_width == vw && g_height == vh);
        if (canBlitFbo) {
            // Fast hardware blit path (skips 3-channel pow() fragment shader over 4.6M pixels on mobile).
            GlBindFramebuffer(0);
            if (!fullScreen) {
                GlViewport(0, 0, ww, wh);
                glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
                glClear(GL_COLOR_BUFFER_BIT);
            } else if (gl::glInvalidateFramebuffer != nullptr) {
                static const GLenum kDefaultAtts[3] = {GL_COLOR, GL_DEPTH, GL_STENCIL};
                gl::glInvalidateFramebuffer(GL_FRAMEBUFFER, 3, kDefaultAtts);
            }
            glBindFramebuffer(GL_READ_FRAMEBUFFER, g_fbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
            const GLenum filter = (g_width == vw && g_height == vh) ? GL_NEAREST : GL_LINEAR;
            glBlitFramebuffer(0, 0, g_width, g_height, vx, vy, vx + vw, vy + vh, GL_COLOR_BUFFER_BIT, filter);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            g_boundFbo = 0;
            g_fboKnown = true;
            perf::Add(perf::kTargetBinds, 2);
            perf::Add(perf::kDraws);
        } else {
            GlBindFramebuffer(0);
            GlCap(GL_BLEND, false);
            GlCap(GL_DEPTH_TEST, false);
            GlCap(GL_CULL_FACE, false);
            if (!fullScreen) {
                GlViewport(0, 0, ww, wh);
                glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
                glClear(GL_COLOR_BUFFER_BIT);
            } else if (gl::glInvalidateFramebuffer != nullptr) {
                static const GLenum kDefaultAtts[3] = {GL_COLOR, GL_DEPTH, GL_STENCIL};
                gl::glInvalidateFramebuffer(GL_FRAMEBUFFER, 3, kDefaultAtts);
            }
            GlViewport(vx, vy, vw, vh);
            GlUseProgram(g_blitProgram);
            glUniform1f(g_blitGamma, gamma);
            glUniform1i(g_blitTex, 0);
            {
                const float step[2] = {taps > 1 ? 1.0f / (taps * std::max(1, vw)) : 0.0f, taps > 1 ? 1.0f / (taps * std::max(1, vh)) : 0.0f};
                if (taps != g_blitTapsSet || step[0] != g_blitTapStepSet[0] || step[1] != g_blitTapStepSet[1]) {
                    glUniform1i(g_blitTaps, taps);
                    glUniform2fv(g_blitTapStep, 1, step);
                    g_blitTapsSet = taps;
                    g_blitTapStepSet[0] = step[0];
                    g_blitTapStepSet[1] = step[1];
                }
            }
            GlActiveTexture(0);
            GlBindTexture2D(g_colorTex);
            GlBindVertexArray(g_vao);
            perf::Add(perf::kUniforms, 2);
            perf::Add(perf::kDraws);
            ApplyAlphaCoverage();
            GlShadingRate(GL_SHADING_RATE_1X1_PIXELS_QCOM);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        }
    }
    GlBindFramebuffer(0);
    GlViewport(0, 0, ww, wh);
    touch_overlay::Draw(ww, wh);
    gpuprof::FrameEnd();
    GlShadingRate(GL_SHADING_RATE_1X1_PIXELS_QCOM);
    perf::BeforePresent();
    FenceRingSlice();
    platform::sdl::SwapWindow();
    AdvanceRingSlice();
    perf::AfterPresent();
    g_fbo0InvalidatedThisFrame = false;
    g_sceneDepthWritten = false;
    if (g_needSceneDepthFrames > 0) --g_needSceneDepthFrames;
    RefreshDirectFbo0();
}

}  // namespace dotd::gfx
