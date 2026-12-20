#include "XrApp.h"

#include <EGL/eglext.h>
#include <android/native_window_jni.h>
#include <android_native_app_glue.h>

#include <cmath>
#include <cstring>
#include <vector>

#include "Log.h"

namespace {

constexpr const char* kAppName = "AmbiPlayer360";
constexpr uint32_t kAppVersion = 1;
constexpr float kPi = 3.14159265358979323846f;

// Full sphere for the equirect layer; radius 0 = infinitely far (no parallax)
constexpr float kEquirectRadius = 0.0f;
constexpr float kEquirectHorizontalAngle = 2.0f * kPi;
constexpr float kEquirectUpperAngle = kPi / 2.0f;
constexpr float kEquirectLowerAngle = -kPi / 2.0f;

// Thumbstick seek: fire past kSeekFireThreshold, re-arm below kSeekRearmThreshold
constexpr float kSeekFireThreshold = 0.7f;
constexpr float kSeekRearmThreshold = 0.3f;

constexpr EGLint kEglPbufferSize = 16;
constexpr EGLint kEglColorBits = 8;
constexpr EGLint kEglContextVersion = 3;

constexpr const char* kTouchProfile = "/interaction_profiles/oculus/touch_controller";

#define XR_CHECK(call)                                                       \
    do {                                                                     \
        const XrResult xrCheckResult = (call);                               \
        if (XR_FAILED(xrCheckResult)) {                                      \
            LOGE("%s failed: %d (%s:%d)", #call, xrCheckResult, __FILE__, __LINE__); \
            return false;                                                    \
        }                                                                    \
    } while (0)

template <typename Fn>
Fn loadXrFunction(XrInstance instance, const char* name) {
    PFN_xrVoidFunction fn = nullptr;
    if (XR_FAILED(xrGetInstanceProcAddr(instance, name, &fn))) LOGE("Missing OpenXR function %s", name);
    return reinterpret_cast<Fn>(fn);
}

XrPath toPath(XrInstance instance, const char* str) {
    XrPath path = XR_NULL_PATH;
    xrStringToPath(instance, str, &path);
    return path;
}

/** Yaw-only part of an orientation (heading of the -Z forward vector). */
Quat yawOnly(const Quat& q) {
    // Forward = q * (0,0,-1)
    const float fx = -2.0f * (q.x * q.z + q.w * q.y);
    const float fz = -(1.0f - 2.0f * (q.x * q.x + q.y * q.y));
    const float yaw = std::atan2(-fx, -fz);
    return {0.0f, std::sin(yaw / 2.0f), 0.0f, std::cos(yaw / 2.0f)};
}

XrQuaternionf toXr(const Quat& q) { return {q.x, q.y, q.z, q.w}; }
Quat fromXr(const XrQuaternionf& q) { return {q.x, q.y, q.z, q.w}; }

}  // namespace

bool XrApp::init(android_app* app) {
    if (!initLoader(app)) return false;
    if (!createInstance(app)) return false;
    if (!initEgl()) return false;
    if (!createSession()) return false;
    if (!createActions()) return false;
    return true;
}

bool XrApp::initLoader(android_app* app) {
    // The Khronos loader needs the VM and activity before anything else
    auto initializeLoader = loadXrFunction<PFN_xrInitializeLoaderKHR>(XR_NULL_HANDLE, "xrInitializeLoaderKHR");
    if (!initializeLoader) return false;

    XrLoaderInitInfoAndroidKHR loaderInfo{XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR};
    loaderInfo.applicationVM = app->activity->vm;
    loaderInfo.applicationContext = app->activity->clazz;
    XR_CHECK(initializeLoader(reinterpret_cast<XrLoaderInitInfoBaseHeaderKHR*>(&loaderInfo)));
    return true;
}

bool XrApp::createInstance(android_app* app) {
    // Log what the runtime offers, then require what we need
    uint32_t extensionCount = 0;
    xrEnumerateInstanceExtensionProperties(nullptr, 0, &extensionCount, nullptr);
    std::vector<XrExtensionProperties> available(extensionCount, {XR_TYPE_EXTENSION_PROPERTIES});
    xrEnumerateInstanceExtensionProperties(nullptr, extensionCount, &extensionCount, available.data());

    auto isAvailable = [&available](const char* name) {
        for (const auto& ext : available) {
            if (std::strcmp(ext.extensionName, name) == 0) return true;
        }
        return false;
    };

    const std::vector<const char*> enabled = {
        XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME,
        XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME,
        XR_KHR_COMPOSITION_LAYER_EQUIRECT2_EXTENSION_NAME,
    };
    for (const char* name : enabled) {
        if (isAvailable(name)) continue;
        LOGE("OpenXR runtime lacks required extension %s", name);
        return false;
    }

    XrInstanceCreateInfoAndroidKHR androidInfo{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
    androidInfo.applicationVM = app->activity->vm;
    androidInfo.applicationActivity = app->activity->clazz;

    XrInstanceCreateInfo createInfo{XR_TYPE_INSTANCE_CREATE_INFO};
    createInfo.next = &androidInfo;
    std::strncpy(createInfo.applicationInfo.applicationName, kAppName, XR_MAX_APPLICATION_NAME_SIZE - 1);
    createInfo.applicationInfo.applicationVersion = kAppVersion;
    createInfo.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    createInfo.enabledExtensionCount = static_cast<uint32_t>(enabled.size());
    createInfo.enabledExtensionNames = enabled.data();
    XR_CHECK(xrCreateInstance(&createInfo, &instance_));

    XrSystemGetInfo systemInfo{XR_TYPE_SYSTEM_GET_INFO};
    systemInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    XR_CHECK(xrGetSystem(instance_, &systemInfo, &systemId_));

    XrInstanceProperties props{XR_TYPE_INSTANCE_PROPERTIES};
    xrGetInstanceProperties(instance_, &props);
    LOGI("OpenXR runtime: %s", props.runtimeName);
    return true;
}

bool XrApp::initEgl() {
    eglDisplay_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(eglDisplay_, nullptr, nullptr);

    // Any ES3-capable config with a tiny pbuffer: we never draw
    const EGLint configAttribs[] = {
        EGL_RED_SIZE, kEglColorBits, EGL_GREEN_SIZE, kEglColorBits, EGL_BLUE_SIZE, kEglColorBits,
        EGL_ALPHA_SIZE, kEglColorBits, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_NONE};
    EGLint numConfigs = 0;
    if (!eglChooseConfig(eglDisplay_, configAttribs, &eglConfig_, 1, &numConfigs) || numConfigs == 0) {
        LOGE("EGL: no suitable config");
        return false;
    }

    const EGLint contextAttribs[] = {EGL_CONTEXT_CLIENT_VERSION, kEglContextVersion, EGL_NONE};
    eglContext_ = eglCreateContext(eglDisplay_, eglConfig_, EGL_NO_CONTEXT, contextAttribs);
    const EGLint surfaceAttribs[] = {EGL_WIDTH, kEglPbufferSize, EGL_HEIGHT, kEglPbufferSize, EGL_NONE};
    eglSurface_ = eglCreatePbufferSurface(eglDisplay_, eglConfig_, surfaceAttribs);
    if (eglContext_ == EGL_NO_CONTEXT || !eglMakeCurrent(eglDisplay_, eglSurface_, eglSurface_, eglContext_)) {
        LOGE("EGL: context creation failed");
        return false;
    }
    return true;
}

bool XrApp::createSession() {
    // The GLES binding requires querying graphics requirements first
    auto getGlesRequirements =
        loadXrFunction<PFN_xrGetOpenGLESGraphicsRequirementsKHR>(instance_, "xrGetOpenGLESGraphicsRequirementsKHR");
    XrGraphicsRequirementsOpenGLESKHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR};
    XR_CHECK(getGlesRequirements(instance_, systemId_, &requirements));

    XrGraphicsBindingOpenGLESAndroidKHR binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR};
    binding.display = eglDisplay_;
    binding.config = eglConfig_;
    binding.context = eglContext_;

    XrSessionCreateInfo sessionInfo{XR_TYPE_SESSION_CREATE_INFO};
    sessionInfo.next = &binding;
    sessionInfo.systemId = systemId_;
    XR_CHECK(xrCreateSession(instance_, &sessionInfo, &session_));

    // LOCAL: world anchor for the sphere; VIEW: the head
    XrReferenceSpaceCreateInfo spaceInfo{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    spaceInfo.poseInReferenceSpace.orientation.w = 1.0f;
    spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    XR_CHECK(xrCreateReferenceSpace(session_, &spaceInfo, &localSpace_));
    spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    XR_CHECK(xrCreateReferenceSpace(session_, &spaceInfo, &viewSpace_));
    return true;
}

bool XrApp::createActions() {
    XrActionSetCreateInfo setInfo{XR_TYPE_ACTION_SET_CREATE_INFO};
    std::strcpy(setInfo.actionSetName, "player");
    std::strcpy(setInfo.localizedActionSetName, "Player");
    XR_CHECK(xrCreateActionSet(instance_, &setInfo, &actionSet_));

    // Helper to declare one action
    auto makeAction = [this](XrActionType type, const char* name, const char* label, XrAction* out) {
        XrActionCreateInfo info{XR_TYPE_ACTION_CREATE_INFO};
        info.actionType = type;
        std::strcpy(info.actionName, name);
        std::strcpy(info.localizedActionName, label);
        return xrCreateAction(actionSet_, &info, out);
    };
    XR_CHECK(makeAction(XR_ACTION_TYPE_BOOLEAN_INPUT, "toggle_play", "Play/Pause", &togglePlayAction_));
    XR_CHECK(makeAction(XR_ACTION_TYPE_FLOAT_INPUT, "seek", "Seek", &seekAction_));
    XR_CHECK(makeAction(XR_ACTION_TYPE_BOOLEAN_INPUT, "recenter", "Recenter", &recenterAction_));
    XR_CHECK(makeAction(XR_ACTION_TYPE_BOOLEAN_INPUT, "exit", "Exit", &exitAction_));

    // Touch controller bindings: triggers, thumbsticks, A/X recentre, B/Y exit
    const XrActionSuggestedBinding bindings[] = {
        {togglePlayAction_, toPath(instance_, "/user/hand/left/input/trigger/value")},
        {togglePlayAction_, toPath(instance_, "/user/hand/right/input/trigger/value")},
        {seekAction_, toPath(instance_, "/user/hand/left/input/thumbstick/x")},
        {seekAction_, toPath(instance_, "/user/hand/right/input/thumbstick/x")},
        {recenterAction_, toPath(instance_, "/user/hand/right/input/a/click")},
        {recenterAction_, toPath(instance_, "/user/hand/left/input/x/click")},
        {exitAction_, toPath(instance_, "/user/hand/right/input/b/click")},
        {exitAction_, toPath(instance_, "/user/hand/left/input/y/click")},
    };
    XrInteractionProfileSuggestedBinding suggested{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    suggested.interactionProfile = toPath(instance_, kTouchProfile);
    suggested.suggestedBindings = bindings;
    suggested.countSuggestedBindings = sizeof(bindings) / sizeof(bindings[0]);
    XR_CHECK(xrSuggestInteractionProfileBindings(instance_, &suggested));

    XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    attach.countActionSets = 1;
    attach.actionSets = &actionSet_;
    XR_CHECK(xrAttachSessionActionSets(session_, &attach));
    return true;
}

ANativeWindow* XrApp::createVideoSurface(JNIEnv* env, int width, int height) {
    // Prefer sRGB so the compositor treats video values as display-encoded
    uint32_t formatCount = 0;
    xrEnumerateSwapchainFormats(session_, 0, &formatCount, nullptr);
    std::vector<int64_t> formats(formatCount);
    xrEnumerateSwapchainFormats(session_, formatCount, &formatCount, formats.data());
    if (formats.empty()) return nullptr;

    int64_t format = formats.front();
    for (int64_t f : formats) {
        if (f == GL_SRGB8_ALPHA8) format = f;
    }

    XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    info.usageFlags = XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
    info.format = format;
    info.sampleCount = 1;
    info.width = static_cast<uint32_t>(width);
    info.height = static_cast<uint32_t>(height);
    info.faceCount = 1;
    info.arraySize = 1;
    info.mipCount = 1;
    if (XR_FAILED(xrCreateSwapchain(session_, &info, &videoSwapchain_))) {
        LOGE("Video swapchain creation failed (%dx%d)", width, height);
        return nullptr;
    }

    // GL texture names of the swapchain images
    uint32_t imageCount = 0;
    xrEnumerateSwapchainImages(videoSwapchain_, 0, &imageCount, nullptr);
    std::vector<XrSwapchainImageOpenGLESKHR> images(imageCount, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR});
    xrEnumerateSwapchainImages(videoSwapchain_, imageCount, &imageCount,
                               reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data()));
    swapchainTextures_.clear();
    for (const auto& image : images) swapchainTextures_.push_back(image.image);

    // Decoder -> SurfaceTexture -> blit into the swapchain
    if (!blitter_.init(env, width, height)) return nullptr;

    videoWidth_ = width;
    videoHeight_ = height;
    LOGI("Video swapchain %dx%d format 0x%llx, %u images", width, height, static_cast<long long>(format), imageCount);
    return blitter_.window();
}

void XrApp::updateVideoImage() {
    if (videoSwapchain_ == XR_NULL_HANDLE) return;
    if (blitter_.latchFrame() != FrameUpdate::kNewFrame) return;

    // Copy the new decoded frame into the next swapchain image
    uint32_t index = 0;
    XrSwapchainImageAcquireInfo acquireInfo{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    if (XR_FAILED(xrAcquireSwapchainImage(videoSwapchain_, &acquireInfo, &index))) return;

    XrSwapchainImageWaitInfo waitInfo{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    waitInfo.timeout = XR_INFINITE_DURATION;
    xrWaitSwapchainImage(videoSwapchain_, &waitInfo);

    blitter_.blit(swapchainTextures_[index]);

    XrSwapchainImageReleaseInfo releaseInfo{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    xrReleaseSwapchainImage(videoSwapchain_, &releaseInfo);
    videoImageReady_ = true;
}

void XrApp::pollEvents() {
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(instance_, &event) == XR_SUCCESS) {
        switch (event.type) {
            case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED: {
                const auto& change = *reinterpret_cast<XrEventDataSessionStateChanged*>(&event);
                handleSessionStateChange(change.state);
                break;
            }
            case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING:
                exitRequested_ = true;
                break;
            default:
                break;
        }
        event = {XR_TYPE_EVENT_DATA_BUFFER};
    }
}

void XrApp::handleSessionStateChange(XrSessionState state) {
    sessionState_ = state;
    LOGI("XR session state %d", state);

    switch (state) {
        case XR_SESSION_STATE_READY: {
            XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO};
            begin.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
            sessionRunning_ = XR_SUCCEEDED(xrBeginSession(session_, &begin));
            break;
        }
        case XR_SESSION_STATE_STOPPING:
            xrEndSession(session_);
            sessionRunning_ = false;
            break;
        case XR_SESSION_STATE_EXITING:
        case XR_SESSION_STATE_LOSS_PENDING:
            exitRequested_ = true;
            break;
        default:
            break;
    }
}

InputEvents XrApp::renderFrame(SharedHeadPose& headPose) {
    XrFrameWaitInfo waitInfo{XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState frameState{XR_TYPE_FRAME_STATE};
    if (XR_FAILED(xrWaitFrame(session_, &waitInfo, &frameState))) return {};

    XrFrameBeginInfo beginInfo{XR_TYPE_FRAME_BEGIN_INFO};
    xrBeginFrame(session_, &beginInfo);

    // Head orientation at display time; audio gets it relative to the scene
    XrSpaceLocation head{XR_TYPE_SPACE_LOCATION};
    if (XR_SUCCEEDED(xrLocateSpace(viewSpace_, localSpace_, frameState.predictedDisplayTime, &head)) &&
        (head.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
        lastHead_ = fromXr(head.pose.orientation);
        headPose.store(multiply(conjugate(sceneYaw_), lastHead_));
    }

    // Input only while focused; remote recenter works regardless of controller focus
    InputEvents input;
    if (sessionState_ == XR_SESSION_STATE_FOCUSED) input = pollInput();
    if (input.recenter || recenterRequested_) {
        recenter(lastHead_);
        recenterRequested_ = false;
    }

    // Latest decoded frame into the swapchain
    updateVideoImage();

    // The equirect video layer, oriented by the scene yaw
    XrCompositionLayerEquirect2KHR layer{XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR};
    layer.space = localSpace_;
    layer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    layer.subImage.swapchain = videoSwapchain_;
    layer.subImage.imageRect = {{0, 0}, {videoWidth_, videoHeight_}};
    layer.subImage.imageArrayIndex = 0;
    layer.pose.orientation = toXr(sceneYaw_);
    layer.pose.position = head.pose.position;
    layer.radius = kEquirectRadius;
    layer.centralHorizontalAngle = kEquirectHorizontalAngle;
    layer.upperVerticalAngle = kEquirectUpperAngle;
    layer.lowerVerticalAngle = kEquirectLowerAngle;

    const bool showLayer = frameState.shouldRender && videoImageReady_;
    const XrCompositionLayerBaseHeader* layers[] = {reinterpret_cast<XrCompositionLayerBaseHeader*>(&layer)};

    XrFrameEndInfo endInfo{XR_TYPE_FRAME_END_INFO};
    endInfo.displayTime = frameState.predictedDisplayTime;
    endInfo.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    endInfo.layerCount = showLayer ? 1 : 0;
    endInfo.layers = layers;
    xrEndFrame(session_, &endInfo);

    return input;
}

InputEvents XrApp::pollInput() {
    const XrActiveActionSet active{actionSet_, XR_NULL_PATH};
    XrActionsSyncInfo syncInfo{XR_TYPE_ACTIONS_SYNC_INFO};
    syncInfo.countActiveActionSets = 1;
    syncInfo.activeActionSets = &active;
    if (XR_FAILED(xrSyncActions(session_, &syncInfo))) return {};

    InputEvents input;
    input.togglePlay = risingEdge(togglePlayAction_);
    input.recenter = risingEdge(recenterAction_);
    input.exitRequested = risingEdge(exitAction_);

    // Thumbstick: one seek step per flick
    XrActionStateGetInfo getInfo{XR_TYPE_ACTION_STATE_GET_INFO};
    getInfo.action = seekAction_;
    XrActionStateFloat seek{XR_TYPE_ACTION_STATE_FLOAT};
    xrGetActionStateFloat(session_, &getInfo, &seek);
    const float x = seek.isActive ? seek.currentState : 0.0f;
    if (seekArmed_ && std::fabs(x) > kSeekFireThreshold) {
        input.seekSteps = x > 0.0f ? 1 : -1;
        seekArmed_ = false;
    } else if (std::fabs(x) < kSeekRearmThreshold) {
        seekArmed_ = true;
    }
    return input;
}

bool XrApp::risingEdge(XrAction action) {
    XrActionStateGetInfo getInfo{XR_TYPE_ACTION_STATE_GET_INFO};
    getInfo.action = action;
    XrActionStateBoolean state{XR_TYPE_ACTION_STATE_BOOLEAN};
    if (XR_FAILED(xrGetActionStateBoolean(session_, &getInfo, &state))) return false;
    return state.isActive && state.changedSinceLastSync && state.currentState;
}

void XrApp::recenter(const Quat& head) {
    sceneYaw_ = yawOnly(head);
    LOGI("Recentred: yaw quat (%.3f, %.3f)", sceneYaw_.y, sceneYaw_.w);
}

void XrApp::shutdown(JNIEnv* env) {
    blitter_.destroy(env);
    if (videoSwapchain_ != XR_NULL_HANDLE) xrDestroySwapchain(videoSwapchain_);
    if (actionSet_ != XR_NULL_HANDLE) xrDestroyActionSet(actionSet_);
    if (viewSpace_ != XR_NULL_HANDLE) xrDestroySpace(viewSpace_);
    if (localSpace_ != XR_NULL_HANDLE) xrDestroySpace(localSpace_);
    if (session_ != XR_NULL_HANDLE) xrDestroySession(session_);
    if (instance_ != XR_NULL_HANDLE) xrDestroyInstance(instance_);
    videoSwapchain_ = XR_NULL_HANDLE;
    actionSet_ = XR_NULL_HANDLE;
    viewSpace_ = localSpace_ = XR_NULL_HANDLE;
    session_ = XR_NULL_HANDLE;
    instance_ = XR_NULL_HANDLE;

    if (eglDisplay_ != EGL_NO_DISPLAY) {
        eglMakeCurrent(eglDisplay_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (eglSurface_ != EGL_NO_SURFACE) eglDestroySurface(eglDisplay_, eglSurface_);
        if (eglContext_ != EGL_NO_CONTEXT) eglDestroyContext(eglDisplay_, eglContext_);
        eglTerminate(eglDisplay_);
    }
    eglDisplay_ = EGL_NO_DISPLAY;
    eglContext_ = EGL_NO_CONTEXT;
    eglSurface_ = EGL_NO_SURFACE;
}
