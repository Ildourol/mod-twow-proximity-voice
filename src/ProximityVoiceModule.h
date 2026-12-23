#pragma once
// mod-twow-proximity-voice — server-authoritative proximity voice control module.
// Phase 02 Worker 01 — Turtle WoW Integrated Voice System (C++14-clean)
//
// Wires core hooks (WorldScript/PlayerScript/CommandScript) to AudienceRouter
// and RelayControlClient. Core headers are included only in the .cpp so this
// header stays lightweight for sibling modules and static-analysis tools.

#include "AudienceRouter.h"
#include "EmbeddedRelayServer.h"
#include "RelayControlClient.h"
#include "TicketExchangeServer.h"
#include "TwowVoice/VoiceProtocol.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class Player;
class ChatHandler;

namespace twow_voice {

struct ProximityVoiceConfig {
    bool enabled = true;
    float maxRangeYards = kDefaultMaxRangeYards; // hard-capped at 40.0
    bool worldChatAudio = false;
    std::string relayControlHost = "127.0.0.1";
    std::uint16_t relayControlPort = 9443;
    std::string relayControlSecretSpec = "env:TWOW_VOICE_CONTROL_SECRET";
    std::string relayControlSecret; // resolved from env only; never logged
    std::uint32_t realmId = 1;      // integer wire namespace id
    std::uint32_t worldserverId = 1; // integer wire namespace id
    std::string realmNamespace = "twow-realm"; // local ticket-scope string namespace
    bool allowRemoteRelayControl = false;
    std::string relayMediaHost = "127.0.0.1";
    std::uint16_t relayMediaPort = 3725;
    // Relay deployment mode:
    //   EmbeddedRelay=0 => Option A: external standalone twow-voice-relay
    //                      controlled over RelayControlHost:RelayControlPort.
    //   EmbeddedRelay=1 => Option B: self-contained EmbeddedRelayServer in
    //                      mangosd (single-process Linux / Windows 11 mode);
    //                      no RelayControlClient TCP and no control secret.
    bool embeddedRelay = true;
    std::string embeddedMediaBindHost = "0.0.0.0";
    std::uint16_t embeddedMediaBindPort = 9442;
    std::size_t embeddedMaxFanout = kMaxAudiencePerSpeaker; // clamped 1..64
    bool embeddedAllowCrossInstance = false;
    std::string ticketBindHost = "127.0.0.1";
    std::uint16_t ticketBindPort = 0; // 0 => ticket exchange disabled (default)
    bool ticketBindAllowRemote = false;
    std::uint32_t audienceRefreshMs = 500;
    std::uint32_t ticketTtlMs = 15000;
    std::uint32_t relayRefreshMs = 2000; // must stay well below relay maxTicketTtlMs (5000)
    std::uint32_t shutdownFlushMs = 500;
    std::size_t maxAudiencePerSpeaker = 64;
    AudienceMode defaultAudience = AudienceMode::Everyone;
    bool allowServerTtsWithoutOptIn = true;
    bool speakingIndicatorsEnabled = true;
    bool debugLogging = false;
};

struct ProximityVoiceStatus {
    bool enabled = false;
    bool started = false;
    bool relayConfigured = false;
    bool relayRunning = false;
    bool relayConnected = false;
    bool embeddedRelay = true;          // EmbeddedRelay=1 (Option B)
    bool embeddedRelayConfigured = false;
    bool embeddedRelayRunning = false;
    std::string embeddedMediaBindHost;
    std::uint16_t embeddedMediaBindPort = 0;
    std::size_t embeddedMaxFanout = 0;
    bool embeddedAllowCrossInstance = false;
    std::size_t embeddedRoutes = 0;
    std::uint64_t embeddedForwardedDatagrams = 0;
    std::uint64_t embeddedBadTag = 0;
    std::uint64_t embeddedReplayRejected = 0;
    bool ticketExchangeRunning = false;
    std::uint16_t ticketBindPort = 0;
    std::size_t activeTicketClaims = 0;
    std::uint64_t ticketClaimsRedeemed = 0;
    std::uint64_t ticketClaimsRejected = 0;
    bool dbPersistenceActive = false;
    float maxRangeYards = kDefaultMaxRangeYards;
    bool worldChatAudio = false;
    std::uint32_t realmId = 1;
    std::uint32_t worldserverId = 1;
    std::string realmNamespace;
    std::size_t trackedPlayers = 0;
    std::size_t activeRoutes = 0;
    std::size_t activeTickets = 0;
    std::size_t activeBans = 0;
    std::size_t pendingRelayRevokes = 0;
    std::uint64_t totalRoutesMinted = 0;
    std::uint64_t totalTicketsMinted = 0;
    std::uint64_t relaySent = 0;
    std::uint64_t relayAcked = 0;
    std::uint64_t relayDropped = 0;
    std::uint64_t relayRejected = 0;
    std::string lastError;
};

class ProximityVoiceManager {
public:
    static ProximityVoiceManager& Instance();

    void Startup();
    void Shutdown();
    // Config reload path (WORLDHOOK_ON_AFTER_CONFIG_LOAD reload=true): stops
    // the active relay/control workers cleanly and restarts in the newly
    // configured mode (Enabled=0 off, EmbeddedRelay=1 Option B, 0 Option A).
    void Reload();
    void Update(std::uint32_t diffMs);

    void OnPlayerLogin(Player* player);
    void OnPlayerBeforeLogout(Player* player);
    void OnPlayerLogout(Player* player);
    void OnPlayerMapChanged(Player* player);

    bool HandleVoiceCommand(ChatHandler* handler, const std::string& arguments);
    ProximityVoiceStatus GetStatus() const;

    // Read-only accessors useful to sibling modules / diagnostics.
    bool IsEnabled() const;
    std::string RealmNamespace() const;
    std::uint32_t RealmId() const;
    std::uint32_t WorldserverId() const;
    bool GetPlayerTicket(std::uint64_t playerGuid, VoiceTicket& outTicket) const;
    // Returns opaque V1|TCAP addon metadata only (never mediaKey/routingKey).
    bool GetPlayerTicketClaimMetadata(std::uint64_t playerGuid, std::string& outMetadata);

private:
    ProximityVoiceManager();
    ~ProximityVoiceManager();
    ProximityVoiceManager(const ProximityVoiceManager&) = delete;
    ProximityVoiceManager& operator=(const ProximityVoiceManager&) = delete;

    struct SpatialSentState {
        float distYd = 0.0f;
        float bearingRad = 0.0f;
        std::uint64_t lastSentMs = 0;
    };

    struct TrackedPlayer {
        std::uint64_t guid = 0;
        std::uint32_t accountId = 0;
        std::uint32_t mapId = 0;
        std::uint32_t instanceId = 0;
        std::uint64_t routeId = 0;
        std::uint64_t tokenId = 0;
        std::uint64_t audienceEpoch = 0;
        std::uint64_t ticketExpiresAtMs = 0; // wall-clock epoch ms (matches VoiceTicket)
        std::uint64_t lastRelayPushMs = 0;   // monotonic ms (refresh pacing)
        std::string playerName;
        // Per-listener spatial state: speaker routeId -> last sent {dist,bearing,time}.
        // Cleared on logout, map change, revocation, or audience removal.
        std::unordered_map<std::uint64_t, SpatialSentState> spatialSent;
        // Speaker routeIds whose V1|TALKER metadata was already sent to this listener.
        // Cleared on logout, map change, revocation, audience drop, or config toggle off.
        std::unordered_set<std::uint64_t> talkerMetaSent;
    };

    struct ActivePlayerEntry {
        Player* player = nullptr;
        PlayerVoiceView view;
        std::string playerName;
    };

    void LoadConfigLocked();
    bool ResolveSecretLocked(const std::string& spec, std::string& outSecret, std::string& outError) const;
    bool CheckDatabaseSchemaLocked(std::string& outError) const;
    bool LoadDatabaseStateLocked();
    AccountVoicePrefs DefaultPrefsLocked() const;

    void RevokeTrackedLocked(std::uint64_t guid, const std::string& reason);
    void QueueRevokeLocked(const RelayRevokeCommand& command);
    void FlushPendingRevokesLocked();
    void ApplyEmbeddedRevokeLocked(const RelayRevokeCommand& command);

    void PruneAndTrackLocked(std::uint64_t nowMonoMs);
    void RefreshAudienceLocked(std::uint64_t nowMonoMs, std::uint64_t nowWallMs);
    void RefreshSpatialAudienceLocked(const std::vector<ActivePlayerEntry>& active,
                                      const std::vector<RouteUpdate>& updates,
                                      std::uint64_t nowMonoMs);
    void UpdateRelayStatusLocked();

    static std::uint64_t MonoNowMs();
    static std::uint64_t WallNowMs();

    mutable std::mutex m_mutex;
    ProximityVoiceConfig m_config;
    AudienceRouter m_router;
    RelayControlClient m_relay;
    EmbeddedRelayServer m_embedded;
    TicketExchangeServer m_ticketExchange;
    bool m_started;
    bool m_relayConfigured;
    bool m_embeddedConfigured;
    std::uint64_t m_ttsBusToken; // ServerAudioBus owner token (0 = not claimed)
    bool m_dbPersistenceActive;
    bool m_dirty;
    std::uint32_t m_refreshAccumMs;
    std::string m_lastError;
    std::uint64_t m_lastRelayRejected;

    std::unordered_map<std::uint64_t, TrackedPlayer> m_tracked;
    std::deque<RelayRevokeCommand> m_pendingRelayRevokes;
    std::string m_lastEmbeddedRouteError;
    std::uint64_t m_totalRoutesMinted;
    std::uint64_t m_totalTicketsMinted;
    std::size_t m_spatialTickCursor;
};

} // namespace twow_voice

// Core module loader function (name is sanitized from "mod-twow-proximity-voice").
void Addmod_twow_proximity_voiceScripts();
