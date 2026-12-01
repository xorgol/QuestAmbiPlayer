#include "VideoBlitter.h"

#include <GLES2/gl2ext.h>
#include <android/surface_texture_jni.h>

#include "Log.h"

namespace {

constexpr const char* kSurfaceTextureClass = "android/graphics/SurfaceTexture";
constexpr const char* kSurfaceTextureCtorSig = "(I)V";
constexpr int kQuadVertexCount = 4;

// Full-screen quad from gl_VertexID; tc (0,0) = bottom-left, the GL/OpenXR image convention
constexpr const char* kVertexShader = R"(#version 300 es
uniform mat4 uTexTransform;
out vec2 vTexCoord;
void main() {
    vec2 tc = vec2(float(gl_VertexID & 1), float((gl_VertexID >> 1) & 1));
    vTexCoord = (uTexTransform * vec4(tc, 0.0, 1.0)).xy;
    gl_Position = vec4(tc * 2.0 - 1.0, 0.0, 1.0);
}
)";

// Video samples are sRGB-encoded; linearise so the sRGB swapchain re-encodes them unchanged
constexpr const char* kFragmentShader = R"(#version 300 es
#extension GL_OES_EGL_image_external_essl3 : require
precision mediump float;
uniform samplerExternalOES uVideo;
in vec2 vTexCoord;
out vec4 outColor;
vec3 srgbToLinear(vec3 c) {
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(0.04045, c));
}
void main() {
    vec3 c = texture(uVideo, vTexCoord).rgb;
    outColor = vec4(srgbToLinear(c), 1.0);
}
)";

GLuint compileShader(GLenum type, const char* source) {
    const GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);

    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok == GL_TRUE) return shader;

    char log[512];
    glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
    LOGE("Shader compile failed: %s", log);
    glDeleteShader(shader);
    return 0;
}

}  // namespace

VideoBlitter::~VideoBlitter() = default;

bool VideoBlitter::init(JNIEnv* env, int width, int height) {
    width_ = width;
    height_ = height;

    // External OES texture that the SurfaceTexture will feed
    glGenTextures(1, &externalTexture_);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, externalTexture_);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    // Java SurfaceTexture (needed to obtain the NDK ASurfaceTexture)
    jclass cls = env->FindClass(kSurfaceTextureClass);
    jmethodID ctor = cls ? env->GetMethodID(cls, "<init>", kSurfaceTextureCtorSig) : nullptr;
    if (!ctor) {
        LOGE("SurfaceTexture class not found");
        return false;
    }
    jobject local = env->NewObject(cls, ctor, static_cast<jint>(externalTexture_));
    surfaceTextureRef_ = env->NewGlobalRef(local);
    env->DeleteLocalRef(local);
    env->DeleteLocalRef(cls);

    surfaceTexture_ = ASurfaceTexture_fromSurfaceTexture(env, surfaceTextureRef_);
    window_ = surfaceTexture_ ? ASurfaceTexture_acquireANativeWindow(surfaceTexture_) : nullptr;
    if (!window_) {
        LOGE("SurfaceTexture window creation failed");
        return false;
    }

    // Draw resources
    glGenFramebuffers(1, &framebuffer_);
    glGenVertexArrays(1, &vertexArray_);
    if (!createProgram()) return false;

    LOGI("Video blitter ready %dx%d", width_, height_);
    return true;
}

bool VideoBlitter::createProgram() {
    const GLuint vs = compileShader(GL_VERTEX_SHADER, kVertexShader);
    const GLuint fs = compileShader(GL_FRAGMENT_SHADER, kFragmentShader);
    if (!vs || !fs) return false;

    program_ = glCreateProgram();
    glAttachShader(program_, vs);
    glAttachShader(program_, fs);
    glLinkProgram(program_);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint ok = GL_FALSE;
    glGetProgramiv(program_, GL_LINK_STATUS, &ok);
    if (ok != GL_TRUE) {
        LOGE("Shader link failed");
        return false;
    }

    transformUniform_ = glGetUniformLocation(program_, "uTexTransform");
    return true;
}

FrameUpdate VideoBlitter::latchFrame() {
    if (!surfaceTexture_) return FrameUpdate::kUnchanged;

    // Picks up a queued decoder buffer if there is one; otherwise keeps the current image
    if (ASurfaceTexture_updateTexImage(surfaceTexture_) != 0) return FrameUpdate::kUnchanged;

    const int64_t timestamp = ASurfaceTexture_getTimestamp(surfaceTexture_);
    if (timestamp == lastTimestampNs_) return FrameUpdate::kUnchanged;

    lastTimestampNs_ = timestamp;
    ASurfaceTexture_getTransformMatrix(surfaceTexture_, transform_);
    return FrameUpdate::kNewFrame;
}

void VideoBlitter::blit(GLuint targetTexture) {
    // Render target: the swapchain image
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, targetTexture, 0);
    glViewport(0, 0, width_, height_);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);

    // One quad sampling the video with the SurfaceTexture transform
    glUseProgram(program_);
    glUniformMatrix4fv(transformUniform_, 1, GL_FALSE, transform_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, externalTexture_);
    glBindVertexArray(vertexArray_);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, kQuadVertexCount);

    // Unbind so the runtime can use the image
    glBindVertexArray(0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void VideoBlitter::destroy(JNIEnv* env) {
    if (window_) ANativeWindow_release(window_);
    if (surfaceTexture_) ASurfaceTexture_release(surfaceTexture_);
    if (surfaceTextureRef_) env->DeleteGlobalRef(surfaceTextureRef_);
    window_ = nullptr;
    surfaceTexture_ = nullptr;
    surfaceTextureRef_ = nullptr;

    if (program_) glDeleteProgram(program_);
    if (framebuffer_) glDeleteFramebuffers(1, &framebuffer_);
    if (vertexArray_) glDeleteVertexArrays(1, &vertexArray_);
    if (externalTexture_) glDeleteTextures(1, &externalTexture_);
    program_ = framebuffer_ = vertexArray_ = externalTexture_ = 0;
}
