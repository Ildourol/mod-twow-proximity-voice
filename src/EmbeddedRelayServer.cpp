// Embedded in-process UDP proximity media relay for mod-twow-proximity-voice
// (Option B — single-process Linux / Windows 11 mangosd mode; C++14-clean).
//
// Socket/lifecycle worker only. Deterministic media parsing, HMAC routing-tag
// verification, replay window, rate limits, instance/audience isolation, and
// in-memory route state live header-inline in EmbeddedRelayServer.h so the
// standalone proximity unit test links without this translation unit.
//
// Sockets: exactly one UDP socket bound to EmbeddedMediaBindHost:EmbeddedMediaBindPort
// on a dedicated std::thread. No TCP control listener, no HTTP stats socket,
// no RelayControlClient, no OpenSSL, and no dependency on relay/ sources.

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "bcrypt.lib")
#endif
typedef SOCKET twow_embedded_socket_t;
typedef int twow_embedded_socklen_t;
static const twow_embedded_socket_t kEmbeddedInvalidSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
typedef int twow_embedded_socket_t;
typedef socklen_t twow_embedded_socklen_t;
static const twow_embedded_socket_t kEmbeddedInvalidSocket = -1;
#endif

#include "EmbeddedRelayServer.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <utility>

namespace twow_voice {

namespace {

void CloseEmbeddedSocket(twow_embedded_socket_t sock) {
    if (sock == kEmbeddedInvalidSocket) {
        return;
    }
#ifdef _WIN32
    closesocket(sock);
#else
    close(sock);
#endif
}

bool SetEmbeddedSocketNonBlocking(twow_embedded_socket_t sock) {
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

bool EmbeddedEndpointFromSockaddr(const sockaddr* sa, EmbeddedEndpoint& out) {
    if (sa == nullptr) {
        return false;
    }
    if (sa->sa_family == AF_INET) {
        const sockaddr_in* sin = reinterpret_cast<const sockaddr_in*>(sa);
        out = EmbeddedEndpoint();
        out.family = 4;
        std::memcpy(out.addr, &sin->sin_addr, 4u);
        out.port = ntohs(sin->sin_port);
        return true;
    }
    if (sa->sa_family == AF_INET6) {
        const sockaddr_in6* sin6 = reinterpret_cast<const sockaddr_in6*>(sa);
        out = EmbeddedEndpoint();
        out.family = 6;
        std::memcpy(out.addr, &sin6->sin6_addr, 16u);
        out.port = ntohs(sin6->sin6_port);
        return true;
    }
    return false;
}

bool EmbeddedEndpointToSockaddr(const EmbeddedEndpoint& ep, sockaddr_storage& ss, int& len) {
    std::memset(&ss, 0, sizeof(ss));
    if (ep.family == 4) {
        sockaddr_in* sin = reinterpret_cast<sockaddr_in*>(&ss);
        sin->sin_family = AF_INET;
        sin->sin_port = htons(ep.port);
        std::memcpy(&sin->sin_addr, ep.addr, 4u);
        len = static_cast<int>(sizeof(sockaddr_in));
        return true;
    }
    if (ep.family == 6) {
        sockaddr_in6* sin6 = reinterpret_cast<sockaddr_in6*>(&ss);
        sin6->sin6_family = AF_INET6;
        sin6->sin6_port = htons(ep.port);
        std::memcpy(&sin6->sin6_addr, ep.addr, 16u);
        len = static_cast<int>(sizeof(sockaddr_in6));
        return true;
    }
    return false;
}

#ifdef _WIN32
struct CachedAesGcmAlg {
    BCRYPT_ALG_HANDLE alg = nullptr;
    DWORD keyObjLen = 0;

    CachedAesGcmAlg() {
        BCRYPT_ALG_HANDLE handle = nullptr;
        if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&handle, BCRYPT_AES_ALGORITHM, nullptr, 0))) {
            return;
        }
        if (!BCRYPT_SUCCESS(BCryptSetProperty(
                handle, BCRYPT_CHAINING_MODE,
                reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                sizeof(BCRYPT_CHAIN_MODE_GCM), 0))) {
            BCryptCloseAlgorithmProvider(handle, 0);
            return;
        }
        DWORD objLen = 0;
        DWORD cb = 0;
        if (!BCRYPT_SUCCESS(BCryptGetProperty(handle, BCRYPT_OBJECT_LENGTH,
                                              reinterpret_cast<PUCHAR>(&objLen),
                                              sizeof(objLen), &cb, 0))) {
            BCryptCloseAlgorithmProvider(handle, 0);
            return;
        }
        alg = handle;
        keyObjLen = objLen;
    }

    ~CachedAesGcmAlg() {
        if (alg != nullptr) {
            BCryptCloseAlgorithmProvider(alg, 0);
            alg = nullptr;
        }
    }

    CachedAesGcmAlg(const CachedAesGcmAlg&) = delete;
    CachedAesGcmAlg& operator=(const CachedAesGcmAlg&) = delete;

    bool IsValid() const { return alg != nullptr; }
};

const CachedAesGcmAlg& GetCachedAesGcmAlg() {
    static const CachedAesGcmAlg instance;
    return instance;
}
#endif

bool OsAesGcmEncrypt(const std::uint8_t key[32],
                     const std::uint8_t iv[12],
                     const std::uint8_t* aad,
                     std::size_t aadLen,
                     const std::uint8_t* plaintext,
                     std::size_t plaintextLen,
                     std::vector<std::uint8_t>& outCiphertextAndTag) {
    outCiphertextAndTag.clear();
#ifdef _WIN32
    const CachedAesGcmAlg& cached = GetCachedAesGcmAlg();
    if (!cached.IsValid()) {
        return false;
    }
    BCRYPT_KEY_HANDLE keyHandle = nullptr;
    std::vector<std::uint8_t> keyObj(cached.keyObjLen == 0 ? 1u : cached.keyObjLen, 0);
    if (!BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(
            cached.alg, &keyHandle, keyObj.data(), static_cast<ULONG>(keyObj.size()),
            const_cast<PUCHAR>(key), 32u, 0))) {
        return false;
    }
    std::uint8_t tag[16] = {0};
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = const_cast<PUCHAR>(iv);
    info.cbNonce = 12u;
    info.pbAuthData = (aadLen > 0u) ? const_cast<PUCHAR>(aad) : nullptr;
    info.cbAuthData = static_cast<ULONG>(aadLen);
    info.pbTag = tag;
    info.cbTag = sizeof(tag);

    outCiphertextAndTag.resize(plaintextLen + sizeof(tag));
    ULONG outBytes = 0;
    // CNG GCM rejects null input/output pointers even when the byte count is
    // zero; pass a valid 1-byte stack dummy buffer for empty plaintext.
    std::uint8_t emptyDummy[1] = {0};
    PUCHAR inPtr = (plaintextLen > 0u) ? const_cast<PUCHAR>(plaintext) : emptyDummy;
    PUCHAR outPtr = (plaintextLen > 0u) ? outCiphertextAndTag.data() : emptyDummy;
    const NTSTATUS status = BCryptEncrypt(
        keyHandle,
        inPtr,
        static_cast<ULONG>(plaintextLen),
        &info,
        nullptr,
        0,
        outPtr,
        static_cast<ULONG>(plaintextLen),
        &outBytes,
        0);
    BCryptDestroyKey(keyHandle);
    if (!BCRYPT_SUCCESS(status) || outBytes != plaintextLen) {
        outCiphertextAndTag.clear();
        return false;
    }
    std::memcpy(outCiphertextAndTag.data() + plaintextLen, tag, sizeof(tag));
    return true;
#else
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (ctx == nullptr) return false;
    bool ok = false;
    int len = 0;
    int ctLen = 0;
    outCiphertextAndTag.resize(plaintextLen + 16u);
    if (EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, 12, nullptr) == 1 &&
        EVP_EncryptInit_ex(ctx, nullptr, nullptr, key, iv) == 1 &&
        (aadLen == 0 || EVP_EncryptUpdate(ctx, nullptr, &len, aad, static_cast<int>(aadLen)) == 1) &&
        (plaintextLen == 0 || EVP_EncryptUpdate(ctx, outCiphertextAndTag.data(), &len, plaintext, static_cast<int>(plaintextLen)) == 1)) {
        ctLen = len;
        if (EVP_EncryptFinal_ex(ctx, outCiphertextAndTag.data() + ctLen, &len) == 1) {
            ctLen += len;
            if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, 16,
                                    outCiphertextAndTag.data() + ctLen) == 1) {
                outCiphertextAndTag.resize(static_cast<std::size_t>(ctLen) + 16u);
                ok = true;
            }
        }
    }
    EVP_CIPHER_CTX_free(ctx);
    if (!ok) outCiphertextAndTag.clear();
    return ok;
#endif
}

bool OsAesGcmDecrypt(const std::uint8_t key[32],
                     const std::uint8_t iv[12],
                     const std::uint8_t* aad,
                     std::size_t aadLen,
                     const std::uint8_t* ciphertextAndTag,
                     std::size_t len,
                     std::vector<std::uint8_t>& outPlaintext) {
    outPlaintext.clear();
    if (ciphertextAndTag == nullptr || len < 16u) {
        return false;
    }
    const std::size_t ctLen = len - 16u;
    const std::uint8_t* tag = ciphertextAndTag + ctLen;
#ifdef _WIN32
    const CachedAesGcmAlg& cached = GetCachedAesGcmAlg();
    if (!cached.IsValid()) {
        return false;
    }
    BCRYPT_KEY_HANDLE keyHandle = nullptr;
    std::vector<std::uint8_t> keyObj(cached.keyObjLen == 0 ? 1u : cached.keyObjLen, 0);
    if (!BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(
            cached.alg, &keyHandle, keyObj.data(), static_cast<ULONG>(keyObj.size()),
            const_cast<PUCHAR>(key), 32u, 0))) {
        return false;
    }
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = const_cast<PUCHAR>(iv);
    info.cbNonce = 12u;
    info.pbAuthData = (aadLen > 0u) ? const_cast<PUCHAR>(aad) : nullptr;
    info.cbAuthData = static_cast<ULONG>(aadLen);
    info.pbTag = const_cast<PUCHAR>(tag);
    info.cbTag = 16u;

    outPlaintext.resize(ctLen);
    ULONG outBytes = 0;
    // CNG GCM rejects null input/output pointers even when the byte count is
    // zero; pass a valid 1-byte stack dummy buffer for empty ciphertext.
    std::uint8_t emptyDummy[1] = {0};
    PUCHAR inPtr = (ctLen > 0u) ? const_cast<PUCHAR>(ciphertextAndTag) : emptyDummy;
    PUCHAR outPtr = (ctLen > 0u) ? outPlaintext.data() : emptyDummy;
    const NTSTATUS status = BCryptDecrypt(
        keyHandle,
        inPtr,
        static_cast<ULONG>(ctLen),
        &info,
        nullptr,
        0,
        outPtr,
        static_cast<ULONG>(ctLen),
        &outBytes,
        0);
    BCryptDestroyKey(keyHandle);
    if (!BCRYPT_SUCCESS(status) || outBytes != ctLen) {
        outPlaintext.clear();
        return false;
    }
    return true;
#else
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (ctx == nullptr) return false;
    bool ok = false;
    int decLen = 0;
    int ptLen = 0;
    outPlaintext.resize(ctLen);
    if (EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, 12, nullptr) == 1 &&
        EVP_DecryptInit_ex(ctx, nullptr, nullptr, key, iv) == 1 &&
        (aadLen == 0 || EVP_DecryptUpdate(ctx, nullptr, &decLen, aad, static_cast<int>(aadLen)) == 1) &&
        (ctLen == 0 || EVP_DecryptUpdate(ctx, outPlaintext.data(), &decLen, ciphertextAndTag, static_cast<int>(ctLen)) == 1)) {
        ptLen = decLen;
        std::uint8_t dummyFinalOut = 0;
        std::uint8_t* finalOutPtr = (ptLen == 0 && ctLen == 0) ? &dummyFinalOut : (outPlaintext.data() + ptLen);
        if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, 16, const_cast<std::uint8_t*>(tag)) == 1 &&
            EVP_DecryptFinal_ex(ctx, finalOutPtr, &decLen) == 1) {
            ptLen += decLen;
            outPlaintext.resize(static_cast<std::size_t>(ptLen));
            ok = true;
        }
    }
    EVP_CIPHER_CTX_free(ctx);
    if (!ok) outPlaintext.clear();
    return ok;
#endif
}

} // namespace

EmbeddedRelayServer::EmbeddedRelayServer()
    : m_mutex(),
      m_sendMutex(),
      m_config(),
      m_core(),
      m_configured(false),
      m_wsaStarted(false),
      m_running(false),
      m_stopRequested(false),
      m_worker(),
      m_socket(static_cast<std::intptr_t>(kEmbeddedInvalidSocket)),
      m_boundPort(0) {
    m_core.SetCryptoHooks(&OsAesGcmEncrypt, &OsAesGcmDecrypt);
}

EmbeddedRelayServer::~EmbeddedRelayServer() {
    Stop();
}

bool EmbeddedRelayServer::Configure(const EmbeddedRelayConfig& config, std::string& outError) {
    outError.clear();
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_running.load()) {
        outError = "cannot reconfigure a running embedded relay server";
        return false;
    }
    if (!ticket_exchange_detail::IsSafeHostToken(config.bindHost)) {
        outError = "EmbeddedMediaBindHost is empty or contains invalid characters";
        return false;
    }
    if (config.bindPort == 0) {
        outError = "EmbeddedMediaBindPort must be in 1..65535";
        return false;
    }
    EmbeddedRelayConfig normalized = config;
    embedded_relay_detail::NormalizeConfig(normalized);
    m_config = normalized;
    m_configured = true;
    m_boundPort = normalized.bindPort;
    m_core.Configure(normalized);
    return true;
}

bool EmbeddedRelayServer::Start() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_running.load()) {
        return true;
    }
    if (!m_configured) {
        return false;
    }
    std::string error;
    if (!BindSocket(error)) {
        return false;
    }
    m_stopRequested.store(false);
    m_core.Configure(m_config);
    m_running.store(true);
    try {
        m_worker = std::thread(&EmbeddedRelayServer::WorkerLoop, this);
    } catch (...) {
        m_running.store(false);
        CloseSocketLocked();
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

void EmbeddedRelayServer::Stop() {
    std::thread worker;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stopRequested.store(true);
        if (m_worker.joinable()) {
            worker = std::move(m_worker);
        }
    }
    if (worker.joinable()) {
        worker.join();
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        CloseSocketLocked();
        m_running.store(false);
        m_configured = false;
        m_boundPort = 0;
#ifdef _WIN32
        if (m_wsaStarted) {
            WSACleanup();
            m_wsaStarted = false;
        }
#endif
    }
    m_stopRequested.store(false);
    m_core.Clear();
}

bool EmbeddedRelayServer::IsConfigured() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_configured;
}

bool EmbeddedRelayServer::IsRunning() const {
    return m_running.load();
}

std::uint16_t EmbeddedRelayServer::BoundPort() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_boundPort;
}

std::string EmbeddedRelayServer::BindAddress() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_config.bindHost;
}

bool EmbeddedRelayServer::ApplyRouteSet(const EmbeddedRelayRouteSet& route, std::uint64_t nowMs,
                                        std::string* outError) {
    return m_core.ApplyRouteSet(route, nowMs, outError);
}

bool EmbeddedRelayServer::DeleteRoute(std::uint64_t routeId, std::uint32_t realmId,
                                      std::uint32_t worldserverId, bool* outRemoved,
                                      std::string* outError) {
    return m_core.DeleteRoute(routeId, realmId, worldserverId, outRemoved, outError);
}

std::size_t EmbeddedRelayServer::RevokeAllRoutes(std::uint32_t realmId,
                                                 std::uint32_t worldserverId) {
    return m_core.RevokeAllRoutes(realmId, worldserverId);
}

void EmbeddedRelayServer::ExpireRoutes(std::uint64_t nowMs) {
    m_core.ExpireRoutes(nowMs);
}

EmbeddedRelayStats EmbeddedRelayServer::GetStats() const {
    return m_core.GetStats();
}

std::size_t EmbeddedRelayServer::ActiveRouteCount() const {
    return m_core.ActiveRouteCount();
}

std::size_t EmbeddedRelayServer::BoundRouteCount() const {
    return m_core.BoundRouteCount();
}

void EmbeddedRelayServer::RecordSendError() {
    m_core.RecordSendError();
}

void EmbeddedRelayServer::SetClientSttCallback(EmbeddedClientSttFn callback) {
    m_core.SetClientSttCallback(callback);
}

bool EmbeddedRelayServer::SendServerTtsOpus(std::uint64_t playerGuid,
                                            std::uint16_t flags,
                                            const std::uint8_t* opus,
                                            std::size_t opusLen) {
    if (!m_running.load()) {
        return false;
    }
    EmbeddedOutboundDatagram dg;
    if (!m_core.BuildServerTtsDatagram(playerGuid, flags, opus, opusLen, WallNowMs(), dg)) {
        return false;
    }
    sockaddr_storage dstSs;
    int dstLen = 0;
    if (!EmbeddedEndpointToSockaddr(dg.dst, dstSs, dstLen)) {
        return false;
    }
    std::lock_guard<std::mutex> sendLock(m_sendMutex);
    const twow_embedded_socket_t sock = static_cast<twow_embedded_socket_t>(m_socket);
    if (sock == kEmbeddedInvalidSocket) {
        return false;
    }
    const int sent = static_cast<int>(
        sendto(sock, reinterpret_cast<const char*>(dg.data.data()),
               static_cast<int>(dg.data.size()), 0,
               reinterpret_cast<const sockaddr*>(&dstSs),
               static_cast<twow_embedded_socklen_t>(dstLen)));
    if (sent < 0) {
        m_core.RecordSendError();
        return false;
    }
    return true;
}

std::uint64_t EmbeddedRelayServer::WallNowMs() {
    const std::chrono::system_clock::duration d =
        std::chrono::system_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(d).count());
}

bool EmbeddedRelayServer::BindSocket(std::string& outError) {
    outError.clear();
    CloseSocketLocked();
#ifdef _WIN32
    if (!m_wsaStarted) {
        WSADATA wsaData;
        if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
            outError = "WSAStartup failed";
            return false;
        }
        m_wsaStarted = true;
    }
#endif
    char portStr[16];
    std::snprintf(portStr, sizeof(portStr), "%u",
                  static_cast<unsigned>(m_config.bindPort));
    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;
    hints.ai_flags = AI_PASSIVE;
    struct addrinfo* results = nullptr;
    if (getaddrinfo(m_config.bindHost.c_str(), portStr, &hints, &results) != 0 ||
        results == nullptr) {
        outError = "cannot resolve EmbeddedMediaBindHost: " + m_config.bindHost;
#ifdef _WIN32
        if (m_wsaStarted) {
            WSACleanup();
            m_wsaStarted = false;
        }
#endif
        return false;
    }

    twow_embedded_socket_t bound = kEmbeddedInvalidSocket;
    std::uint16_t boundPort = m_config.bindPort;
    for (struct addrinfo* ai = results;
         ai != nullptr && bound == kEmbeddedInvalidSocket; ai = ai->ai_next) {
        const twow_embedded_socket_t sock = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (sock == kEmbeddedInvalidSocket) {
            continue;
        }
        int one = 1;
#ifdef _WIN32
#ifdef SO_EXCLUSIVEADDRUSE
        // Windows: exclusive address use fails closed on duplicate bind
        // instead of allowing another process to share/hijack the port.
        setsockopt(sock, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                   reinterpret_cast<const char*>(&one), static_cast<int>(sizeof(one)));
#endif
#else
        setsockopt(sock, SOL_SOCKET, SO_REUSEADDR,
                   reinterpret_cast<const char*>(&one), static_cast<int>(sizeof(one)));
#endif
#ifdef IPV6_V6ONLY
        if (ai->ai_family == AF_INET6) {
            setsockopt(sock, IPPROTO_IPV6, IPV6_V6ONLY,
                       reinterpret_cast<const char*>(&one), static_cast<int>(sizeof(one)));
        }
#endif
        if (bind(sock, ai->ai_addr, static_cast<int>(ai->ai_addrlen)) != 0) {
            CloseEmbeddedSocket(sock);
            continue;
        }
        sockaddr_storage ss;
        std::memset(&ss, 0, sizeof(ss));
        twow_embedded_socklen_t slen = static_cast<twow_embedded_socklen_t>(sizeof(ss));
        if (getsockname(sock, reinterpret_cast<sockaddr*>(&ss), &slen) != 0 ||
            !SetEmbeddedSocketNonBlocking(sock)) {
            CloseEmbeddedSocket(sock);
            continue;
        }
        EmbeddedEndpoint local;
        if (EmbeddedEndpointFromSockaddr(reinterpret_cast<const sockaddr*>(&ss), local)) {
            boundPort = local.port;
        }
        bound = sock;
        break;
    }
    freeaddrinfo(results);
    if (bound == kEmbeddedInvalidSocket) {
        outError = "failed to bind UDP embedded media listener " +
                   m_config.bindHost + ":" + std::string(portStr);
#ifdef _WIN32
        if (m_wsaStarted) {
            WSACleanup();
            m_wsaStarted = false;
        }
#endif
        return false;
    }
    {
        std::lock_guard<std::mutex> sendLock(m_sendMutex);
        m_socket = static_cast<std::intptr_t>(bound);
    }
    m_boundPort = boundPort;
    return true;
}

void EmbeddedRelayServer::CloseSocketLocked() {
    std::lock_guard<std::mutex> sendLock(m_sendMutex);
    if (m_socket != static_cast<std::intptr_t>(kEmbeddedInvalidSocket)) {
        CloseEmbeddedSocket(static_cast<twow_embedded_socket_t>(m_socket));
        m_socket = static_cast<std::intptr_t>(kEmbeddedInvalidSocket);
    }
}

void EmbeddedRelayServer::WorkerLoop() {
    // Bound each UDP receive/drain pass so a continuous datagram flood cannot
    // pin the worker in the inner loop and starve Stop()/join. After at most
    // kMaxPacketsPerDrain datagrams the outer loop re-checks m_stopRequested.
    const std::size_t kMaxPacketsPerDrain = 64u;
    std::uint64_t lastExpireMs = WallNowMs();
    while (!m_stopRequested.load()) {
        twow_embedded_socket_t sock = kEmbeddedInvalidSocket;
        {
            std::lock_guard<std::mutex> sendLock(m_sendMutex);
            sock = static_cast<twow_embedded_socket_t>(m_socket);
        }
        if (sock == kEmbeddedInvalidSocket) {
            break;
        }
        fd_set readfds;
        FD_ZERO(&readfds);
        FD_SET(sock, &readfds);
        timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 100000; // 100 ms poll so Stop() joins promptly
#ifdef _WIN32
        const int nfds = 0;
#else
        const int nfds = static_cast<int>(sock) + 1;
#endif
        const int ready = select(nfds, &readfds, nullptr, nullptr, &tv);
        if (ready < 0) {
#ifndef _WIN32
            if (errno == EINTR) {
                continue;
            }
#endif
            break;
        }
        const std::uint64_t nowMs = WallNowMs();
        if (ready > 0 && FD_ISSET(sock, &readfds)) {
            for (std::size_t drained = 0; drained < kMaxPacketsPerDrain; ++drained) {
                if (m_stopRequested.load()) {
                    break;
                }
                sockaddr_storage ss;
                twow_embedded_socklen_t slen = static_cast<twow_embedded_socklen_t>(sizeof(ss));
                std::memset(&ss, 0, sizeof(ss));
                std::uint8_t buf[2048];
                const int n = static_cast<int>(
                    recvfrom(sock, reinterpret_cast<char*>(buf),
                             static_cast<int>(sizeof(buf)), 0,
                             reinterpret_cast<sockaddr*>(&ss), &slen));
                if (n < 0) {
                    break;
                }
                EmbeddedEndpoint src;
                if (!EmbeddedEndpointFromSockaddr(
                        reinterpret_cast<const sockaddr*>(&ss), src)) {
                    continue;
                }
                std::vector<EmbeddedOutboundDatagram> out;
                m_core.ProcessMediaDatagram(buf, static_cast<std::size_t>(n), src, nowMs, out);
                for (std::size_t i = 0; i < out.size(); ++i) {
                    sockaddr_storage dstSs;
                    int dstLen = 0;
                    if (!EmbeddedEndpointToSockaddr(out[i].dst, dstSs, dstLen)) {
                        continue;
                    }
                    const int sent = static_cast<int>(
                        sendto(sock, reinterpret_cast<const char*>(out[i].data.data()),
                               static_cast<int>(out[i].data.size()), 0,
                               reinterpret_cast<const sockaddr*>(&dstSs),
                               static_cast<twow_embedded_socklen_t>(dstLen)));
                    if (sent < 0) {
                        m_core.RecordSendError();
                    }
                }
            }
        }
        if (nowMs >= lastExpireMs + 500ULL) {
            m_core.ExpireRoutes(nowMs);
            lastExpireMs = nowMs;
        }
    }
    m_running.store(false);
}

} // namespace twow_voice
