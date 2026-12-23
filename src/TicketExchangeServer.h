#pragma once
// Authenticated loopback/private Ticket Exchange side-channel for
// mod-twow-proximity-voice (TH-02 / KI-01, C++14-clean).
//
// Design:
//  - WoW addon/chat channels only ever carry opaque claim endpoint metadata:
//        V1|TCAP|<relayHost>|<relayPort>|<ticketHost>|<ticketPort>|<claimId>|<claimToken>
//    They NEVER carry VoiceTicket::mediaKeyHex or routingKeyHex.
//  - The claimToken is a single-use 256-bit OS-CSPRNG secret with a short
//    15 s TTL. The server stores only HMAC-SHA256(claimToken,
//    canonical(claimId, accountId, playerGuid, realmId, expiresAtMs)) so the
//    claim is bound to the player/account/realm/expiry without persisting the
//    raw bearer token.
//  - A dedicated worker thread owns the optional TCP listener (default
//    disabled: TicketBindPort = 0, loopback host 127.0.0.1). Accept, reads,
//    and writes are non-blocking and bounded; the worker never calls into the
//    world/map thread. Stop() joins the worker and wipes every claim and
//    buffered key/token byte.
//  - Claims are invalidated on single use, expiry, disconnect/map-change
//    (RevokeClaimsForPlayer), ticket rotation (RevokeClaimsForTicket), and
//    clean server shutdown.
//
// Wire protocol (one bounded request/response per TCP connection):
//   Request : V1|TCLAIM|<claimId>|<claimTokenHex>\n        (<= 512 bytes)
//   Success : V1|TICKET|<tokenIdHex>|<routeIdHex>|<keyId>|<routingKeyHex>|
//             <mediaKeyHex>|<instanceScopeId>|<mapId>|<instanceId>|
//             <audienceEpoch>|<listenMask>|<speakMask>|<issuedAtMs>|
//             <expiresAtMs>|<speakerCount>\n
//             V1|SPK|<routeIdHex>|<talkerId>|<keyId>|<mediaKeyHex>\n (repeated)
//   Error   : V1|TERR|<not_found|expired|rejected|ticket_expired|malformed|
//             payload_too_large|internal>\n
//
// The claim registry and protocol helpers are header-inline so the standalone
// proximity unit test can exercise claim lifecycle without linking the socket
// server object; TicketExchangeServer.cpp provides the TCP worker lifecycle.

#include "AudienceRouter.h"
#include "OsCsprng.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace twow_voice {

static constexpr std::size_t kTicketClaimTokenBytes = 32u;      // 256-bit
static constexpr std::size_t kTicketClaimTokenHexChars = 64u;
static constexpr std::size_t kTicketClaimIdBytes = 16u;         // 128-bit id
static constexpr std::size_t kTicketClaimIdHexChars = 32u;
static constexpr std::uint32_t kTicketClaimDefaultTtlMs = 15000u;
static constexpr std::uint32_t kTicketClaimMinTtlMs = 1000u;
static constexpr std::uint32_t kTicketClaimMaxTtlMs = 30000u;
static constexpr std::size_t kTicketExchangeMaxRequestBytes = 512u;
static constexpr std::size_t kTicketExchangeMaxResponseBytes = 65536u;
static constexpr std::size_t kTicketExchangeMaxConnections = 32u;
static constexpr std::size_t kTicketExchangeMaxMetadataBytes = 255u;

enum class TicketClaimStatus : std::uint8_t {
    Ok = 0,
    Malformed = 1,
    NotFound = 2,
    Expired = 3,
    WrongBinding = 4,
    TicketExpired = 5,
    CapacityExceeded = 6,
    EntropyFailure = 7
};

inline const char* TicketClaimStatusName(TicketClaimStatus status) {
    switch (status) {
        case TicketClaimStatus::Ok:               return "ok";
        case TicketClaimStatus::Malformed:        return "malformed";
        case TicketClaimStatus::NotFound:         return "not_found";
        case TicketClaimStatus::Expired:          return "expired";
        case TicketClaimStatus::WrongBinding:     return "rejected";
        case TicketClaimStatus::TicketExpired:    return "ticket_expired";
        case TicketClaimStatus::CapacityExceeded: return "payload_too_large";
        case TicketClaimStatus::EntropyFailure:   return "internal";
        default:                                  return "rejected";
    }
}

struct TicketClaimBinding {
    std::uint32_t accountId = 0;
    std::uint64_t playerGuid = 0;
    std::uint32_t realmId = 0;
    std::uint64_t expiresAtMs = 0;
};

struct TicketClaimStats {
    std::uint64_t issued = 0;
    std::uint64_t redeemed = 0;
    std::uint64_t rejected = 0;
    std::uint64_t expired = 0;
    std::uint64_t revoked = 0;
    std::size_t active = 0;
};

namespace ticket_exchange_detail {

static constexpr std::size_t kTicketExchangeMaxSpeakers = 64u;
static constexpr const char* kTicketClaimHmacDomain = "TWOW_VOICE_TICKET_CLAIM_V1";

inline void WipeString(std::string& value) {
    if (!value.empty()) {
        volatile char* p = &value[0];
        for (std::size_t i = 0; i < value.size(); ++i) {
            p[i] = '\0';
        }
    }
    value.clear();
}

inline void WipeTicketKeys(VoiceTicket& ticket) {
    WipeString(ticket.routingKeyHex);
    WipeString(ticket.mediaKeyHex);
    for (std::size_t i = 0; i < ticket.authorizedSpeakers.size(); ++i) {
        WipeString(ticket.authorizedSpeakers[i].mediaKeyHex);
    }
    ticket.authorizedSpeakers.clear();
}

class SecureBuffer {
public:
    explicit SecureBuffer(std::size_t size) : m_data(size, 0) {}
    ~SecureBuffer() {
        if (!m_data.empty()) {
            os_random::SecureZero(&m_data[0], m_data.size());
        }
    }
    std::uint8_t* data() {
        return m_data.empty() ? nullptr : &m_data[0];
    }
    const std::uint8_t* data() const {
        return m_data.empty() ? nullptr : &m_data[0];
    }
    std::size_t size() const { return m_data.size(); }

private:
    SecureBuffer(const SecureBuffer&);
    SecureBuffer& operator=(const SecureBuffer&);
    std::vector<std::uint8_t> m_data;
};

inline bool ConstantTimeEquals(const std::uint8_t* a, const std::uint8_t* b, std::size_t len) {
    if (a == nullptr || b == nullptr) {
        return false;
    }
    volatile std::uint8_t diff = 0;
    for (std::size_t i = 0; i < len; ++i) {
        diff = static_cast<std::uint8_t>(diff | static_cast<std::uint8_t>(a[i] ^ b[i]));
    }
    return diff == 0;
}

inline std::string LowerCopy(const std::string& input) {
    std::string out;
    out.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(input[i]))));
    }
    return out;
}

inline std::string HexEncode(const std::uint8_t* data, std::size_t len) {
    static const char* kHex = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2u);
    for (std::size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(data[i] >> 4) & 0x0Fu]);
        out.push_back(kHex[data[i] & 0x0Fu]);
    }
    return out;
}

inline std::string HexU64(std::uint64_t value) {
    static const char* kHex = "0123456789abcdef";
    std::string out(16, '0');
    for (int i = 15; i >= 0; --i) {
        out[static_cast<std::size_t>(i)] = kHex[value & 0x0Fu];
        value >>= 4;
    }
    return out;
}

inline int HexNibbleLower(char ch) {
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    return -1;
}

inline bool DecodeHexLower(const std::string& value, std::uint8_t* out, std::size_t outLen) {
    if (out == nullptr || value.size() != outLen * 2u) {
        return false;
    }
    for (std::size_t i = 0; i < outLen; ++i) {
        const int hi = HexNibbleLower(value[i * 2u]);
        const int lo = HexNibbleLower(value[i * 2u + 1u]);
        if (hi < 0 || lo < 0) {
            for (std::size_t j = 0; j <= i && j < outLen; ++j) {
                out[j] = 0;
            }
            return false;
        }
        out[i] = static_cast<std::uint8_t>((hi << 4) | lo);
    }
    return true;
}

inline bool IsValidHexToken(const std::string& value, std::size_t expectedLen) {
    if (value.size() != expectedLen) {
        return false;
    }
    for (std::size_t i = 0; i < value.size(); ++i) {
        if (HexNibbleLower(value[i]) < 0) {
            return false;
        }
    }
    return true;
}

inline bool IsSafeHostToken(const std::string& host) {
    if (host.empty() || host.size() > 128u) {
        return false;
    }
    for (std::size_t i = 0; i < host.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(host[i]);
        if (ch <= 0x20u || ch >= 0x7Fu || ch == '|' || ch == '\\') {
            return false;
        }
    }
    return true;
}

inline std::uint32_t ClampClaimTtl(std::uint32_t ttlMs) {
    if (ttlMs < kTicketClaimMinTtlMs) {
        return kTicketClaimMinTtlMs;
    }
    if (ttlMs > kTicketClaimMaxTtlMs) {
        return kTicketClaimMaxTtlMs;
    }
    return ttlMs;
}

// Minimal SHA-256 + HMAC-SHA256 (FIPS 180-4 / RFC 2104)
class Sha256 {
public:
    Sha256() { Reset(); }

    void Reset() {
        m_state[0] = 0x6a09e667u;
        m_state[1] = 0xbb67ae85u;
        m_state[2] = 0x3c6ef372u;
        m_state[3] = 0xa54ff53au;
        m_state[4] = 0x510e527fu;
        m_state[5] = 0x9b05688cu;
        m_state[6] = 0x1f83d9abu;
        m_state[7] = 0x5be0cd19u;
        m_bitLen = 0;
        m_bufLen = 0;
    }

    void Update(const std::uint8_t* data, std::size_t len) {
        for (std::size_t i = 0; i < len; ++i) {
            m_buffer[m_bufLen++] = data[i];
            if (m_bufLen == 64u) {
                Transform(m_buffer);
                m_bufLen = 0;
                m_bitLen += 512u;
            }
        }
    }

    void Final(std::uint8_t out[32]) {
        const std::uint64_t totalBits = m_bitLen + static_cast<std::uint64_t>(m_bufLen) * 8ULL;
        m_buffer[m_bufLen++] = 0x80u;
        if (m_bufLen > 56u) {
            while (m_bufLen < 64u) {
                m_buffer[m_bufLen++] = 0;
            }
            Transform(m_buffer);
            m_bufLen = 0;
        }
        while (m_bufLen < 56u) {
            m_buffer[m_bufLen++] = 0;
        }
        for (int i = 7; i >= 0; --i) {
            m_buffer[56 + (7 - i)] = static_cast<std::uint8_t>((totalBits >> (i * 8)) & 0xFFu);
        }
        Transform(m_buffer);
        for (int i = 0; i < 8; ++i) {
            out[i * 4 + 0] = static_cast<std::uint8_t>((m_state[i] >> 24) & 0xFFu);
            out[i * 4 + 1] = static_cast<std::uint8_t>((m_state[i] >> 16) & 0xFFu);
            out[i * 4 + 2] = static_cast<std::uint8_t>((m_state[i] >> 8) & 0xFFu);
            out[i * 4 + 3] = static_cast<std::uint8_t>(m_state[i] & 0xFFu);
        }
    }

private:
    static std::uint32_t RotR(std::uint32_t x, std::uint32_t n) {
        return (x >> n) | (x << (32u - n));
    }

    void Transform(const std::uint8_t block[64]) {
        static const std::uint32_t K[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
            0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
            0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
            0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
            0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
            0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
            0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
            0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
            0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
        };

        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (static_cast<std::uint32_t>(block[i * 4 + 0]) << 24) |
                   (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
                   (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
                   static_cast<std::uint32_t>(block[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t s0 = RotR(w[i - 15], 7) ^ RotR(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = RotR(w[i - 2], 17) ^ RotR(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        std::uint32_t a = m_state[0];
        std::uint32_t b = m_state[1];
        std::uint32_t c = m_state[2];
        std::uint32_t d = m_state[3];
        std::uint32_t e = m_state[4];
        std::uint32_t f = m_state[5];
        std::uint32_t g = m_state[6];
        std::uint32_t h = m_state[7];

        for (int i = 0; i < 64; ++i) {
            const std::uint32_t S1 = RotR(e, 6) ^ RotR(e, 11) ^ RotR(e, 25);
            const std::uint32_t ch = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 = h + S1 + ch + K[i] + w[i];
            const std::uint32_t S0 = RotR(a, 2) ^ RotR(a, 13) ^ RotR(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = S0 + maj;
            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        m_state[0] += a;
        m_state[1] += b;
        m_state[2] += c;
        m_state[3] += d;
        m_state[4] += e;
        m_state[5] += f;
        m_state[6] += g;
        m_state[7] += h;
    }

    std::uint32_t m_state[8];
    std::uint64_t m_bitLen;
    std::uint8_t m_buffer[64];
    std::size_t m_bufLen;
};

inline void HmacSha256Raw(const std::uint8_t* key, std::size_t keyLen,
                          const std::uint8_t* message, std::size_t messageLen,
                          std::uint8_t out[32]) {
    std::uint8_t keyBlock[64];
    std::memset(keyBlock, 0, sizeof(keyBlock));
    if (keyLen > 64u) {
        Sha256 keyHash;
        keyHash.Update(key, keyLen);
        keyHash.Final(keyBlock);
    } else if (keyLen > 0u) {
        std::memcpy(keyBlock, key, keyLen);
    }

    std::uint8_t innerPad[64];
    std::uint8_t outerPad[64];
    for (std::size_t i = 0; i < 64u; ++i) {
        innerPad[i] = static_cast<std::uint8_t>(keyBlock[i] ^ 0x36u);
        outerPad[i] = static_cast<std::uint8_t>(keyBlock[i] ^ 0x5cu);
    }

    Sha256 inner;
    inner.Update(innerPad, sizeof(innerPad));
    inner.Update(message, messageLen);
    std::uint8_t innerDigest[32];
    inner.Final(innerDigest);

    Sha256 outer;
    outer.Update(outerPad, sizeof(outerPad));
    outer.Update(innerDigest, sizeof(innerDigest));
    outer.Final(out);

    os_random::SecureZero(keyBlock, sizeof(keyBlock));
    os_random::SecureZero(innerPad, sizeof(innerPad));
    os_random::SecureZero(outerPad, sizeof(outerPad));
    os_random::SecureZero(innerDigest, sizeof(innerDigest));
}

inline std::string BuildClaimBindingCanonicalString(const std::string& claimId,
                                                    const TicketClaimBinding& binding) {
    std::string out;
    out.reserve(160u);
    out.append(kTicketClaimHmacDomain);
    out.push_back('|');
    out.append(claimId);
    out.push_back('|');
    out.append(HexU64(static_cast<std::uint64_t>(binding.accountId)));
    out.push_back('|');
    out.append(HexU64(binding.playerGuid));
    out.push_back('|');
    out.append(HexU64(static_cast<std::uint64_t>(binding.realmId)));
    out.push_back('|');
    std::ostringstream oss;
    oss << binding.expiresAtMs;
    out.append(oss.str());
    return out;
}

inline void ComputeClaimProofRaw(const std::uint8_t tokenBytes[32],
                                 const std::string& claimId,
                                 const TicketClaimBinding& binding,
                                 std::uint8_t outProof[32]) {
    const std::string canonical = BuildClaimBindingCanonicalString(claimId, binding);
    HmacSha256Raw(tokenBytes, 32u,
                  reinterpret_cast<const std::uint8_t*>(canonical.data()),
                  canonical.size(), outProof);
}

} // namespace ticket_exchange_detail

// Thread-safe in-memory single-use claim registry. Kept independent of socket
// I/O so the security lifecycle is unit-testable.
class TicketClaimRegistry {
public:
    explicit TicketClaimRegistry(std::size_t maxClaims = 4096u,
                                 std::uint32_t defaultTtlMs = kTicketClaimDefaultTtlMs);
    ~TicketClaimRegistry();
    TicketClaimRegistry(const TicketClaimRegistry&) = delete;
    TicketClaimRegistry& operator=(const TicketClaimRegistry&) = delete;

    void ConfigureLimits(std::size_t maxClaims, std::uint32_t defaultTtlMs);

    // Mints a 128-bit claimId and a single-use 256-bit claimToken from the OS
    // CSPRNG. The raw token is returned once in outClaimTokenHex and never
    // stored; only HMAC-SHA256(token, binding) is retained.
    bool IssueClaim(const VoiceTicket& ticket,
                    std::uint32_t accountId,
                    std::uint64_t playerGuid,
                    std::uint32_t realmId,
                    std::uint64_t nowMs,
                    std::uint32_t ttlMs,
                    std::string& outClaimId,
                    std::string& outClaimTokenHex,
                    TicketClaimStatus* outStatus = nullptr);

    // Verifies the token HMAC binding, asserted session binding (when given),
    // expiry, and single-use state. Valid redemption consumes and wipes the
    // claim before returning the scoped VoiceTicket snapshot.
    bool RedeemClaim(const std::string& claimId,
                     const std::string& claimTokenHex,
                     std::uint64_t nowMs,
                     VoiceTicket& outTicket,
                     TicketClaimStatus* outStatus = nullptr,
                     const TicketClaimBinding* assertedBinding = nullptr);

    std::size_t RevokeClaim(const std::string& claimId);
    std::size_t RevokeClaimsForPlayer(std::uint64_t playerGuid);
    std::size_t RevokeClaimsForTicket(std::uint64_t ticketTokenId);
    std::size_t SweepExpired(std::uint64_t nowMs);
    void Clear();

    std::size_t ActiveClaimCount() const;
    TicketClaimStats GetStats() const;

    // Canonical binding string and HMAC proof helper (exposed for tests).
    static std::string BuildClaimBindingCanonical(const std::string& claimId,
                                                  const TicketClaimBinding& binding);
    static bool ComputeClaimProof(const std::string& claimTokenHex,
                                  const std::string& claimId,
                                  const TicketClaimBinding& binding,
                                  std::uint8_t outProof[32]);

private:
    struct ClaimRecord {
        TicketClaimBinding binding;
        std::uint8_t tokenBinding[32];
        VoiceTicket ticket;

        ClaimRecord() : binding(), tokenBinding(), ticket() {
            for (std::size_t i = 0; i < sizeof(tokenBinding); ++i) {
                tokenBinding[i] = 0;
            }
        }
    };

    static void WipeRecord(ClaimRecord& record);
    void SweepExpiredLocked(std::uint64_t nowMs);

    mutable std::mutex m_mutex;
    std::size_t m_maxClaims;
    std::uint32_t m_defaultTtlMs;
    std::unordered_map<std::string, ClaimRecord> m_claims;
    TicketClaimStats m_stats;
};

struct TicketExchangeConfig {
    std::string bindHost = "127.0.0.1";
    std::uint16_t bindPort = 0; // 0 => disabled (default)
    std::string relayHost = "127.0.0.1";
    std::uint16_t relayPort = 3725;
    std::uint32_t realmId = 1;
    std::uint32_t claimTtlMs = kTicketClaimDefaultTtlMs;
    std::size_t maxClaims = 4096u;
    std::size_t maxConnections = 16u;
    std::uint32_t ioTimeoutMs = 2000u;
    std::uint32_t pollIntervalMs = 50u;
    bool allowRemoteBind = false;
};

struct TicketExchangeStats {
    bool running = false;
    std::uint16_t bindPort = 0;
    std::uint64_t connectionsAccepted = 0;
    std::uint64_t requestsServed = 0;
    std::uint64_t requestsRejected = 0;
    std::uint64_t bytesRejected = 0;
    std::uint64_t claimsIssued = 0;
    std::uint64_t claimsRedeemed = 0;
    std::uint64_t claimsRejected = 0;
    std::uint64_t claimsExpired = 0;
    std::uint64_t claimsRevoked = 0;
    std::size_t activeClaims = 0;
};

class TicketExchangeServer {
public:
    TicketExchangeServer();
    ~TicketExchangeServer();
    TicketExchangeServer(const TicketExchangeServer&) = delete;
    TicketExchangeServer& operator=(const TicketExchangeServer&) = delete;

    bool Configure(const TicketExchangeConfig& config, std::string& outError);
    bool Start();
    void Stop();
    bool IsConfigured() const;
    bool IsRunning() const;

    // Mints a claim bound to this player/ticket and formats the opaque
    // V1|TCAP addon metadata line (never contains mediaKey/routingKey).
    bool IssueClaimMetadata(const VoiceTicket& ticket,
                            std::uint32_t accountId,
                            std::uint64_t playerGuid,
                            std::uint32_t realmId,
                            std::uint64_t nowMs,
                            std::string& outMetadata,
                            std::uint32_t ttlMs = 0,
                            std::string* outError = nullptr);

    std::size_t RevokeClaim(const std::string& claimId);
    std::size_t RevokeClaimsForPlayer(std::uint64_t playerGuid);
    std::size_t RevokeClaimsForTicket(std::uint64_t ticketTokenId);
    std::size_t SweepExpired(std::uint64_t nowMs);
    void ClearClaims();

    std::size_t ActiveClaimCount() const;
    TicketExchangeStats GetStats() const;
    TicketExchangeConfig GetConfig() const;

    static bool BuildClaimMetadata(const TicketExchangeConfig& config,
                                   const std::string& claimId,
                                   const std::string& claimTokenHex,
                                   std::string& outMetadata);
    static bool ParseClaimRequestLine(const std::string& line,
                                      std::string& outClaimId,
                                      std::string& outClaimTokenHex);
    static bool BuildTicketResponse(const VoiceTicket& ticket, std::string& outResponse);
    static bool IsLoopbackOrPrivateHost(const std::string& host);
    static bool IsValidHexToken(const std::string& value, std::size_t expectedLen);

private:
    void WorkerLoop();
    bool CreateListenSocket(std::string& outError);
    void CloseListenSocket();
    void HandleRequestLine(const std::string& line, std::string& outResponse);
    static std::uint64_t SteadyNowMs();
    static std::uint64_t WallNowMs();

    mutable std::mutex m_mutex;
    TicketExchangeConfig m_config;
    bool m_configured;
    std::atomic<bool> m_running;
    std::atomic<bool> m_stopRequested;
    bool m_wsaStarted;
    std::thread m_worker;
    std::intptr_t m_listenSocket;

    std::atomic<std::uint64_t> m_connectionsAccepted;
    std::atomic<std::uint64_t> m_requestsServed;
    std::atomic<std::uint64_t> m_requestsRejected;
    std::atomic<std::uint64_t> m_bytesRejected;

    TicketClaimRegistry m_registry;
};

// ---------------------------------------------------------------------------
// Inline TicketClaimRegistry implementation
// ---------------------------------------------------------------------------

inline TicketClaimRegistry::TicketClaimRegistry(std::size_t maxClaims, std::uint32_t defaultTtlMs)
    : m_mutex(),
      m_maxClaims(maxClaims == 0 ? 1u : maxClaims),
      m_defaultTtlMs(ticket_exchange_detail::ClampClaimTtl(
          defaultTtlMs == 0 ? kTicketClaimDefaultTtlMs : defaultTtlMs)),
      m_claims(),
      m_stats() {}

inline TicketClaimRegistry::~TicketClaimRegistry() {
    Clear();
}

inline void TicketClaimRegistry::ConfigureLimits(std::size_t maxClaims,
                                                 std::uint32_t defaultTtlMs) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_maxClaims = (maxClaims == 0) ? 1u : maxClaims;
    m_defaultTtlMs = ticket_exchange_detail::ClampClaimTtl(
        defaultTtlMs == 0 ? kTicketClaimDefaultTtlMs : defaultTtlMs);
}

inline std::string TicketClaimRegistry::BuildClaimBindingCanonical(
    const std::string& claimId, const TicketClaimBinding& binding) {
    return ticket_exchange_detail::BuildClaimBindingCanonicalString(claimId, binding);
}

inline bool TicketClaimRegistry::ComputeClaimProof(const std::string& claimTokenHex,
                                                   const std::string& claimId,
                                                   const TicketClaimBinding& binding,
                                                   std::uint8_t outProof[32]) {
    if (outProof == nullptr) {
        return false;
    }
    for (std::size_t i = 0; i < 32u; ++i) {
        outProof[i] = 0;
    }
    if (!ticket_exchange_detail::IsValidHexToken(claimTokenHex, kTicketClaimTokenHexChars) ||
        claimId.empty() || claimId.size() > 64u) {
        return false;
    }
    ticket_exchange_detail::SecureBuffer tokenBytes(kTicketClaimTokenBytes);
    if (!ticket_exchange_detail::DecodeHexLower(
            claimTokenHex, tokenBytes.data(), tokenBytes.size())) {
        return false;
    }
    ticket_exchange_detail::ComputeClaimProofRaw(
        tokenBytes.data(), claimId, binding, outProof);
    return true;
}

inline void TicketClaimRegistry::WipeRecord(ClaimRecord& record) {
    os_random::SecureZero(record.tokenBinding, sizeof(record.tokenBinding));
    ticket_exchange_detail::WipeTicketKeys(record.ticket);
    record.ticket = VoiceTicket();
}

inline void TicketClaimRegistry::SweepExpiredLocked(std::uint64_t nowMs) {
    for (std::unordered_map<std::string, ClaimRecord>::iterator itr = m_claims.begin();
         itr != m_claims.end();) {
        ClaimRecord& record = itr->second;
        const bool ticketExpired =
            record.ticket.expiresAtMs != 0 && nowMs >= record.ticket.expiresAtMs;
        if (nowMs >= record.binding.expiresAtMs || ticketExpired) {
            WipeRecord(record);
            itr = m_claims.erase(itr);
            ++m_stats.expired;
        } else {
            ++itr;
        }
    }
}

inline bool TicketClaimRegistry::IssueClaim(const VoiceTicket& ticket,
                                            std::uint32_t accountId,
                                            std::uint64_t playerGuid,
                                            std::uint32_t realmId,
                                            std::uint64_t nowMs,
                                            std::uint32_t ttlMs,
                                            std::string& outClaimId,
                                            std::string& outClaimTokenHex,
                                            TicketClaimStatus* outStatus) {
    using namespace ticket_exchange_detail;
    WipeString(outClaimId);
    WipeString(outClaimTokenHex);
    if (outStatus != nullptr) {
        *outStatus = TicketClaimStatus::Ok;
    }
    const auto fail = [&](TicketClaimStatus status) -> bool {
        if (outStatus != nullptr) {
            *outStatus = status;
        }
        WipeString(outClaimId);
        WipeString(outClaimTokenHex);
        return false;
    };

    if (ticket.tokenId == 0 || ticket.routeId == 0 || playerGuid == 0 || accountId == 0 ||
        realmId == 0 || ticket.playerGuid != playerGuid ||
        (ticket.accountId != 0 && ticket.accountId != accountId)) {
        return fail(TicketClaimStatus::Malformed);
    }
    if (ticket.expiresAtMs != 0 && nowMs >= ticket.expiresAtMs) {
        return fail(TicketClaimStatus::TicketExpired);
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    SweepExpiredLocked(nowMs);
    if (m_claims.size() >= m_maxClaims) {
        ++m_stats.rejected;
        return fail(TicketClaimStatus::CapacityExceeded);
    }

    const std::uint32_t requestedTtl = (ttlMs == 0) ? m_defaultTtlMs : ttlMs;
    const std::uint32_t ttl = ClampClaimTtl(requestedTtl);
    if (nowMs > std::numeric_limits<std::uint64_t>::max() - static_cast<std::uint64_t>(ttl)) {
        return fail(TicketClaimStatus::Malformed);
    }
    std::uint64_t expiresAtMs = nowMs + static_cast<std::uint64_t>(ttl);
    if (ticket.expiresAtMs != 0 && ticket.expiresAtMs < expiresAtMs) {
        expiresAtMs = ticket.expiresAtMs;
    }
    if (expiresAtMs <= nowMs) {
        return fail(TicketClaimStatus::TicketExpired);
    }

    SecureBuffer tokenBytes(kTicketClaimTokenBytes);
    bool tokenOk = false;
    for (int attempt = 0; attempt < 4 && !tokenOk; ++attempt) {
        if (!os_random::FillBytes(tokenBytes.data(), tokenBytes.size())) {
            ++m_stats.rejected;
            return fail(TicketClaimStatus::EntropyFailure);
        }
        for (std::size_t i = 0; i < tokenBytes.size(); ++i) {
            if (tokenBytes.data()[i] != 0) {
                tokenOk = true;
                break;
            }
        }
    }
    if (!tokenOk) {
        ++m_stats.rejected;
        return fail(TicketClaimStatus::EntropyFailure);
    }

    std::string candidateId;
    for (int attempt = 0; attempt < 8 && candidateId.empty(); ++attempt) {
        std::uint8_t idBytes[kTicketClaimIdBytes];
        for (std::size_t i = 0; i < sizeof(idBytes); ++i) {
            idBytes[i] = 0;
        }
        if (!os_random::FillBytes(idBytes, sizeof(idBytes))) {
            os_random::SecureZero(idBytes, sizeof(idBytes));
            ++m_stats.rejected;
            return fail(TicketClaimStatus::EntropyFailure);
        }
        bool nonZero = false;
        for (std::size_t i = 0; i < sizeof(idBytes); ++i) {
            if (idBytes[i] != 0) {
                nonZero = true;
                break;
            }
        }
        if (nonZero) {
            const std::string candidate = HexEncode(idBytes, sizeof(idBytes));
            if (m_claims.find(candidate) == m_claims.end()) {
                candidateId = candidate;
            }
        }
        os_random::SecureZero(idBytes, sizeof(idBytes));
    }
    if (candidateId.empty()) {
        ++m_stats.rejected;
        return fail(TicketClaimStatus::EntropyFailure);
    }

    TicketClaimBinding binding;
    binding.accountId = accountId;
    binding.playerGuid = playerGuid;
    binding.realmId = realmId;
    binding.expiresAtMs = expiresAtMs;

    std::uint8_t proof[32];
    for (std::size_t i = 0; i < sizeof(proof); ++i) {
        proof[i] = 0;
    }
    ComputeClaimProofRaw(tokenBytes.data(), candidateId, binding, proof);

    ClaimRecord& record = m_claims[candidateId];
    record.binding = binding;
    for (std::size_t i = 0; i < sizeof(record.tokenBinding); ++i) {
        record.tokenBinding[i] = proof[i];
    }
    record.ticket = ticket;
    os_random::SecureZero(proof, sizeof(proof));

    outClaimId = candidateId;
    outClaimTokenHex = HexEncode(tokenBytes.data(), tokenBytes.size());
    ++m_stats.issued;
    return true;
}

inline bool TicketClaimRegistry::RedeemClaim(const std::string& claimId,
                                             const std::string& claimTokenHex,
                                             std::uint64_t nowMs,
                                             VoiceTicket& outTicket,
                                             TicketClaimStatus* outStatus,
                                             const TicketClaimBinding* assertedBinding) {
    using namespace ticket_exchange_detail;
    WipeTicketKeys(outTicket);
    outTicket = VoiceTicket();
    if (outStatus != nullptr) {
        *outStatus = TicketClaimStatus::Ok;
    }
    const auto fail = [&](TicketClaimStatus status) -> bool {
        if (outStatus != nullptr) {
            *outStatus = status;
        }
        WipeTicketKeys(outTicket);
        outTicket = VoiceTicket();
        return false;
    };

    if (!IsValidHexToken(claimId, kTicketClaimIdHexChars) ||
        !IsValidHexToken(claimTokenHex, kTicketClaimTokenHexChars)) {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_stats.rejected;
        return fail(TicketClaimStatus::Malformed);
    }
    SecureBuffer tokenBytes(kTicketClaimTokenBytes);
    if (!DecodeHexLower(claimTokenHex, tokenBytes.data(), tokenBytes.size())) {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_stats.rejected;
        return fail(TicketClaimStatus::Malformed);
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    std::unordered_map<std::string, ClaimRecord>::iterator itr = m_claims.find(claimId);
    if (itr == m_claims.end()) {
        ++m_stats.rejected;
        return fail(TicketClaimStatus::NotFound);
    }
    ClaimRecord& record = itr->second;

    std::uint8_t expectedProof[32];
    for (std::size_t i = 0; i < sizeof(expectedProof); ++i) {
        expectedProof[i] = 0;
    }
    ComputeClaimProofRaw(tokenBytes.data(), claimId, record.binding, expectedProof);
    const bool proofOk = ConstantTimeEquals(expectedProof, record.tokenBinding, 32u);
    os_random::SecureZero(expectedProof, sizeof(expectedProof));
    if (!proofOk) {
        ++m_stats.rejected;
        return fail(TicketClaimStatus::WrongBinding);
    }

    if (assertedBinding != nullptr) {
        const bool bindingMatches =
            assertedBinding->accountId == record.binding.accountId &&
            assertedBinding->playerGuid == record.binding.playerGuid &&
            assertedBinding->realmId == record.binding.realmId &&
            assertedBinding->expiresAtMs == record.binding.expiresAtMs;
        if (!bindingMatches) {
            ++m_stats.rejected;
            return fail(TicketClaimStatus::WrongBinding);
        }
    }

    if (nowMs >= record.binding.expiresAtMs) {
        WipeRecord(record);
        m_claims.erase(itr);
        ++m_stats.expired;
        ++m_stats.rejected;
        return fail(TicketClaimStatus::Expired);
    }
    if (record.ticket.expiresAtMs != 0 && nowMs >= record.ticket.expiresAtMs) {
        WipeRecord(record);
        m_claims.erase(itr);
        ++m_stats.expired;
        ++m_stats.rejected;
        return fail(TicketClaimStatus::TicketExpired);
    }

    outTicket = record.ticket;
    WipeRecord(record);
    m_claims.erase(itr);
    ++m_stats.redeemed;
    return true;
}

inline std::size_t TicketClaimRegistry::RevokeClaim(const std::string& claimId) {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::unordered_map<std::string, ClaimRecord>::iterator itr = m_claims.find(claimId);
    if (itr == m_claims.end()) {
        return 0;
    }
    WipeRecord(itr->second);
    m_claims.erase(itr);
    ++m_stats.revoked;
    return 1;
}

inline std::size_t TicketClaimRegistry::RevokeClaimsForPlayer(std::uint64_t playerGuid) {
    if (playerGuid == 0) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    std::size_t removed = 0;
    for (std::unordered_map<std::string, ClaimRecord>::iterator itr = m_claims.begin();
         itr != m_claims.end();) {
        if (itr->second.ticket.playerGuid == playerGuid) {
            WipeRecord(itr->second);
            itr = m_claims.erase(itr);
            ++removed;
        } else {
            ++itr;
        }
    }
    if (removed > 0) {
        m_stats.revoked += removed;
    }
    return removed;
}

inline std::size_t TicketClaimRegistry::RevokeClaimsForTicket(std::uint64_t ticketTokenId) {
    if (ticketTokenId == 0) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    std::size_t removed = 0;
    for (std::unordered_map<std::string, ClaimRecord>::iterator itr = m_claims.begin();
         itr != m_claims.end();) {
        if (itr->second.ticket.tokenId == ticketTokenId) {
            WipeRecord(itr->second);
            itr = m_claims.erase(itr);
            ++removed;
        } else {
            ++itr;
        }
    }
    if (removed > 0) {
        m_stats.revoked += removed;
    }
    return removed;
}

inline std::size_t TicketClaimRegistry::SweepExpired(std::uint64_t nowMs) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::size_t before = m_claims.size();
    SweepExpiredLocked(nowMs);
    return before - m_claims.size();
}

inline void TicketClaimRegistry::Clear() {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (std::unordered_map<std::string, ClaimRecord>::iterator itr = m_claims.begin();
         itr != m_claims.end(); ++itr) {
        WipeRecord(itr->second);
    }
    m_claims.clear();
    m_stats = TicketClaimStats();
}

inline std::size_t TicketClaimRegistry::ActiveClaimCount() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_claims.size();
}

inline TicketClaimStats TicketClaimRegistry::GetStats() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    TicketClaimStats out = m_stats;
    out.active = m_claims.size();
    return out;
}

// ---------------------------------------------------------------------------
// Inline protocol/validation helpers for TicketExchangeServer
// ---------------------------------------------------------------------------

inline bool TicketExchangeServer::IsValidHexToken(const std::string& value,
                                                  std::size_t expectedLen) {
    return ticket_exchange_detail::IsValidHexToken(value, expectedLen);
}

inline bool TicketExchangeServer::IsLoopbackOrPrivateHost(const std::string& host) {
    const std::string lower = ticket_exchange_detail::LowerCopy(host);
    if (lower.empty()) {
        return false;
    }
    if (lower == "localhost" || lower == "::1") {
        return true;
    }
    unsigned octets[4] = {0, 0, 0, 0};
    int part = 0;
    std::size_t index = 0;
    bool validIpv4 = true;
    while (index < lower.size() && validIpv4) {
        const std::size_t dot = lower.find('.', index);
        const std::string token = (dot == std::string::npos)
            ? lower.substr(index)
            : lower.substr(index, dot - index);
        if (part >= 4 || token.empty() || token.size() > 3u) {
            validIpv4 = false;
            break;
        }
        unsigned value = 0;
        for (std::size_t i = 0; i < token.size(); ++i) {
            if (token[i] < '0' || token[i] > '9') {
                validIpv4 = false;
                break;
            }
            value = value * 10u + static_cast<unsigned>(token[i] - '0');
        }
        if (!validIpv4 || value > 255u) {
            validIpv4 = false;
            break;
        }
        octets[part++] = value;
        if (dot == std::string::npos) {
            break;
        }
        index = dot + 1u;
        if (index >= lower.size()) {
            validIpv4 = false;
            break;
        }
    }
    if (validIpv4 && part == 4) {
        if (octets[0] == 127u) {
            return true;
        }
        if (octets[0] == 10u) {
            return true;
        }
        if (octets[0] == 192u && octets[1] == 168u) {
            return true;
        }
        if (octets[0] == 172u && octets[1] >= 16u && octets[1] <= 31u) {
            return true;
        }
        if (octets[0] == 169u && octets[1] == 254u) {
            return true;
        }
        return false;
    }
    if (lower.find(':') != std::string::npos) {
        if (lower.compare(0, 2, "fc") == 0 || lower.compare(0, 2, "fd") == 0) {
            return true;
        }
        if (lower.compare(0, 3, "fe8") == 0 || lower.compare(0, 3, "fe9") == 0 ||
            lower.compare(0, 3, "fea") == 0 || lower.compare(0, 3, "feb") == 0) {
            return true;
        }
    }
    return false;
}

inline bool TicketExchangeServer::BuildClaimMetadata(const TicketExchangeConfig& config,
                                                     const std::string& claimId,
                                                     const std::string& claimTokenHex,
                                                     std::string& outMetadata) {
    outMetadata.clear();
    if (!ticket_exchange_detail::IsSafeHostToken(config.relayHost) ||
        !ticket_exchange_detail::IsSafeHostToken(config.bindHost)) {
        return false;
    }
    if (config.relayPort == 0 || config.bindPort == 0) {
        return false;
    }
    if (!ticket_exchange_detail::IsValidHexToken(claimId, kTicketClaimIdHexChars) ||
        !ticket_exchange_detail::IsValidHexToken(claimTokenHex, kTicketClaimTokenHexChars)) {
        return false;
    }
    std::ostringstream oss;
    oss << "V1|TCAP|" << config.relayHost << "|" << static_cast<unsigned>(config.relayPort)
        << "|" << config.bindHost << "|" << static_cast<unsigned>(config.bindPort)
        << "|" << claimId << "|" << claimTokenHex;
    const std::string metadata = oss.str();
    if (metadata.size() > kTicketExchangeMaxMetadataBytes) {
        return false;
    }
    outMetadata = metadata;
    return true;
}

inline bool TicketExchangeServer::ParseClaimRequestLine(const std::string& line,
                                                        std::string& outClaimId,
                                                        std::string& outClaimTokenHex) {
    using namespace ticket_exchange_detail;
    WipeString(outClaimId);
    WipeString(outClaimTokenHex);
    std::string input = line;
    if (!input.empty() && input[input.size() - 1u] == '\r') {
        input.erase(input.size() - 1u);
    }
    if (input.empty() || input.size() > kTicketExchangeMaxRequestBytes) {
        WipeString(input);
        return false;
    }
    const std::size_t p1 = input.find('|');
    if (p1 == std::string::npos) {
        WipeString(input);
        return false;
    }
    const std::size_t p2 = input.find('|', p1 + 1u);
    if (p2 == std::string::npos) {
        WipeString(input);
        return false;
    }
    const std::size_t p3 = input.find('|', p2 + 1u);
    if (p3 == std::string::npos) {
        WipeString(input);
        return false;
    }
    if (input.find('|', p3 + 1u) != std::string::npos) {
        WipeString(input);
        return false;
    }
    const std::string version = input.substr(0, p1);
    const std::string kind = input.substr(p1 + 1u, p2 - p1 - 1u);
    const std::string claimId = input.substr(p2 + 1u, p3 - p2 - 1u);
    const std::string tokenHex = input.substr(p3 + 1u);
    WipeString(input);
    if (version != "V1" || kind != "TCLAIM" ||
        !IsValidHexToken(claimId, kTicketClaimIdHexChars) ||
        !IsValidHexToken(tokenHex, kTicketClaimTokenHexChars)) {
        return false;
    }
    outClaimId = claimId;
    outClaimTokenHex = tokenHex;
    return true;
}

inline bool TicketExchangeServer::BuildTicketResponse(const VoiceTicket& ticket,
                                                      std::string& outResponse) {
    using namespace ticket_exchange_detail;
    outResponse.clear();
    if (ticket.tokenId == 0 || ticket.routeId == 0 || ticket.keyId == 0 ||
        !IsValidHexToken(ticket.routingKeyHex, 64u) ||
        !IsValidHexToken(ticket.mediaKeyHex, 64u)) {
        return false;
    }
    const std::size_t speakerCount = std::min<std::size_t>(
        ticket.authorizedSpeakers.size(), kTicketExchangeMaxSpeakers);
    for (std::size_t i = 0; i < speakerCount; ++i) {
        const AuthorizedSpeaker& speaker = ticket.authorizedSpeakers[i];
        if (speaker.routeId == 0 || speaker.talkerId == 0 || speaker.talkerId > 254u ||
            speaker.keyId == 0 || !IsValidHexToken(speaker.mediaKeyHex, 64u)) {
            return false;
        }
    }

    std::ostringstream oss;
    oss << "V1|TICKET|"
        << HexU64(ticket.tokenId) << "|"
        << HexU64(ticket.routeId) << "|"
        << ticket.keyId << "|"
        << ticket.routingKeyHex << "|"
        << ticket.mediaKeyHex << "|"
        << ticket.instanceScopeId << "|"
        << ticket.mapId << "|"
        << ticket.instanceId << "|"
        << ticket.audienceEpoch << "|"
        << ticket.listenMask << "|"
        << ticket.speakMask << "|"
        << ticket.issuedAtMs << "|"
        << ticket.expiresAtMs << "|"
        << static_cast<unsigned>(speakerCount) << "\n";
    for (std::size_t i = 0; i < speakerCount; ++i) {
        const AuthorizedSpeaker& speaker = ticket.authorizedSpeakers[i];
        oss << "V1|SPK|"
            << HexU64(speaker.routeId) << "|"
            << static_cast<unsigned>(speaker.talkerId) << "|"
            << speaker.keyId << "|"
            << speaker.mediaKeyHex << "\n";
    }
    const std::string response = oss.str();
    if (response.size() > kTicketExchangeMaxResponseBytes) {
        return false;
    }
    outResponse = response;
    return true;
}

} // namespace twow_voice
