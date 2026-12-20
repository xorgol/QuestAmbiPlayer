#include <android_native_app_glue.h>
#include <jni.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
#include <string>

#include "AudioEngine.h"
#include "HeadPose.h"
#include "Log.h"
#include "RemoteControl.h"
#include "VideoPlayer.h"
#include "XrApp.h"

namespace {

constexpr int64_t kMicrosPerMilli = 1000LL;
constexpr int64_t kSeekStepUs = 10 * 1000000LL;
constexpr int kPollBlockForever = -1;
constexpr int kPollNoWait = 0;
constexpr float kRadToDeg = 57.29577951f;
constexpr const char* kStartModePaused = "paused";

/** Lifecycle flags updated by the NativeActivity glue. */
struct AppState {
    bool resumed = false;
};

/** Optional launch playback state requested by the operator UI / intent. */
enum class StartMode {
    kPlaying,
    kPaused,
};

StartMode parseStartMode(const std::string& raw) {
    return raw == kStartModePaused ? StartMode::kPaused : StartMode::kPlaying;
}

std::string extractBasename(const std::string& path) {
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

/** Converts an OpenXR head quaternion (+Y up, -Z forward) into YXZ Euler degrees. */
void quatToEulerDeg(const Quat& q, float& yawDeg, float& pitchDeg, float& rollDeg) {
    const float sinPitch = std::clamp(2.0f * (q.w * q.x - q.y * q.z), -1.0f, 1.0f);
    pitchDeg = std::asin(sinPitch) * kRadToDeg;

    const float sinYawCosPitch = 2.0f * (q.w * q.y + q.x * q.z);
    const float cosYawCosPitch = 1.0f - 2.0f * (q.x * q.x + q.y * q.y);
    yawDeg = std::atan2(sinYawCosPitch, cosYawCosPitch) * kRadToDeg;

    const float sinRollCosPitch = 2.0f * (q.w * q.z + q.x * q.y);
    const float cosRollCosPitch = 1.0f - 2.0f * (q.x * q.x + q.z * q.z);
    rollDeg = std::atan2(sinRollCosPitch, cosRollCosPitch) * kRadToDeg;
}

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

    // Files and optional start mode chosen in the 2D list or operator UI
    const std::string videoPath = callStringGetter(env, app->activity->clazz, "getVideoPath");
    const std::string audioPath = callStringGetter(env, app->activity->clazz, "getAudioPath");
    StartMode startMode = parseStartMode(callStringGetter(env, app->activity->clazz, "getStartMode"));
    const std::string videoName = extractBasename(videoPath);
    LOGI("Starting: video=%s audio=%s start=%s", videoPath.c_str(),
         audioPath.empty() ? "(none)" : audioPath.c_str(),
         startMode == StartMode::kPaused ? "paused" : "playing");

    XrApp xr;
    VideoPlayer video;
    SharedHeadPose headPose;
    AudioEngine audio;
    RemoteControl remote;

    if (!xr.init(app)) {
        LOGE("OpenXR initialisation failed, exiting");
        ANativeActivity_finish(app->activity);
        xr.shutdown(env);
        app->activity->vm->DetachCurrentThread();
        return;
    }

    // Remote control runs on its own background socket thread (optional feature)
    remote.start();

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

    PlayerPhase phase = PlayerPhase::kLoading;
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

        // Publish live telemetry and process remote commands even if the XR session is idle
        RemoteStatus status;
        status.phase = phase;
        status.playbackState = audio.playbackState();
        status.positionMs = audio.positionUs() / kMicrosPerMilli;
        status.durationMs = durationUs / kMicrosPerMilli;
        status.videoName = videoName;
        status.hasAmbisonics = audio.hasAmbisonics();
        quatToEulerDeg(headPose.load(), status.yawDeg, status.pitchDeg, status.rollDeg);
        remote.updateStatus(status);

        bool remoteExit = false;
        RemoteCommand cmd;
        while ((cmd = remote.pollCommand()).action != RemoteAction::kNone) {
            if (cmd.action == RemoteAction::kExit) {
                remoteExit = true;
                break;
            }
            if (cmd.action == RemoteAction::kRecenter) {
                xr.requestRecenter();
                continue;
            }

            if (phase == PlayerPhase::kLoading) {
                if (cmd.action == RemoteAction::kPlay) startMode = StartMode::kPlaying;
                if (cmd.action == RemoteAction::kPause) startMode = StartMode::kPaused;
                continue;
            }

            switch (cmd.action) {
                case RemoteAction::kPlay:
                    audio.setPlaybackState(PlaybackState::kPlaying);
                    break;
                case RemoteAction::kPause:
                    audio.setPlaybackState(PlaybackState::kPaused);
                    break;
                case RemoteAction::kTogglePlay: {
                    const bool playing = audio.playbackState() == PlaybackState::kPlaying;
                    audio.setPlaybackState(playing ? PlaybackState::kPaused : PlaybackState::kPlaying);
                    break;
                }
                case RemoteAction::kSeekAbs: {
                    const int64_t target = std::clamp<int64_t>(cmd.valueMs * kMicrosPerMilli, 0, durationUs);
                    audio.seekTo(target);
                    video.seekTo(target);
                    break;
                }
                case RemoteAction::kSeekRel: {
                    const int64_t target =
                        std::clamp<int64_t>(audio.positionUs() + cmd.valueMs * kMicrosPerMilli, 0, durationUs);
                    audio.seekTo(target);
                    video.seekTo(target);
                    break;
                }
                default:
                    break;
            }
        }
        if (remoteExit) {
            ANativeActivity_finish(app->activity);
            break;
        }
        if (!xr.isSessionRunning()) continue;

        // Files opened: wire decoder -> swapchain (needs this GL thread), audio clock -> video timing
        if (phase == PlayerPhase::kLoading && loading.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            if (!loading.get()) {
                LOGE("Cannot open %s, exiting", videoPath.c_str());
                ANativeActivity_finish(app->activity);
                break;
            }

            ANativeWindow* window = xr.createVideoSurface(env, video.width(), video.height());
            audio.start();
            if (window) video.start(window, [&audio] { return audio.positionUs(); });
            audio.setPlaybackState(startMode == StartMode::kPaused ? PlaybackState::kPaused : PlaybackState::kPlaying);
            durationUs = std::max(video.durationUs(), audio.durationUs());
            phase = PlayerPhase::kPlaying;
        }

        xr.setVideoLayerVisibility(video.hasFrame() ? LayerVisibility::kVisible : LayerVisibility::kHidden);
        const InputEvents input = xr.renderFrame(headPose);
        if (input.exitRequested) {
            ANativeActivity_finish(app->activity);
            break;
        }
        if (phase != PlayerPhase::kPlaying) continue;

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
    remote.stop();
    if (loading.valid()) loading.wait();
    video.stop();
    audio.stop();
    xr.shutdown(env);
    app->activity->vm->DetachCurrentThread();
}
