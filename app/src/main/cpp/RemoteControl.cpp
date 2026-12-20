#include "RemoteControl.h"

#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>

#include "Log.h"

namespace {

constexpr const char* kSocketName = "ambiplayer_ctrl";
constexpr int kListenBacklog = 4;
constexpr int kPollTimeoutMs = 100;
constexpr int kClientTimeoutUs = 500000;
constexpr size_t kMaxLineBytes = 512;

constexpr const char* kCmdStatus = "STATUS";
constexpr const char* kCmdPlay = "PLAY";
constexpr const char* kCmdPause = "PAUSE";
constexpr const char* kCmdToggle = "TOGGLE";
constexpr const char* kCmdSeek = "SEEK ";
constexpr const char* kCmdSeekRel = "SEEK_REL ";
constexpr const char* kCmdRecenter = "RECENTER";
constexpr const char* kCmdExit = "EXIT";

constexpr const char* kReplyOk = "{\"ok\":true}\n";
constexpr const char* kReplyInvalidArg = "{\"ok\":false,\"error\":\"invalid_argument\"}\n";
constexpr const char* kReplyUnknownCmd = "{\"ok\":false,\"error\":\"unknown_command\"}\n";

std::string escapeJson(const std::string& input) {
    std::string out;
    out.reserve(input.size() + 8);

    for (unsigned char c : input) {
        if (c == '\\') {
            out += "\\\\";
            continue;
        }
        if (c == '"') {
            out += "\\\"";
            continue;
        }
        if (c < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\u%04x", c);
            out += buf;
            continue;
        }
        out.push_back(static_cast<char>(c));
    }

    return out;
}

bool parseInt64Strict(const std::string& text, int64_t& valueOut) {
    if (text.empty()) return false;

    char* end = nullptr;
    errno = 0;
    const long long parsed = std::strtoll(text.c_str(), &end, 10);
    if (errno != 0 || end == text.c_str()) return false;

    // Allow trailing whitespace only
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') ++end;
    if (*end != '\0') return false;

    valueOut = static_cast<int64_t>(parsed);
    return true;
}

bool sendAll(int fd, const std::string& payload) {
    size_t sent = 0;
    while (sent < payload.size()) {
        // MSG_NOSIGNAL prevents SIGPIPE if the operator disconnects mid-reply
        const ssize_t n = ::send(fd, payload.data() + sent, payload.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

}  // namespace

RemoteControl::~RemoteControl() { stop(); }

bool RemoteControl::start() {
    if (running_.load(std::memory_order_acquire)) return true;

    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        LOGE("Remote: socket() failed: %s", std::strerror(errno));
        return false;
    }

    // Abstract namespace socket: leading NUL byte with exact address length
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    addr.sun_path[0] = '\0';
    const size_t nameLen = std::strlen(kSocketName);
    std::memcpy(addr.sun_path + 1, kSocketName, nameLen);
    const socklen_t addrLen =
        static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + nameLen);

    if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), addrLen) != 0) {
        LOGE("Remote: bind(@%s) failed: %s", kSocketName, std::strerror(errno));
        ::close(fd);
        return false;
    }

    if (::listen(fd, kListenBacklog) != 0) {
        LOGE("Remote: listen(@%s) failed: %s", kSocketName, std::strerror(errno));
        ::close(fd);
        return false;
    }

    listenFd_ = fd;
    running_.store(true, std::memory_order_release);
    serverThread_ = std::thread(&RemoteControl::serverLoop, this);
    LOGI("Remote: listening on localabstract:%s", kSocketName);
    return true;
}

void RemoteControl::stop() {
    if (!running_.exchange(false, std::memory_order_acq_rel)) return;

    if (listenFd_ >= 0) {
        ::shutdown(listenFd_, SHUT_RDWR);
        ::close(listenFd_);
        listenFd_ = -1;
    }

    if (serverThread_.joinable()) serverThread_.join();
    LOGI("Remote: stopped");
}

RemoteCommand RemoteControl::pollCommand() {
    std::lock_guard<std::mutex> lock(commandMutex_);
    if (commandQueue_.empty()) return {};

    const RemoteCommand cmd = commandQueue_.front();
    commandQueue_.pop_front();
    return cmd;
}

void RemoteControl::updateStatus(const RemoteStatus& status) {
    std::lock_guard<std::mutex> lock(statusMutex_);
    status_ = status;
}

void RemoteControl::serverLoop() {
    while (running_.load(std::memory_order_acquire)) {
        pollfd pfd{};
        pfd.fd = listenFd_;
        pfd.events = POLLIN;

        const int ready = ::poll(&pfd, 1, kPollTimeoutMs);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (ready == 0 || (pfd.revents & POLLIN) == 0) continue;

        const int clientFd = ::accept4(listenFd_, nullptr, nullptr, SOCK_CLOEXEC);
        if (clientFd < 0) continue;

        handleClient(clientFd);
        ::close(clientFd);
    }
}

void RemoteControl::handleClient(int clientFd) {
    timeval timeout{};
    timeout.tv_sec = 0;
    timeout.tv_usec = kClientTimeoutUs;
    ::setsockopt(clientFd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    ::setsockopt(clientFd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    // Read a single newline-terminated command line
    std::string line;
    line.reserve(64);
    char ch = '\0';

    while (line.size() < kMaxLineBytes) {
        const ssize_t n = ::recv(clientFd, &ch, 1, 0);
        if (n <= 0) break;
        if (ch == '\n') break;
        if (ch == '\r') continue;
        line.push_back(ch);
    }

    if (line.empty()) return;

    const std::string reply = dispatchLine(line);
    sendAll(clientFd, reply);
}

std::string RemoteControl::dispatchLine(const std::string& line) {
    if (line == kCmdStatus) return formatStatusJson();

    if (line == kCmdPlay) {
        enqueueCommand(RemoteAction::kPlay);
        return kReplyOk;
    }

    if (line == kCmdPause) {
        enqueueCommand(RemoteAction::kPause);
        return kReplyOk;
    }

    if (line == kCmdToggle) {
        enqueueCommand(RemoteAction::kTogglePlay);
        return kReplyOk;
    }

    if (line == kCmdRecenter) {
        enqueueCommand(RemoteAction::kRecenter);
        return kReplyOk;
    }

    if (line == kCmdExit) {
        enqueueCommand(RemoteAction::kExit);
        return kReplyOk;
    }

    const size_t seekLen = std::strlen(kCmdSeek);
    if (line.compare(0, seekLen, kCmdSeek) == 0) {
        int64_t targetMs = 0;
        if (!parseInt64Strict(line.substr(seekLen), targetMs)) return kReplyInvalidArg;
        enqueueCommand(RemoteAction::kSeekAbs, targetMs);
        return kReplyOk;
    }

    const size_t seekRelLen = std::strlen(kCmdSeekRel);
    if (line.compare(0, seekRelLen, kCmdSeekRel) == 0) {
        int64_t deltaMs = 0;
        if (!parseInt64Strict(line.substr(seekRelLen), deltaMs)) return kReplyInvalidArg;
        enqueueCommand(RemoteAction::kSeekRel, deltaMs);
        return kReplyOk;
    }

    return kReplyUnknownCmd;
}

std::string RemoteControl::formatStatusJson() {
    RemoteStatus snapshot;
    {
        std::lock_guard<std::mutex> lock(statusMutex_);
        snapshot = status_;
    }

    const char* phaseStr = snapshot.phase == PlayerPhase::kPlaying ? "playing" : "loading";
    const char* playingStr = snapshot.playbackState == PlaybackState::kPlaying ? "true" : "false";
    const char* ambiStr = snapshot.hasAmbisonics ? "true" : "false";

    char numBuf[128];
    std::snprintf(numBuf, sizeof(numBuf),
                  "\"yawDeg\":%.2f,\"pitchDeg\":%.2f,\"rollDeg\":%.2f",
                  snapshot.yawDeg, snapshot.pitchDeg, snapshot.rollDeg);

    std::ostringstream oss;
    oss << "{\"ok\":true"
        << ",\"phase\":\"" << phaseStr << "\""
        << ",\"playing\":" << playingStr
        << ",\"positionMs\":" << snapshot.positionMs
        << ",\"durationMs\":" << snapshot.durationMs
        << ",\"video\":\"" << escapeJson(snapshot.videoName) << "\""
        << ",\"hasAmbisonics\":" << ambiStr
        << "," << numBuf
        << "}\n";
    return oss.str();
}

void RemoteControl::enqueueCommand(RemoteAction action, int64_t valueMs) {
    std::lock_guard<std::mutex> lock(commandMutex_);
    commandQueue_.push_back({action, valueMs});
}
