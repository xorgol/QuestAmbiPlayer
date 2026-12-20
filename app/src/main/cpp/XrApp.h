#pragma once

#include <EGL/egl.h>
#include <android/native_window.h>
#include <jni.h>

#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <cstdint>
#include <vector>

#include "HeadPose.h"
#include "VideoBlitter.h"

struct android_app;

/** Controller actions collected during one frame. */
struct InputEvents {
    bool togglePlay = false;
    int seekSteps = 0;  // -1 back, +1 forward, 0 none
    bool recenter = false;
    bool exitRequested = false;
};

enum class LayerVisibility {
    kHidden,
    kVisible,
};


/**
 * OpenXR session for a video-only app: one equirect composition layer whose
 * swapchain receives each decoded video frame through VideoBlitter.
 * Also publishes head orientation (relative to the recentred scene) for audio.
 */
class XrApp {
public:
    bool init(android_app* app);
    void shutdown(JNIEnv* env);

    /** Processes runtime events (session lifecycle). Call every loop iteration. */
    void pollEvents();
    bool isSessionRunning() const { return sessionRunning_; }
    bool exitRequested() const { return exitRequested_; }

    /** Creates the equirect video swapchain; returns the window MediaCodec should decode into. */
    ANativeWindow* createVideoSurface(JNIEnv* env, int width, int height);

    void setVideoLayerVisibility(LayerVisibility visibility) { videoVisibility_ = visibility; }

    /** Queues a yaw recenter on the next rendered XR frame. */
    void requestRecenter() { recenterRequested_ = true; }

    /** One XR frame: wait/begin/end, input sync, head pose publish. */
    InputEvents renderFrame(SharedHeadPose& headPose);

private:
    bool initLoader(android_app* app);
    bool createInstance(android_app* app);
    bool initEgl();
    bool createSession();
    bool createActions();
    void handleSessionStateChange(XrSessionState state);
    InputEvents pollInput();
    bool risingEdge(XrAction action);
    void recenter(const Quat& head);
    void updateVideoImage();

    // OpenXR handles
    XrInstance instance_ = XR_NULL_HANDLE;
    XrSystemId systemId_ = XR_NULL_SYSTEM_ID;
    XrSession session_ = XR_NULL_HANDLE;
    XrSpace localSpace_ = XR_NULL_HANDLE;
    XrSpace viewSpace_ = XR_NULL_HANDLE;
    XrSessionState sessionState_ = XR_SESSION_STATE_UNKNOWN;
    bool sessionRunning_ = false;
    bool exitRequested_ = false;

    // Video layer
    XrSwapchain videoSwapchain_ = XR_NULL_HANDLE;
    std::vector<uint32_t> swapchainTextures_;
    VideoBlitter blitter_;
    bool videoImageReady_ = false;
    int videoWidth_ = 0;
    int videoHeight_ = 0;
    LayerVisibility videoVisibility_ = LayerVisibility::kHidden;

    // Scene orientation (yaw only) set by recentring; picture and sound share it
    Quat sceneYaw_;
    Quat lastHead_;
    bool recenterRequested_ = false;

    // Input
    XrActionSet actionSet_ = XR_NULL_HANDLE;
    XrAction togglePlayAction_ = XR_NULL_HANDLE;
    XrAction seekAction_ = XR_NULL_HANDLE;
    XrAction recenterAction_ = XR_NULL_HANDLE;
    XrAction exitAction_ = XR_NULL_HANDLE;
    bool seekArmed_ = true;

    // Minimal EGL context: required by the GLES graphics binding, never rendered with
    EGLDisplay eglDisplay_ = EGL_NO_DISPLAY;
    EGLConfig eglConfig_ = nullptr;
    EGLContext eglContext_ = EGL_NO_CONTEXT;
    EGLSurface eglSurface_ = EGL_NO_SURFACE;
};
