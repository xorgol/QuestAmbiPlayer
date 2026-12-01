#include "AudioEngine.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <time.h>

#include "Log.h"
#include "api/binaural_surround_renderer.h"

namespace {

using vraudio::BinauralSurroundRenderer;

constexpr int kOutputChannels = 2;
constexpr int kDefaultSampleRate = 48000;
constexpr size_t kRenderBlockFrames = 256;      // Resonance processing block (~5 ms at 48 kHz)
constexpr size_t kReadChunkFrames = 4096;       // reader thread file read size
constexpr double kRingSeconds = 2.0;            // decoded audio buffered ahead
constexpr int64_t kMicrosPerSecond = 1000000;
constexpr int64_t kNanosPerSecond = 1000000000;
constexpr auto kReaderIdleSleep = std::chrono::milliseconds(5);
constexpr auto kSeekParkTimeout = std::chrono::milliseconds(500);

/** Maps the sidecar channel count to a Resonance format (AmbiX ACN/SN3D, optional head-locked stereo). */
BinauralSurroundRenderer::SurroundFormat formatForChannels(int channels) {
    switch (channels) {
        case 4: return BinauralSurroundRenderer::kFirstOrderAmbisonics;
        case 9: return BinauralSurroundRenderer::kSecondOrderAmbisonics;
        case 16: return BinauralSurroundRenderer::kThirdOrderAmbisonics;
        case 6: return BinauralSurroundRenderer::kFirstOrderAmbisonicsWithNonDiegeticStereo;
        case 11: return BinauralSurroundRenderer::kSecondOrderAmbisonicsWithNonDiegeticStereo;
        case 18: return BinauralSurroundRenderer::kThirdOrderAmbisonicsWithNonDiegeticStereo;
        default: return BinauralSurroundRenderer::kInvalid;
    }
}

const char* formatName(BinauralSurroundRenderer::SurroundFormat format) {
    switch (format) {
        case BinauralSurroundRenderer::kFirstOrderAmbisonics: return "AmbiX 1st order";
        case BinauralSurroundRenderer::kSecondOrderAmbisonics: return "AmbiX 2nd order";
        case BinauralSurroundRenderer::kThirdOrderAmbisonics: return "AmbiX 3rd order";
        case BinauralSurroundRenderer::kFirstOrderAmbisonicsWithNonDiegeticStereo: return "AmbiX 1st order + head-locked stereo";
        case BinauralSurroundRenderer::kSecondOrderAmbisonicsWithNonDiegeticStereo: return "AmbiX 2nd order + head-locked stereo";
        case BinauralSurroundRenderer::kThirdOrderAmbisonicsWithNonDiegeticStereo: return "AmbiX 3rd order + head-locked stereo";
        default: return "invalid";
    }
}

}  // namespace

/** Single-producer / single-consumer ring of interleaved float frames. */
class AudioEngine::RingBuffer {
public:
    RingBuffer(size_t capacityFrames, int channels)
        : capacity_(capacityFrames), channels_(channels), data_(capacityFrames * channels) {}

    size_t availableToRead() const {
        return write_.load(std::memory_order_acquire) - read_.load(std::memory_order_relaxed);
    }
    size_t availableToWrite() const {
        return capacity_ - (write_.load(std::memory_order_relaxed) - read_.load(std::memory_order_acquire));
    }

    void write(const float* src, size_t frames) {
        const size_t w = write_.load(std::memory_order_relaxed);
        copyIn(w, src, frames);
        write_.store(w + frames, std::memory_order_release);
    }

    size_t read(float* dst, size_t frames) {
        const size_t n = std::min(frames, availableToRead());
        const size_t r = read_.load(std::memory_order_relaxed);
        copyOut(r, dst, n);
        read_.store(r + n, std::memory_order_release);
        return n;
    }

    /** Only valid while both sides are idle (callback parked, reader in seek). */
    void reset() {
        read_.store(0, std::memory_order_relaxed);
        write_.store(0, std::memory_order_release);
    }

private:
    void copyIn(size_t pos, const float* src, size_t frames) {
        const size_t start = pos % capacity_;
        const size_t first = std::min(frames, capacity_ - start);
        std::memcpy(&data_[start * channels_], src, first * channels_ * sizeof(float));
        std::memcpy(&data_[0], src + first * channels_, (frames - first) * channels_ * sizeof(float));
    }
    void copyOut(size_t pos, float* dst, size_t frames) const {
        const size_t start = pos % capacity_;
        const size_t first = std::min(frames, capacity_ - start);
        std::memcpy(dst, &data_[start * channels_], first * channels_ * sizeof(float));
        std::memcpy(dst + first * channels_, &data_[0], (frames - first) * channels_ * sizeof(float));
    }

    const size_t capacity_;
    const int channels_;
    std::vector<float> data_;
    std::atomic<size_t> read_{0};
    std::atomic<size_t> write_{0};
};

AudioEngine::AudioEngine() = default;

AudioEngine::~AudioEngine() { stop(); }

bool AudioEngine::open(const std::string& wavPath, const SharedHeadPose* headPose) {
    headPose_ = headPose;
    sampleRate_ = kDefaultSampleRate;
    hasAmbisonics_ = false;

    // No sidecar: silent clock only
    if (wavPath.empty()) {
        LOGI("Audio: no AmbiX sidecar, running silent clock");
        return true;
    }

    if (!wav_.open(wavPath)) return false;

    // Pick the renderer from the channel count
    const auto format = formatForChannels(wav_.channelCount());
    if (format == BinauralSurroundRenderer::kInvalid) {
        LOGE("Audio: %d channels is not an AmbiX layout (4/9/16, +2 for head-locked stereo)", wav_.channelCount());
        return false;
    }

    channels_ = wav_.channelCount();
    sampleRate_ = wav_.sampleRate();
    renderer_.reset(BinauralSurroundRenderer::Create(kRenderBlockFrames, sampleRate_, format));
    if (!renderer_) {
        LOGE("Audio: Resonance renderer creation failed");
        return false;
    }

    // Buffers sized once, so the callback never allocates
    const auto ringFrames = static_cast<size_t>(kRingSeconds * sampleRate_);
    ring_ = std::make_unique<RingBuffer>(ringFrames, channels_);
    readScratch_.resize(kReadChunkFrames * channels_);
    blockScratch_.resize(kRenderBlockFrames * channels_);
    hasAmbisonics_ = true;

    LOGI("Audio: decoder=%s channels=%d rate=%d block=%zu", formatName(format), channels_, sampleRate_,
         kRenderBlockFrames);
    return true;
}

void AudioEngine::start() {
    if (running_.exchange(true)) return;
    if (!openStream()) LOGE("Audio: stream open failed, clock will not advance");
    reader_ = std::thread(&AudioEngine::readerLoop, this);
}

void AudioEngine::stop() {
    if (!running_.exchange(false)) return;
    if (reader_.joinable()) reader_.join();
    closeStream();
}

bool AudioEngine::openStream() {
    AAudioStreamBuilder* builder = nullptr;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK) return false;

    // Low-latency float stereo: head-tracking delay is bounded by this buffer
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setChannelCount(builder, kOutputChannels);
    AAudioStreamBuilder_setSampleRate(builder, sampleRate_);
    AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setUsage(builder, AAUDIO_USAGE_MEDIA);
    AAudioStreamBuilder_setContentType(builder, AAUDIO_CONTENT_TYPE_MUSIC);
    AAudioStreamBuilder_setDataCallback(builder, &AudioEngine::dataCallbackThunk, this);
    AAudioStreamBuilder_setErrorCallback(builder, &AudioEngine::errorCallbackThunk, this);

    const aaudio_result_t result = AAudioStreamBuilder_openStream(builder, &stream_);
    AAudioStreamBuilder_delete(builder);
    if (result != AAUDIO_OK) {
        LOGE("Audio: openStream failed: %s", AAudio_convertResultToText(result));
        stream_ = nullptr;
        return false;
    }

    LOGI("Audio: stream rate=%d burst=%d buffer=%d", AAudioStream_getSampleRate(stream_),
         AAudioStream_getFramesPerBurst(stream_), AAudioStream_getBufferSizeInFrames(stream_));
    return AAudioStream_requestStart(stream_) == AAUDIO_OK;
}

void AudioEngine::closeStream() {
    if (!stream_) return;
    AAudioStream_requestStop(stream_);
    AAudioStream_close(stream_);
    stream_ = nullptr;
}

aaudio_data_callback_result_t AudioEngine::dataCallbackThunk(AAudioStream*, void* user, void* audioData,
                                                             int32_t numFrames) {
    return static_cast<AudioEngine*>(user)->onAudio(static_cast<float*>(audioData), numFrames);
}

void AudioEngine::errorCallbackThunk(AAudioStream*, void* user, aaudio_result_t error) {
    // Device change (e.g. headphones plugged in): reopen from the reader thread, never from here
    LOGW("Audio: stream error %s, scheduling restart", AAudio_convertResultToText(error));
    static_cast<AudioEngine*>(user)->restartRequested_.store(true, std::memory_order_release);
}

aaudio_data_callback_result_t AudioEngine::onAudio(float* out, int32_t numFrames) {
    const size_t frames = static_cast<size_t>(numFrames);

    // Seek in progress: stay out of the ring/renderer until the reader is done
    if (seekTargetFrame_.load(std::memory_order_acquire) >= 0) {
        callbackParked_.store(true, std::memory_order_release);
        std::memset(out, 0, frames * kOutputChannels * sizeof(float));
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    callbackParked_.store(false, std::memory_order_release);

    // Paused: silence, clock frozen
    if (state_.load(std::memory_order_acquire) == PlaybackState::kPaused) {
        std::memset(out, 0, frames * kOutputChannels * sizeof(float));
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }

    // No ambisonics: silence, but advance the clock for the video
    if (!hasAmbisonics_) {
        std::memset(out, 0, frames * kOutputChannels * sizeof(float));
        playedFrames_.fetch_add(numFrames, std::memory_order_release);
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }

    // Latest head orientation counter-rotates the sound field
    const Quat head = headPose_->load();
    renderer_->SetHeadRotation(head.w, head.x, head.y, head.z);

    // Pull rendered stereo, feeding the renderer one block at a time
    size_t produced = 0;
    while (produced < frames) {
        const size_t available = renderer_->GetAvailableFramesInStereoOutputBuffer();
        if (available == 0) {
            renderBlockInput();
            continue;
        }
        const size_t chunk = std::min(available, frames - produced);
        produced += renderer_->GetInterleavedStereoOutput(out + produced * kOutputChannels, chunk);
    }
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void AudioEngine::renderBlockInput() {
    // Take one block from the ring; pad with silence on underrun or end of file
    const size_t got = ring_->read(blockScratch_.data(), kRenderBlockFrames);
    if (got < kRenderBlockFrames) {
        std::fill(blockScratch_.begin() + got * channels_, blockScratch_.end(), 0.0f);
    }

    // Clock: count real frames; past the end of file keep time running for the video
    const bool atEndOfFile = nextReadFrame_.load(std::memory_order_acquire) >= wav_.frameCount();
    if (got > 0 || atEndOfFile) {
        playedFrames_.fetch_add(atEndOfFile && got == 0 ? kRenderBlockFrames : got, std::memory_order_release);
    } else {
        underrunCount_.fetch_add(1, std::memory_order_relaxed);
    }

    renderer_->AddInterleavedInput(blockScratch_.data(), channels_, kRenderBlockFrames);
}

void AudioEngine::seekTo(int64_t positionUs) {
    const int64_t target = std::max<int64_t>(0, positionUs) * sampleRate_ / kMicrosPerSecond;
    seekTargetFrame_.store(target, std::memory_order_release);
}

void AudioEngine::applyPendingSeek() {
    const int64_t target = seekTargetFrame_.load(std::memory_order_acquire);
    if (target < 0) return;

    // Wait until the callback has seen the request and stepped away from the ring/renderer
    const auto deadline = std::chrono::steady_clock::now() + kSeekParkTimeout;
    while (stream_ && !callbackParked_.load(std::memory_order_acquire)) {
        if (std::chrono::steady_clock::now() > deadline) {
            LOGW("Audio: callback did not park for seek, continuing");
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    // Both sides idle: reset buffers and position
    if (ring_) ring_->reset();
    if (renderer_) renderer_->Clear();
    nextReadFrame_.store(target, std::memory_order_release);
    playedFrames_.store(target, std::memory_order_release);

    // Prime the ring before releasing the callback
    fillRing();
    seekTargetFrame_.store(-1, std::memory_order_release);
    LOGI("Audio: seek to frame %lld", static_cast<long long>(target));
}

void AudioEngine::fillRing() {
    if (!hasAmbisonics_) return;

    // Read whole chunks while there is room
    while (ring_->availableToWrite() >= kReadChunkFrames) {
        const int64_t pos = nextReadFrame_.load(std::memory_order_relaxed);
        const size_t got = wav_.readFrames(pos, kReadChunkFrames, readScratch_.data());
        if (got == 0) return;
        ring_->write(readScratch_.data(), got);
        nextReadFrame_.store(pos + static_cast<int64_t>(got), std::memory_order_release);
    }
}

void AudioEngine::updateLatencyEstimate() {
    if (!stream_) return;

    // Frames written but not yet heard = written - presented (extrapolated to now)
    int64_t presentedFrame = 0;
    int64_t presentedTimeNs = 0;
    if (AAudioStream_getTimestamp(stream_, CLOCK_MONOTONIC, &presentedFrame, &presentedTimeNs) != AAUDIO_OK) return;

    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    const int64_t nowNs = now.tv_sec * kNanosPerSecond + now.tv_nsec;
    const int64_t presentedNow = presentedFrame + (nowNs - presentedTimeNs) * sampleRate_ / kNanosPerSecond;
    const int64_t latency = AAudioStream_getFramesWritten(stream_) - presentedNow;
    latencyFrames_.store(std::max<int64_t>(0, latency), std::memory_order_release);
}

void AudioEngine::readerLoop() {
    int64_t lastReportedUnderruns = 0;

    while (running_.load(std::memory_order_acquire)) {
        // Device changed: reopen the stream (not allowed inside the error callback)
        if (restartRequested_.exchange(false)) {
            closeStream();
            openStream();
        }

        applyPendingSeek();
        fillRing();
        updateLatencyEstimate();

        // Report underruns from here, not from the real-time callback
        const int64_t underruns = underrunCount_.load(std::memory_order_relaxed);
        if (underruns != lastReportedUnderruns) {
            LOGW("Audio: %lld underruns", static_cast<long long>(underruns));
            lastReportedUnderruns = underruns;
        }

        std::this_thread::sleep_for(kReaderIdleSleep);
    }
}

int64_t AudioEngine::positionUs() const {
    // While playing, subtract what is still in the output pipeline
    int64_t frames = playedFrames_.load(std::memory_order_acquire);
    if (state_.load(std::memory_order_acquire) == PlaybackState::kPlaying) {
        frames -= latencyFrames_.load(std::memory_order_acquire);
    }
    return std::max<int64_t>(0, frames) * kMicrosPerSecond / sampleRate_;
}

int64_t AudioEngine::durationUs() const {
    if (!hasAmbisonics_) return 0;
    return wav_.frameCount() * kMicrosPerSecond / sampleRate_;
}
