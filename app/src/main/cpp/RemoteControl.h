#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

#include "AudioEngine.h"

/** Commands sent by an external operator over the abstract Unix socket. */
enum class RemoteAction {
    kNone,
    kPlay,
    kPause,
    kTogglePlay,
    kSeekAbs,
    kSeekRel,
    kRecenter,
    kExit,
};

/** High-level player lifecycle reported in STATUS responses. */
enum class PlayerPhase {
    kLoading,
    kPlaying,
};

struct RemoteCommand {
    RemoteAction action = RemoteAction::kNone;
    int64_t valueMs = 0;
};

struct RemoteStatus {
    PlayerPhase phase = PlayerPhase::kLoading;
    PlaybackState playbackState = PlaybackState::kPaused;
    int64_t positionMs = 0;
    int64_t durationMs = 0;
    std::string videoName;
    bool hasAmbisonics = false;
    float yawDeg = 0.0f;
    float pitchDeg = 0.0f;
    float rollDeg = 0.0f;
};

/**
 * Lightweight newline-delimited command server over an abstract AF_UNIX socket.
 *
 * Host tools forward a TCP port to `localabstract:ambiplayer_ctrl` via ADB and
 * send single-line commands (STATUS, PLAY, PAUSE, TOGGLE, SEEK <ms>,
 * SEEK_REL <delta_ms>, RECENTER, EXIT), receiving single-line JSON replies.
 */
class RemoteControl {
public:
    RemoteControl() = default;
    ~RemoteControl();

    RemoteControl(const RemoteControl&) = delete;
    RemoteControl& operator=(const RemoteControl&) = delete;

    bool start();
    void stop();

    /** Non-blocking dequeue of the next operator command (kNone if empty). */
    RemoteCommand pollCommand();

    /** Replaces the status snapshot served to STATUS queries. */
    void updateStatus(const RemoteStatus& status);

private:
    void serverLoop();
    void handleClient(int clientFd);
    std::string dispatchLine(const std::string& line);
    std::string formatStatusJson();
    void enqueueCommand(RemoteAction action, int64_t valueMs = 0);

    int listenFd_ = -1;
    std::atomic<bool> running_{false};
    std::thread serverThread_;

    std::mutex commandMutex_;
    std::deque<RemoteCommand> commandQueue_;

    std::mutex statusMutex_;
    RemoteStatus status_;
};
