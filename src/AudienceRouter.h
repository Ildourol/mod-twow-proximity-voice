#pragma once
// Server-authoritative proximity audience routing and scoped voice ticket minting.
// Phase 02 Worker 01 — Turtle WoW Integrated Voice System (C++14-clean)
//
// This file deliberately has NO dependency on Ildourol/core headers so that the
// routing/ticket rules can be unit-tested standalone and reused by sibling
// modules. ProximityVoiceModule.cpp adapts live Player/WorldSession objects into
// PlayerVoiceView/AudienceRelation snapshots on the world thread.
//
// Security invariants:
//  - Client-supplied coordinates are never accepted. Positions come only from
//    server-side Player state via PlayerVoiceView.
//  - Range is hard-capped at 40.0 yards (RouterConfig::maxRangeYards clamped).
//  - Same mapId + instanceId, bidirectional CanSeeInWorld visibility/phase,
//    mutual audience consent, mute/ignore, and ban checks are enforced.
//  - Route IDs and ticket tokens are random 64-bit values (never sequential
//    client-visible netIds).
//  - Tickets are scoped to (realmId, worldserverId, mapId, instanceId,
//    audienceEpoch), have a short TTL, are single-use for handshake binding,
//    and are rejected on replay or after expiry/revocation.

#include "TwowVoice/VoiceProtocol.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace twow_voice {

// Single fanout cap contract shared with twow-voice-relay (RelayConfig::maxAudiencePerSpeaker
// default 64 and RelayControlClient's queue validator). Keep module and relay aligned so
// oversized route sets are rejected before enqueue instead of blackholing audio.
static constexpr std::size_t kMaxAudiencePerSpeaker = 64u;

enum class AudienceMode : std::uint8_t {
    Everyone = 0,
    Faction  = 1,
    Party    = 2,
    Raid     = 3,
    Guild    = 4,
    Friends  = 5,
    Off      = 6
};

const char* AudienceModeName(AudienceMode mode);
bool ParseAudienceMode(const std::string& text, AudienceMode& out);

// Ticket capability masks (relay control + media handshake scope).
enum TicketScopeFlags : std::uint32_t {
    TICKET_SCOPE_LISTEN      = 0x01u,
    TICKET_SCOPE_SPEAK       = 0x02u,
    TICKET_SCOPE_PROXIMITY   = 0x04u,
    TICKET_SCOPE_WORLD_AUDIO = 0x08u
};

struct AccountVoicePrefs {
    bool voiceEnabled = false;       // explicit .voice optin on required (fail-closed)
    bool microphoneEnabled = false;  // speaking is opt-in (fail-closed default)
    bool spatialEnabled = true;
    AudienceMode audience = AudienceMode::Everyone;
};

// Server-built snapshot of one online human player. Filled from live Player /
// WorldSession state on the world thread; never from client-provided fields.
struct PlayerVoiceView {
    std::uint64_t guid = 0;
    std::uint32_t accountId = 0;
    std::uint32_t mapId = 0;
    std::uint32_t instanceId = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    std::uint32_t teamId = 0;
    std::uint32_t guildId = 0;
    bool inWorld = false;
    bool connected = false;          // IsConnected && HasNetworkTransport && !IsHeadless
    bool voiceEnabled = false;
    bool microphoneEnabled = false;
    AudienceMode audience = AudienceMode::Everyone;
};

// Pairwise relationship facts resolved from core APIs by the module adapter.
struct AudienceRelation {
    bool sameFaction = false;
    bool sameParty = false;          // same group/subgroup (IsInSameGroupWith)
    bool sameRaid = false;           // same raid/group pointer (IsInSameRaidWith)
    bool sameGuild = false;
    bool listenerHasFriend = false;
    bool speakerHasFriend = false;
    bool listenerIgnoresSpeaker = false;
    bool speakerIgnoresListener = false;
    bool listenerCanSeeSpeaker = false; // listener->CanSeeInWorld(speaker)
    bool speakerCanSeeListener = false; // speaker->CanSeeInWorld(listener)
};

struct RouterConfig {
    float maxRangeYards = kDefaultMaxRangeYards; // clamped to [0, 40]
    bool worldChatAudio = false;                 // off by default
    std::uint32_t ticketTtlMs = 15000;
    std::uint32_t maxTicketTtlMs = 30000;
    std::size_t maxActiveTickets = 8192;
    std::size_t maxActiveRoutes = 4096;
};

struct BanRecord {
    std::uint32_t accountId = 0;
    std::string reason;
    std::uint32_t bannedBy = 0;
    std::uint64_t createdAtMs = 0;
    bool permanent = true;
    std::uint64_t expiresAtMs = 0; // meaningful when !permanent
};

struct RouteState {
    std::uint64_t playerGuid = 0;
    std::uint64_t routeId = 0;
    std::uint64_t audienceEpoch = 0;
    std::vector<std::uint64_t> listeners;
    std::uint64_t updatedAtMs = 0;
};

struct RouteUpdate {
    std::uint64_t playerGuid = 0;
    std::uint64_t routeId = 0;
    std::uint64_t audienceEpoch = 0;
    std::vector<std::uint64_t> listeners;
    bool changed = false;
};

struct TicketRequest {
    std::uint64_t playerGuid = 0;
    std::uint32_t accountId = 0;
    std::uint64_t routeId = 0;
    std::string realmId;
    std::string worldserverId;
    std::uint32_t mapId = 0;
    std::uint32_t instanceId = 0;
    std::uint64_t audienceEpoch = 0;
    std::uint32_t listenMask = 0;
    std::uint32_t speakMask = 0;
    std::uint32_t ttlMs = 0; // 0 => RouterConfig::ticketTtlMs
    std::uint64_t nowMs = 0;
};

struct TicketScope {
    std::string realmId;
    std::string worldserverId;
    std::uint32_t mapId = 0;
    std::uint32_t instanceId = 0;
    std::uint64_t audienceEpoch = 0;
};

// One authorized speaker entry in a listener's server-derived roster snapshot.
// mediaKeyHex is the speaker's 32-byte AES-256-GCM content key; it is delivered
// only to authorized listeners (never to the relay), so the relay forwards
// opaque ciphertext while listeners decrypt end-to-end.
struct AuthorizedSpeaker {
    std::uint64_t routeId = 0;
    std::uint16_t talkerId = 0;
    std::string mediaKeyHex; // 64 lowercase hex chars = 32-byte speaker media key
    std::uint32_t keyId = 0; // matches speaker's media header key epoch
};

struct VoiceTicket {
    std::uint8_t version = kProtocolVersion;
    std::uint64_t tokenId = 0;
    std::uint64_t routeId = 0;
    std::uint64_t playerGuid = 0;
    std::uint32_t accountId = 0;
    std::string realmId;
    std::string worldserverId;
    std::string instanceScope; // "<realmId>:<worldserverId>:<mapId>:<instanceId>"
    std::uint64_t instanceScopeId = 0; // numeric wire scope: (mapId << 32) | instanceId
    std::uint32_t mapId = 0;
    std::uint32_t instanceId = 0;
    std::uint64_t audienceEpoch = 0;
    std::uint32_t listenMask = 0;
    std::uint32_t speakMask = 0;
    std::string ticketId;      // 16-char lowercase hex token identifier
    std::string routingKeyHex; // 64 lowercase hex chars = 32-byte relay routing/HMAC key
    std::string mediaKeyHex;   // 64 lowercase hex chars = 32-byte speaker AEAD media key
    std::uint32_t keyId = 0;   // relay/media header key epoch (applies to both keys)
    std::uint64_t issuedAtMs = 0;
    std::uint64_t expiresAtMs = 0;
    bool bound = false;
    std::string boundEndpoint;
    std::uint64_t boundAtMs = 0;
    // Listener roster snapshot: authorized speakers whose audience includes this
    // ticket's player, with the speaker's current media key/keyId for decryption.
    std::vector<AuthorizedSpeaker> authorizedSpeakers;
};

// Random source abstraction so routeId/tokenId minting is deterministic in tests.
// Production code uses SystemRandomSource (OS CSPRNG; fails closed).
class IRandomSource {
public:
    virtual ~IRandomSource() {}
    virtual std::uint64_t Next64() = 0;
    // Fills bytes from the random source. Default bridges deterministic test
    // implementations that only implement Next64(). Production overrides with
    // the OS CSPRNG and returns false on entropy failure.
    virtual bool FillBytes(std::uint8_t* out, std::size_t len);
};

class SystemRandomSource : public IRandomSource {
public:
    SystemRandomSource();
    std::uint64_t Next64() override;
    bool FillBytes(std::uint8_t* out, std::size_t len) override;
};

// 64-packet (configurable 1..64) sliding replay window for monotonic u64 media
// sequence numbers. Sequence 0 is reserved/invalid.
class ReplayWindow {
public:
    explicit ReplayWindow(std::uint64_t windowSize = 64);

    bool Accept(std::uint64_t seq);
    void Reset();
    std::uint64_t HighestSeq() const { return m_hasSeq ? m_maxSeq : 0; }
    std::uint64_t WindowSize() const { return m_windowSize; }

private:
    std::uint64_t m_windowSize;
    bool m_hasSeq;
    std::uint64_t m_maxSeq;
    std::uint64_t m_bitmap;
};

class AudienceRouter {
public:
    explicit AudienceRouter(const RouterConfig& config = RouterConfig(),
                            std::shared_ptr<IRandomSource> randomSource = std::shared_ptr<IRandomSource>());

    void SetConfig(const RouterConfig& config);
    const RouterConfig& Config() const { return m_config; }
    float EffectiveMaxRangeYards() const { return m_config.maxRangeYards; }

    // Distance is exact 3D center distance (equivalent to core
    // GetDistance(..., SizeFactor::None)); non-finite positions fail closed.
    bool IsWithinRange(const PlayerVoiceView& listener, const PlayerVoiceView& speaker) const;
    bool CanSpeak(const PlayerVoiceView& speaker, std::uint64_t wallNowMs) const;
    bool CanHear(const PlayerVoiceView& listener, const PlayerVoiceView& speaker,
                 const AudienceRelation& relation, std::uint64_t wallNowMs) const;

    // Persistent voice mute list (owner muted target). Core social ignore is
    // supplied separately through AudienceRelation::listener/speakerIgnores.
    void Mute(std::uint64_t ownerGuid, std::uint64_t mutedGuid);
    bool Unmute(std::uint64_t ownerGuid, std::uint64_t mutedGuid);
    bool IsMuted(std::uint64_t ownerGuid, std::uint64_t mutedGuid) const;
    std::vector<std::uint64_t> ListMutes(std::uint64_t ownerGuid) const;
    std::size_t ClearMutes(std::uint64_t ownerGuid);

    // Account bans (wall-clock ms). Permanent or expiring.
    bool SetBan(std::uint32_t accountId, const std::string& reason, std::uint32_t bannedBy,
                std::uint64_t nowWallMs, std::uint64_t durationSeconds, bool permanent);
    bool ClearBan(std::uint32_t accountId);
    bool IsBanned(std::uint32_t accountId, std::uint64_t wallNowMs) const;
    bool GetBan(std::uint32_t accountId, std::uint64_t wallNowMs, BanRecord& out) const;
    std::vector<BanRecord> ListActiveBans(std::uint64_t wallNowMs) const;
    void LoadBanRecord(const BanRecord& record);

    // Account preferences (used by commands; module copies effective flags into
    // PlayerVoiceView before calling CanHear).
    void SetAccountPrefs(std::uint32_t accountId, const AccountVoicePrefs& prefs);
    AccountVoicePrefs GetAccountPrefs(std::uint32_t accountId) const;
    bool HasAccountPrefs(std::uint32_t accountId) const;
    std::size_t AccountPrefsCount() const { return m_prefs.size(); }

    // Route lifecycle. UpdateRoute rotates routeId + audienceEpoch and revokes
    // existing tickets for the speaker whenever the listener set changes.
    RouteUpdate UpdateRoute(std::uint64_t playerGuid,
                            const std::vector<std::uint64_t>& listenerGuids,
                            std::uint64_t nowMs);
    bool RemoveRoute(std::uint64_t playerGuid);
    bool GetRoute(std::uint64_t playerGuid, RouteState& out) const;
    std::size_t RouteCount() const { return m_routes.size(); }
    std::vector<RouteState> ListRoutes() const;

    // Scoped ticket minting / validation.
    bool MintTicket(const TicketRequest& request, VoiceTicket& outTicket, std::string& outError);
    VoiceError ValidateAndBindTicket(std::uint64_t tokenId, std::uint64_t routeId,
                                     std::uint64_t playerGuid, const std::string& endpointKey,
                                     std::uint64_t nowMs,
                                     const TicketScope* expectedScope = nullptr);
    VoiceError ValidateBoundSession(std::uint64_t tokenId, std::uint64_t routeId,
                                    std::uint64_t playerGuid, const std::string& endpointKey,
                                    std::uint64_t nowMs);
    bool RevokeTicket(std::uint64_t tokenId);
    std::size_t RevokePlayer(std::uint64_t playerGuid);
    std::size_t RevokeRoute(std::uint64_t routeId);
    std::size_t SweepExpired(std::uint64_t nowMs);
    bool GetTicket(std::uint64_t tokenId, VoiceTicket& out) const;
    std::size_t ActiveTicketCount() const { return m_tickets.size(); }
    // Recomputes every stored ticket's listener roster snapshot from current
    // routes and speaker tickets. Called once per audience refresh after all
    // tickets have been minted/rotated. Unchanged route/ticket state skips
    // the rebuild entirely (dirty-generation cache, FIXPR-02).
    void RefreshAuthorizedSpeakerRosters();
    std::uint64_t RosterRefreshBuilds() const { return m_rosterBuildCount; }
    std::uint64_t RosterRefreshSkips() const { return m_rosterSkipCount; }
    std::uint64_t RosterStateVersion() const { return m_rosterStateVersion; }

    static std::string MakeInstanceScope(const std::string& realmId,
                                         const std::string& worldserverId,
                                         std::uint32_t mapId,
                                         std::uint32_t instanceId);
    static std::uint64_t MakeInstanceScopeId(std::uint32_t mapId, std::uint32_t instanceId);
    static bool MatchesScope(const VoiceTicket& ticket, const TicketScope& scope);

private:
    struct StoredTicket {
        VoiceTicket ticket;
    };

    std::uint64_t NextNonZeroRandom();
    bool FillRandomBytes(std::uint8_t* out, std::size_t len) const;
    bool IsRouteIdInUse(std::uint64_t routeId) const;
    bool Permits(const PlayerVoiceView& owner, const PlayerVoiceView& other,
                 const AudienceRelation& relation, bool ownerIsListener) const;
    void RevokePlayerTicketsInternal(std::uint64_t playerGuid);
    void MarkRosterStateDirty();
    std::vector<AuthorizedSpeaker> BuildAuthorizedSpeakersForListener(std::uint64_t listenerGuid) const;

    RouterConfig m_config;
    std::shared_ptr<IRandomSource> m_random;
    std::unordered_map<std::uint64_t, std::unordered_set<std::uint64_t> > m_mutes;
    std::unordered_map<std::uint32_t, BanRecord> m_bans;
    std::unordered_map<std::uint32_t, AccountVoicePrefs> m_prefs;
    std::unordered_map<std::uint64_t, RouteState> m_routes;
    std::unordered_map<std::uint64_t, StoredTicket> m_tickets;
    // Dirty-generation roster cache: bumped by any route/ticket mutation that
    // can change a listener roster (talker key/scope/audience state).
    std::uint64_t m_rosterStateVersion;
    std::uint64_t m_rosterRefreshedVersion;
    std::uint64_t m_rosterBuildCount;
    std::uint64_t m_rosterSkipCount;
};

} // namespace twow_voice
