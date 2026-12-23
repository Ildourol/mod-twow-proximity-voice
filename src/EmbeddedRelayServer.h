#pragma once
// Embedded in-process UDP proximity media relay for mod-twow-proximity-voice
// (Option B — single-process Linux / Windows 11 mangosd mode; C++14-clean).
//
// This file is 100% self-contained inside modules/mod-twow-proximity-voice so
// the module directory can be copied into Ildourol/core/modules/ without
// pulling in anything from the standalone relay/ project.
//
// Layering:
//   - EmbeddedRelayCore: deterministic, socket-free media/route state machine.
//     All methods are header-inline so tests/unit/proximity/test_proximity_router.cpp
//     can exercise the packet/route helpers without linking EmbeddedRelayServer.cpp
//     or changing the standalone test CMake target.
//   - EmbeddedRelayServer: one dedicated std::thread + one UDP socket bound only
//     to ProximityVoice.EmbeddedMediaBindHost:EmbeddedMediaBindPort. No TCP
//     control listener, no RelayControlClient, no TWOW_VOICE_CONTROL_SECRET.
//
// Security contract (same wire format and guarantees as the standalone relay):
//   UDP media datagram = RelayMediaHeader(36 B) || opaque ciphertext(0..140 B)
//                        || HMAC-SHA256(routingKey, header || ciphertext)(32 B)
//   - 36-byte RelayMediaHeader parsing/validation (version, msgType, seq != 0).
//   - 32-byte routing tag verified with constant-time comparison.
//   - 64-packet sliding replay window (ReplayWindow from AudienceRouter.h).
//   - Strict handshake endpoint binding: first valid media packet for an
//     unbound route must be a handshake; later packets from any other IP/port
//     are dropped so an unauthenticated peer cannot hijack a bound endpoint.
//   - Opaque ciphertext forwarding: the relay never reads mediaKey/AEAD
//     plaintext and never rewrites payload bytes.
//   - 50 pps / burst 50 per-speaker token bucket (kMaxOpusPacketsPerSec).
//   - Pre-auth per-IP token bucket before parsing/routing.
//   - Mutual isolation by realmId, worldserverId, instanceScope, and audience;
//     cross-instance forwarding requires both EmbeddedAllowCrossInstance=1 and
//     an explicit per-entry crossInstance=true flag.
//   - Bounded fanout: EmbeddedMaxFanout is clamped to 1..64.
//   - In-memory route apply/delete/revoke_all API for ProximityVoiceModule.

#include "AudienceRouter.h"
#include "OsCsprng.h"
#include "TicketExchangeServer.h" // pure C++14 SHA-256/HMAC helpers (header-inline)
#include "TwowVoice/ServerAudioBus.hpp" // per-player VoiceMode P2P/STT gating

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace twow_voice {

static_assert(sizeof(RelayMediaHeader) == 36,
              "RelayMediaHeader wire size must be 36 bytes for the embedded relay");

enum : std::size_t {
    kEmbeddedRelayHeaderBytes = sizeof(RelayMediaHeader),                       // 36
    kEmbeddedRelayMaxCiphertextBytes = kMaxOpusPayloadBytes + kAesGcmTagBytes,  // 140
    kEmbeddedRelayMinAudioCiphertextBytes = kAesGcmTagBytes + 1,                // 17
    kEmbeddedRelayMaxDatagramBytes =
        kEmbeddedRelayHeaderBytes + kEmbeddedRelayMaxCiphertextBytes + kRelayRoutingTagBytes, // 208
    kEmbeddedRelayMaxFanout = kMaxAudiencePerSpeaker                             // 64
};

enum : std::uint8_t {
    kEmbeddedMediaMsgAudio = RELAY_MSG_AUDIO,
    kEmbeddedMediaMsgHandshake = RELAY_MSG_HANDSHAKE,
    kEmbeddedMediaMsgKeepalive = RELAY_MSG_KEEPALIVE,
    kEmbeddedMediaMsgServerTts = RELAY_MSG_SERVER_TTS,
    kEmbeddedMediaMsgClientStt = RELAY_MSG_CLIENT_STT,
    kEmbeddedMediaMsgClientSttEos = RELAY_MSG_CLIENT_STT_EOS
};

enum class EmbeddedMediaResult : std::uint8_t {
    Routed = 0,
    KeepAlive,
    HandshakeBound,
    HandshakeRefreshed,
    DroppedPreAuthLimited,
    DroppedMalformed,
    DroppedUnknownRoute,
    DroppedExpiredRoute,
    DroppedKeyMismatch,
    DroppedBadTag,
    DroppedReplay,
    DroppedUnboundEndpoint,
    DroppedSourceMismatch,
    DroppedNotPermitted,
    DroppedRateLimited
};

inline const char* EmbeddedMediaResultName(EmbeddedMediaResult result) {
    switch (result) {
        case EmbeddedMediaResult::Routed: return "routed";
        case EmbeddedMediaResult::KeepAlive: return "keepalive";
        case EmbeddedMediaResult::HandshakeBound: return "handshake_bound";
        case EmbeddedMediaResult::HandshakeRefreshed: return "handshake_refreshed";
        case EmbeddedMediaResult::DroppedPreAuthLimited: return "preauth_limited";
        case EmbeddedMediaResult::DroppedMalformed: return "malformed";
        case EmbeddedMediaResult::DroppedUnknownRoute: return "unknown_route";
        case EmbeddedMediaResult::DroppedExpiredRoute: return "expired_route";
        case EmbeddedMediaResult::DroppedKeyMismatch: return "key_mismatch";
        case EmbeddedMediaResult::DroppedBadTag: return "bad_tag";
        case EmbeddedMediaResult::DroppedReplay: return "replay";
        case EmbeddedMediaResult::DroppedUnboundEndpoint: return "unbound_endpoint";
        case EmbeddedMediaResult::DroppedSourceMismatch: return "source_mismatch";
        case EmbeddedMediaResult::DroppedNotPermitted: return "not_permitted";
        case EmbeddedMediaResult::DroppedRateLimited: return "rate_limited";
        default: return "unknown";
    }
}

// IPv4/IPv6 UDP endpoint (mirrors the relay Endpoint contract without
// depending on relay/ headers).
struct EmbeddedEndpoint {
    std::uint8_t family = 0; // 4 = IPv4, 6 = IPv6
    std::uint8_t addr[16] = {0};
    std::uint16_t port = 0;  // host byte order

    bool IsValid() const { return family == 4 || family == 6; }

    bool operator==(const EmbeddedEndpoint& other) const {
        if (family != other.family || port != other.port) {
            return false;
        }
        if (family == 4) {
            return std::memcmp(addr, other.addr, 4) == 0;
        }
        if (family == 6) {
            return std::memcmp(addr, other.addr, 16) == 0;
        }
        return false;
    }
    bool operator!=(const EmbeddedEndpoint& other) const { return !(*this == other); }
};

struct EmbeddedOutboundDatagram {
    EmbeddedEndpoint dst;
    std::vector<std::uint8_t> data;
};

struct EmbeddedRelayConfig {
    // Listener settings used by EmbeddedRelayServer (core ignores them).
    std::string bindHost = "0.0.0.0";
    std::uint16_t bindPort = 9442;

    // Security/policy bounds (core clamps to safe ranges).
    std::size_t maxFanout = kEmbeddedRelayMaxFanout; // clamped 1..64
    bool allowCrossInstance = false;                 // EmbeddedAllowCrossInstance

    // Relay parity defaults matching relay/src/RelayServer.cpp RelayConfig.
    std::uint32_t maxTicketTtlMs = 5000; // module refreshes every RelayRefreshMs (2000)
    std::size_t maxRoutes = 10000;
    std::uint32_t speakerPps = kMaxOpusPacketsPerSec;   // 50 pps
    std::uint32_t speakerBurst = kMaxOpusPacketsPerSec; // 50 packets
    std::uint32_t preAuthPps = 200;
    std::uint32_t preAuthBurst = 400;
    std::size_t maxPreAuthEntries = 65536;
};

struct EmbeddedAudienceEntry {
    std::uint64_t targetRouteId = 0;
    std::uint16_t talkerId = 0;
    bool crossInstance = false;
};

// Direct in-memory route set pushed by ProximityVoiceModule when
// ProximityVoice.EmbeddedRelay = 1 (no JSON/control TCP required).
struct EmbeddedRelayRouteSet {
    std::uint32_t realmId = 0;
    std::uint32_t worldserverId = 0;
    std::uint64_t routeId = 0;
    std::uint64_t playerGuid = 0;
    std::uint64_t instanceScope = 0;
    std::string ticketId;
    std::uint8_t routingKey[32] = {0};
    std::uint8_t mediaKey[32] = {0};
    bool hasMediaKey = false;
    std::uint32_t keyId = 0;
    std::uint64_t issuedAtMs = 0;
    std::uint64_t expiresAtMs = 0;
    bool listen = false;
    bool speak = false;
    std::uint32_t audienceEpoch = 0;
    std::vector<EmbeddedAudienceEntry> audience;
};

using EmbeddedAeadEncryptFn = bool (*)(const std::uint8_t key[32],
                                       const std::uint8_t iv[12],
                                       const std::uint8_t* aad, std::size_t aadLen,
                                       const std::uint8_t* plaintext, std::size_t plaintextLen,
                                       std::vector<std::uint8_t>& outCiphertextAndTag);
using EmbeddedAeadDecryptFn = bool (*)(const std::uint8_t key[32],
                                       const std::uint8_t iv[12],
                                       const std::uint8_t* aad, std::size_t aadLen,
                                       const std::uint8_t* ciphertextAndTag, std::size_t len,
                                       std::vector<std::uint8_t>& outPlaintext);
using EmbeddedClientSttFn = std::function<void(std::uint64_t playerGuid,
                                               std::uint64_t seq,
                                               const std::uint8_t* opus,
                                               std::size_t opusLen,
                                               bool isEndOfUtterance)>;

struct EmbeddedRelayStats {
    std::uint64_t mediaDatagramsReceived = 0;
    std::uint64_t mediaDatagramsRouted = 0;
    std::uint64_t forwardedDatagrams = 0;
    std::uint64_t malformedPackets = 0;
    std::uint64_t preAuthLimited = 0;
    std::uint64_t unknownRoute = 0;
    std::uint64_t expiredRoute = 0;
    std::uint64_t keyMismatch = 0;
    std::uint64_t badTag = 0;
    std::uint64_t replayRejected = 0;
    std::uint64_t unboundEndpoint = 0;
    std::uint64_t sourceMismatch = 0;
    std::uint64_t notPermitted = 0;
    std::uint64_t rateLimited = 0;
    std::uint64_t keepalives = 0;
    std::uint64_t handshakesBound = 0;
    std::uint64_t handshakesRefreshed = 0;
    std::uint64_t audienceMissing = 0;
    std::uint64_t audienceCrossNamespaceBlocked = 0;
    std::uint64_t audienceCrossInstanceBlocked = 0;
    std::uint64_t audienceSelfSkipped = 0;
    std::uint64_t audienceNotListening = 0;
    std::uint64_t audienceUnbound = 0;
    std::uint64_t audienceExpired = 0;
    std::uint64_t routesRegistered = 0;
    std::uint64_t routesUpdated = 0;
    std::uint64_t routesRevoked = 0;
    std::uint64_t routesExpired = 0;
    std::uint64_t routeConflicts = 0;
    std::uint64_t routesRejected = 0;
    std::uint64_t routesApplied = 0; // successful set operations
    std::uint64_t routesDeleted = 0; // successful del operations (removed or absent)
    std::uint64_t sendErrors = 0;
};

namespace embedded_relay_detail {

inline int HexNibble(char ch) {
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    if (ch >= 'A' && ch <= 'F') {
        return ch - 'A' + 10;
    }
    return -1;
}

// Strict 64-hex-char -> 32-byte routing key decoder. Zeroes `out` on failure.
inline bool DecodeRoutingKeyHex(const std::string& hex, std::uint8_t out[32]) {
    if (out == nullptr) {
        return false;
    }
    std::memset(out, 0, 32);
    if (hex.size() != 64u) {
        return false;
    }
    for (std::size_t i = 0; i < 32u; ++i) {
        const int hi = HexNibble(hex[i * 2u]);
        const int lo = HexNibble(hex[i * 2u + 1u]);
        if (hi < 0 || lo < 0) {
            std::memset(out, 0, 32);
            return false;
        }
        out[i] = static_cast<std::uint8_t>((hi << 4) | lo);
    }
    return true;
}

inline void NormalizeConfig(EmbeddedRelayConfig& cfg) {
    if (cfg.maxFanout < 1u) {
        cfg.maxFanout = 1u;
    }
    if (cfg.maxFanout > kEmbeddedRelayMaxFanout) {
        cfg.maxFanout = kEmbeddedRelayMaxFanout;
    }
    if (cfg.maxRoutes == 0) {
        cfg.maxRoutes = 1;
    }
    if (cfg.maxRoutes > 1000000u) {
        cfg.maxRoutes = 1000000u;
    }
    if (cfg.maxTicketTtlMs == 0 || cfg.maxTicketTtlMs > 60000u) {
        cfg.maxTicketTtlMs = 5000u;
    }
    if (cfg.speakerPps == 0 || cfg.speakerBurst == 0) {
        cfg.speakerPps = kMaxOpusPacketsPerSec;
        cfg.speakerBurst = kMaxOpusPacketsPerSec;
    }
    if (cfg.preAuthPps == 0 || cfg.preAuthBurst == 0) {
        cfg.preAuthPps = 200;
        cfg.preAuthBurst = 400;
    }
    if (cfg.maxPreAuthEntries == 0) {
        cfg.maxPreAuthEntries = 1;
    }
}

inline bool VerifyHmacSha256Tag(const std::uint8_t* key, std::size_t keyLen,
                                const std::uint8_t* data, std::size_t dataLen,
                                const std::uint8_t* expectedTag) {
    if (key == nullptr || keyLen == 0 || expectedTag == nullptr) {
        return false;
    }
    std::uint8_t computed[32];
    std::memset(computed, 0, sizeof(computed));
    ticket_exchange_detail::HmacSha256Raw(key, keyLen, data, dataLen, computed);
    const bool ok = ticket_exchange_detail::ConstantTimeEquals(computed, expectedTag, 32u);
    os_random::SecureZero(computed, sizeof(computed));
    return ok;
}

} // namespace embedded_relay_detail

// ---------------------------------------------------------------------------
// EmbeddedRelayCore — deterministic, thread-safe in-memory relay state machine
// ---------------------------------------------------------------------------
class EmbeddedRelayCore {
public:
    EmbeddedRelayCore() : m_mutex(), m_config(), m_stats(), m_routes(), m_preAuthBuckets() {
        embedded_relay_detail::NormalizeConfig(m_config);
    }

    explicit EmbeddedRelayCore(const EmbeddedRelayConfig& config)
        : m_mutex(), m_config(config), m_stats(), m_routes(), m_preAuthBuckets() {
        embedded_relay_detail::NormalizeConfig(m_config);
    }

    EmbeddedRelayCore(const EmbeddedRelayCore&) = delete;
    EmbeddedRelayCore& operator=(const EmbeddedRelayCore&) = delete;

    // Replaces configuration and clears every route, pre-auth bucket, and stat.
    void Configure(const EmbeddedRelayConfig& config) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_config = config;
        embedded_relay_detail::NormalizeConfig(m_config);
        ClearLocked();
    }

    void Clear() {
        std::lock_guard<std::mutex> lock(m_mutex);
        ClearLocked();
    }

    EmbeddedRelayConfig GetConfig() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_config;
    }

    EmbeddedRelayStats GetStats() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_stats;
    }

    std::size_t ActiveRouteCount() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_routes.size();
    }

    std::size_t BoundRouteCount() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::size_t count = 0;
        for (std::unordered_map<std::uint64_t, Route>::const_iterator it = m_routes.begin();
             it != m_routes.end(); ++it) {
            if (it->second.bound) {
                ++count;
            }
        }
        return count;
    }

    bool HasRoute(std::uint64_t routeId) const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return routeId != 0 && m_routes.find(routeId) != m_routes.end();
    }

    // In-memory route add/update (equivalent to authenticated relay "set").
    bool ApplyRouteSet(const EmbeddedRelayRouteSet& input, std::uint64_t nowMs,
                       std::string* outError = nullptr) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (outError != nullptr) {
            outError->clear();
        }
        const auto fail = [&](const char* code) -> bool {
            if (outError != nullptr) {
                *outError = (code != nullptr) ? std::string(code) : std::string("malformed");
            }
            ++m_stats.routesRejected;
            return false;
        };

        if (input.realmId == 0 || input.worldserverId == 0) {
            return fail("malformed_namespace");
        }
        if (input.routeId == 0) {
            return fail("malformed_route_id");
        }
        if (input.expiresAtMs <= nowMs) {
            return fail("ticket_expired");
        }
        if (input.issuedAtMs > input.expiresAtMs) {
            return fail("invalid_ticket_window");
        }
        if (input.audience.size() > m_config.maxFanout) {
            return fail("audience_too_large");
        }

        std::vector<EmbeddedAudienceEntry> audience;
        audience.reserve(input.audience.size());
        for (std::size_t i = 0; i < input.audience.size(); ++i) {
            const EmbeddedAudienceEntry& entry = input.audience[i];
            if (entry.targetRouteId == 0) {
                return fail("malformed_audience_entry");
            }
            if (static_cast<unsigned>(entry.talkerId) > 254u) {
                return fail("malformed_audience_entry");
            }
            if (entry.crossInstance && !m_config.allowCrossInstance) {
                return fail("cross_instance_disabled");
            }
            bool duplicate = false;
            for (std::size_t j = 0; j < audience.size(); ++j) {
                if (audience[j].targetRouteId == entry.targetRouteId) {
                    duplicate = true;
                    break;
                }
            }
            if (duplicate) {
                return fail("duplicate_audience_target");
            }
            audience.push_back(entry);
        }

        std::unordered_map<std::uint64_t, Route>::iterator rit = m_routes.find(input.routeId);
        if (rit != m_routes.end() &&
            (rit->second.realmId != input.realmId ||
             rit->second.worldserverId != input.worldserverId)) {
            ++m_stats.routeConflicts;
            return fail("route_conflict");
        }
        if (rit == m_routes.end() && m_routes.size() >= m_config.maxRoutes) {
            return fail("route_limit");
        }

        std::uint64_t expiresAtMs = input.expiresAtMs;
        const std::uint64_t maxExpiry =
            (nowMs > ~static_cast<std::uint64_t>(0) - static_cast<std::uint64_t>(m_config.maxTicketTtlMs))
                ? ~static_cast<std::uint64_t>(0)
                : (nowMs + static_cast<std::uint64_t>(m_config.maxTicketTtlMs));
        if (expiresAtMs > maxExpiry) {
            expiresAtMs = maxExpiry;
        }

        Route route;
        if (rit != m_routes.end()) {
            route = rit->second;
            const bool playerChanged = (route.playerGuid != input.playerGuid);
            const bool sessionChanged =
                playerChanged ||
                (route.keyId != input.keyId) ||
                (std::memcmp(route.routingKey, input.routingKey, 32u) != 0);
            if (sessionChanged) {
                route.bound = false;
                route.endpoint = EmbeddedEndpoint();
                route.replay = ReplayWindow(64);
                route.speakerTokens = static_cast<double>(m_config.speakerBurst);
                route.speakerBucketMs = nowMs;
                if (playerChanged) {
                    // Route ID was reassigned to a different player; drop the
                    // prior player's ServerTTS snapshot and sequence counter.
                    ClearTtsSnapshot(route);
                    route.serverTtsSeq = 0;
                }
                // Otherwise preserve tts* and serverTtsSeq so outgoing ServerTTS
                // keeps using the last client-handshaked session until the client
                // completes RELAY_MSG_HANDSHAKE for the rotated keyId.
            }
            ++m_stats.routesUpdated;
        } else {
            route.routeId = input.routeId;
            route.realmId = input.realmId;
            route.worldserverId = input.worldserverId;
            route.speakerTokens = static_cast<double>(m_config.speakerBurst);
            route.speakerBucketMs = nowMs;
            ++m_stats.routesRegistered;
        }

        route.routeId = input.routeId;
        route.realmId = input.realmId;
        route.worldserverId = input.worldserverId;
        route.playerGuid = input.playerGuid;
        route.instanceScope = input.instanceScope;
        route.ticketId = input.ticketId;
        std::memcpy(route.routingKey, input.routingKey, 32u);
        if (input.hasMediaKey) {
            std::memcpy(route.mediaKey, input.mediaKey, 32u);
            route.hasMediaKey = true;
        } else {
            os_random::SecureZero(route.mediaKey, sizeof(route.mediaKey));
            route.hasMediaKey = false;
        }
        route.keyId = input.keyId;
        route.issuedAtMs = input.issuedAtMs;
        route.expiresAtMs = expiresAtMs;
        route.listen = input.listen;
        route.speak = input.speak;
        route.audienceEpoch = input.audienceEpoch;
        route.audience = audience;

        if (rit == m_routes.end()) {
            m_routes.insert(std::make_pair(input.routeId, route));
        } else {
            rit->second = route;
        }
        ++m_stats.routesApplied;
        return true;
    }

    void SetCryptoHooks(EmbeddedAeadEncryptFn encryptFn, EmbeddedAeadDecryptFn decryptFn) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_encryptFn = encryptFn;
        m_decryptFn = decryptFn;
    }

    void SetClientSttCallback(EmbeddedClientSttFn callback) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_clientSttFn = callback;
    }

    // Builds an encrypted/HMAC-signed RELAY_MSG_SERVER_TTS UDP datagram addressed to the
    // bound listener route matching playerGuid (Option 2 server-offloaded TTS stream).
    bool BuildServerTtsDatagram(std::uint64_t playerGuid,
                                std::uint16_t flags,
                                const std::uint8_t* opus,
                                std::size_t opusLen,
                                std::uint64_t nowMs,
                                EmbeddedOutboundDatagram& outDatagram) {
        outDatagram = EmbeddedOutboundDatagram();
        if (playerGuid == 0 || opus == nullptr || opusLen == 0 ||
            opusLen > kMaxOpusPayloadBytes) {
            return false;
        }
        std::uint8_t mediaKey[32] = {0};
        std::uint8_t routingKey[32] = {0};
        RelayMediaHeader hdr;
        std::memset(&hdr, 0, sizeof(hdr));
        EmbeddedEndpoint dst;
        EmbeddedAeadEncryptFn encryptFn = nullptr;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            encryptFn = m_encryptFn;
            if (encryptFn == nullptr) {
                return false;
            }
            Route* best = nullptr;
            bool bestUseTts = false;
            std::uint64_t bestBoundAtMs = 0;
            for (std::unordered_map<std::uint64_t, Route>::iterator it = m_routes.begin();
                 it != m_routes.end(); ++it) {
                Route& r = it->second;
                if (r.playerGuid != playerGuid || nowMs >= r.expiresAtMs) {
                    continue;
                }
                const bool useTts = r.ttsBound;
                const bool activeBound = useTts || r.bound;
                const bool activeHasMediaKey = useTts ? r.ttsHasMediaKey : r.hasMediaKey;
                const EmbeddedEndpoint& activeEndpoint = useTts ? r.ttsEndpoint : r.endpoint;
                if (!activeBound || !activeHasMediaKey || !activeEndpoint.IsValid()) {
                    continue;
                }
                const std::uint64_t candidateBoundAt = useTts ? r.ttsBoundAtMs : 0ULL;
                bool isBetter = (best == nullptr);
                if (!isBetter) {
                    if (useTts != bestUseTts) {
                        isBetter = useTts;
                    } else if (candidateBoundAt != bestBoundAtMs) {
                        isBetter = (candidateBoundAt > bestBoundAtMs);
                    } else {
                        isBetter = (r.routeId > best->routeId);
                    }
                }
                if (isBetter) {
                    best = &r;
                    bestUseTts = useTts;
                    bestBoundAtMs = candidateBoundAt;
                }
            }
            if (best != nullptr) {
                std::uint8_t salt[4] = {0, 0, 0, 0};
                if (!os_random::FillBytes(salt, sizeof(salt))) {
                    return false;
                }
                ++best->serverTtsSeq;
                hdr.version = kProtocolVersion;
                hdr.msgType = kEmbeddedMediaMsgServerTts;
                hdr.flags = flags;
                hdr.routeId = best->routeId;
                hdr.seq = best->serverTtsSeq;
                hdr.keyId = bestUseTts ? best->ttsKeyId : best->keyId;
                std::memcpy(hdr.iv, salt, 4u);
                for (int b = 0; b < 8; ++b) {
                    hdr.iv[4 + b] = static_cast<std::uint8_t>(
                        (hdr.seq >> ((7 - b) * 8)) & 0xFFu);
                }
                std::memcpy(mediaKey, bestUseTts ? best->ttsMediaKey : best->mediaKey, 32u);
                std::memcpy(routingKey, bestUseTts ? best->ttsRoutingKey : best->routingKey, 32u);
                dst = bestUseTts ? best->ttsEndpoint : best->endpoint;
            }
        }
        if (hdr.routeId == 0 || !dst.IsValid()) {
            os_random::SecureZero(mediaKey, sizeof(mediaKey));
            os_random::SecureZero(routingKey, sizeof(routingKey));
            return false;
        }
        std::uint8_t hdrBytes[kEmbeddedRelayHeaderBytes];
        std::memcpy(hdrBytes, &hdr, sizeof(hdrBytes));
        std::vector<std::uint8_t> ciphertextAndTag;
        const bool encOk = encryptFn(mediaKey, hdr.iv, hdrBytes, sizeof(hdrBytes),
                                     opus, opusLen, ciphertextAndTag);
        os_random::SecureZero(mediaKey, sizeof(mediaKey));
        if (!encOk || ciphertextAndTag.size() < kAesGcmTagBytes ||
            ciphertextAndTag.size() > kEmbeddedRelayMaxCiphertextBytes) {
            os_random::SecureZero(routingKey, sizeof(routingKey));
            return false;
        }
        std::vector<std::uint8_t> wire;
        wire.reserve(kEmbeddedRelayHeaderBytes + ciphertextAndTag.size() + kRelayRoutingTagBytes);
        wire.insert(wire.end(), hdrBytes, hdrBytes + sizeof(hdrBytes));
        wire.insert(wire.end(), ciphertextAndTag.begin(), ciphertextAndTag.end());
        std::uint8_t routingTag[32] = {0};
        ticket_exchange_detail::HmacSha256Raw(routingKey, 32u, wire.data(), wire.size(), routingTag);
        os_random::SecureZero(routingKey, sizeof(routingKey));
        wire.insert(wire.end(), routingTag, routingTag + 32u);
        if (wire.size() > kEmbeddedRelayMaxDatagramBytes) {
            return false;
        }
        outDatagram.dst = dst;
        outDatagram.data.swap(wire);
        return true;
    }

    // In-memory route delete (equivalent to authenticated relay "del").
    // Namespace mismatch is rejected without removing the route.
    bool DeleteRoute(std::uint64_t routeId, std::uint32_t realmId,
                     std::uint32_t worldserverId, bool* outRemoved = nullptr,
                     std::string* outError = nullptr) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (outRemoved != nullptr) {
            *outRemoved = false;
        }
        if (outError != nullptr) {
            outError->clear();
        }
        if (routeId == 0) {
            if (outError != nullptr) {
                *outError = "malformed_route_id";
            }
            return false;
        }
        std::unordered_map<std::uint64_t, Route>::iterator it = m_routes.find(routeId);
        if (it != m_routes.end()) {
            if (it->second.realmId != realmId || it->second.worldserverId != worldserverId) {
                if (outError != nullptr) {
                    *outError = "namespace_mismatch";
                }
                return false;
            }
            ZeroRouteSecrets(it->second);
            m_routes.erase(it);
            ++m_stats.routesRevoked;
            if (outRemoved != nullptr) {
                *outRemoved = true;
            }
        }
        ++m_stats.routesDeleted;
        return true;
    }

    // In-memory revoke_all scoped to one (realmId, worldserverId) namespace.
    std::size_t RevokeAllRoutes(std::uint32_t realmId, std::uint32_t worldserverId) {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::size_t removed = 0;
        for (std::unordered_map<std::uint64_t, Route>::iterator it = m_routes.begin();
             it != m_routes.end();) {
            if (it->second.realmId == realmId && it->second.worldserverId == worldserverId) {
                ZeroRouteSecrets(it->second);
                it = m_routes.erase(it);
                ++removed;
            } else {
                ++it;
            }
        }
        m_stats.routesRevoked += static_cast<std::uint64_t>(removed);
        return removed;
    }

    void ExpireRoutes(std::uint64_t nowMs) {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (std::unordered_map<std::uint64_t, Route>::iterator it = m_routes.begin();
             it != m_routes.end();) {
            if (nowMs >= it->second.expiresAtMs) {
                ++m_stats.routesExpired;
                ZeroRouteSecrets(it->second);
                it = m_routes.erase(it);
            } else {
                ++it;
            }
        }
        for (std::unordered_map<PreAuthKey, PreAuthBucket, PreAuthKeyHash>::iterator it =
                 m_preAuthBuckets.begin();
             it != m_preAuthBuckets.end();) {
            if (nowMs > it->second.lastSeenMs && nowMs - it->second.lastSeenMs > 60000ULL) {
                it = m_preAuthBuckets.erase(it);
            } else {
                ++it;
            }
        }
    }

    // Verifies and routes one UDP media datagram (opaque ciphertext bytes are
    // forwarded unchanged for proximity audio; client STT audio is decrypted on
    // the server when mediaKey & decrypt hook are present).
    EmbeddedMediaResult ProcessMediaDatagram(const std::uint8_t* data, std::size_t len,
                                             const EmbeddedEndpoint& src, std::uint64_t nowMs,
                                             std::vector<EmbeddedOutboundDatagram>& out) {
        out.clear();
        std::uint64_t sttPlayerGuid = 0;
        std::uint64_t sttSeq = 0;
        bool sttEos = false;
        std::uint8_t sttKey[32] = {0};
        std::uint8_t sttIv[12] = {0};
        bool needSttDecrypt = false;
        EmbeddedAeadDecryptFn decryptFn = nullptr;
        EmbeddedClientSttFn sttCb;
        {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_stats.mediaDatagramsReceived;

        if (!src.IsValid()) {
            ++m_stats.malformedPackets;
            return EmbeddedMediaResult::DroppedMalformed;
        }
        if (!ConsumePreAuthLocked(src, nowMs)) {
            ++m_stats.preAuthLimited;
            return EmbeddedMediaResult::DroppedPreAuthLimited;
        }
        if (data == nullptr || len < kEmbeddedRelayHeaderBytes + kRelayRoutingTagBytes ||
            len > kEmbeddedRelayMaxDatagramBytes) {
            ++m_stats.malformedPackets;
            return EmbeddedMediaResult::DroppedMalformed;
        }

        RelayMediaHeader hdr;
        std::memcpy(&hdr, data, sizeof(hdr));
        const bool isSupportedType =
            (hdr.msgType == kEmbeddedMediaMsgAudio) ||
            (hdr.msgType == kEmbeddedMediaMsgHandshake) ||
            (hdr.msgType == kEmbeddedMediaMsgKeepalive) ||
            (hdr.msgType == kEmbeddedMediaMsgClientStt) ||
            (hdr.msgType == kEmbeddedMediaMsgClientSttEos);
        if (hdr.version != kProtocolVersion || !isSupportedType ||
            hdr.routeId == 0 || hdr.seq == 0) {
            ++m_stats.malformedPackets;
            return EmbeddedMediaResult::DroppedMalformed;
        }

        std::unordered_map<std::uint64_t, Route>::iterator rit = m_routes.find(hdr.routeId);
        if (rit == m_routes.end()) {
            ++m_stats.unknownRoute;
            return EmbeddedMediaResult::DroppedUnknownRoute;
        }
        if (nowMs >= rit->second.expiresAtMs) {
            ++m_stats.expiredRoute;
            ZeroRouteSecrets(rit->second);
            m_routes.erase(rit);
            return EmbeddedMediaResult::DroppedExpiredRoute;
        }
        Route& route = rit->second;
        if (hdr.keyId != route.keyId) {
            ++m_stats.keyMismatch;
            return EmbeddedMediaResult::DroppedKeyMismatch;
        }

        const std::size_t ciphertextLen =
            len - kEmbeddedRelayHeaderBytes - kRelayRoutingTagBytes;
        const std::uint8_t* tag = data + (len - kRelayRoutingTagBytes);
        if (!embedded_relay_detail::VerifyHmacSha256Tag(
                route.routingKey, 32u, data, len - kRelayRoutingTagBytes, tag)) {
            ++m_stats.badTag;
            return EmbeddedMediaResult::DroppedBadTag;
        }
        if (ciphertextLen > kEmbeddedRelayMaxCiphertextBytes) {
            ++m_stats.malformedPackets;
            return EmbeddedMediaResult::DroppedMalformed;
        }
        if (hdr.msgType == kEmbeddedMediaMsgAudio || hdr.msgType == kEmbeddedMediaMsgClientStt) {
            if (ciphertextLen < kEmbeddedRelayMinAudioCiphertextBytes) {
                ++m_stats.malformedPackets;
                return EmbeddedMediaResult::DroppedMalformed;
            }
        } else if (hdr.msgType == kEmbeddedMediaMsgClientSttEos) {
            if (ciphertextLen != kAesGcmTagBytes) {
                ++m_stats.malformedPackets;
                return EmbeddedMediaResult::DroppedMalformed;
            }
        } else if (hdr.msgType == kEmbeddedMediaMsgKeepalive) {
            if (ciphertextLen != 0) {
                ++m_stats.malformedPackets;
                return EmbeddedMediaResult::DroppedMalformed;
            }
        }

        if (!route.bound) {
            if (hdr.msgType != kEmbeddedMediaMsgHandshake) {
                ++m_stats.unboundEndpoint;
                return EmbeddedMediaResult::DroppedUnboundEndpoint;
            }
            if (!route.replay.Accept(hdr.seq)) {
                ++m_stats.replayRejected;
                return EmbeddedMediaResult::DroppedReplay;
            }
            route.bound = true;
            route.endpoint = src;
            SnapshotTtsSession(route, nowMs);
            ++m_stats.handshakesBound;
            return EmbeddedMediaResult::HandshakeBound;
        }

        if (!(route.endpoint == src)) {
            ++m_stats.sourceMismatch;
            return EmbeddedMediaResult::DroppedSourceMismatch;
        }
        if (!route.replay.Accept(hdr.seq)) {
            ++m_stats.replayRejected;
            return EmbeddedMediaResult::DroppedReplay;
        }
        if (hdr.msgType == kEmbeddedMediaMsgHandshake) {
            SnapshotTtsSession(route, nowMs);
            ++m_stats.handshakesRefreshed;
            return EmbeddedMediaResult::HandshakeRefreshed;
        }
        if (hdr.msgType == kEmbeddedMediaMsgKeepalive) {
            ++m_stats.keepalives;
            return EmbeddedMediaResult::KeepAlive;
        }

        if (hdr.msgType == kEmbeddedMediaMsgClientStt ||
            hdr.msgType == kEmbeddedMediaMsgClientSttEos) {
            if (!route.speak) {
                ++m_stats.notPermitted;
                return EmbeddedMediaResult::DroppedNotPermitted;
            }
            // Gate D VoiceMode Option 1 (players): STT TX disabled while the
            // route/ticket stays alive for P2P proximity voice.
            PlayerVoiceModeSnapshot sttMode;
            if (ServerAudioBus::Instance().GetPlayerVoiceMode(route.playerGuid, sttMode) &&
                !sttMode.sttTxAllowed) {
                ++m_stats.notPermitted;
                return EmbeddedMediaResult::DroppedNotPermitted;
            }
            if (!ConsumeSttTokenLocked(route, nowMs)) {
                ++m_stats.rateLimited;
                return EmbeddedMediaResult::DroppedRateLimited;
            }
            if (route.hasMediaKey && m_decryptFn != nullptr && m_clientSttFn &&
                route.playerGuid != 0) {
                needSttDecrypt = true;
                sttPlayerGuid = route.playerGuid;
                sttSeq = hdr.seq;
                sttEos = (hdr.msgType == kEmbeddedMediaMsgClientSttEos);
                std::memcpy(sttKey, route.mediaKey, 32u);
                std::memcpy(sttIv, hdr.iv, 12u);
                decryptFn = m_decryptFn;
                sttCb = m_clientSttFn;
            }
        } else {
        if (!route.speak) {
            ++m_stats.notPermitted;
            return EmbeddedMediaResult::DroppedNotPermitted;
        }
        // Gate D VoiceMode Option 3 (bots): P2P TX disallowed. Drop P2P media
        // forwarding but keep the route/ticket alive for STT+TTS.
        PlayerVoiceModeSnapshot audioMode;
        if (ServerAudioBus::Instance().GetPlayerVoiceMode(route.playerGuid, audioMode) &&
            !audioMode.p2pTxAllowed) {
            ++m_stats.notPermitted;
            return EmbeddedMediaResult::DroppedNotPermitted;
        }
        if (!ConsumeSpeakerTokenLocked(route, nowMs)) {
            ++m_stats.rateLimited;
            return EmbeddedMediaResult::DroppedRateLimited;
        }

        ++m_stats.mediaDatagramsRouted;

        const std::uint32_t speakerRealm = route.realmId;
        const std::uint32_t speakerWs = route.worldserverId;
        const std::uint64_t speakerInstance = route.instanceScope;
        const std::uint64_t speakerRoute = route.routeId;

        for (std::size_t i = 0; i < route.audience.size(); ++i) {
            const EmbeddedAudienceEntry& entry = route.audience[i];
            if (entry.targetRouteId == speakerRoute) {
                ++m_stats.audienceSelfSkipped;
                continue;
            }
            std::unordered_map<std::uint64_t, Route>::iterator tit =
                m_routes.find(entry.targetRouteId);
            if (tit == m_routes.end()) {
                ++m_stats.audienceMissing;
                continue;
            }
            Route& target = tit->second;
            if (target.realmId != speakerRealm || target.worldserverId != speakerWs) {
                ++m_stats.audienceCrossNamespaceBlocked;
                continue;
            }
            if (nowMs >= target.expiresAtMs) {
                ++m_stats.audienceExpired;
                continue;
            }
            if (target.instanceScope != speakerInstance &&
                (!entry.crossInstance || !m_config.allowCrossInstance)) {
                ++m_stats.audienceCrossInstanceBlocked;
                continue;
            }
            if (!target.listen) {
                ++m_stats.audienceNotListening;
                continue;
            }
            if (!target.bound) {
                ++m_stats.audienceUnbound;
                continue;
            }
            EmbeddedOutboundDatagram dg;
            dg.dst = target.endpoint;
            dg.data.assign(data, data + len);
            out.push_back(dg);
            ++m_stats.forwardedDatagrams;
        }
        return EmbeddedMediaResult::Routed;
        }
        }
        if (needSttDecrypt) {
            const std::size_t ctLen = len - kEmbeddedRelayHeaderBytes - kRelayRoutingTagBytes;
            std::vector<std::uint8_t> opusPlain;
            const bool decOk = decryptFn(sttKey, sttIv, data, kEmbeddedRelayHeaderBytes,
                                         data + kEmbeddedRelayHeaderBytes, ctLen, opusPlain);
            os_random::SecureZero(sttKey, sizeof(sttKey));
            if (decOk && (sttEos || (!opusPlain.empty() && opusPlain.size() <= kMaxOpusPayloadBytes))) {
                sttCb(sttPlayerGuid, sttSeq,
                      opusPlain.empty() ? nullptr : opusPlain.data(),
                      opusPlain.size(), sttEos);
            }
        } else {
            os_random::SecureZero(sttKey, sizeof(sttKey));
        }
        return EmbeddedMediaResult::Routed;
    }

    void RecordSendError() {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_stats.sendErrors;
    }

    // Minimal JSON summary (counts only; never exposes routing keys or media).
    std::string StatsJson(std::uint64_t nowMs) const {
        std::lock_guard<std::mutex> lock(m_mutex);
        (void)nowMs;
        std::string out = "{";
        bool first = true;
        AppendJsonStat(out, "routesActive", static_cast<std::uint64_t>(m_routes.size()), first);
        AppendJsonStat(out, "routesBound", static_cast<std::uint64_t>(BoundRouteCountLocked()), first);
        AppendJsonStat(out, "preAuthBuckets", static_cast<std::uint64_t>(m_preAuthBuckets.size()), first);
        AppendJsonStat(out, "mediaDatagramsReceived", m_stats.mediaDatagramsReceived, first);
        AppendJsonStat(out, "mediaDatagramsRouted", m_stats.mediaDatagramsRouted, first);
        AppendJsonStat(out, "forwardedDatagrams", m_stats.forwardedDatagrams, first);
        AppendJsonStat(out, "malformedPackets", m_stats.malformedPackets, first);
        AppendJsonStat(out, "preAuthLimited", m_stats.preAuthLimited, first);
        AppendJsonStat(out, "unknownRoute", m_stats.unknownRoute, first);
        AppendJsonStat(out, "expiredRoute", m_stats.expiredRoute, first);
        AppendJsonStat(out, "keyMismatch", m_stats.keyMismatch, first);
        AppendJsonStat(out, "badTag", m_stats.badTag, first);
        AppendJsonStat(out, "replayRejected", m_stats.replayRejected, first);
        AppendJsonStat(out, "unboundEndpoint", m_stats.unboundEndpoint, first);
        AppendJsonStat(out, "sourceMismatch", m_stats.sourceMismatch, first);
        AppendJsonStat(out, "notPermitted", m_stats.notPermitted, first);
        AppendJsonStat(out, "rateLimited", m_stats.rateLimited, first);
        AppendJsonStat(out, "keepalives", m_stats.keepalives, first);
        AppendJsonStat(out, "handshakesBound", m_stats.handshakesBound, first);
        AppendJsonStat(out, "handshakesRefreshed", m_stats.handshakesRefreshed, first);
        AppendJsonStat(out, "audienceMissing", m_stats.audienceMissing, first);
        AppendJsonStat(out, "audienceCrossNamespaceBlocked", m_stats.audienceCrossNamespaceBlocked, first);
        AppendJsonStat(out, "audienceCrossInstanceBlocked", m_stats.audienceCrossInstanceBlocked, first);
        AppendJsonStat(out, "audienceSelfSkipped", m_stats.audienceSelfSkipped, first);
        AppendJsonStat(out, "audienceNotListening", m_stats.audienceNotListening, first);
        AppendJsonStat(out, "audienceUnbound", m_stats.audienceUnbound, first);
        AppendJsonStat(out, "audienceExpired", m_stats.audienceExpired, first);
        AppendJsonStat(out, "routesRegistered", m_stats.routesRegistered, first);
        AppendJsonStat(out, "routesUpdated", m_stats.routesUpdated, first);
        AppendJsonStat(out, "routesRevoked", m_stats.routesRevoked, first);
        AppendJsonStat(out, "routesExpired", m_stats.routesExpired, first);
        AppendJsonStat(out, "routeConflicts", m_stats.routeConflicts, first);
        AppendJsonStat(out, "routesRejected", m_stats.routesRejected, first);
        AppendJsonStat(out, "sendErrors", m_stats.sendErrors, first);
        out += "}";
        return out;
    }

private:
    struct PreAuthKey {
        std::uint8_t family = 0;
        std::uint8_t addr[16] = {0};
        bool operator==(const PreAuthKey& other) const {
            if (family != other.family) {
                return false;
            }
            if (family == 4) {
                return std::memcmp(addr, other.addr, 4) == 0;
            }
            return std::memcmp(addr, other.addr, 16) == 0;
        }
    };

    struct PreAuthKeyHash {
        std::size_t operator()(const PreAuthKey& key) const {
            std::uint64_t h = 14695981039346656037ULL;
            h ^= key.family;
            h *= 1099511628211ULL;
            const std::size_t n = (key.family == 4) ? 4u : 16u;
            for (std::size_t i = 0; i < n; ++i) {
                h ^= key.addr[i];
                h *= 1099511628211ULL;
            }
            return static_cast<std::size_t>(h);
        }
    };

    struct PreAuthBucket {
        double tokens = 0.0;
        std::uint64_t lastRefillMs = 0;
        std::uint64_t lastSeenMs = 0;
    };

    struct Route {
        std::uint64_t routeId = 0;
        std::uint32_t realmId = 0;
        std::uint32_t worldserverId = 0;
        std::uint64_t playerGuid = 0;
        std::uint64_t instanceScope = 0;
        std::string ticketId;
        std::uint8_t routingKey[32] = {0};
        std::uint8_t mediaKey[32] = {0};
        bool hasMediaKey = false;
        std::uint32_t keyId = 0;
        std::uint64_t issuedAtMs = 0;
        std::uint64_t expiresAtMs = 0;
        bool listen = false;
        bool speak = false;
        std::uint32_t audienceEpoch = 0;
        std::vector<EmbeddedAudienceEntry> audience;
        bool bound = false;
        EmbeddedEndpoint endpoint;
        ReplayWindow replay;
        // Last client-handshaked session for ServerTTS, preserved across
        // key/ticket rotation on the same routeId+playerGuid so outgoing TTS
        // is not dropped while the client completes the new handshake.
        bool ttsBound = false;
        EmbeddedEndpoint ttsEndpoint;
        std::uint32_t ttsKeyId = 0;
        std::uint8_t ttsRoutingKey[32] = {0};
        std::uint8_t ttsMediaKey[32] = {0};
        bool ttsHasMediaKey = false;
        std::uint64_t ttsBoundAtMs = 0;
        std::uint64_t serverTtsSeq = 0;
        double speakerTokens = 0.0;
        std::uint64_t speakerBucketMs = 0;
        double sttTokens = 0.0;
        std::uint64_t sttBucketMs = 0;
    };

    static void ClearTtsSnapshot(Route& route) {
        route.ttsBound = false;
        route.ttsEndpoint = EmbeddedEndpoint();
        route.ttsKeyId = 0;
        os_random::SecureZero(route.ttsRoutingKey, sizeof(route.ttsRoutingKey));
        os_random::SecureZero(route.ttsMediaKey, sizeof(route.ttsMediaKey));
        route.ttsHasMediaKey = false;
        route.ttsBoundAtMs = 0;
    }

    static void ZeroRouteSecrets(Route& route) {
        os_random::SecureZero(route.routingKey, sizeof(route.routingKey));
        os_random::SecureZero(route.mediaKey, sizeof(route.mediaKey));
        route.hasMediaKey = false;
        ClearTtsSnapshot(route);
    }

    static void SnapshotTtsSession(Route& route, std::uint64_t nowMs) {
        route.ttsBound = true;
        route.ttsEndpoint = route.endpoint;
        route.ttsKeyId = route.keyId;
        std::memcpy(route.ttsRoutingKey, route.routingKey, 32u);
        if (route.hasMediaKey) {
            std::memcpy(route.ttsMediaKey, route.mediaKey, 32u);
            route.ttsHasMediaKey = true;
        } else {
            os_random::SecureZero(route.ttsMediaKey, sizeof(route.ttsMediaKey));
            route.ttsHasMediaKey = false;
        }
        route.ttsBoundAtMs = nowMs;
    }

    static void AppendJsonStat(std::string& out, const char* name, std::uint64_t value,
                               bool& first) {
        if (!first) {
            out += ",";
        }
        first = false;
        out += "\"";
        out += name;
        out += "\":";
        out += std::to_string(value);
    }

    std::size_t BoundRouteCountLocked() const {
        std::size_t count = 0;
        for (std::unordered_map<std::uint64_t, Route>::const_iterator it = m_routes.begin();
             it != m_routes.end(); ++it) {
            if (it->second.bound) {
                ++count;
            }
        }
        return count;
    }

    void ClearLocked() {
        for (std::unordered_map<std::uint64_t, Route>::iterator it = m_routes.begin();
             it != m_routes.end(); ++it) {
            ZeroRouteSecrets(it->second);
        }
        m_routes.clear();
        m_preAuthBuckets.clear();
        m_stats = EmbeddedRelayStats();
    }

    bool ConsumePreAuthLocked(const EmbeddedEndpoint& src, std::uint64_t nowMs) {
        PreAuthKey key;
        key.family = src.family;
        std::memcpy(key.addr, src.addr, 16u);
        std::unordered_map<PreAuthKey, PreAuthBucket, PreAuthKeyHash>::iterator it =
            m_preAuthBuckets.find(key);
        if (it == m_preAuthBuckets.end()) {
            if (m_preAuthBuckets.size() >= m_config.maxPreAuthEntries) {
                return false;
            }
            PreAuthBucket bucket;
            bucket.tokens = static_cast<double>(m_config.preAuthBurst);
            bucket.lastRefillMs = nowMs;
            bucket.lastSeenMs = nowMs;
            it = m_preAuthBuckets.insert(std::make_pair(key, bucket)).first;
        }
        PreAuthBucket& bucket = it->second;
        if (nowMs > bucket.lastRefillMs) {
            const double add = static_cast<double>(nowMs - bucket.lastRefillMs) *
                               static_cast<double>(m_config.preAuthPps) / 1000.0;
            bucket.tokens += add;
            if (bucket.tokens > static_cast<double>(m_config.preAuthBurst)) {
                bucket.tokens = static_cast<double>(m_config.preAuthBurst);
            }
            bucket.lastRefillMs = nowMs;
        }
        bucket.lastSeenMs = nowMs;
        if (bucket.tokens < 1.0) {
            return false;
        }
        bucket.tokens -= 1.0;
        return true;
    }

    bool ConsumeSpeakerTokenLocked(Route& route, std::uint64_t nowMs) {
        const double burst = static_cast<double>(m_config.speakerBurst);
        if (nowMs > route.speakerBucketMs) {
            const double add = static_cast<double>(nowMs - route.speakerBucketMs) *
                               static_cast<double>(m_config.speakerPps) / 1000.0;
            route.speakerTokens += add;
            if (route.speakerTokens > burst) {
                route.speakerTokens = burst;
            }
            route.speakerBucketMs = nowMs;
        }
        if (route.speakerTokens < 1.0) {
            return false;
        }
        route.speakerTokens -= 1.0;
        return true;
    }

    bool ConsumeSttTokenLocked(Route& route, std::uint64_t nowMs) {
        const double burst = static_cast<double>(m_config.speakerBurst) + 10.0;
        if (route.sttBucketMs == 0) {
            route.sttTokens = burst;
            route.sttBucketMs = nowMs;
        } else if (nowMs > route.sttBucketMs) {
            const double add = static_cast<double>(nowMs - route.sttBucketMs) *
                               (static_cast<double>(m_config.speakerPps) + 5.0) / 1000.0;
            route.sttTokens += add;
            if (route.sttTokens > burst) {
                route.sttTokens = burst;
            }
            route.sttBucketMs = nowMs;
        }
        if (route.sttTokens < 1.0) {
            return false;
        }
        route.sttTokens -= 1.0;
        return true;
    }

    mutable std::mutex m_mutex;
    EmbeddedRelayConfig m_config;
    EmbeddedRelayStats m_stats;
    std::unordered_map<std::uint64_t, Route> m_routes;
    std::unordered_map<PreAuthKey, PreAuthBucket, PreAuthKeyHash> m_preAuthBuckets;
    EmbeddedAeadEncryptFn m_encryptFn = nullptr;
    EmbeddedAeadDecryptFn m_decryptFn = nullptr;
    EmbeddedClientSttFn m_clientSttFn;
};

// ---------------------------------------------------------------------------
// EmbeddedRelayServer — dedicated UDP worker thread + lifecycle
//
// Implemented in EmbeddedRelayServer.cpp (socket I/O only). The deterministic
// media/route logic lives inline in EmbeddedRelayCore above so standalone unit
// tests do not need to link the socket worker translation unit.
// ---------------------------------------------------------------------------
class EmbeddedRelayServer {
public:
    EmbeddedRelayServer();
    ~EmbeddedRelayServer();
    EmbeddedRelayServer(const EmbeddedRelayServer&) = delete;
    EmbeddedRelayServer& operator=(const EmbeddedRelayServer&) = delete;

    // Validates and stores config; resets the embedded core (routes/stats).
    bool Configure(const EmbeddedRelayConfig& config, std::string& outError);
    // Binds ONLY the UDP socket EmbeddedMediaBindHost:EmbeddedMediaBindPort and
    // starts one std::thread worker. No TCP/control/HTTP listeners are opened.
    bool Start();
    // Signals stop, joins the UDP worker thread, closes the socket, wipes core
    // routes, and releases winsock. Idempotent.
    void Stop();

    bool IsConfigured() const;
    bool IsRunning() const;
    std::uint16_t BoundPort() const;
    std::string BindAddress() const;

    // Direct in-memory route APIs used by ProximityVoiceModule (no TCP/JSON).
    bool ApplyRouteSet(const EmbeddedRelayRouteSet& route, std::uint64_t nowMs,
                       std::string* outError = nullptr);
    bool DeleteRoute(std::uint64_t routeId, std::uint32_t realmId,
                     std::uint32_t worldserverId, bool* outRemoved = nullptr,
                     std::string* outError = nullptr);
    std::size_t RevokeAllRoutes(std::uint32_t realmId, std::uint32_t worldserverId);
    void ExpireRoutes(std::uint64_t nowMs);
    EmbeddedRelayStats GetStats() const;
    std::size_t ActiveRouteCount() const;
    std::size_t BoundRouteCount() const;
    void RecordSendError();

    // Option 2 server-offloaded TTS/STT hooks
    void SetClientSttCallback(EmbeddedClientSttFn callback);
    bool SendServerTtsOpus(std::uint64_t playerGuid,
                           std::uint16_t flags,
                           const std::uint8_t* opus,
                           std::size_t opusLen);

    EmbeddedRelayCore& Core() { return m_core; }
    const EmbeddedRelayCore& Core() const { return m_core; }

private:
    void WorkerLoop();
    bool BindSocket(std::string& outError);
    void CloseSocketLocked();
    static std::uint64_t WallNowMs();

    mutable std::mutex m_mutex;
    mutable std::mutex m_sendMutex;
    EmbeddedRelayConfig m_config;
    EmbeddedRelayCore m_core;
    bool m_configured;
    bool m_wsaStarted;
    std::atomic<bool> m_running;
    std::atomic<bool> m_stopRequested;
    std::thread m_worker;
    std::intptr_t m_socket;
    std::uint16_t m_boundPort;
};

} // namespace twow_voice
