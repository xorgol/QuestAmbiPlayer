#pragma once

#include <GLES3/gl3.h>
#include <android/native_window.h>
#include <android/surface_texture.h>
#include <jni.h>

#include <cstdint>

/** Whether a call to latchFrame() picked up a new decoded image. */
enum class FrameUpdate {
    kUnchanged,
    kNewFrame,
};

/**
 * Bridges MediaCodec output to an OpenXR swapchain:
 * decoder -> SurfaceTexture (external OES texture) -> GL draw -> swapchain image.
 * Uses the SurfaceTexture transform matrix, so orientation and crop are always right.
 * All methods except window() must run on the thread owning the EGL context.
 */
class VideoBlitter {
public:
    ~VideoBlitter();

    bool init(JNIEnv* env, int width, int height);
    void destroy(JNIEnv* env);

    /** Producer side for MediaCodec. */
    ANativeWindow* window() const { return window_; }

    /** Latches the newest decoded frame into the external texture. */
    FrameUpdate latchFrame();

    /** Draws the latched frame into target (an sRGB swapchain image of the video size). */
    void blit(GLuint targetTexture);

private:
    bool createProgram();

    int width_ = 0;
    int height_ = 0;
    GLuint externalTexture_ = 0;
    GLuint program_ = 0;
    GLuint framebuffer_ = 0;
    GLuint vertexArray_ = 0;
    GLint transformUniform_ = -1;
    float transform_[16] = {};
    int64_t lastTimestampNs_ = -1;

    jobject surfaceTextureRef_ = nullptr;  // global ref to android.graphics.SurfaceTexture
    ASurfaceTexture* surfaceTexture_ = nullptr;
    ANativeWindow* window_ = nullptr;
};
