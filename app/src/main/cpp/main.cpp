#include <android_native_app_glue.h>
#include <jni.h>

#include <algorithm>
#include <chrono>
#include <future>
#include <string>

#include "AudioEngine.h"
#include "HeadPose.h"
#include "Log.h"
#include "VideoPlayer.h"
#include "XrApp.h"

namespace {

constexpr int64_t kSeekStepUs = 10 * 1000000LL;
constexpr int kPollBlockForever = -1;
constexpr int kPollNoWait = 0;

/** Lifecycle flags updated by the NativeActivity glue. */
struct AppState {
    bool resumed = false;
};

/** Player startup: files open in the background, then playback is wired up. */
enum class Phase {
    kLoading,
    kPlaying,
};

void onAppCommand(android_app* app, int32_t cmd) {
    auto* state = static_cast<AppState*>(app->userData);
    switch (cmd) {
        case APP_CMD_RESUME: state->resumed = true; break;
        case APP_CMD_PAUSE: state->resumed = false; break;
        default: break;
    }
}

/** Calls a no-arg String getter on PlayerActivity (Kotlin side). */
std::string callStringGetter(JNIEnv* env, jobject activity, const char* method) {
    jclass cls = env->GetObjectClass(activity);
    jmethodID id = env->GetMethodID(cls, method, "()Ljava/lang/String;");
    if (!id) return {};

    auto value = static_cast<jstring>(env->CallObjectMethod(activity, id));
    if (!value) return {};

    const char* chars = env->GetStringUTFChars(value, nullptr);
    std::string result(chars);
    env->ReleaseStringUTFChars(value, chars);
    return result;
}

/** Drains Android lifecycle/input events; blocks only when nothing needs rendering. */
void pumpAndroidEvents(android_app* app, const AppState& state, const XrApp& xr) {
    const bool idle = !state.resumed && !xr.isSessionRunning() && !app->destroyRequested;
    int timeout = idle ? kPollBlockForever : kPollNoWait;

    int events = 0;
    android_poll_source* source = nullptr;
    while (ALooper_pollOnce(timeout, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0) {
        if (source) source->process(app, source);
        if (app->destroyRequested) return;
        timeout = kPollNoWait;
    }
}

}  // namespace

void android_main(android_app* app) {
    JNIEnv* env = nullptr;
    app->activity->vm->AttachCurrentThread(&env, nullptr);

    AppState appState;
    app->userData = &appState;
    app->onAppCmd = onAppCommand;

    // Files chosen in the 2D list
    const std::string videoPath = callStringGetter(env, app->activity->clazz, "getVideoPath");
    const std::string audioPath = callStringGetter(env, app->activity->clazz, "getAudioPath");
    LOGI("Starting: video=%s audio=%s", videoPath.c_str(), audioPath.empty() ? "(none)" : audioPath.c_str());

    XrApp xr;
    VideoPlayer video;
    SharedHeadPose headPose;
    AudioEngine audio;

    if (!xr.init(app)) {
        LOGE("OpenXR initialisation failed, exiting");
        ANativeActivity_finish(app->activity);
        xr.shutdown(env);
        app->activity->vm->DetachCurrentThread();
        return;
    }

    // Opening large files can take seconds (big MOV indexes): do it off this thread so
    // lifecycle events keep being answered (no "app not responding") and XR keeps rendering
    std::future<bool> loading = std::async(std::launch::async, [&] {
        if (!video.open(videoPath)) return false;

        // Ambisonics are optional: fall back to a silent clock so the video still plays
        if (!audio.open(audioPath, &headPose)) {
            LOGW("AmbiX sidecar unusable, playing video without audio");
            audio.open("", &headPose);
        }
        return true;
    });

    Phase phase = Phase::kLoading;
    int64_t durationUs = 0;
    bool wasResumed = false;

    while (!app->destroyRequested) {
        pumpAndroidEvents(app, appState, xr);
        if (app->destroyRequested) break;

        xr.pollEvents();
        if (xr.exitRequested()) {
            ANativeActivity_finish(app->activity);
            break;
        }

        // Headset off / app sent to background: pause once on the transition
        if (wasResumed && !appState.resumed) audio.setPlaybackState(PlaybackState::kPaused);
        wasResumed = appState.resumed;
        if (!xr.isSessionRunning()) continue;

        // Files opened: wire decoder -> swapchain (needs this GL thread), audio clock -> video timing
        if (phase == Phase::kLoading && loading.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            if (!loading.get()) {
                LOGE("Cannot open %s, exiting", videoPath.c_str());
                ANativeActivity_finish(app->activity);
                break;
            }

            ANativeWindow* window = xr.createVideoSurface(env, video.width(), video.height());
            audio.start();
            if (window) video.start(window, [&audio] { return audio.positionUs(); });
            audio.setPlaybackState(PlaybackState::kPlaying);
            durationUs = std::max(video.durationUs(), audio.durationUs());
            phase = Phase::kPlaying;
        }

        xr.setVideoLayerVisibility(video.hasFrame() ? LayerVisibility::kVisible : LayerVisibility::kHidden);
        const InputEvents input = xr.renderFrame(headPose);
        if (input.exitRequested) {
            ANativeActivity_finish(app->activity);
            break;
        }
        if (phase != Phase::kPlaying) continue;

        // Transport controls
        if (input.togglePlay) {
            const bool playing = audio.playbackState() == PlaybackState::kPlaying;
            audio.setPlaybackState(playing ? PlaybackState::kPaused : PlaybackState::kPlaying);
            LOGI("%s at %.1fs", playing ? "Paused" : "Playing", audio.positionUs() / 1e6);
        }
        if (input.seekSteps != 0) {
            const int64_t target = std::clamp<int64_t>(audio.positionUs() + input.seekSteps * kSeekStepUs, 0, durationUs);
            audio.seekTo(target);
            video.seekTo(target);
        }
    }

    // Tear down in reverse order of dependency (a still-running load finishes first)
    if (loading.valid()) loading.wait();
    video.stop();
    audio.stop();
    xr.shutdown(env);
    app->activity->vm->DetachCurrentThread();
}
