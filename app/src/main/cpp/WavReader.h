#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

/** Sample encodings supported in the AmbiX sidecar. */
enum class SampleEncoding {
    kInt16,
    kInt24,
    kInt32,
    kFloat32,
};

/**
 * Minimal random-access WAV reader (PCM 16/24/32-bit, float32, WAVE_FORMAT_EXTENSIBLE).
 * Any channel count is accepted, so 3rd-order AmbiX (16 channels) is fine.
 * Not real-time safe: call from the audio reader thread, never the callback.
 */
class WavReader {
public:
    ~WavReader();

    bool open(const std::string& path);
    void close();

    int channelCount() const { return channels_; }
    int sampleRate() const { return sampleRate_; }
    int64_t frameCount() const { return frameCount_; }

    /** Reads up to frameCount interleaved frames starting at startFrame as float. Returns frames read. */
    size_t readFrames(int64_t startFrame, size_t frameCount, float* interleavedOut);

private:
    bool parseHeader();

    int fd_ = -1;
    int channels_ = 0;
    int sampleRate_ = 0;
    int bytesPerSample_ = 0;
    SampleEncoding encoding_ = SampleEncoding::kInt16;
    int64_t dataOffset_ = 0;
    int64_t frameCount_ = 0;
    std::vector<uint8_t> scratch_;
};
