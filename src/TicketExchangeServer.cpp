// Authenticated loopback/private Ticket Exchange side-channel for
// mod-twow-proximity-voice (TH-02 / KI-01, C++14-clean).
//
// This translation unit owns only the optional TCP worker/lifecycle. Claim
// minting/HMAC verification and protocol helpers live inline in
// TicketExchangeServer.h so the standalone proximity unit test can exercise
// claim lifecycle without linking socket server code.

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif
typedef SOCKET twow_ticket_socket_t;
typedef int twow_ticket_socklen_t;
static const twow_ticket_socket_t kTicketInvalidSocket = INVALID_SOCKET;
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
typedef int twow_ticket_socket_t;
typedef socklen_t twow_ticket_socklen_t;
static const twow_ticket_socket_t kTicketInvalidSocket = -1;
#endif

#include "TicketExchangeServer.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

namespace twow_voice {

namespace {

void BuildErrorResponse(const char* code, std::string& outResponse) {
    outResponse.clear();
    outResponse.append("V1|TERR|");
    outResponse.append(code ? code : "internal");
    outResponse.push_back('\n');
}

#ifdef _WIN32
int LastTicketSocketError() { return WSAGetLastError(); }
bool IsTicketWouldBlock(int err) { return err == WSAEWOULDBLOCK; }
#else
int LastTicketSocketError() { return errno; }
bool IsTicketWouldBlock(int err) { return err == EAGAIN || err == EWOULDBLOCK; }
#endif

bool SetTicketSocketNonBlocking(twow_ticket_socket_t sock) {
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

void CloseTicketSocket(twow_ticket_socket_t sock) {
    if (sock == kTicketInvalidSocket) {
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

TicketExchangeServer::TicketExchangeServer()
    : m_mutex(),
      m_config(),
      m_configured(false),
      m_running(false),
      m_stopRequested(false),
      m_wsaStarted(false),
      m_worker(),
      m_listenSocket(static_cast<std::intptr_t>(kTicketInvalidSocket)),
      m_connectionsAccepted(0),
      m_requestsServed(0),
      m_requestsRejected(0),
      m_bytesRejected(0),
      m_registry() {}

TicketExchangeServer::~TicketExchangeServer() {
    Stop();
}

bool TicketExchangeServer::Configure(const TicketExchangeConfig& config, std::string& outError) {
    outError.clear();
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_running.load()) {
        outError = "cannot reconfigure a running ticket exchange server";
        return false;
    }
    if (config.bindPort == 0) {
        outError = "TicketBindPort is disabled (0)";
        return false;
    }
    if (!ticket_exchange_detail::IsSafeHostToken(config.bindHost)) {
        outError = "TicketBindHost is empty or contains invalid characters";
        return false;
    }
    if (!config.allowRemoteBind && !IsLoopbackOrPrivateHost(config.bindHost)) {
        outError = "TicketBindHost must be loopback or private unless TicketBindAllowRemote=1";
        return false;
    }
    if (!ticket_exchange_detail::IsSafeHostToken(config.relayHost)) {
        outError = "RelayMediaHost is empty or contains invalid characters";
        return false;
    }
    if (config.relayPort == 0) {
        outError = "RelayMediaPort must be non-zero";
        return false;
    }
    if (config.realmId == 0) {
        outError = "RealmId must be non-zero";
        return false;
    }

    TicketExchangeConfig normalized = config;
    normalized.claimTtlMs = ticket_exchange_detail::ClampClaimTtl(
        config.claimTtlMs == 0 ? kTicketClaimDefaultTtlMs : config.claimTtlMs);
    if (normalized.maxClaims == 0) {
        normalized.maxClaims = 1u;
    }
    if (normalized.maxConnections == 0) {
        normalized.maxConnections = 1u;
    }
    if (normalized.maxConnections > kTicketExchangeMaxConnections) {
        normalized.maxConnections = kTicketExchangeMaxConnections;
    }
    normalized.ioTimeoutMs =
        std::max<std::uint32_t>(100u, std::min<std::uint32_t>(config.ioTimeoutMs, 30000u));
    normalized.pollIntervalMs =
        std::max<std::uint32_t>(10u, std::min<std::uint32_t>(config.pollIntervalMs, 1000u));

    m_config = normalized;
    m_configured = true;
    m_connectionsAccepted.store(0);
    m_requestsServed.store(0);
    m_requestsRejected.store(0);
    m_bytesRejected.store(0);
    m_registry.ConfigureLimits(normalized.maxClaims, normalized.claimTtlMs);
    m_registry.Clear();
    return true;
}

bool TicketExchangeServer::CreateListenSocket(std::string& outError) {
    outError.clear();
    CloseListenSocket();

    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    char portStr[16];
    std::snprintf(portStr, sizeof(portStr), "%u", static_cast<unsigned>(m_config.bindPort));
    struct addrinfo* results = nullptr;
    if (getaddrinfo(m_config.bindHost.c_str(), portStr, &hints, &results) != 0) {
        outError = "unable to resolve TicketBindHost";
        return false;
    }

    twow_ticket_socket_t bound = kTicketInvalidSocket;
    for (struct addrinfo* ai = results;
         ai != nullptr && bound == kTicketInvalidSocket; ai = ai->ai_next) {
        const twow_ticket_socket_t sock = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (sock == kTicketInvalidSocket) {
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
            CloseTicketSocket(sock);
            continue;
        }
        if (listen(sock, 8) != 0) {
            CloseTicketSocket(sock);
            continue;
        }
        if (!SetTicketSocketNonBlocking(sock)) {
            CloseTicketSocket(sock);
            continue;
        }
        bound = sock;
    }
    freeaddrinfo(results);
    if (bound == kTicketInvalidSocket) {
        outError = "unable to bind TicketBindHost:TicketBindPort";
        return false;
    }
    m_listenSocket = static_cast<std::intptr_t>(bound);
    return true;
}

void TicketExchangeServer::CloseListenSocket() {
    if (m_listenSocket != static_cast<std::intptr_t>(kTicketInvalidSocket)) {
        CloseTicketSocket(static_cast<twow_ticket_socket_t>(m_listenSocket));
        m_listenSocket = static_cast<std::intptr_t>(kTicketInvalidSocket);
    }
}

bool TicketExchangeServer::Start() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_running.load()) {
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
    std::string error;
    if (!CreateListenSocket(error)) {
#ifdef _WIN32
        if (m_wsaStarted) {
            WSACleanup();
            m_wsaStarted = false;
        }
#endif
        return false;
    }
    m_stopRequested.store(false);
    m_running.store(true);
    try {
        m_worker = std::thread(&TicketExchangeServer::WorkerLoop, this);
    } catch (...) {
        m_running.store(false);
        CloseListenSocket();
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

void TicketExchangeServer::Stop() {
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
        CloseListenSocket();
        m_running.store(false);
        m_configured = false;
#ifdef _WIN32
        if (m_wsaStarted) {
            WSACleanup();
            m_wsaStarted = false;
        }
#endif
    }
    m_registry.Clear();
}

bool TicketExchangeServer::IsConfigured() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_configured;
}

bool TicketExchangeServer::IsRunning() const {
    return m_running.load();
}

TicketExchangeConfig TicketExchangeServer::GetConfig() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_config;
}

bool TicketExchangeServer::IssueClaimMetadata(const VoiceTicket& ticket,
                                              std::uint32_t accountId,
                                              std::uint64_t playerGuid,
                                              std::uint32_t realmId,
                                              std::uint64_t nowMs,
                                              std::string& outMetadata,
                                              std::uint32_t ttlMs,
                                              std::string* outError) {
    outMetadata.clear();
    if (outError != nullptr) {
        outError->clear();
    }
    TicketExchangeConfig cfg;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_configured) {
            if (outError != nullptr) {
                *outError = "ticket exchange server is not configured/enabled";
            }
            return false;
        }
        cfg = m_config;
    }
    std::string claimId;
    std::string claimTokenHex;
    TicketClaimStatus status = TicketClaimStatus::Ok;
    if (!m_registry.IssueClaim(ticket, accountId, playerGuid, realmId, nowMs, ttlMs,
                               claimId, claimTokenHex, &status)) {
        if (outError != nullptr) {
            *outError = TicketClaimStatusName(status);
        }
        return false;
    }
    if (!BuildClaimMetadata(cfg, claimId, claimTokenHex, outMetadata)) {
        m_registry.RevokeClaim(claimId);
        ticket_exchange_detail::WipeString(claimId);
        ticket_exchange_detail::WipeString(claimTokenHex);
        outMetadata.clear();
        if (outError != nullptr) {
            *outError = "unable to build bounded TCAP metadata";
        }
        return false;
    }
    ticket_exchange_detail::WipeString(claimId);
    ticket_exchange_detail::WipeString(claimTokenHex);
    return true;
}

std::size_t TicketExchangeServer::RevokeClaim(const std::string& claimId) {
    return m_registry.RevokeClaim(claimId);
}

std::size_t TicketExchangeServer::RevokeClaimsForPlayer(std::uint64_t playerGuid) {
    return m_registry.RevokeClaimsForPlayer(playerGuid);
}

std::size_t TicketExchangeServer::RevokeClaimsForTicket(std::uint64_t ticketTokenId) {
    return m_registry.RevokeClaimsForTicket(ticketTokenId);
}

std::size_t TicketExchangeServer::SweepExpired(std::uint64_t nowMs) {
    return m_registry.SweepExpired(nowMs);
}

void TicketExchangeServer::ClearClaims() {
    m_registry.Clear();
}

std::size_t TicketExchangeServer::ActiveClaimCount() const {
    return m_registry.ActiveClaimCount();
}

TicketExchangeStats TicketExchangeServer::GetStats() const {
    TicketExchangeStats stats;
    stats.running = m_running.load();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        stats.bindPort = m_config.bindPort;
    }
    stats.connectionsAccepted = m_connectionsAccepted.load();
    stats.requestsServed = m_requestsServed.load();
    stats.requestsRejected = m_requestsRejected.load();
    stats.bytesRejected = m_bytesRejected.load();
    const TicketClaimStats claimStats = m_registry.GetStats();
    stats.claimsIssued = claimStats.issued;
    stats.claimsRedeemed = claimStats.redeemed;
    stats.claimsRejected = claimStats.rejected;
    stats.claimsExpired = claimStats.expired;
    stats.claimsRevoked = claimStats.revoked;
    stats.activeClaims = claimStats.active;
    return stats;
}

std::uint64_t TicketExchangeServer::SteadyNowMs() {
    const std::chrono::steady_clock::duration d =
        std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(d).count());
}

std::uint64_t TicketExchangeServer::WallNowMs() {
    const std::chrono::system_clock::duration d =
        std::chrono::system_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(d).count());
}

void TicketExchangeServer::HandleRequestLine(const std::string& line, std::string& outResponse) {
    outResponse.clear();
    std::string claimId;
    std::string claimTokenHex;
    if (!ParseClaimRequestLine(line, claimId, claimTokenHex)) {
        ++m_requestsRejected;
        BuildErrorResponse("malformed", outResponse);
        return;
    }
    VoiceTicket ticket;
    TicketClaimStatus status = TicketClaimStatus::Ok;
    const bool ok = m_registry.RedeemClaim(claimId, claimTokenHex, WallNowMs(),
                                           ticket, &status, nullptr);
    ticket_exchange_detail::WipeString(claimId);
    ticket_exchange_detail::WipeString(claimTokenHex);
    if (!ok) {
        ++m_requestsRejected;
        ticket_exchange_detail::WipeTicketKeys(ticket);
        BuildErrorResponse(TicketClaimStatusName(status), outResponse);
        return;
    }
    if (!BuildTicketResponse(ticket, outResponse)) {
        ++m_requestsRejected;
        ticket_exchange_detail::WipeTicketKeys(ticket);
        outResponse.clear();
        BuildErrorResponse("payload_too_large", outResponse);
        return;
    }
    ticket_exchange_detail::WipeTicketKeys(ticket);
    ++m_requestsServed;
}

void TicketExchangeServer::WorkerLoop() {
    TicketExchangeConfig cfg;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        cfg = m_config;
    }
    const twow_ticket_socket_t listenSock =
        static_cast<twow_ticket_socket_t>(m_listenSocket);
    if (listenSock == kTicketInvalidSocket) {
        m_running.store(false);
        return;
    }

    struct Conn {
        twow_ticket_socket_t sock;
        std::string inBuf;
        std::string outBuf;
        std::size_t outSent;
        bool requestDone;
        std::uint64_t acceptedMs;

        Conn()
            : sock(kTicketInvalidSocket), inBuf(), outBuf(), outSent(0),
              requestDone(false), acceptedMs(0) {}
    };
    std::vector<Conn> conns;

    const auto resetConn = [](Conn& conn) {
        ticket_exchange_detail::WipeString(conn.inBuf);
        ticket_exchange_detail::WipeString(conn.outBuf);
        if (conn.sock != kTicketInvalidSocket) {
            CloseTicketSocket(conn.sock);
            conn.sock = kTicketInvalidSocket;
        }
        conn.outSent = 0;
    };
    const auto setErrorAndFinish = [&](Conn& conn, const char* code, bool tooLarge) {
        if (tooLarge) {
            ++m_bytesRejected;
        }
        ++m_requestsRejected;
        ticket_exchange_detail::WipeString(conn.inBuf);
        BuildErrorResponse(code, conn.outBuf);
        conn.outSent = 0;
        conn.requestDone = true;
    };
    const auto tryWrite = [&](Conn& conn) -> bool {
        while (conn.outSent < conn.outBuf.size()) {
            const std::size_t remaining = conn.outBuf.size() - conn.outSent;
            const int chunk = static_cast<int>(std::min<std::size_t>(remaining, 4096u));
            int flags = 0;
#ifdef MSG_NOSIGNAL
            flags |= MSG_NOSIGNAL;
#endif
            const int n = static_cast<int>(send(
                conn.sock, conn.outBuf.data() + conn.outSent, chunk, flags));
            if (n > 0) {
                conn.outSent += static_cast<std::size_t>(n);
                continue;
            }
            const int err = LastTicketSocketError();
            if (n < 0 && IsTicketWouldBlock(err)) {
                return true;
            }
            return false;
        }
        return true;
    };

    while (!m_stopRequested.load()) {
        const std::uint64_t now = SteadyNowMs();
        for (std::size_t i = 0; i < conns.size(); ++i) {
            if (conns[i].sock != kTicketInvalidSocket &&
                now - conns[i].acceptedMs > static_cast<std::uint64_t>(cfg.ioTimeoutMs)) {
                resetConn(conns[i]);
                ++m_requestsRejected;
            }
        }

        fd_set readSet;
        fd_set writeSet;
        FD_ZERO(&readSet);
        FD_ZERO(&writeSet);
        FD_SET(listenSock, &readSet);
        twow_ticket_socket_t maxSock = listenSock;
        for (std::size_t i = 0; i < conns.size(); ++i) {
            Conn& conn = conns[i];
            if (conn.sock == kTicketInvalidSocket) {
                continue;
            }
            if (!conn.requestDone) {
                FD_SET(conn.sock, &readSet);
            }
            if (conn.outSent < conn.outBuf.size()) {
                FD_SET(conn.sock, &writeSet);
            }
            if (conn.sock > maxSock) {
                maxSock = conn.sock;
            }
        }
        struct timeval tv;
        tv.tv_sec = static_cast<long>(cfg.pollIntervalMs / 1000u);
        tv.tv_usec = static_cast<long>((cfg.pollIntervalMs % 1000u) * 1000u);
        const int ready = select(static_cast<int>(maxSock + 1),
                                 &readSet, &writeSet, nullptr, &tv);
        if (ready > 0) {
            if (FD_ISSET(listenSock, &readSet)) {
                for (;;) {
                    struct sockaddr_storage addr;
                    twow_ticket_socklen_t addrLen =
                        static_cast<twow_ticket_socklen_t>(sizeof(addr));
                    const twow_ticket_socket_t client = accept(
                        listenSock, reinterpret_cast<struct sockaddr*>(&addr), &addrLen);
                    if (client == kTicketInvalidSocket) {
                        break;
                    }
                    if (conns.size() >= cfg.maxConnections) {
                        CloseTicketSocket(client);
                        ++m_requestsRejected;
                        continue;
                    }
                    if (!SetTicketSocketNonBlocking(client)) {
                        CloseTicketSocket(client);
                        ++m_requestsRejected;
                        continue;
                    }
                    int one = 1;
                    setsockopt(client, IPPROTO_TCP, TCP_NODELAY,
                               reinterpret_cast<const char*>(&one),
                               static_cast<int>(sizeof(one)));
                    Conn newConn;
                    newConn.sock = client;
                    newConn.acceptedMs = now;
                    conns.push_back(newConn);
                    ++m_connectionsAccepted;
                }
            }

            for (std::size_t i = 0; i < conns.size(); ++i) {
                Conn& conn = conns[i];
                if (conn.sock == kTicketInvalidSocket) {
                    continue;
                }
                if (!conn.requestDone && FD_ISSET(conn.sock, &readSet)) {
                    bool peerClosed = false;
                    bool handled = false;
                    for (;;) {
                        if (conn.inBuf.size() >= kTicketExchangeMaxRequestBytes) {
                            setErrorAndFinish(conn, "payload_too_large", true);
                            handled = true;
                            break;
                        }
                        const std::size_t remaining =
                            kTicketExchangeMaxRequestBytes - conn.inBuf.size();
                        char buffer[256];
                        const int want = static_cast<int>(
                            std::min<std::size_t>(sizeof(buffer), remaining));
                        const int n = static_cast<int>(recv(conn.sock, buffer, want, 0));
                        if (n > 0) {
                            conn.inBuf.append(buffer, static_cast<std::size_t>(n));
                            os_random::SecureZero(buffer, sizeof(buffer));
                            if (conn.inBuf.find('\n') != std::string::npos) {
                                break;
                            }
                            if (conn.inBuf.size() >= kTicketExchangeMaxRequestBytes) {
                                setErrorAndFinish(conn, "payload_too_large", true);
                                handled = true;
                                break;
                            }
                            continue;
                        }
                        os_random::SecureZero(buffer, sizeof(buffer));
                        if (n == 0) {
                            peerClosed = true;
                            break;
                        }
                        const int err = LastTicketSocketError();
                        if (IsTicketWouldBlock(err)) {
                            break;
                        }
                        peerClosed = true;
                        break;
                    }
                    if (handled) {
                        continue;
                    }
                    if (peerClosed) {
                        resetConn(conn);
                        ++m_requestsRejected;
                        continue;
                    }
                    const std::size_t newline = conn.inBuf.find('\n');
                    if (newline != std::string::npos) {
                        std::string line = conn.inBuf.substr(0, newline);
                        if (!line.empty() && line[line.size() - 1u] == '\r') {
                            line.erase(line.size() - 1u);
                        }
                        ticket_exchange_detail::WipeString(conn.inBuf);
                        if (line.size() > kTicketExchangeMaxRequestBytes) {
                            ticket_exchange_detail::WipeString(line);
                            setErrorAndFinish(conn, "payload_too_large", true);
                        } else {
                            HandleRequestLine(line, conn.outBuf);
                            ticket_exchange_detail::WipeString(line);
                            conn.outSent = 0;
                            conn.requestDone = true;
                        }
                    }
                }
            }
        }

        // Flush responses (including newly generated ones) without blocking.
        for (std::size_t i = 0; i < conns.size(); ++i) {
            Conn& conn = conns[i];
            if (conn.sock == kTicketInvalidSocket) {
                continue;
            }
            if (!conn.requestDone || conn.outSent >= conn.outBuf.size()) {
                continue;
            }
            if (!tryWrite(conn)) {
                resetConn(conn);
                continue;
            }
            if (conn.outSent >= conn.outBuf.size()) {
                resetConn(conn);
            }
        }

        for (std::size_t i = 0; i < conns.size();) {
            if (conns[i].sock == kTicketInvalidSocket) {
                conns.erase(conns.begin() + static_cast<std::ptrdiff_t>(i));
            } else {
                ++i;
            }
        }
    }

    for (std::size_t i = 0; i < conns.size(); ++i) {
        resetConn(conns[i]);
    }
    conns.clear();
    CloseListenSocket();
    m_running.store(false);
}

} // namespace twow_voice
