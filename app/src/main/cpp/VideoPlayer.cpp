#include "VideoPlayer.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "Log.h"

namespace {

constexpr int64_t kInputTimeoutUs = 2000;
constexpr int64_t kOutputTimeoutUs = 10000;
constexpr int64_t kEarlyToleranceUs = 4000;     // show a frame this close to its time
constexpr int64_t kLateDropThresholdUs = 50000; // frames later than this are dropped
constexpr auto kPresentationPollInterval = std::chrono::milliseconds(2);
constexpr const char* kVideoMimePrefix = "video/";

}  // namespace

VideoPlayer::~VideoPlayer() {
    stop();
    if (format_) AMediaFormat_delete(format_);
    if (extractor_) AMediaExtractor_delete(extractor_);
    if (fd_ >= 0) close(fd_);
}

bool VideoPlayer::open(const std::string& path) {
    fd_ = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd_ < 0) {
        LOGE("Video: cannot open %s", path.c_str());
        return false;
    }

    struct stat st {};
    fstat(fd_, &st);

    extractor_ = AMediaExtractor_new();
    if (AMediaExtractor_setDataSourceFd(extractor_, fd_, 0, st.st_size) != AMEDIA_OK) {
        LOGE("Video: extractor cannot read %s", path.c_str());
        return false;
    }

    // First video track wins; audio tracks in the container are ignored (sidecar is used)
    const size_t trackCount = AMediaExtractor_getTrackCount(extractor_);
    for (size_t i = 0; i < trackCount; ++i) {
        AMediaFormat* fmt = AMediaExtractor_getTrackFormat(extractor_, i);
        const char* mime = nullptr;
        if (!AMediaFormat_getString(fmt, AMEDIAFORMAT_KEY_MIME, &mime) ||
            std::strncmp(mime, kVideoMimePrefix, std::strlen(kVideoMimePrefix)) != 0) {
            AMediaFormat_delete(fmt);
            continue;
        }

        AMediaExtractor_selectTrack(extractor_, i);
        format_ = fmt;
        mime_ = mime;
        AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_WIDTH, &width_);
        AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT, &height_);
        AMediaFormat_getInt64(fmt, AMEDIAFORMAT_KEY_DURATION, &durationUs_);
        break;
    }

    if (!format_) {
        LOGE("Video: no video track in %s", path.c_str());
        return false;
    }

    LOGI("Video: %s %s %dx%d duration=%.1fs", path.c_str(), mime_.c_str(), width_, height_, durationUs_ / 1e6);
    return true;
}

bool VideoPlayer::start(ANativeWindow* window, ClockUs clock) {
    clock_ = std::move(clock);

    // Hardware decoder rendering into the compositor's surface
    codec_ = AMediaCodec_createDecoderByType(mime_.c_str());
    if (!codec_) {
        LOGE("Video: no decoder for %s", mime_.c_str());
        return false;
    }
    if (AMediaCodec_configure(codec_, format_, window, nullptr, 0) != AMEDIA_OK ||
        AMediaCodec_start(codec_) != AMEDIA_OK) {
        LOGE("Video: decoder configure/start failed (%dx%d %s)", width_, height_, mime_.c_str());
        return false;
    }

    running_.store(true, std::memory_order_release);
    thread_ = std::thread(&VideoPlayer::decodeLoop, this);
    return true;
}

void VideoPlayer::stop() {
    if (!running_.exchange(false)) return;
    if (thread_.joinable()) thread_.join();
    if (codec_) {
        AMediaCodec_stop(codec_);
        AMediaCodec_delete(codec_);
        codec_ = nullptr;
    }
}

void VideoPlayer::seekTo(int64_t positionUs) { seekTargetUs_.store(std::max<int64_t>(0, positionUs)); }

void VideoPlayer::decodeLoop() {
    while (running_.load(std::memory_order_acquire)) {
        handleSeek();
        feedInput();
        drainOutput();
    }
    if (droppedLateFrames_ > 0) LOGW("Video: dropped %lld late frames", static_cast<long long>(droppedLateFrames_));
}

void VideoPlayer::handleSeek() {
    const int64_t target = seekTargetUs_.exchange(-1);
    if (target < 0) return;

    // Jump to the previous keyframe, then decode-and-drop up to the target
    AMediaExtractor_seekTo(extractor_, target, AMEDIAEXTRACTOR_SEEK_PREVIOUS_SYNC);
    AMediaCodec_flush(codec_);
    inputDone_ = false;
    dropUntilUs_ = target;
    LOGI("Video: seek to %.2fs", target / 1e6);
}

void VideoPlayer::feedInput() {
    if (inputDone_) return;

    const ssize_t index = AMediaCodec_dequeueInputBuffer(codec_, kInputTimeoutUs);
    if (index < 0) return;

    size_t capacity = 0;
    uint8_t* buffer = AMediaCodec_getInputBuffer(codec_, index, &capacity);
    const ssize_t size = AMediaExtractor_readSampleData(extractor_, buffer, capacity);

    // End of stream
    if (size < 0) {
        AMediaCodec_queueInputBuffer(codec_, index, 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
        inputDone_ = true;
        return;
    }

    const int64_t pts = AMediaExtractor_getSampleTime(extractor_);
    AMediaCodec_queueInputBuffer(codec_, index, 0, static_cast<size_t>(size), pts, 0);
    AMediaExtractor_advance(extractor_);
}

void VideoPlayer::drainOutput() {
    AMediaCodecBufferInfo info{};
    const ssize_t index = AMediaCodec_dequeueOutputBuffer(codec_, &info, kOutputTimeoutUs);
    if (index == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
        AMediaFormat* fmt = AMediaCodec_getOutputFormat(codec_);
        LOGI("Video: output format %s", AMediaFormat_toString(fmt));
        AMediaFormat_delete(fmt);
        return;
    }
    if (index < 0) return;

    // Frames before a seek target are decoded only to reach it
    if (info.presentationTimeUs < dropUntilUs_) {
        AMediaCodec_releaseOutputBuffer(codec_, index, false);
        return;
    }
    dropUntilUs_ = -1;

    const FrameAction action = waitForPresentation(info.presentationTimeUs);
    AMediaCodec_releaseOutputBuffer(codec_, index, action == FrameAction::kRender);
    if (action == FrameAction::kRender) hasFrame_.store(true, std::memory_order_release);
}

VideoPlayer::FrameAction VideoPlayer::waitForPresentation(int64_t ptsUs) {
    // Wait for the audio clock (stays put while paused); bail out on seek/stop
    while (running_.load(std::memory_order_acquire) && seekTargetUs_.load() < 0) {
        const int64_t lead = ptsUs - clock_();
        if (lead <= kEarlyToleranceUs) break;
        std::this_thread::sleep_for(kPresentationPollInterval);
    }

    // A seek arrived while waiting: this frame is stale
    if (seekTargetUs_.load() >= 0) return FrameAction::kDrop;

    // Too late: skip it so video catches up with audio
    if (clock_() - ptsUs > kLateDropThresholdUs) {
        ++droppedLateFrames_;
        return FrameAction::kDrop;
    }
    return FrameAction::kRender;
}
