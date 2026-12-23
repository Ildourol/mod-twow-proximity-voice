// Non-blocking relay control-plane client for mod-twow-proximity-voice.
// Phase 02 Worker 01 — Turtle WoW Integrated Voice System (C++14-clean)
//
// Self-contained SHA-256/HMAC-SHA256 avoids extra link dependencies in the
// static module archive. Wire framing matches twow-voice-relay exactly:
//   u32_le(bodyLen) || body || HMAC-SHA256(secret, "TWOW_VOICE_CTRL_V1" || u32_le(bodyLen) || body)
// Transport is authenticated TCP (loopback by default).

#include "RelayControlClient.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <limits>
#include <sstream>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif
typedef SOCKET twow_socket_t;
typedef int twow_socklen_t;
static const twow_socket_t kInvalidSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
typedef int twow_socket_t;
typedef socklen_t twow_socklen_t;
static const twow_socket_t kInvalidSocket = -1;
#endif

#include "OsCsprng.h"

namespace twow_voice {

namespace {

// Rebuild a pending control frame with a fresh wall-clock tsMs (and fresh
// seq/nonce so the relay never sees a changed body under a cached seq) once it
// is old enough that relay controlMaxSkewMs (default 30 s) could reject it.
const std::uint64_t kPendingFrameMaxAgeMs = 10000ULL;

// ---------------------------------------------------------------------------
// Minimal SHA-256 + HMAC-SHA256 (FIPS 180-4 / RFC 2104)
// ---------------------------------------------------------------------------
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
            if (m_bufLen == 64) {
                Transform(m_buffer);
                m_bufLen = 0;
                m_bitLen += 512;
            }
        }
    }

    void Final(std::uint8_t out[32]) {
        const std::uint64_t totalBits = m_bitLen + static_cast<std::uint64_t>(m_bufLen) * 8ULL;
        m_buffer[m_bufLen++] = 0x80;
        if (m_bufLen > 56) {
            while (m_bufLen < 64) {
                m_buffer[m_bufLen++] = 0;
            }
            Transform(m_buffer);
            m_bufLen = 0;
        }
        while (m_bufLen < 56) {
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
        return (x >> n) | (x << (32 - n));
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

std::string BytesToHex(const std::uint8_t* data, std::size_t len) {
    static const char* kHex = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (std::size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(data[i] >> 4) & 0x0Fu]);
        out.push_back(kHex[data[i] & 0x0Fu]);
    }
    return out;
}

std::string Sha256Raw(const std::uint8_t* data, std::size_t len) {
    Sha256 sha;
    sha.Update(data, len);
    std::uint8_t digest[32];
    sha.Final(digest);
    return std::string(reinterpret_cast<const char*>(digest), sizeof(digest));
}

std::string HmacSha256Raw(const std::string& key, const std::string& message) {
    std::uint8_t keyBlock[64];
    std::memset(keyBlock, 0, sizeof(keyBlock));
    if (key.size() > 64) {
        const std::string hashed = Sha256Raw(reinterpret_cast<const std::uint8_t*>(key.data()),
                                             key.size());
        std::memcpy(keyBlock, hashed.data(), hashed.size());
    } else if (!key.empty()) {
        std::memcpy(keyBlock, key.data(), key.size());
    }

    std::uint8_t innerPad[64];
    std::uint8_t outerPad[64];
    for (std::size_t i = 0; i < 64; ++i) {
        innerPad[i] = static_cast<std::uint8_t>(keyBlock[i] ^ 0x36u);
        outerPad[i] = static_cast<std::uint8_t>(keyBlock[i] ^ 0x5cu);
    }

    Sha256 inner;
    inner.Update(innerPad, sizeof(innerPad));
    inner.Update(reinterpret_cast<const std::uint8_t*>(message.data()), message.size());
    std::uint8_t innerDigest[32];
    inner.Final(innerDigest);

    Sha256 outer;
    outer.Update(outerPad, sizeof(outerPad));
    outer.Update(innerDigest, sizeof(innerDigest));
    std::uint8_t finalDigest[32];
    outer.Final(finalDigest);
    return std::string(reinterpret_cast<const char*>(finalDigest), sizeof(finalDigest));
}

std::string Hex64(std::uint64_t value) {
    std::ostringstream oss;
    oss << "0x" << std::hex << std::setw(16) << std::setfill('0') << value;
    return oss.str();
}

std::string EscapeJsonString(const std::string& input) {
    static const char* kHex = "0123456789abcdef";
    std::string out;
    out.reserve(input.size() + 8);
    for (std::size_t i = 0; i < input.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(input[i]);
        switch (ch) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (ch < 0x20) {
                    out += "\\u00";
                    out.push_back(kHex[(ch >> 4) & 0x0F]);
                    out.push_back(kHex[ch & 0x0F]);
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    return out;
}

bool IsValidHexString(const std::string& text, std::size_t maxLen) {
    if (text.size() > maxLen) {
        return false;
    }
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char ch = text[i];
        const bool digit = (ch >= '0' && ch <= '9');
        const bool lower = (ch >= 'a' && ch <= 'f');
        const bool upper = (ch >= 'A' && ch <= 'F');
        if (!digit && !lower && !upper) {
            return false;
        }
    }
    return true;
}

bool JsonFindKey(const std::string& line, const std::string& key, std::size_t& valuePos) {
    const std::string needle = "\"" + key + "\"";
    std::size_t pos = line.find(needle);
    if (pos == std::string::npos) {
        return false;
    }
    pos = line.find(':', pos + needle.size());
    if (pos == std::string::npos) {
        return false;
    }
    ++pos;
    while (pos < line.size() && std::isspace(static_cast<unsigned char>(line[pos]))) {
        ++pos;
    }
    valuePos = pos;
    return true;
}

bool ExtractJsonString(const std::string& line, const std::string& key, std::string& out) {
    std::size_t pos = 0;
    if (!JsonFindKey(line, key, pos) || pos >= line.size() || line[pos] != '"') {
        return false;
    }
    ++pos;
    std::string value;
    while (pos < line.size()) {
        const char ch = line[pos++];
        if (ch == '"') {
            out = value;
            return true;
        }
        if (ch == '\\' && pos < line.size()) {
            const char esc = line[pos++];
            switch (esc) {
                case '"': value.push_back('"'); break;
                case '\\': value.push_back('\\'); break;
                case '/': value.push_back('/'); break;
                case 'n': value.push_back('\n'); break;
                case 'r': value.push_back('\r'); break;
                case 't': value.push_back('\t'); break;
                default: value.push_back(esc); break;
            }
        } else {
            value.push_back(ch);
        }
    }
    return false;
}

bool ExtractJsonUint64(const std::string& line, const std::string& key, std::uint64_t& out) {
    std::size_t pos = 0;
    if (!JsonFindKey(line, key, pos) || pos >= line.size()) {
        return false;
    }
    if (line[pos] == '"') {
        ++pos;
    }
    std::uint64_t value = 0;
    bool any = false;
    while (pos < line.size() && line[pos] >= '0' && line[pos] <= '9') {
        const std::uint64_t digit = static_cast<std::uint64_t>(line[pos] - '0');
        if (value > ((std::numeric_limits<std::uint64_t>::max)() - digit) / 10ULL) {
            return false;
        }
        value = value * 10ULL + digit;
        any = true;
        ++pos;
    }
    if (!any) {
        return false;
    }
    out = value;
    return true;
}

bool ExtractJsonBool(const std::string& line, const std::string& key, bool& out) {
    std::size_t pos = 0;
    if (!JsonFindKey(line, key, pos)) {
        return false;
    }
    if (line.compare(pos, 4, "true") == 0) {
        out = true;
        return true;
    }
    if (line.compare(pos, 5, "false") == 0) {
        out = false;
        return true;
    }
    return false;
}

#ifdef _WIN32
int LastSocketError() { return WSAGetLastError(); }
bool IsWouldBlockError(int err) { return err == WSAEWOULDBLOCK; }
bool IsConnectInProgressError(int err) {
    return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS || err == WSAEALREADY;
}
#else
int LastSocketError() { return errno; }
bool IsWouldBlockError(int err) { return err == EAGAIN || err == EWOULDBLOCK; }
bool IsConnectInProgressError(int err) {
    return err == EINPROGRESS || err == EWOULDBLOCK || err == EAGAIN;
}
#endif

bool SetSocketNonBlocking(twow_socket_t sock) {
#ifdef _WIN32
    u_long mode = 1;
    return ioctlsocket(sock, FIONBIO, &mode) == 0;
#else
    const int flags = fcntl(sock, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    return fcntl(sock, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

void CloseNativeSocket(twow_socket_t sock) {
    if (sock == kInvalidSocket) {
        return;
    }
#ifdef _WIN32
    shutdown(sock, SD_BOTH);
    closesocket(sock);
#else
    shutdown(sock, SHUT_RDWR);
    close(sock);
#endif
}

} // namespace

// ---------------------------------------------------------------------------
// Static helpers
// ---------------------------------------------------------------------------

std::string RelayControlClient::Sha256Hex(const std::string& message) {
    const std::string raw = Sha256Raw(reinterpret_cast<const std::uint8_t*>(message.data()),
                                      message.size());
    return BytesToHex(reinterpret_cast<const std::uint8_t*>(raw.data()), raw.size());
}

std::string RelayControlClient::HmacSha256Hex(const std::string& key, const std::string& message) {
    const std::string raw = HmacSha256Raw(key, message);
    return BytesToHex(reinterpret_cast<const std::uint8_t*>(raw.data()), raw.size());
}

bool RelayControlClient::IsLoopbackHost(const std::string& host) {
    std::string lower;
    lower.reserve(host.size());
    for (std::size_t i = 0; i < host.size(); ++i) {
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(host[i]))));
    }
    return lower == "127.0.0.1" || lower == "localhost" || lower == "::1";
}

std::string RelayControlClient::BuildSetBody(const RelayControlConfig& config,
                                             std::uint64_t seq,
                                             const std::string& nonce,
                                             std::uint64_t tsMs,
                                             const std::string& bootId,
                                             const RelayRouteSetCommand& command) {
    if (command.playerGuid == 0 || command.routeId == 0) {
        return std::string();
    }
    if (command.routingKeyHex.size() != relay_ctrl::kRoutingKeyBytes * 2u ||
        !IsValidHexString(command.routingKeyHex, relay_ctrl::kRoutingKeyBytes * 2u)) {
        return std::string();
    }
    if (!IsValidHexString(command.ticketId, 64u)) {
        return std::string();
    }
    if (command.expiresAtMs == 0 || command.issuedAtMs > command.expiresAtMs) {
        return std::string();
    }
    if (command.audience.size() > kMaxAudiencePerRoute) {
        return std::string();
    }
    for (std::size_t i = 0; i < command.audience.size(); ++i) {
        if (command.audience[i].routeId == 0 || command.audience[i].talkerId > 254u) {
            return std::string();
        }
        for (std::size_t j = 0; j < i; ++j) {
            if (command.audience[j].routeId == command.audience[i].routeId) {
                return std::string();
            }
        }
    }

    std::ostringstream oss;
    oss << "{\"v\":" << relay_ctrl::kControlProtocolVersion
        << ",\"type\":\"set\""
        << ",\"realmId\":" << config.realmId
        << ",\"worldserverId\":" << config.worldserverId
        << ",\"seq\":" << seq
        << ",\"nonce\":\"" << EscapeJsonString(nonce) << "\"";
    if (!bootId.empty()) {
        oss << ",\"bootId\":\"" << EscapeJsonString(bootId) << "\"";
    }
    oss << ",\"tsMs\":" << tsMs
        << ",\"route\":{"
        << "\"routeId\":\"" << Hex64(command.routeId) << "\""
        << ",\"playerGuid\":\"" << Hex64(command.playerGuid) << "\""
        << ",\"instanceScope\":" << command.instanceScope
        << ",\"ticketId\":\"" << EscapeJsonString(command.ticketId) << "\""
        << ",\"routingKey\":\"" << EscapeJsonString(command.routingKeyHex) << "\""
        << ",\"keyId\":" << command.keyId
        << ",\"issuedAtMs\":" << command.issuedAtMs
        << ",\"expiresAtMs\":" << command.expiresAtMs
        << ",\"listen\":" << (command.listen ? "true" : "false")
        << ",\"speak\":" << (command.speak ? "true" : "false")
        << ",\"audienceEpoch\":" << command.audienceEpoch
        << ",\"audience\":[";
    for (std::size_t i = 0; i < command.audience.size(); ++i) {
        if (i != 0) {
            oss << ",";
        }
        oss << "{\"routeId\":\"" << Hex64(command.audience[i].routeId) << "\""
            << ",\"talkerId\":" << static_cast<unsigned>(command.audience[i].talkerId)
            << ",\"crossInstance\":"
            << (command.audience[i].crossInstance ? "true" : "false")
            << "}";
    }
    oss << "]}}";
    const std::string body = oss.str();
    if (body.size() > relay_ctrl::kControlMaxBodyBytes) {
        return std::string();
    }
    return body;
}

std::string RelayControlClient::BuildDelBody(const RelayControlConfig& config,
                                             std::uint64_t seq,
                                             const std::string& nonce,
                                             std::uint64_t tsMs,
                                             const std::string& bootId,
                                             const RelayRevokeCommand& command) {
    if (command.routeId == 0) {
        return std::string();
    }
    std::ostringstream oss;
    oss << "{\"v\":" << relay_ctrl::kControlProtocolVersion
        << ",\"type\":\"del\""
        << ",\"realmId\":" << config.realmId
        << ",\"worldserverId\":" << config.worldserverId
        << ",\"seq\":" << seq
        << ",\"nonce\":\"" << EscapeJsonString(nonce) << "\"";
    if (!bootId.empty()) {
        oss << ",\"bootId\":\"" << EscapeJsonString(bootId) << "\"";
    }
    oss << ",\"tsMs\":" << tsMs
        << ",\"routeId\":\"" << Hex64(command.routeId) << "\"}";
    const std::string body = oss.str();
    if (body.size() > relay_ctrl::kControlMaxBodyBytes) {
        return std::string();
    }
    return body;
}

std::string RelayControlClient::BuildRevokeAllBody(const RelayControlConfig& config,
                                                   std::uint64_t seq,
                                                   const std::string& nonce,
                                                   std::uint64_t tsMs,
                                                   const std::string& bootId,
                                                   const RelayRevokeAllCommand& command) {
    (void)command;
    std::ostringstream oss;
    oss << "{\"v\":" << relay_ctrl::kControlProtocolVersion
        << ",\"type\":\"revoke_all\""
        << ",\"realmId\":" << config.realmId
        << ",\"worldserverId\":" << config.worldserverId
        << ",\"seq\":" << seq
        << ",\"nonce\":\"" << EscapeJsonString(nonce) << "\"";
    if (!bootId.empty()) {
        oss << ",\"bootId\":\"" << EscapeJsonString(bootId) << "\"";
    }
    oss << ",\"tsMs\":" << tsMs << "}";
    const std::string body = oss.str();
    if (body.size() > relay_ctrl::kControlMaxBodyBytes) {
        return std::string();
    }
    return body;
}

bool RelayControlClient::BuildControlTcpFrame(const std::string& secret,
                                              const std::string& body,
                                              std::string& outFrame) {
    outFrame.clear();
    if (secret.empty() || body.empty() || body.size() > relay_ctrl::kControlMaxBodyBytes) {
        return false;
    }
    const std::uint32_t len = static_cast<std::uint32_t>(body.size());
    std::string authenticated;
    authenticated.reserve(std::strlen(relay_ctrl::kControlHmacDomain) + 4u + body.size());
    authenticated.append(relay_ctrl::kControlHmacDomain);
    authenticated.push_back(static_cast<char>(len & 0xFFu));
    authenticated.push_back(static_cast<char>((len >> 8) & 0xFFu));
    authenticated.push_back(static_cast<char>((len >> 16) & 0xFFu));
    authenticated.push_back(static_cast<char>((len >> 24) & 0xFFu));
    authenticated.append(body);

    const std::string tag = HmacSha256Raw(secret, authenticated);
    if (tag.size() != relay_ctrl::kControlTagBytes) {
        return false;
    }

    outFrame.reserve(4u + body.size() + tag.size());
    outFrame.push_back(static_cast<char>(len & 0xFFu));
    outFrame.push_back(static_cast<char>((len >> 8) & 0xFFu));
    outFrame.push_back(static_cast<char>((len >> 16) & 0xFFu));
    outFrame.push_back(static_cast<char>((len >> 24) & 0xFFu));
    outFrame.append(body);
    outFrame.append(tag);
    return true;
}

bool RelayControlClient::VerifyControlTag(const std::string& secret,
                                          const std::string& body,
                                          const std::uint8_t* tag,
                                          std::size_t tagLen) {
    if (tag == nullptr || tagLen != relay_ctrl::kControlTagBytes ||
        body.size() > relay_ctrl::kControlMaxBodyBytes) {
        return false;
    }
    const std::uint32_t len = static_cast<std::uint32_t>(body.size());
    std::string authenticated;
    authenticated.reserve(std::strlen(relay_ctrl::kControlHmacDomain) + 4u + body.size());
    authenticated.append(relay_ctrl::kControlHmacDomain);
    authenticated.push_back(static_cast<char>(len & 0xFFu));
    authenticated.push_back(static_cast<char>((len >> 8) & 0xFFu));
    authenticated.push_back(static_cast<char>((len >> 16) & 0xFFu));
    authenticated.push_back(static_cast<char>((len >> 24) & 0xFFu));
    authenticated.append(body);

    const std::string expected = HmacSha256Raw(secret, authenticated);
    if (expected.size() != static_cast<std::size_t>(relay_ctrl::kControlTagBytes)) {
        return false;
    }
    volatile unsigned char diff = 0;
    for (std::size_t i = 0; i < relay_ctrl::kControlTagBytes; ++i) {
        diff = static_cast<unsigned char>(
            diff | static_cast<unsigned char>(expected[i] ^ tag[i]));
    }
    return diff == 0;
}

bool RelayControlClient::ParseAckJson(const std::string& body, RelayAckInfo& out) {
    out = RelayAckInfo();
    if (body.empty() || body.size() > relay_ctrl::kControlMaxBodyBytes) {
        return false;
    }
    std::string type;
    if (!ExtractJsonString(body, "type", type) || type != "ack") {
        return false;
    }
    std::uint64_t version = 0;
    if (ExtractJsonUint64(body, "v", version) &&
        version != static_cast<std::uint64_t>(relay_ctrl::kControlProtocolVersion)) {
        return false;
    }
    bool ok = false;
    if (!ExtractJsonBool(body, "ok", ok)) {
        return false;
    }
    std::uint64_t seq = 0;
    if (!ExtractJsonUint64(body, "seq", seq)) {
        return false;
    }
    out.ok = ok;
    out.seq = seq;

    std::string value;
    if (ExtractJsonString(body, "error", value)) {
        out.error = value;
    }
    if (ExtractJsonString(body, "op", value)) {
        out.op = value;
    }
    if (ExtractJsonString(body, "routeId", value)) {
        out.routeId = value;
    }
    std::uint64_t number = 0;
    if (ExtractJsonUint64(body, "expiresAtMs", number)) {
        out.expiresAtMs = number;
    }
    bool flag = false;
    if (ExtractJsonBool(body, "removed", flag)) {
        out.removed = flag;
    }
    if (ExtractJsonUint64(body, "removed", number)) {
        out.removedCount = number;
    }
    if (ExtractJsonUint64(body, "routesActive", number)) {
        out.routesActive = number;
    }
    return true;
}

// ---------------------------------------------------------------------------
// RelayControlClient lifecycle
// ---------------------------------------------------------------------------

RelayControlClient::RelayControlClient()
    : m_mutex(),
      m_cv(),
      m_config(),
      m_configured(false),
      m_running(false),
      m_wsaStarted(false),
      m_stopRequested(false),
      m_connected(false),
      m_stopGraceMs(0),
      m_worker(),
      m_routeQueue(),
      m_revokeQueue(),
      m_pending(),
      m_nextSeq(1),
      m_socket(static_cast<std::intptr_t>(kInvalidSocket)),
      m_recvBuffer(),
      m_sentCount(0),
      m_ackedCount(0),
      m_retriedCount(0),
      m_droppedCount(0),
      m_connectAttempts(0),
      m_connectFailures(0),
      m_rejectedCount(0) {
}

RelayControlClient::~RelayControlClient() {
    Stop(0);
}

bool RelayControlClient::Configure(const RelayControlConfig& config, std::string& outError) {
    outError.clear();
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_running) {
        outError = "cannot reconfigure a running relay control client";
        return false;
    }
    if (config.host.empty()) {
        outError = "RelayControlHost is empty";
        return false;
    }
    if (config.port == 0) {
        outError = "RelayControlPort must be non-zero";
        return false;
    }
    if (config.secret.size() < relay_ctrl::kMinControlSecretBytes) {
        outError = "RelayControlSecret is missing or shorter than 32 bytes";
        return false;
    }
    if (config.secret.size() > relay_ctrl::kMaxControlSecretBytes) {
        outError = "RelayControlSecret is larger than 4096 bytes";
        return false;
    }
    if (config.secret.compare(0, 4, "env:") == 0) {
        outError = "RelayControlSecret was not resolved from environment";
        return false;
    }
    if (config.realmId == 0 || config.worldserverId == 0) {
        outError = "RealmId and worldserverId must be non-zero uint32 values";
        return false;
    }
    if (!config.bootId.empty()) {
        if (config.bootId.size() > 64) {
            outError = "RelayControl bootId is longer than 64 characters";
            return false;
        }
        for (std::size_t i = 0; i < config.bootId.size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(config.bootId[i]);
            if (c < 0x21 || c > 0x7E) {
                outError = "RelayControl bootId must be printable ASCII";
                return false;
            }
        }
    }
    if (!config.allowRemoteHost && !IsLoopbackHost(config.host)) {
        outError = "RelayControlHost must be loopback unless RelayControlAllowRemote=1";
        return false;
    }

    RelayControlConfig normalized = config;
    normalized.connectTimeoutMs = std::max<std::uint32_t>(100u, std::min<std::uint32_t>(config.connectTimeoutMs, 30000u));
    normalized.retryIntervalMs = std::max<std::uint32_t>(50u, std::min<std::uint32_t>(config.retryIntervalMs, 10000u));
    normalized.revokeRetryIntervalMs = std::max<std::uint32_t>(50u, std::min<std::uint32_t>(config.revokeRetryIntervalMs, 10000u));
    normalized.shutdownFlushMs = std::min<std::uint32_t>(config.shutdownFlushMs, 5000u);
    if (normalized.maxPendingAcks == 0) {
        normalized.maxPendingAcks = 1;
    }
    if (normalized.maxRouteQueue == 0) {
        normalized.maxRouteQueue = 1;
    }
    if (normalized.maxRevokeQueue == 0) {
        normalized.maxRevokeQueue = 1;
    }
    if (normalized.bootId.empty()) {
        if (!MakeBootId(normalized.bootId)) {
            outError = "OS CSPRNG unavailable while generating bootId";
            return false;
        }
    }
    m_config = normalized;
    m_configured = true;
    m_routeQueue.clear();
    m_revokeQueue.clear();
    m_pending.clear();
    m_recvBuffer.clear();
    return true;
}

bool RelayControlClient::Start() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_running) {
        return true;
    }
    if (!m_configured) {
        return false;
    }
#ifdef _WIN32
    if (!m_wsaStarted) {
        WSADATA wsaData;
        if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
            return false;
        }
        m_wsaStarted = true;
    }
#endif
    m_stopRequested.store(false);
    m_stopGraceMs = m_config.shutdownFlushMs;
    m_connected.store(false);
    m_running = true;
    try {
        m_worker = std::thread(&RelayControlClient::WorkerLoop, this);
    } catch (...) {
        m_running = false;
#ifdef _WIN32
        if (m_wsaStarted) {
            WSACleanup();
            m_wsaStarted = false;
        }
#endif
        return false;
    }
    return true;
}

void RelayControlClient::Stop(std::uint32_t flushGraceMs) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_running) {
            return;
        }
        m_stopGraceMs = std::min<std::uint32_t>(flushGraceMs, 5000u);
        m_stopRequested.store(true);
    }
    m_cv.notify_all();
    if (m_worker.joinable()) {
        m_worker.join();
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_running = false;
    m_connected.store(false);
    m_routeQueue.clear();
    m_revokeQueue.clear();
    m_pending.clear();
    m_recvBuffer.clear();
#ifdef _WIN32
    if (m_wsaStarted) {
        WSACleanup();
        m_wsaStarted = false;
    }
#endif
}

bool RelayControlClient::IsRunning() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_running;
}

bool RelayControlClient::IsConnected() const {
    return m_connected.load();
}

std::uint64_t RelayControlClient::SteadyNowMs() {
    const std::chrono::steady_clock::duration d = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(d).count());
}

std::uint64_t RelayControlClient::WallNowMs() {
    const std::chrono::system_clock::duration d = std::chrono::system_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(d).count());
}

std::uint64_t RelayControlClient::NextSeq() {
    std::uint64_t seq = m_nextSeq.fetch_add(1);
    if (seq == 0) {
        seq = m_nextSeq.fetch_add(1);
    }
    return seq;
}

bool RelayControlClient::GenerateRandomHex(std::size_t byteLen, std::string& outHex) {
    outHex.clear();
    if (byteLen == 0 || byteLen > 64u) {
        return false;
    }
    std::uint8_t bytes[64];
    bool ok = false;
    for (int attempt = 0; attempt < 4 && !ok; ++attempt) {
        if (!os_random::FillBytes(bytes, byteLen)) {
            os_random::SecureZero(bytes, sizeof(bytes));
            return false;
        }
        for (std::size_t i = 0; i < byteLen; ++i) {
            if (bytes[i] != 0) {
                ok = true;
                break;
            }
        }
    }
    if (!ok) {
        os_random::SecureZero(bytes, sizeof(bytes));
        return false;
    }
    outHex = BytesToHex(bytes, byteLen);
    os_random::SecureZero(bytes, sizeof(bytes));
    return true;
}

bool RelayControlClient::MakeNonce(std::string& outNonce) {
    return GenerateRandomHex(16u, outNonce);
}

bool RelayControlClient::MakeBootId(std::string& outBootId) {
    return GenerateRandomHex(16u, outBootId);
}

std::string RelayControlClient::BootId() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_config.bootId;
}

bool RelayControlClient::QueueRouteSet(const RelayRouteSetCommand& command) {
    if (command.playerGuid == 0 || command.routeId == 0 || command.expiresAtMs == 0 ||
        command.issuedAtMs > command.expiresAtMs) {
        return false;
    }
    if (command.routingKeyHex.size() != relay_ctrl::kRoutingKeyBytes * 2u ||
        !IsValidHexString(command.routingKeyHex, relay_ctrl::kRoutingKeyBytes * 2u)) {
        return false;
    }
    if (!IsValidHexString(command.ticketId, 64u)) {
        return false;
    }
    if (command.audience.size() > kMaxAudiencePerRoute) {
        return false;
    }
    for (std::size_t i = 0; i < command.audience.size(); ++i) {
        if (command.audience[i].routeId == 0 || command.audience[i].talkerId > 254u) {
            return false;
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_running) {
            return false;
        }
        std::string nonce;
        if (!MakeNonce(nonce)) {
            m_rejectedCount.fetch_add(1);
            return false;
        }
        QueuedCommand queued;
        queued.isRevoke = false;
        queued.isRevokeAll = false;
        queued.seq = NextSeq();
        queued.nonce = nonce;
        queued.route = command;
        if (m_routeQueue.size() >= m_config.maxRouteQueue) {
            m_routeQueue.pop_front();
            m_droppedCount.fetch_add(1);
        }
        m_routeQueue.push_back(queued);
    }
    m_cv.notify_all();
    return true;
}

bool RelayControlClient::QueueRevoke(const RelayRevokeCommand& command) {
    if (command.playerGuid == 0 || command.routeId == 0) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_running) {
            return false;
        }
        if (m_revokeQueue.size() >= m_config.maxRevokeQueue) {
            m_rejectedCount.fetch_add(1);
            return false;
        }
        std::string nonce;
        if (!MakeNonce(nonce)) {
            m_rejectedCount.fetch_add(1);
            return false;
        }
        QueuedCommand queued;
        queued.isRevoke = true;
        queued.isRevokeAll = false;
        queued.seq = NextSeq();
        queued.nonce = nonce;
        queued.revoke = command;
        m_revokeQueue.push_back(queued);
    }
    m_cv.notify_all();
    return true;
}

bool RelayControlClient::QueueRevokeAll(const RelayRevokeAllCommand& command) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_running) {
            return false;
        }
        if (m_revokeQueue.size() >= m_config.maxRevokeQueue) {
            m_rejectedCount.fetch_add(1);
            return false;
        }
        std::string nonce;
        if (!MakeNonce(nonce)) {
            m_rejectedCount.fetch_add(1);
            return false;
        }
        QueuedCommand queued;
        queued.isRevoke = true;
        queued.isRevokeAll = true;
        queued.seq = NextSeq();
        queued.nonce = nonce;
        queued.revokeAll = command;
        m_revokeQueue.push_back(queued);
    }
    m_cv.notify_all();
    return true;
}

RelayControlStats RelayControlClient::GetStats() const {
    RelayControlStats stats;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        stats.connected = m_connected.load();
        stats.queuedRevokes = m_revokeQueue.size();
        stats.queuedRoutes = m_routeQueue.size();
        stats.pendingAcks = m_pending.size();
    }
    stats.sent = m_sentCount.load();
    stats.acked = m_ackedCount.load();
    stats.retried = m_retriedCount.load();
    stats.dropped = m_droppedCount.load();
    stats.connectAttempts = m_connectAttempts.load();
    stats.connectFailures = m_connectFailures.load();
    stats.rejected = m_rejectedCount.load();
    return stats;
}

bool RelayControlClient::HasPendingRevokes() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_revokeQueue.empty()) {
        return true;
    }
    for (std::map<std::uint64_t, PendingMessage>::const_iterator itr = m_pending.begin();
         itr != m_pending.end(); ++itr) {
        if (itr->second.isRevoke) {
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Socket helpers (worker thread only)
// ---------------------------------------------------------------------------

void RelayControlClient::CloseSocket() {
    if (m_socket != static_cast<std::intptr_t>(kInvalidSocket)) {
        CloseNativeSocket(static_cast<twow_socket_t>(m_socket));
        m_socket = static_cast<std::intptr_t>(kInvalidSocket);
    }
    m_connected.store(false);
    m_recvBuffer.clear();
}

bool RelayControlClient::ConnectSocket(std::uint64_t /*nowMs*/) {
    RelayControlConfig cfg;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        cfg = m_config;
    }

    m_connectAttempts.fetch_add(1);
    CloseSocket();

    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    char portStr[16];
    std::snprintf(portStr, sizeof(portStr), "%u", static_cast<unsigned>(cfg.port));

    struct addrinfo* results = nullptr;
    if (getaddrinfo(cfg.host.c_str(), portStr, &hints, &results) != 0) {
        m_connectFailures.fetch_add(1);
        return false;
    }

    bool connected = false;
    for (struct addrinfo* ai = results; ai != nullptr && !connected; ai = ai->ai_next) {
        const twow_socket_t sock = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (sock == kInvalidSocket) {
            continue;
        }
        if (!SetSocketNonBlocking(sock)) {
            CloseNativeSocket(sock);
            continue;
        }

        const int rc = connect(sock, ai->ai_addr, static_cast<int>(ai->ai_addrlen));
        bool attemptOk = false;
        if (rc == 0) {
            attemptOk = true;
        } else {
            const int err = LastSocketError();
            if (IsConnectInProgressError(err)) {
                fd_set writeSet;
                FD_ZERO(&writeSet);
                FD_SET(sock, &writeSet);
                struct timeval tv;
                tv.tv_sec = static_cast<long>(cfg.connectTimeoutMs / 1000u);
                tv.tv_usec = static_cast<long>((cfg.connectTimeoutMs % 1000u) * 1000u);
                const int sel = select(static_cast<int>(sock + 1), nullptr, &writeSet, nullptr, &tv);
                if (sel > 0 && FD_ISSET(sock, &writeSet)) {
                    int soErr = 0;
                    twow_socklen_t optLen = static_cast<twow_socklen_t>(sizeof(soErr));
                    if (getsockopt(sock, SOL_SOCKET, SO_ERROR,
                                   reinterpret_cast<char*>(&soErr), &optLen) == 0 &&
                        soErr == 0) {
                        attemptOk = true;
                    }
                }
            }
        }

        if (attemptOk) {
            int one = 1;
            setsockopt(sock, IPPROTO_TCP, TCP_NODELAY,
                       reinterpret_cast<const char*>(&one), static_cast<int>(sizeof(one)));
            m_socket = static_cast<std::intptr_t>(sock);
            m_recvBuffer.clear();
            m_connected.store(true);
            connected = true;
        } else {
            CloseNativeSocket(sock);
        }
    }

    freeaddrinfo(results);
    if (!connected) {
        m_connectFailures.fetch_add(1);
    }
    return connected;
}

bool RelayControlClient::SendFrame(const std::string& frame) {
    if (!m_connected.load() || m_socket == static_cast<std::intptr_t>(kInvalidSocket)) {
        return false;
    }
    const twow_socket_t sock = static_cast<twow_socket_t>(m_socket);
    std::size_t offset = 0;
    const std::uint64_t startMs = SteadyNowMs();
    while (offset < frame.size()) {
        int flags = 0;
#ifdef MSG_NOSIGNAL
        flags |= MSG_NOSIGNAL;
#endif
        const int n = static_cast<int>(
            send(sock, frame.data() + offset, static_cast<int>(frame.size() - offset), flags));
        if (n > 0) {
            offset += static_cast<std::size_t>(n);
            continue;
        }
        const int err = LastSocketError();
        if (!IsWouldBlockError(err)) {
            return false;
        }
        if (SteadyNowMs() - startMs > 1500ULL) {
            return false;
        }
        fd_set writeSet;
        FD_ZERO(&writeSet);
        FD_SET(sock, &writeSet);
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 100000;
        const int sel = select(static_cast<int>(sock + 1), nullptr, &writeSet, nullptr, &tv);
        if (sel < 0) {
            const int selErr = LastSocketError();
            if (!IsWouldBlockError(selErr)) {
                return false;
            }
        }
    }
    return true;
}

void RelayControlClient::DrainIncoming(std::uint64_t /*nowMs*/) {
    if (!m_connected.load() || m_socket == static_cast<std::intptr_t>(kInvalidSocket)) {
        return;
    }
    std::string secret;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        secret = m_config.secret;
    }
    const twow_socket_t sock = static_cast<twow_socket_t>(m_socket);
    char buffer[4096];
    bool peerClosed = false;
    for (;;) {
        const int n = static_cast<int>(recv(sock, buffer, static_cast<int>(sizeof(buffer)), 0));
        if (n > 0) {
            m_recvBuffer.append(buffer, static_cast<std::size_t>(n));
            if (m_recvBuffer.size() > 4u + relay_ctrl::kControlMaxBodyBytes +
                                          relay_ctrl::kControlTagBytes + 4096u) {
                CloseSocket();
                return;
            }
            continue;
        }
        if (n == 0) {
            peerClosed = true;
            break;
        }
        const int err = LastSocketError();
        if (IsWouldBlockError(err)) {
            break;
        }
        CloseSocket();
        return;
    }

    // Binary TCP framing: u32_le bodyLen || body || 32-byte HMAC-SHA256 tag.
    // Verify the tag BEFORE parsing JSON; malformed/bad-tag frames close the
    // connection (fail closed, matching RelayDaemon).
    for (;;) {
        if (m_recvBuffer.size() < 4u) {
            break;
        }
        const unsigned char* raw = reinterpret_cast<const unsigned char*>(m_recvBuffer.data());
        const std::uint32_t bodyLen = static_cast<std::uint32_t>(raw[0]) |
                                      (static_cast<std::uint32_t>(raw[1]) << 8) |
                                      (static_cast<std::uint32_t>(raw[2]) << 16) |
                                      (static_cast<std::uint32_t>(raw[3]) << 24);
        if (bodyLen == 0 || bodyLen > relay_ctrl::kControlMaxBodyBytes) {
            m_rejectedCount.fetch_add(1);
            CloseSocket();
            return;
        }
        const std::size_t frameLen = 4u + static_cast<std::size_t>(bodyLen) +
                                     relay_ctrl::kControlTagBytes;
        if (m_recvBuffer.size() < frameLen) {
            break;
        }
        const std::string body = m_recvBuffer.substr(4u, static_cast<std::size_t>(bodyLen));
        const std::uint8_t* tag = reinterpret_cast<const std::uint8_t*>(
            m_recvBuffer.data() + 4u + static_cast<std::size_t>(bodyLen));
        if (!VerifyControlTag(secret, body, tag, relay_ctrl::kControlTagBytes)) {
            m_rejectedCount.fetch_add(1);
            CloseSocket();
            return;
        }
        RelayAckInfo ack;
        if (!ParseAckJson(body, ack)) {
            m_rejectedCount.fetch_add(1);
            CloseSocket();
            return;
        }
        HandleAck(ack);
        m_recvBuffer.erase(0, frameLen);
    }

    if (peerClosed) {
        CloseSocket();
    }
}

void RelayControlClient::HandleAck(const RelayAckInfo& ack) {
    if (ack.seq == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    std::map<std::uint64_t, PendingMessage>::iterator itr = m_pending.find(ack.seq);
    if (itr == m_pending.end()) {
        return;
    }
    if (ack.ok) {
        m_pending.erase(itr);
        m_ackedCount.fetch_add(1);
        return;
    }
    // Timestamp/nonce-window errors are retryable: force a rebuild with fresh
    // wall-clock tsMs, seq and nonce on the next send instead of losing a
    // queued revoke. All other explicit rejections remain terminal.
    if (ack.error == "stale_timestamp" || ack.error == "nonce_cache_full") {
        itr->second.frame.clear();
        itr->second.builtWallMs = 0;
        itr->second.lastSentMs = 0;
        return;
    }
    // Explicit relay rejection is terminal for this command: do not retry the
    // identical body forever (relay would only return the cached rejection).
    m_pending.erase(itr);
    m_rejectedCount.fetch_add(1);
}

void RelayControlClient::MoveQueuedToPending(std::uint64_t nowMs) {
    std::lock_guard<std::mutex> lock(m_mutex);
    while (m_pending.size() < m_config.maxPendingAcks &&
           (!m_revokeQueue.empty() || !m_routeQueue.empty())) {
        QueuedCommand queued;
        if (!m_revokeQueue.empty()) {
            queued = m_revokeQueue.front();
            m_revokeQueue.pop_front();
        } else {
            queued = m_routeQueue.front();
            m_routeQueue.pop_front();
        }
        const std::uint64_t tsMs = WallNowMs();
        std::string body;
        if (queued.isRevokeAll) {
            body = BuildRevokeAllBody(m_config, queued.seq, queued.nonce, tsMs,
                                      m_config.bootId, queued.revokeAll);
        } else if (queued.isRevoke) {
            body = BuildDelBody(m_config, queued.seq, queued.nonce, tsMs,
                                m_config.bootId, queued.revoke);
        } else {
            body = BuildSetBody(m_config, queued.seq, queued.nonce, tsMs,
                                m_config.bootId, queued.route);
        }
        if (body.empty()) {
            m_droppedCount.fetch_add(1);
            continue;
        }
        std::string frame;
        if (!BuildControlTcpFrame(m_config.secret, body, frame)) {
            m_droppedCount.fetch_add(1);
            continue;
        }
        PendingMessage pending;
        pending.isRevoke = queued.isRevoke;
        pending.isRevokeAll = queued.isRevokeAll;
        pending.seq = queued.seq;
        pending.nonce = queued.nonce;
        pending.route = queued.route;
        pending.revoke = queued.revoke;
        pending.revokeAll = queued.revokeAll;
        pending.frame = frame;
        pending.builtWallMs = tsMs;
        pending.firstQueuedMs = nowMs;
        pending.lastSentMs = 0;
        pending.attempts = 0;
        m_pending[queued.seq] = pending;
    }
}

void RelayControlClient::SendDuePending(std::uint64_t nowMs) {
    std::vector<std::pair<std::uint64_t, std::string> > due;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const std::uint32_t routeRetryMs = m_config.retryIntervalMs;
        const std::uint32_t revokeRetryMs = m_config.revokeRetryIntervalMs;
        const std::uint64_t wallNow = WallNowMs();
        std::vector<PendingMessage> rebuilt;
        for (std::map<std::uint64_t, PendingMessage>::iterator itr = m_pending.begin();
             itr != m_pending.end();) {
            PendingMessage& msg = itr->second;
            const std::uint32_t retryMs = msg.isRevoke ? revokeRetryMs : routeRetryMs;
            if (!msg.isRevoke && msg.attempts >= 8u &&
                msg.lastSentMs != 0 && nowMs - msg.lastSentMs >= retryMs) {
                itr = m_pending.erase(itr);
                m_droppedCount.fetch_add(1);
                continue;
            }
            const bool dueNow = msg.frame.empty() || (msg.lastSentMs == 0) ||
                (nowMs - msg.lastSentMs >= retryMs);
            if (!dueNow) {
                ++itr;
                continue;
            }
            const bool stale = msg.frame.empty() ||
                (msg.builtWallMs != 0 && wallNow > msg.builtWallMs &&
                 (wallNow - msg.builtWallMs) >= kPendingFrameMaxAgeMs);
            if (!stale) {
                due.push_back(std::make_pair(itr->first, msg.frame));
                ++itr;
                continue;
            }
            // Rebuild with fresh wall-clock tsMs. New seq/nonce avoids the
            // relay's (seq -> bodyHash) replay check treating a refreshed body
            // as a conflicting duplicate.
            std::string nonce;
            if (!MakeNonce(nonce)) {
                // Fail closed: keep the pending command but do not send stale bytes.
                ++itr;
                continue;
            }
            const std::uint64_t newSeq = NextSeq();
            std::string body;
            if (msg.isRevokeAll) {
                body = BuildRevokeAllBody(m_config, newSeq, nonce, wallNow,
                                          m_config.bootId, msg.revokeAll);
            } else if (msg.isRevoke) {
                body = BuildDelBody(m_config, newSeq, nonce, wallNow,
                                    m_config.bootId, msg.revoke);
            } else {
                body = BuildSetBody(m_config, newSeq, nonce, wallNow,
                                    m_config.bootId, msg.route);
            }
            std::string frame;
            if (body.empty() || !BuildControlTcpFrame(m_config.secret, body, frame)) {
                itr = m_pending.erase(itr);
                m_droppedCount.fetch_add(1);
                continue;
            }
            PendingMessage refreshed = msg;
            refreshed.seq = newSeq;
            refreshed.nonce = nonce;
            refreshed.frame = frame;
            refreshed.builtWallMs = wallNow;
            refreshed.lastSentMs = 0;
            refreshed.attempts = 0;
            itr = m_pending.erase(itr);
            rebuilt.push_back(refreshed);
            due.push_back(std::make_pair(newSeq, frame));
        }
        for (std::size_t i = 0; i < rebuilt.size(); ++i) {
            m_pending[rebuilt[i].seq] = rebuilt[i];
        }
    }

    for (std::size_t i = 0; i < due.size(); ++i) {
        if (!SendFrame(due[i].second)) {
            CloseSocket();
            return;
        }
        const std::uint64_t seq = due[i].first;
        std::lock_guard<std::mutex> lock(m_mutex);
        std::map<std::uint64_t, PendingMessage>::iterator itr = m_pending.find(seq);
        if (itr != m_pending.end()) {
            ++itr->second.attempts;
            itr->second.lastSentMs = nowMs;
            if (itr->second.attempts > 1) {
                m_retriedCount.fetch_add(1);
            }
            m_sentCount.fetch_add(1);
        }
    }
}

void RelayControlClient::WorkerLoop() {
    m_socket = static_cast<std::intptr_t>(kInvalidSocket);
    m_recvBuffer.clear();
    std::uint64_t nextConnectMs = 0;
    std::uint64_t stopDeadlineMs = 0;
    bool stopDeadlineSet = false;

    for (;;) {
        const std::uint64_t now = SteadyNowMs();
        const bool stopping = m_stopRequested.load();

        if (stopping) {
            if (!stopDeadlineSet) {
                stopDeadlineSet = true;
                std::uint32_t graceMs = 0;
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    graceMs = m_stopGraceMs;
                }
                if (graceMs > 0 && m_connected.load() && HasPendingRevokes()) {
                    stopDeadlineMs = now + graceMs;
                } else {
                    break;
                }
            }
            if (now >= stopDeadlineMs) {
                break;
            }
            if (!m_connected.load()) {
                break;
            }
            if (!HasPendingRevokes()) {
                // Flush any last ACKs before leaving.
                DrainIncoming(now);
                break;
            }
        }

        if (!m_connected.load()) {
            if (!stopping && now >= nextConnectMs) {
                if (!ConnectSocket(now)) {
                    std::uint32_t retryMs = 1000;
                    {
                        std::lock_guard<std::mutex> lock(m_mutex);
                        retryMs = m_config.retryIntervalMs;
                    }
                    nextConnectMs = now + retryMs;
                    std::unique_lock<std::mutex> lock(m_mutex);
                    m_cv.wait_for(lock, std::chrono::milliseconds(50));
                    continue;
                }
            } else if (stopping) {
                break;
            } else {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_cv.wait_for(lock, std::chrono::milliseconds(50));
                continue;
            }
        }

        if (m_connected.load()) {
            MoveQueuedToPending(now);
            SendDuePending(now);
            if (!m_connected.load()) {
                continue;
            }
            DrainIncoming(now);
        }

        std::unique_lock<std::mutex> lock(m_mutex);
        m_cv.wait_for(lock, std::chrono::milliseconds(stopping ? 20 : 50));
    }

    CloseSocket();
    m_connected.store(false);
}

} // namespace twow_voice
