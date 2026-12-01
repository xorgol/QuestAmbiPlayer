#pragma once

#include <android/native_window.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>

/**
 * Hardware video decode (MediaCodec) straight into an ANativeWindow
 * (the OpenXR equirect swapchain surface). Frames are released against an
 * external clock (the audio engine), so audio is the master.
 */
class VideoPlayer {
public:
    using ClockUs = std::function<int64_t()>;

    ~VideoPlayer();

    /** Reads the container and picks the first video track. */
    bool open(const std::string& path);

    int width() const { return width_; }
    int height() const { return height_; }
    int64_t durationUs() const { return durationUs_; }

    /** Starts decoding into window; frames are shown when clock() reaches their timestamp. */
    bool start(ANativeWindow* window, ClockUs clock);
    void stop();

    /** Asynchronous: the decoder thread jumps to the keyframe before positionUs and drops up to it. */
    void seekTo(int64_t positionUs);

    /** True once the first frame has been rendered (layer can be shown). */
    bool hasFrame() const { return hasFrame_.load(std::memory_order_acquire); }

private:
    enum class FrameAction {
        kRender,
        kDrop,
    };

    void decodeLoop();
    void handleSeek();
    void feedInput();
    void drainOutput();
    FrameAction waitForPresentation(int64_t ptsUs);

    int fd_ = -1;
    AMediaExtractor* extractor_ = nullptr;
    AMediaCodec* codec_ = nullptr;
    AMediaFormat* format_ = nullptr;
    std::string mime_;
    int width_ = 0;
    int height_ = 0;
    int64_t durationUs_ = 0;

    ClockUs clock_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<int64_t> seekTargetUs_{-1};
    std::atomic<bool> hasFrame_{false};
    bool inputDone_ = false;
    int64_t dropUntilUs_ = -1;
    int64_t droppedLateFrames_ = 0;
};
