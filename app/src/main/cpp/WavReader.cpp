#include "WavReader.h"

#include <algorithm>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

#include "Log.h"

namespace {

constexpr uint16_t kFormatPcm = 0x0001;
constexpr uint16_t kFormatFloat = 0x0003;
constexpr uint16_t kFormatExtensible = 0xFFFE;

constexpr int kRiffHeaderBytes = 12;
constexpr int kChunkHeaderBytes = 8;
constexpr int kFmtMinBytes = 16;
constexpr int kExtensibleSubformatOffset = 24;
constexpr int kBitsPerByte = 8;

constexpr float kInt16Scale = 1.0f / 32768.0f;
constexpr float kInt24Scale = 1.0f / 8388608.0f;
constexpr float kInt32Scale = 1.0f / 2147483648.0f;

uint16_t readU16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t readU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

bool readExact(int fd, int64_t offset, void* dst, size_t bytes) {
    return pread(fd, dst, bytes, offset) == static_cast<ssize_t>(bytes);
}

}  // namespace

WavReader::~WavReader() { close(); }

bool WavReader::open(const std::string& path) {
    close();

    fd_ = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd_ < 0) {
        LOGE("WAV: cannot open %s", path.c_str());
        return false;
    }

    if (!parseHeader()) {
        close();
        return false;
    }

    LOGI("WAV: %s ch=%d rate=%d bytes/sample=%d frames=%lld", path.c_str(), channels_, sampleRate_,
         bytesPerSample_, static_cast<long long>(frameCount_));
    return true;
}

void WavReader::close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
    frameCount_ = 0;
}

bool WavReader::parseHeader() {
    // RIFF/WAVE signature (RF64 for files > 4 GB: data size then comes from the file size)
    uint8_t riff[kRiffHeaderBytes];
    if (!readExact(fd_, 0, riff, sizeof(riff))) return false;
    const bool isRiff = std::memcmp(riff, "RIFF", 4) == 0 || std::memcmp(riff, "RF64", 4) == 0;
    if (!isRiff || std::memcmp(riff + 8, "WAVE", 4) != 0) {
        LOGE("WAV: not a RIFF/WAVE file");
        return false;
    }

    // Walk chunks until both 'fmt ' and 'data' are found
    int64_t offset = kRiffHeaderBytes;
    bool haveFmt = false;
    uint16_t formatTag = 0;
    int bitsPerSample = 0;

    while (true) {
        uint8_t header[kChunkHeaderBytes];
        if (!readExact(fd_, offset, header, sizeof(header))) break;

        const uint32_t chunkSize = readU32(header + 4);
        const int64_t body = offset + kChunkHeaderBytes;

        if (std::memcmp(header, "fmt ", 4) == 0) {
            std::vector<uint8_t> fmt(chunkSize);
            if (chunkSize < kFmtMinBytes || !readExact(fd_, body, fmt.data(), chunkSize)) return false;

            formatTag = readU16(fmt.data());
            channels_ = readU16(fmt.data() + 2);
            sampleRate_ = static_cast<int>(readU32(fmt.data() + 4));
            bitsPerSample = readU16(fmt.data() + 14);

            // WAVE_FORMAT_EXTENSIBLE: the real format tag is the first 2 bytes of the subformat GUID
            if (formatTag == kFormatExtensible && chunkSize >= kExtensibleSubformatOffset + 2) {
                formatTag = readU16(fmt.data() + kExtensibleSubformatOffset);
            }
            haveFmt = true;
        } else if (std::memcmp(header, "data", 4) == 0) {
            if (!haveFmt) {
                LOGE("WAV: data chunk before fmt chunk");
                return false;
            }
            dataOffset_ = body;
            bytesPerSample_ = bitsPerSample / kBitsPerByte;

            // Some writers use 0xFFFFFFFF for unknown size; fall back to file size
            int64_t dataBytes = chunkSize;
            const int64_t fileSize = lseek(fd_, 0, SEEK_END);
            if (dataBytes == 0xFFFFFFFFll || body + dataBytes > fileSize) dataBytes = fileSize - body;

            frameCount_ = dataBytes / (static_cast<int64_t>(bytesPerSample_) * channels_);
            break;
        }

        // Chunks are word aligned
        offset = body + chunkSize + (chunkSize & 1u);
    }

    if (!haveFmt || frameCount_ <= 0 || channels_ <= 0) {
        LOGE("WAV: missing fmt/data chunk");
        return false;
    }

    // Map format tag + bit depth to our encoding
    if (formatTag == kFormatFloat && bytesPerSample_ == 4) {
        encoding_ = SampleEncoding::kFloat32;
        return true;
    }
    if (formatTag != kFormatPcm) {
        LOGE("WAV: unsupported format tag 0x%04x", formatTag);
        return false;
    }
    switch (bytesPerSample_) {
        case 2: encoding_ = SampleEncoding::kInt16; return true;
        case 3: encoding_ = SampleEncoding::kInt24; return true;
        case 4: encoding_ = SampleEncoding::kInt32; return true;
        default:
            LOGE("WAV: unsupported bit depth %d", bitsPerSample);
            return false;
    }
}

size_t WavReader::readFrames(int64_t startFrame, size_t frameCount, float* interleavedOut) {
    if (fd_ < 0 || startFrame >= frameCount_ || startFrame < 0) return 0;

    // Clamp to the end of the file
    const int64_t available = frameCount_ - startFrame;
    const size_t frames = static_cast<size_t>(std::min<int64_t>(available, static_cast<int64_t>(frameCount)));
    const size_t samples = frames * static_cast<size_t>(channels_);
    const size_t bytes = samples * static_cast<size_t>(bytesPerSample_);

    // Float data can be read in place; integer data goes through scratch
    const int64_t offset = dataOffset_ + startFrame * channels_ * bytesPerSample_;
    if (encoding_ == SampleEncoding::kFloat32) {
        return readExact(fd_, offset, interleavedOut, bytes) ? frames : 0;
    }

    scratch_.resize(bytes);
    if (!readExact(fd_, offset, scratch_.data(), bytes)) return 0;

    // Convert little-endian integers to float [-1, 1)
    const uint8_t* src = scratch_.data();
    for (size_t i = 0; i < samples; ++i) {
        switch (encoding_) {
            case SampleEncoding::kInt16:
                interleavedOut[i] = static_cast<int16_t>(readU16(src + i * 2)) * kInt16Scale;
                break;
            case SampleEncoding::kInt24: {
                const uint8_t* s = src + i * 3;
                const int32_t v = static_cast<int32_t>((s[0] << 8) | (s[1] << 16) | (s[2] << 24)) >> 8;
                interleavedOut[i] = v * kInt24Scale;
                break;
            }
            case SampleEncoding::kInt32:
                interleavedOut[i] = static_cast<int32_t>(readU32(src + i * 4)) * kInt32Scale;
                break;
            case SampleEncoding::kFloat32:
                break;
        }
    }
    return frames;
}
