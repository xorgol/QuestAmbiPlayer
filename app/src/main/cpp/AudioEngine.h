#pragma once

#include <aaudio/AAudio.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "HeadPose.h"
#include "WavReader.h"

namespace vraudio {
class BinauralSurroundRenderer;
}

enum class PlaybackState {
    kPaused,
    kPlaying,
};

/**
 * Head-tracked AmbiX -> binaural playback, and the master clock for video sync.
 *
 * Threads:
 *  - reader thread: WAV -> lock-free ring buffer, handles seeks and stream restarts
 *  - AAudio callback: ring -> Resonance (rotated by head pose) -> stereo out
 * Without a sidecar, the engine still runs and provides a clock (silent output).
 */
class AudioEngine {
public:
    AudioEngine();
    ~AudioEngine();

    /** wavPath may be empty (no ambisonics). headPose must outlive the engine. */
    bool open(const std::string& wavPath, const SharedHeadPose* headPose);
    void start();
    void stop();

    void setPlaybackState(PlaybackState state) { state_.store(state, std::memory_order_release); }
    PlaybackState playbackState() const { return state_.load(std::memory_order_acquire); }

    /** Blocking seek (a few ms): parks the callback, refills from the new position. */
    void seekTo(int64_t positionUs);

    /** Presentation clock in microseconds (what the listener hears now). */
    int64_t positionUs() const;

    /** Duration of the sidecar, 0 without one. */
    int64_t durationUs() const;

    /** True when an AmbiX sidecar is actively decoded. */
    bool hasAmbisonics() const { return hasAmbisonics_; }

private:
    class RingBuffer;

    static aaudio_data_callback_result_t dataCallbackThunk(AAudioStream* stream, void* user, void* audioData,
                                                           int32_t numFrames);
    static void errorCallbackThunk(AAudioStream* stream, void* user, aaudio_result_t error);

    aaudio_data_callback_result_t onAudio(float* out, int32_t numFrames);
    void renderBlockInput();
    bool openStream();
    void closeStream();
    void readerLoop();
    void fillRing();
    void applyPendingSeek();
    void updateLatencyEstimate();

    // Source
    WavReader wav_;
    bool hasAmbisonics_ = false;
    int channels_ = 0;
    int sampleRate_ = 0;
    const SharedHeadPose* headPose_ = nullptr;
    std::unique_ptr<vraudio::BinauralSurroundRenderer> renderer_;

    // Ring buffer between reader thread and callback
    std::unique_ptr<RingBuffer> ring_;
    std::vector<float> readScratch_;
    std::vector<float> blockScratch_;

    // Stream
    AAudioStream* stream_ = nullptr;
    std::atomic<bool> restartRequested_{false};

    // Transport
    std::atomic<PlaybackState> state_{PlaybackState::kPaused};
    std::atomic<int64_t> playedFrames_{0};    // source frames handed to the renderer
    std::atomic<int64_t> nextReadFrame_{0};   // next source frame the reader will fetch
    std::atomic<int64_t> latencyFrames_{0};   // output pipeline latency
    std::atomic<int64_t> seekTargetFrame_{-1};
    std::atomic<bool> callbackParked_{false};
    std::atomic<int64_t> underrunCount_{0};  // written by callback, reported by reader

    // Reader thread
    std::thread reader_;
    std::atomic<bool> running_{false};
};
