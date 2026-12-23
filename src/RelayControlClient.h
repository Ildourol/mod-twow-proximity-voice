#pragma once
// Non-blocking relay control-plane client for mod-twow-proximity-voice.
// Phase 02 Worker 01 — Turtle WoW Integrated Voice System (C++14-clean)
//
// Design:
//  - World thread only enqueues bounded set / del (revoke) commands; it
//    never performs socket I/O or waits for the relay.
//  - One worker thread owns the TCP socket (loopback by default), connects with
//    backoff, signs every control frame with HMAC-SHA256 using the shared
//    "TWOW_VOICE_CTRL_V1" binary framing from RelayControlProtocol.hpp,
//    assigns monotonic u64 sequence numbers + random 128-bit nonces, and
//    retries until ACK.
//  - Incoming ACK frames are length-prefixed, checked for a valid HMAC-SHA256
//    tag BEFORE JSON parsing, and fail closed on bad framing/tag.
//  - Revocations are prioritised, bounded separately, and retried until ACKed
//    (or shutdown grace expires) so logout/disconnect revocation is reliable.
//  - Transport is authenticated TCP over a private/loopback interface by
//    default. Remote hosts are refused unless RelayControlAllowRemote is set;
//    in that deployment the operator must provide a private tunnel/mTLS proxy.
//    The control secret is resolved from env:TWOW_VOICE_CONTROL_SECRET only
//    and is never logged.

#include "TwowVoice/RelayControlProtocol.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace twow_voice {

// Must match relay RelayConfig::maxAudiencePerSpeaker default (64) and
// AudienceRouter's kMaxAudiencePerSpeaker. Route sets above this are rejected
// locally instead of being sent and rejected remotely as audience_too_large.
static constexpr std::size_t kMaxAudiencePerRoute = 64u;

struct RelayControlConfig {
    std::string host = "127.0.0.1";
    std::uint16_t port = 9443;
    std::string secret; // resolved from environment only; never logged; >= 32 bytes
    std::uint32_t realmId = 1;
    std::uint32_t worldserverId = 1;
    std::string bootId; // optional; random printable id generated when empty
    bool allowRemoteHost = false;
    std::uint32_t connectTimeoutMs = 2000;
    std::uint32_t retryIntervalMs = 1000;
    std::uint32_t revokeRetryIntervalMs = 500;
    std::uint32_t shutdownFlushMs = 500;
    std::size_t maxPendingAcks = 2048;
    std::size_t maxRouteQueue = 2048;
    std::size_t maxRevokeQueue = 1024;
};

struct RelayAudienceEntry {
    std::uint64_t routeId = 0;
    std::uint16_t talkerId = 0;
    bool crossInstance = false;
};

struct RelayRouteSetCommand {
    std::uint64_t playerGuid = 0;
    std::uint64_t routeId = 0;
    std::string ticketId;      // hex identifier (relay accepts <= 64 hex chars)
    std::uint64_t instanceScope = 0;
    std::string routingKeyHex; // exactly 64 lowercase hex chars = 32 bytes
    std::uint32_t keyId = 0;
    std::uint64_t issuedAtMs = 0;  // wall-clock epoch ms
    std::uint64_t expiresAtMs = 0; // wall-clock epoch ms
    bool listen = false;
    bool speak = false;
    std::uint32_t audienceEpoch = 0;
    std::vector<RelayAudienceEntry> audience;
};

struct RelayRevokeCommand {
    std::uint64_t playerGuid = 0;
    std::uint64_t routeId = 0;
    std::uint64_t tokenId = 0;
    std::string reason;
};

struct RelayRevokeAllCommand {
    std::string reason;
};

struct RelayAckInfo {
    bool ok = false;
    std::uint64_t seq = 0;
    std::string error;
    std::string op;
    std::string routeId;
    std::uint64_t expiresAtMs = 0;
    bool removed = false;
    std::uint64_t removedCount = 0;
    std::uint64_t routesActive = 0;
};

struct RelayControlStats {
    bool connected = false;
    std::size_t queuedRevokes = 0;
    std::size_t queuedRoutes = 0;
    std::size_t pendingAcks = 0;
    std::uint64_t sent = 0;
    std::uint64_t acked = 0;
    std::uint64_t retried = 0;
    std::uint64_t dropped = 0;
    std::uint64_t connectAttempts = 0;
    std::uint64_t connectFailures = 0;
    std::uint64_t rejected = 0;
};

class RelayControlClient {
public:
    RelayControlClient();
    ~RelayControlClient();
    RelayControlClient(const RelayControlClient&) = delete;
    RelayControlClient& operator=(const RelayControlClient&) = delete;

    bool Configure(const RelayControlConfig& config, std::string& outError);
    bool Start();
    void Stop(std::uint32_t flushGraceMs = 0);
    bool IsRunning() const;
    bool IsConnected() const;

    bool QueueRouteSet(const RelayRouteSetCommand& command);
    bool QueueRevoke(const RelayRevokeCommand& command);
    bool QueueRevokeAll(const RelayRevokeAllCommand& command);

    RelayControlStats GetStats() const;
    bool HasPendingRevokes() const;
    std::string BootId() const;

    // OS CSPRNG hex helper (nonce/bootId); fails closed on entropy failure.
    static bool GenerateRandomHex(std::size_t byteLen, std::string& outHex);

    // Canonical wire helpers (exposed for deterministic interop tests).
    // Request/ACK body JSON (no framing/tag).
    static std::string BuildSetBody(const RelayControlConfig& config,
                                    std::uint64_t seq,
                                    const std::string& nonce,
                                    std::uint64_t tsMs,
                                    const std::string& bootId,
                                    const RelayRouteSetCommand& command);
    static std::string BuildDelBody(const RelayControlConfig& config,
                                    std::uint64_t seq,
                                    const std::string& nonce,
                                    std::uint64_t tsMs,
                                    const std::string& bootId,
                                    const RelayRevokeCommand& command);
    static std::string BuildRevokeAllBody(const RelayControlConfig& config,
                                          std::uint64_t seq,
                                          const std::string& nonce,
                                          std::uint64_t tsMs,
                                          const std::string& bootId,
                                          const RelayRevokeAllCommand& command);
    // TCP wire frame: u32_le(bodyLen) || body || tag32 where
    // tag = HMAC-SHA256(secret, "TWOW_VOICE_CTRL_V1" || u32_le(bodyLen) || body).
    static bool BuildControlTcpFrame(const std::string& secret,
                                     const std::string& body,
                                     std::string& outFrame);
    static bool VerifyControlTag(const std::string& secret,
                                 const std::string& body,
                                 const std::uint8_t* tag,
                                 std::size_t tagLen);
    // Parses an authenticated ACK body. Callers MUST verify the frame tag first.
    static bool ParseAckJson(const std::string& body, RelayAckInfo& out);
    static std::string HmacSha256Hex(const std::string& key, const std::string& message);
    static std::string Sha256Hex(const std::string& message);
    static bool IsLoopbackHost(const std::string& host);

private:
    struct QueuedCommand {
        bool isRevoke;
        bool isRevokeAll;
        std::uint64_t seq;
        std::string nonce;
        RelayRouteSetCommand route;
        RelayRevokeCommand revoke;
        RelayRevokeAllCommand revokeAll;
    };

    struct PendingMessage {
        bool isRevoke;
        bool isRevokeAll;
        std::uint64_t seq;
        std::string nonce;
        RelayRouteSetCommand route;
        RelayRevokeCommand revoke;
        RelayRevokeAllCommand revokeAll;
        std::string frame;
        std::uint64_t builtWallMs;
        std::uint64_t firstQueuedMs;
        std::uint64_t lastSentMs;
        std::uint32_t attempts;
    };

    void WorkerLoop();
    bool ConnectSocket(std::uint64_t nowMs);
    void CloseSocket();
    bool SendFrame(const std::string& frame);
    void DrainIncoming(std::uint64_t nowMs);
    void HandleAck(const RelayAckInfo& ack);
    void MoveQueuedToPending(std::uint64_t nowMs);
    void SendDuePending(std::uint64_t nowMs);
    std::uint64_t NextSeq();
    bool MakeNonce(std::string& outNonce);
    bool MakeBootId(std::string& outBootId);
    static std::uint64_t SteadyNowMs();
    static std::uint64_t WallNowMs();

    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    RelayControlConfig m_config;
    bool m_configured;
    bool m_running;
    bool m_wsaStarted;
    std::atomic<bool> m_stopRequested;
    std::atomic<bool> m_connected;
    std::uint32_t m_stopGraceMs;
    std::thread m_worker;

    std::deque<QueuedCommand> m_routeQueue;
    std::deque<QueuedCommand> m_revokeQueue;
    std::map<std::uint64_t, PendingMessage> m_pending;

    std::atomic<std::uint64_t> m_nextSeq;

    // Worker-thread-owned socket/buffer state.
    std::intptr_t m_socket;
    std::string m_recvBuffer;

    std::atomic<std::uint64_t> m_sentCount;
    std::atomic<std::uint64_t> m_ackedCount;
    std::atomic<std::uint64_t> m_retriedCount;
    std::atomic<std::uint64_t> m_droppedCount;
    std::atomic<std::uint64_t> m_connectAttempts;
    std::atomic<std::uint64_t> m_connectFailures;
    std::atomic<std::uint64_t> m_rejectedCount;
};

} // namespace twow_voice
