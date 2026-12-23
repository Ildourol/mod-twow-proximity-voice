// Server-authoritative proximity audience routing and scoped voice ticket minting.
// Phase 02 Worker 01 — Turtle WoW Integrated Voice System (C++14-clean)

#include "AudienceRouter.h"
#include "OsCsprng.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <sstream>

namespace twow_voice {

namespace {

float ClampRange(float value) {
    if (!std::isfinite(value) || value < 0.0f) {
        return 0.0f;
    }
    if (value > kDefaultMaxRangeYards) {
        return kDefaultMaxRangeYards;
    }
    return value;
}

std::uint32_t ClampTtl(std::uint32_t value, std::uint32_t maxValue) {
    if (value < 1000u) {
        return 1000u;
    }
    if (value > maxValue) {
        return maxValue;
    }
    return value;
}

std::string ToLowerTrimmed(const std::string& input) {
    std::string out;
    out.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        unsigned char ch = static_cast<unsigned char>(input[i]);
        if (std::isspace(ch)) {
            continue;
        }
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<unsigned char>(ch - 'A' + 'a');
        }
        out.push_back(static_cast<char>(ch));
    }
    return out;
}

std::string HexEncodeBytes(const std::uint8_t* data, std::size_t len) {
    static const char* kHex = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (std::size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(data[i] >> 4) & 0x0Fu]);
        out.push_back(kHex[data[i] & 0x0Fu]);
    }
    return out;
}

std::string Hex64Raw(std::uint64_t value) {
    static const char* kHex = "0123456789abcdef";
    std::string out(16, '0');
    for (int i = 15; i >= 0; --i) {
        out[static_cast<std::size_t>(i)] = kHex[value & 0x0Fu];
        value >>= 4;
    }
    return out;
}

} // namespace

const char* AudienceModeName(AudienceMode mode) {
    switch (mode) {
        case AudienceMode::Everyone: return "everyone";
        case AudienceMode::Faction:  return "faction";
        case AudienceMode::Party:    return "party";
        case AudienceMode::Raid:     return "raid";
        case AudienceMode::Guild:    return "guild";
        case AudienceMode::Friends:  return "friends";
        case AudienceMode::Off:      return "off";
        default:                     return "off";
    }
}

bool ParseAudienceMode(const std::string& text, AudienceMode& out) {
    const std::string s = ToLowerTrimmed(text);
    if (s == "everyone" || s == "all") {
        out = AudienceMode::Everyone;
        return true;
    }
    if (s == "faction" || s == "samefaction") {
        out = AudienceMode::Faction;
        return true;
    }
    if (s == "party" || s == "group") {
        out = AudienceMode::Party;
        return true;
    }
    if (s == "raid") {
        out = AudienceMode::Raid;
        return true;
    }
    if (s == "guild") {
        out = AudienceMode::Guild;
        return true;
    }
    if (s == "friends" || s == "friend") {
        out = AudienceMode::Friends;
        return true;
    }
    if (s == "off" || s == "none" || s == "disabled") {
        out = AudienceMode::Off;
        return true;
    }
    return false;
}

bool IRandomSource::FillBytes(std::uint8_t* out, std::size_t len) {
    if (len == 0) {
        return true;
    }
    if (out == nullptr) {
        return false;
    }
    std::size_t offset = 0;
    while (offset < len) {
        const std::uint64_t value = Next64();
        for (int b = 0; b < 8 && offset < len; ++b) {
            out[offset++] = static_cast<std::uint8_t>((value >> (b * 8)) & 0xFFu);
        }
    }
    return true;
}

SystemRandomSource::SystemRandomSource() {}

std::uint64_t SystemRandomSource::Next64() {
    std::uint8_t bytes[8];
    if (!os_random::FillBytes(bytes, sizeof(bytes))) {
        return 0;
    }
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= (static_cast<std::uint64_t>(bytes[i]) << (i * 8));
    }
    os_random::SecureZero(bytes, sizeof(bytes));
    return value;
}

bool SystemRandomSource::FillBytes(std::uint8_t* out, std::size_t len) {
    return os_random::FillBytes(out, len);
}

ReplayWindow::ReplayWindow(std::uint64_t windowSize)
    : m_windowSize(windowSize),
      m_hasSeq(false),
      m_maxSeq(0),
      m_bitmap(0) {
    if (m_windowSize == 0) {
        m_windowSize = 1;
    }
    if (m_windowSize > 64) {
        m_windowSize = 64;
    }
}

void ReplayWindow::Reset() {
    m_hasSeq = false;
    m_maxSeq = 0;
    m_bitmap = 0;
}

bool ReplayWindow::Accept(std::uint64_t seq) {
    if (seq == 0) {
        return false;
    }
    if (!m_hasSeq) {
        m_hasSeq = true;
        m_maxSeq = seq;
        m_bitmap = 1ULL;
        return true;
    }
    if (seq > m_maxSeq) {
        const std::uint64_t shift = seq - m_maxSeq;
        if (shift >= 64) {
            m_bitmap = 1ULL;
        } else {
            m_bitmap = (m_bitmap << shift) | 1ULL;
        }
        m_maxSeq = seq;
        return true;
    }
    const std::uint64_t diff = m_maxSeq - seq;
    if (diff >= m_windowSize || diff >= 64) {
        return false;
    }
    const std::uint64_t mask = 1ULL << diff;
    if ((m_bitmap & mask) != 0) {
        return false;
    }
    m_bitmap |= mask;
    return true;
}

AudienceRouter::AudienceRouter(const RouterConfig& config,
                               std::shared_ptr<IRandomSource> randomSource)
    : m_config(),
      m_random(randomSource ? randomSource : std::shared_ptr<IRandomSource>(new SystemRandomSource())),
      m_rosterStateVersion(0),
      m_rosterRefreshedVersion(0),
      m_rosterBuildCount(0),
      m_rosterSkipCount(0) {
    SetConfig(config);
}

void AudienceRouter::MarkRosterStateDirty() {
    ++m_rosterStateVersion;
}

void AudienceRouter::SetConfig(const RouterConfig& config) {
    m_config = config;
    m_config.maxRangeYards = ClampRange(config.maxRangeYards);
    if (m_config.maxTicketTtlMs < 1000u) {
        m_config.maxTicketTtlMs = 1000u;
    }
    if (m_config.maxTicketTtlMs > 30000u) {
        m_config.maxTicketTtlMs = 30000u;
    }
    m_config.ticketTtlMs = ClampTtl(config.ticketTtlMs, m_config.maxTicketTtlMs);
    if (m_config.maxActiveTickets == 0) {
        m_config.maxActiveTickets = 1;
    }
    if (m_config.maxActiveRoutes == 0) {
        m_config.maxActiveRoutes = 1;
    }
}

bool AudienceRouter::IsWithinRange(const PlayerVoiceView& listener,
                                   const PlayerVoiceView& speaker) const {
    const float maxRange = m_config.maxRangeYards;
    if (!(maxRange > 0.0f) || !std::isfinite(maxRange)) {
        return false;
    }
    if (!std::isfinite(listener.x) || !std::isfinite(listener.y) || !std::isfinite(listener.z) ||
        !std::isfinite(speaker.x) || !std::isfinite(speaker.y) || !std::isfinite(speaker.z)) {
        return false;
    }
    const double dx = static_cast<double>(listener.x) - static_cast<double>(speaker.x);
    const double dy = static_cast<double>(listener.y) - static_cast<double>(speaker.y);
    const double dz = static_cast<double>(listener.z) - static_cast<double>(speaker.z);
    const double distSq = dx * dx + dy * dy + dz * dz;
    const double range = static_cast<double>(maxRange);
    return distSq <= range * range;
}

bool AudienceRouter::CanSpeak(const PlayerVoiceView& speaker, std::uint64_t wallNowMs) const {
    if (speaker.guid == 0 || !speaker.connected || !speaker.inWorld) {
        return false;
    }
    if (!speaker.voiceEnabled || !speaker.microphoneEnabled) {
        return false;
    }
    if (IsBanned(speaker.accountId, wallNowMs)) {
        return false;
    }
    return true;
}

bool AudienceRouter::Permits(const PlayerVoiceView& owner, const PlayerVoiceView& other,
                             const AudienceRelation& relation, bool ownerIsListener) const {
    switch (owner.audience) {
        case AudienceMode::Everyone:
            return true;
        case AudienceMode::Faction:
            return relation.sameFaction;
        case AudienceMode::Party:
            return relation.sameParty;
        case AudienceMode::Raid:
            return relation.sameRaid;
        case AudienceMode::Guild:
            return relation.sameGuild;
        case AudienceMode::Friends:
            return ownerIsListener ? relation.listenerHasFriend : relation.speakerHasFriend;
        case AudienceMode::Off:
        default:
            (void)other;
            return false;
    }
}

bool AudienceRouter::CanHear(const PlayerVoiceView& listener, const PlayerVoiceView& speaker,
                             const AudienceRelation& relation, std::uint64_t wallNowMs) const {
    if (listener.guid == 0 || speaker.guid == 0 || listener.guid == speaker.guid) {
        return false;
    }
    if (!listener.connected || !listener.inWorld || !speaker.connected || !speaker.inWorld) {
        return false;
    }
    if (!listener.voiceEnabled || !speaker.voiceEnabled || !speaker.microphoneEnabled) {
        return false;
    }
    if (IsBanned(listener.accountId, wallNowMs) || IsBanned(speaker.accountId, wallNowMs)) {
        return false;
    }
    if (listener.mapId != speaker.mapId || listener.instanceId != speaker.instanceId) {
        return false;
    }
    if (!relation.listenerCanSeeSpeaker || !relation.speakerCanSeeListener) {
        return false;
    }
    if (!IsWithinRange(listener, speaker)) {
        return false;
    }
    if (relation.listenerIgnoresSpeaker || relation.speakerIgnoresListener) {
        return false;
    }
    if (IsMuted(listener.guid, speaker.guid) || IsMuted(speaker.guid, listener.guid)) {
        return false;
    }
    if (!Permits(listener, speaker, relation, true)) {
        return false;
    }
    if (!Permits(speaker, listener, relation, false)) {
        return false;
    }
    return true;
}

void AudienceRouter::Mute(std::uint64_t ownerGuid, std::uint64_t mutedGuid) {
    if (ownerGuid == 0 || mutedGuid == 0 || ownerGuid == mutedGuid) {
        return;
    }
    m_mutes[ownerGuid].insert(mutedGuid);
}

bool AudienceRouter::Unmute(std::uint64_t ownerGuid, std::uint64_t mutedGuid) {
    std::unordered_map<std::uint64_t, std::unordered_set<std::uint64_t> >::iterator itr =
        m_mutes.find(ownerGuid);
    if (itr == m_mutes.end()) {
        return false;
    }
    const bool erased = itr->second.erase(mutedGuid) > 0;
    if (itr->second.empty()) {
        m_mutes.erase(itr);
    }
    return erased;
}

bool AudienceRouter::IsMuted(std::uint64_t ownerGuid, std::uint64_t mutedGuid) const {
    std::unordered_map<std::uint64_t, std::unordered_set<std::uint64_t> >::const_iterator itr =
        m_mutes.find(ownerGuid);
    if (itr == m_mutes.end()) {
        return false;
    }
    return itr->second.find(mutedGuid) != itr->second.end();
}

std::vector<std::uint64_t> AudienceRouter::ListMutes(std::uint64_t ownerGuid) const {
    std::vector<std::uint64_t> out;
    std::unordered_map<std::uint64_t, std::unordered_set<std::uint64_t> >::const_iterator itr =
        m_mutes.find(ownerGuid);
    if (itr == m_mutes.end()) {
        return out;
    }
    out.reserve(itr->second.size());
    for (std::unordered_set<std::uint64_t>::const_iterator mit = itr->second.begin();
         mit != itr->second.end(); ++mit) {
        out.push_back(*mit);
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::size_t AudienceRouter::ClearMutes(std::uint64_t ownerGuid) {
    std::unordered_map<std::uint64_t, std::unordered_set<std::uint64_t> >::iterator itr =
        m_mutes.find(ownerGuid);
    if (itr == m_mutes.end()) {
        return 0;
    }
    const std::size_t count = itr->second.size();
    m_mutes.erase(itr);
    return count;
}

bool AudienceRouter::SetBan(std::uint32_t accountId, const std::string& reason,
                            std::uint32_t bannedBy, std::uint64_t nowWallMs,
                            std::uint64_t durationSeconds, bool permanent) {
    if (accountId == 0) {
        return false;
    }
    BanRecord record;
    record.accountId = accountId;
    record.reason = reason;
    record.bannedBy = bannedBy;
    record.createdAtMs = nowWallMs;
    record.permanent = permanent;
    if (!permanent) {
        if (durationSeconds == 0) {
            return false;
        }
        const std::uint64_t maxSeconds = (std::numeric_limits<std::uint64_t>::max() - nowWallMs) / 1000ULL;
        if (durationSeconds > maxSeconds) {
            return false;
        }
        record.expiresAtMs = nowWallMs + durationSeconds * 1000ULL;
    } else {
        record.expiresAtMs = 0;
    }
    m_bans[accountId] = record;
    return true;
}

bool AudienceRouter::ClearBan(std::uint32_t accountId) {
    return m_bans.erase(accountId) > 0;
}

bool AudienceRouter::IsBanned(std::uint32_t accountId, std::uint64_t wallNowMs) const {
    std::unordered_map<std::uint32_t, BanRecord>::const_iterator itr = m_bans.find(accountId);
    if (itr == m_bans.end()) {
        return false;
    }
    if (itr->second.permanent) {
        return true;
    }
    return wallNowMs < itr->second.expiresAtMs;
}

bool AudienceRouter::GetBan(std::uint32_t accountId, std::uint64_t wallNowMs,
                            BanRecord& out) const {
    std::unordered_map<std::uint32_t, BanRecord>::const_iterator itr = m_bans.find(accountId);
    if (itr == m_bans.end()) {
        return false;
    }
    if (!itr->second.permanent && wallNowMs >= itr->second.expiresAtMs) {
        return false;
    }
    out = itr->second;
    return true;
}

std::vector<BanRecord> AudienceRouter::ListActiveBans(std::uint64_t wallNowMs) const {
    std::vector<BanRecord> out;
    for (std::unordered_map<std::uint32_t, BanRecord>::const_iterator itr = m_bans.begin();
         itr != m_bans.end(); ++itr) {
        if (itr->second.permanent || wallNowMs < itr->second.expiresAtMs) {
            out.push_back(itr->second);
        }
    }
    std::sort(out.begin(), out.end(), [](const BanRecord& a, const BanRecord& b) {
        return a.accountId < b.accountId;
    });
    return out;
}

void AudienceRouter::LoadBanRecord(const BanRecord& record) {
    if (record.accountId != 0) {
        m_bans[record.accountId] = record;
    }
}

void AudienceRouter::SetAccountPrefs(std::uint32_t accountId, const AccountVoicePrefs& prefs) {
    if (accountId == 0) {
        return;
    }
    m_prefs[accountId] = prefs;
}

AccountVoicePrefs AudienceRouter::GetAccountPrefs(std::uint32_t accountId) const {
    std::unordered_map<std::uint32_t, AccountVoicePrefs>::const_iterator itr =
        m_prefs.find(accountId);
    if (itr != m_prefs.end()) {
        return itr->second;
    }
    return AccountVoicePrefs();
}

bool AudienceRouter::HasAccountPrefs(std::uint32_t accountId) const {
    return m_prefs.find(accountId) != m_prefs.end();
}

std::uint64_t AudienceRouter::NextNonZeroRandom() {
    for (int attempt = 0; attempt < 16; ++attempt) {
        const std::uint64_t value = m_random ? m_random->Next64() : 0;
        if (value != 0) {
            return value;
        }
    }
    return 0;
}

bool AudienceRouter::FillRandomBytes(std::uint8_t* out, std::size_t len) const {
    if (len == 0) {
        return true;
    }
    if (out == nullptr || !m_random) {
        return false;
    }
    return m_random->FillBytes(out, len);
}

bool AudienceRouter::IsRouteIdInUse(std::uint64_t routeId) const {
    if (routeId == 0) {
        return true;
    }
    for (std::unordered_map<std::uint64_t, RouteState>::const_iterator itr = m_routes.begin();
         itr != m_routes.end(); ++itr) {
        if (itr->second.routeId == routeId) {
            return true;
        }
    }
    for (std::unordered_map<std::uint64_t, StoredTicket>::const_iterator itr = m_tickets.begin();
         itr != m_tickets.end(); ++itr) {
        if (itr->second.ticket.routeId == routeId) {
            return true;
        }
    }
    return false;
}

void AudienceRouter::RevokePlayerTicketsInternal(std::uint64_t playerGuid) {
    bool removed = false;
    for (std::unordered_map<std::uint64_t, StoredTicket>::iterator itr = m_tickets.begin();
         itr != m_tickets.end();) {
        if (itr->second.ticket.playerGuid == playerGuid) {
            itr = m_tickets.erase(itr);
            removed = true;
        } else {
            ++itr;
        }
    }
    if (removed) {
        MarkRosterStateDirty();
    }
}

RouteUpdate AudienceRouter::UpdateRoute(std::uint64_t playerGuid,
                                        const std::vector<std::uint64_t>& listenerGuids,
                                        std::uint64_t nowMs) {
    RouteUpdate result;
    result.playerGuid = playerGuid;
    if (playerGuid == 0) {
        return result;
    }

    std::vector<std::uint64_t> listeners;
    listeners.reserve(listenerGuids.size());
    for (std::size_t i = 0; i < listenerGuids.size(); ++i) {
        const std::uint64_t guid = listenerGuids[i];
        if (guid != 0 && guid != playerGuid) {
            listeners.push_back(guid);
        }
    }
    std::sort(listeners.begin(), listeners.end());
    listeners.erase(std::unique(listeners.begin(), listeners.end()), listeners.end());

    std::unordered_map<std::uint64_t, RouteState>::iterator existing = m_routes.find(playerGuid);
    if (existing != m_routes.end() && existing->second.listeners == listeners) {
        result.routeId = existing->second.routeId;
        result.audienceEpoch = existing->second.audienceEpoch;
        result.listeners = existing->second.listeners;
        result.changed = false;
        return result;
    }

    if (existing == m_routes.end() && m_routes.size() >= m_config.maxActiveRoutes) {
        return result;
    }

    std::uint64_t newRouteId = 0;
    for (int attempt = 0; attempt < 16; ++attempt) {
        std::uint64_t candidate = NextNonZeroRandom();
        if (candidate == 0) {
            continue;
        }
        // Top byte 0xFE is reserved for synthetic bot/NPC TTS talkers; mask
        // any colliding random draw so real player routes never use it.
        if (IsSyntheticTtsRouteId(candidate)) {
            candidate &= 0x00FFFFFFFFFFFFFFULL;
        }
        if (candidate != 0 && !IsRouteIdInUse(candidate)) {
            newRouteId = candidate;
            break;
        }
    }
    if (newRouteId == 0) {
        return result;
    }

    std::uint64_t epoch = 1;
    if (existing != m_routes.end()) {
        epoch = (existing->second.audienceEpoch == std::numeric_limits<std::uint64_t>::max())
            ? 1
            : existing->second.audienceEpoch + 1;
    }

    // Any audience change invalidates previously minted scoped tickets.
    RevokePlayerTicketsInternal(playerGuid);

    RouteState state;
    state.playerGuid = playerGuid;
    state.routeId = newRouteId;
    state.audienceEpoch = epoch;
    state.listeners = listeners;
    state.updatedAtMs = nowMs;
    m_routes[playerGuid] = state;
    MarkRosterStateDirty();

    result.routeId = state.routeId;
    result.audienceEpoch = state.audienceEpoch;
    result.listeners = state.listeners;
    result.changed = true;
    return result;
}

bool AudienceRouter::RemoveRoute(std::uint64_t playerGuid) {
    RevokePlayerTicketsInternal(playerGuid);
    const bool removed = m_routes.erase(playerGuid) > 0;
    if (removed) {
        MarkRosterStateDirty();
    }
    return removed;
}

bool AudienceRouter::GetRoute(std::uint64_t playerGuid, RouteState& out) const {
    std::unordered_map<std::uint64_t, RouteState>::const_iterator itr = m_routes.find(playerGuid);
    if (itr == m_routes.end()) {
        return false;
    }
    out = itr->second;
    return true;
}

std::vector<RouteState> AudienceRouter::ListRoutes() const {
    std::vector<RouteState> out;
    out.reserve(m_routes.size());
    for (std::unordered_map<std::uint64_t, RouteState>::const_iterator itr = m_routes.begin();
         itr != m_routes.end(); ++itr) {
        out.push_back(itr->second);
    }
    std::sort(out.begin(), out.end(), [](const RouteState& a, const RouteState& b) {
        return a.playerGuid < b.playerGuid;
    });
    return out;
}

std::string AudienceRouter::MakeInstanceScope(const std::string& realmId,
                                              const std::string& worldserverId,
                                              std::uint32_t mapId,
                                              std::uint32_t instanceId) {
    std::ostringstream oss;
    oss << realmId << ":" << worldserverId << ":" << mapId << ":" << instanceId;
    return oss.str();
}

std::uint64_t AudienceRouter::MakeInstanceScopeId(std::uint32_t mapId,
                                                  std::uint32_t instanceId) {
    return (static_cast<std::uint64_t>(mapId) << 32) |
           static_cast<std::uint64_t>(instanceId);
}

bool AudienceRouter::MatchesScope(const VoiceTicket& ticket, const TicketScope& scope) {
    return ticket.realmId == scope.realmId &&
           ticket.worldserverId == scope.worldserverId &&
           ticket.mapId == scope.mapId &&
           ticket.instanceId == scope.instanceId &&
           ticket.audienceEpoch == scope.audienceEpoch;
}

bool AudienceRouter::MintTicket(const TicketRequest& request, VoiceTicket& outTicket,
                                std::string& outError) {
    outError.clear();
    if (request.playerGuid == 0 || request.accountId == 0 || request.routeId == 0) {
        outError = "missing player, account, or route identity";
        return false;
    }
    if (request.realmId.empty() || request.worldserverId.empty()) {
        outError = "realmId and worldserverId are required";
        return false;
    }

    std::unordered_map<std::uint64_t, RouteState>::const_iterator routeItr =
        m_routes.find(request.playerGuid);
    if (routeItr == m_routes.end() || routeItr->second.routeId != request.routeId) {
        outError = "route does not exist for player";
        return false;
    }
    if (request.audienceEpoch != 0 && request.audienceEpoch != routeItr->second.audienceEpoch) {
        outError = "audience epoch mismatch";
        return false;
    }
    const std::uint64_t epoch = routeItr->second.audienceEpoch;

    if (m_tickets.size() >= m_config.maxActiveTickets) {
        SweepExpired(request.nowMs);
    }
    if (m_tickets.size() >= m_config.maxActiveTickets) {
        outError = "ticket capacity exceeded";
        return false;
    }

    std::uint64_t tokenId = 0;
    for (int attempt = 0; attempt < 32; ++attempt) {
        const std::uint64_t candidate = NextNonZeroRandom();
        if (candidate != 0 && m_tickets.find(candidate) == m_tickets.end()) {
            tokenId = candidate;
            break;
        }
    }
    if (tokenId == 0) {
        outError = "unable to allocate ticket token";
        return false;
    }

    const std::uint32_t ttlMs = (request.ttlMs == 0)
        ? m_config.ticketTtlMs
        : ClampTtl(request.ttlMs, m_config.maxTicketTtlMs);

    VoiceTicket ticket;
    ticket.version = kProtocolVersion;
    ticket.tokenId = tokenId;
    ticket.ticketId = Hex64Raw(tokenId);
    ticket.routeId = request.routeId;
    ticket.playerGuid = request.playerGuid;
    ticket.accountId = request.accountId;
    ticket.realmId = request.realmId;
    ticket.worldserverId = request.worldserverId;
    ticket.mapId = request.mapId;
    ticket.instanceId = request.instanceId;
    ticket.instanceScope = MakeInstanceScope(request.realmId, request.worldserverId,
                                             request.mapId, request.instanceId);
    ticket.instanceScopeId = MakeInstanceScopeId(request.mapId, request.instanceId);
    ticket.audienceEpoch = epoch;
    ticket.listenMask = request.listenMask;
    ticket.speakMask = request.speakMask;

    // Mint per-ticket random 32-byte routing key (relay HMAC) and 32-byte
    // media key (speaker AES-256-GCM) exclusively from the OS CSPRNG-backed
    // source. Any entropy failure fails closed (no ticket minted).
    std::uint8_t routingKeyBytes[32];
    std::uint8_t mediaKeyBytes[32];
    bool routingKeyOk = false;
    bool mediaKeyOk = false;
    for (int attempt = 0; attempt < 4 && !routingKeyOk; ++attempt) {
        if (!FillRandomBytes(routingKeyBytes, sizeof(routingKeyBytes))) {
            outError = "CSPRNG failure while allocating routing key";
            os_random::SecureZero(routingKeyBytes, sizeof(routingKeyBytes));
            return false;
        }
        for (std::size_t i = 0; i < sizeof(routingKeyBytes); ++i) {
            if (routingKeyBytes[i] != 0) {
                routingKeyOk = true;
                break;
            }
        }
    }
    if (!routingKeyOk) {
        outError = "unable to allocate routing key";
        os_random::SecureZero(routingKeyBytes, sizeof(routingKeyBytes));
        return false;
    }
    for (int attempt = 0; attempt < 4 && !mediaKeyOk; ++attempt) {
        if (!FillRandomBytes(mediaKeyBytes, sizeof(mediaKeyBytes))) {
            outError = "CSPRNG failure while allocating media key";
            os_random::SecureZero(routingKeyBytes, sizeof(routingKeyBytes));
            os_random::SecureZero(mediaKeyBytes, sizeof(mediaKeyBytes));
            return false;
        }
        for (std::size_t i = 0; i < sizeof(mediaKeyBytes); ++i) {
            if (mediaKeyBytes[i] != 0) {
                mediaKeyOk = true;
                break;
            }
        }
    }
    if (!mediaKeyOk) {
        outError = "unable to allocate media key";
        os_random::SecureZero(routingKeyBytes, sizeof(routingKeyBytes));
        os_random::SecureZero(mediaKeyBytes, sizeof(mediaKeyBytes));
        return false;
    }
    std::uint32_t keyId = 0;
    for (int attempt = 0; attempt < 16 && keyId == 0; ++attempt) {
        std::uint8_t keyIdBytes[4];
        if (!FillRandomBytes(keyIdBytes, sizeof(keyIdBytes))) {
            outError = "CSPRNG failure while allocating key id";
            os_random::SecureZero(routingKeyBytes, sizeof(routingKeyBytes));
            os_random::SecureZero(mediaKeyBytes, sizeof(mediaKeyBytes));
            return false;
        }
        keyId = static_cast<std::uint32_t>(keyIdBytes[0]) |
                (static_cast<std::uint32_t>(keyIdBytes[1]) << 8) |
                (static_cast<std::uint32_t>(keyIdBytes[2]) << 16) |
                (static_cast<std::uint32_t>(keyIdBytes[3]) << 24);
    }
    if (keyId == 0) {
        outError = "unable to allocate key id";
        os_random::SecureZero(routingKeyBytes, sizeof(routingKeyBytes));
        os_random::SecureZero(mediaKeyBytes, sizeof(mediaKeyBytes));
        return false;
    }
    ticket.routingKeyHex = HexEncodeBytes(routingKeyBytes, sizeof(routingKeyBytes));
    ticket.mediaKeyHex = HexEncodeBytes(mediaKeyBytes, sizeof(mediaKeyBytes));
    ticket.keyId = keyId;
    os_random::SecureZero(routingKeyBytes, sizeof(routingKeyBytes));
    os_random::SecureZero(mediaKeyBytes, sizeof(mediaKeyBytes));

    ticket.issuedAtMs = request.nowMs;
    if (request.nowMs > std::numeric_limits<std::uint64_t>::max() - static_cast<std::uint64_t>(ttlMs)) {
        outError = "ticket expiry overflow";
        return false;
    }
    ticket.expiresAtMs = request.nowMs + static_cast<std::uint64_t>(ttlMs);
    ticket.bound = false;
    ticket.boundEndpoint.clear();
    ticket.boundAtMs = 0;

    StoredTicket stored;
    stored.ticket = ticket;
    m_tickets[tokenId] = stored;
    // Populate this ticket's listener roster from currently known speaker tickets.
    outTicket = ticket;
    outTicket.authorizedSpeakers = BuildAuthorizedSpeakersForListener(outTicket.playerGuid);
    m_tickets[tokenId].ticket.authorizedSpeakers = outTicket.authorizedSpeakers;
    MarkRosterStateDirty();
    return true;
}

VoiceError AudienceRouter::ValidateAndBindTicket(std::uint64_t tokenId, std::uint64_t routeId,
                                                 std::uint64_t playerGuid,
                                                 const std::string& endpointKey,
                                                 std::uint64_t nowMs,
                                                 const TicketScope* expectedScope) {
    std::unordered_map<std::uint64_t, StoredTicket>::iterator itr = m_tickets.find(tokenId);
    if (itr == m_tickets.end()) {
        return VoiceError::UnauthorizedSession;
    }
    VoiceTicket& ticket = itr->second.ticket;
    if (ticket.version != kProtocolVersion) {
        return VoiceError::InvalidVersion;
    }
    if (nowMs >= ticket.expiresAtMs) {
        m_tickets.erase(itr);
        MarkRosterStateDirty();
        return VoiceError::TicketExpired;
    }
    if (ticket.routeId != routeId || ticket.playerGuid != playerGuid) {
        return VoiceError::UnauthorizedSession;
    }
    if (expectedScope && !MatchesScope(ticket, *expectedScope)) {
        return VoiceError::UnauthorizedSession;
    }
    if (ticket.bound) {
        // A ticket is a single-use handshake credential; replay is rejected.
        return VoiceError::ReplayRejected;
    }
    if (endpointKey.empty()) {
        return VoiceError::UnauthorizedSession;
    }
    ticket.bound = true;
    ticket.boundEndpoint = endpointKey;
    ticket.boundAtMs = nowMs;
    return VoiceError::Ok;
}

VoiceError AudienceRouter::ValidateBoundSession(std::uint64_t tokenId, std::uint64_t routeId,
                                                std::uint64_t playerGuid,
                                                const std::string& endpointKey,
                                                std::uint64_t nowMs) {
    std::unordered_map<std::uint64_t, StoredTicket>::iterator itr = m_tickets.find(tokenId);
    if (itr == m_tickets.end()) {
        return VoiceError::UnauthorizedSession;
    }
    VoiceTicket& ticket = itr->second.ticket;
    if (ticket.version != kProtocolVersion) {
        return VoiceError::InvalidVersion;
    }
    if (nowMs >= ticket.expiresAtMs) {
        m_tickets.erase(itr);
        MarkRosterStateDirty();
        return VoiceError::TicketExpired;
    }
    if (!ticket.bound || ticket.boundEndpoint != endpointKey ||
        ticket.routeId != routeId || ticket.playerGuid != playerGuid) {
        return VoiceError::UnauthorizedSession;
    }
    return VoiceError::Ok;
}

bool AudienceRouter::RevokeTicket(std::uint64_t tokenId) {
    const bool removed = m_tickets.erase(tokenId) > 0;
    if (removed) {
        MarkRosterStateDirty();
    }
    return removed;
}

std::size_t AudienceRouter::RevokePlayer(std::uint64_t playerGuid) {
    std::size_t removed = 0;
    for (std::unordered_map<std::uint64_t, StoredTicket>::iterator itr = m_tickets.begin();
         itr != m_tickets.end();) {
        if (itr->second.ticket.playerGuid == playerGuid) {
            itr = m_tickets.erase(itr);
            ++removed;
        } else {
            ++itr;
        }
    }
    if (removed > 0) {
        MarkRosterStateDirty();
    }
    return removed;
}

std::size_t AudienceRouter::RevokeRoute(std::uint64_t routeId) {
    std::size_t removed = 0;
    for (std::unordered_map<std::uint64_t, StoredTicket>::iterator itr = m_tickets.begin();
         itr != m_tickets.end();) {
        if (itr->second.ticket.routeId == routeId) {
            itr = m_tickets.erase(itr);
            ++removed;
        } else {
            ++itr;
        }
    }
    if (removed > 0) {
        MarkRosterStateDirty();
    }
    return removed;
}

std::size_t AudienceRouter::SweepExpired(std::uint64_t nowMs) {
    std::size_t removed = 0;
    for (std::unordered_map<std::uint64_t, StoredTicket>::iterator itr = m_tickets.begin();
         itr != m_tickets.end();) {
        if (nowMs >= itr->second.ticket.expiresAtMs) {
            itr = m_tickets.erase(itr);
            ++removed;
        } else {
            ++itr;
        }
    }
    if (removed > 0) {
        MarkRosterStateDirty();
    }
    return removed;
}

bool AudienceRouter::GetTicket(std::uint64_t tokenId, VoiceTicket& out) const {
    std::unordered_map<std::uint64_t, StoredTicket>::const_iterator itr = m_tickets.find(tokenId);
    if (itr == m_tickets.end()) {
        return false;
    }
    out = itr->second.ticket;
    return true;
}

std::vector<AuthorizedSpeaker> AudienceRouter::BuildAuthorizedSpeakersForListener(
    std::uint64_t listenerGuid) const {
    std::vector<AuthorizedSpeaker> roster;
    if (listenerGuid == 0) {
        return roster;
    }
    // Index the newest speak-capable ticket per routeId in one O(T) pass so a
    // per-listener build no longer scans every ticket per route (FIXPR-02).
    std::unordered_map<std::uint64_t, const VoiceTicket*> bestByRouteId;
    bestByRouteId.reserve(m_tickets.size());
    for (std::unordered_map<std::uint64_t, StoredTicket>::const_iterator tit = m_tickets.begin();
         tit != m_tickets.end(); ++tit) {
        const VoiceTicket& ticket = tit->second.ticket;
        if ((ticket.speakMask & TICKET_SCOPE_SPEAK) == 0 || ticket.mediaKeyHex.size() != 64u ||
            ticket.keyId == 0) {
            continue;
        }
        std::unordered_map<std::uint64_t, const VoiceTicket*>::iterator existing =
            bestByRouteId.find(ticket.routeId);
        if (existing == bestByRouteId.end()) {
            bestByRouteId[ticket.routeId] = &ticket;
            continue;
        }
        const VoiceTicket* best = existing->second;
        if (best == nullptr ||
            ticket.issuedAtMs > best->issuedAtMs ||
            (ticket.issuedAtMs == best->issuedAtMs && ticket.tokenId > best->tokenId)) {
            existing->second = &ticket;
        }
    }

    for (std::unordered_map<std::uint64_t, RouteState>::const_iterator rit = m_routes.begin();
         rit != m_routes.end(); ++rit) {
        const RouteState& route = rit->second;
        if (route.routeId == 0 || route.playerGuid == 0 || route.playerGuid == listenerGuid) {
            continue;
        }
        std::unordered_map<std::uint64_t, const VoiceTicket*>::const_iterator bit =
            bestByRouteId.find(route.routeId);
        if (bit == bestByRouteId.end() || bit->second == nullptr ||
            bit->second->playerGuid != route.playerGuid) {
            continue;
        }
        const std::vector<std::uint64_t>::const_iterator lit =
            std::lower_bound(route.listeners.begin(), route.listeners.end(), listenerGuid);
        if (lit == route.listeners.end() || *lit != listenerGuid) {
            continue;
        }
        const std::size_t listenerIndex =
            static_cast<std::size_t>(lit - route.listeners.begin());
        if (listenerIndex >= 254u) {
            continue;
        }
        AuthorizedSpeaker entry;
        entry.routeId = route.routeId;
        entry.talkerId = static_cast<std::uint16_t>(listenerIndex + 1u);
        entry.mediaKeyHex = bit->second->mediaKeyHex;
        entry.keyId = bit->second->keyId;
        roster.push_back(entry);
    }
    std::sort(roster.begin(), roster.end(), [](const AuthorizedSpeaker& a, const AuthorizedSpeaker& b) {
        if (a.routeId != b.routeId) {
            return a.routeId < b.routeId;
        }
        return a.talkerId < b.talkerId;
    });
    return roster;
}

void AudienceRouter::RefreshAuthorizedSpeakerRosters() {
    // Dirty-generation cache: unchanged route/ticket/talker-key state does not
    // rebuild any listener roster across periodic 500 ms audit refreshes.
    if (m_rosterStateVersion == m_rosterRefreshedVersion) {
        ++m_rosterSkipCount;
        return;
    }
    ++m_rosterBuildCount;

    // Single pass over routes/speaker tickets computes every listener roster
    // once: O(T + R * L) instead of O(T * (R + T)) (FIXPR-02).
    std::unordered_map<std::uint64_t, const VoiceTicket*> bestByRouteId;
    bestByRouteId.reserve(m_tickets.size());
    for (std::unordered_map<std::uint64_t, StoredTicket>::const_iterator tit = m_tickets.begin();
         tit != m_tickets.end(); ++tit) {
        const VoiceTicket& ticket = tit->second.ticket;
        if ((ticket.speakMask & TICKET_SCOPE_SPEAK) == 0 || ticket.mediaKeyHex.size() != 64u ||
            ticket.keyId == 0) {
            continue;
        }
        std::unordered_map<std::uint64_t, const VoiceTicket*>::iterator existing =
            bestByRouteId.find(ticket.routeId);
        if (existing == bestByRouteId.end()) {
            bestByRouteId[ticket.routeId] = &ticket;
            continue;
        }
        const VoiceTicket* best = existing->second;
        if (best == nullptr ||
            ticket.issuedAtMs > best->issuedAtMs ||
            (ticket.issuedAtMs == best->issuedAtMs && ticket.tokenId > best->tokenId)) {
            existing->second = &ticket;
        }
    }

    std::unordered_map<std::uint64_t, std::vector<AuthorizedSpeaker> > listenerRosters;
    for (std::unordered_map<std::uint64_t, RouteState>::const_iterator rit = m_routes.begin();
         rit != m_routes.end(); ++rit) {
        const RouteState& route = rit->second;
        if (route.routeId == 0 || route.playerGuid == 0) {
            continue;
        }
        std::unordered_map<std::uint64_t, const VoiceTicket*>::const_iterator bit =
            bestByRouteId.find(route.routeId);
        if (bit == bestByRouteId.end() || bit->second == nullptr ||
            bit->second->playerGuid != route.playerGuid) {
            continue;
        }
        const VoiceTicket* speakerTicket = bit->second;
        const std::size_t listenerLimit = std::min<std::size_t>(route.listeners.size(), 254u);
        for (std::size_t idx = 0; idx < listenerLimit; ++idx) {
            const std::uint64_t listenerGuid = route.listeners[idx];
            if (listenerGuid == 0 || listenerGuid == route.playerGuid) {
                continue;
            }
            AuthorizedSpeaker entry;
            entry.routeId = route.routeId;
            entry.talkerId = static_cast<std::uint16_t>(idx + 1u);
            entry.mediaKeyHex = speakerTicket->mediaKeyHex;
            entry.keyId = speakerTicket->keyId;
            listenerRosters[listenerGuid].push_back(entry);
        }
    }

    for (std::unordered_map<std::uint64_t, std::vector<AuthorizedSpeaker> >::iterator rit =
             listenerRosters.begin();
         rit != listenerRosters.end(); ++rit) {
        std::sort(rit->second.begin(), rit->second.end(),
                  [](const AuthorizedSpeaker& a, const AuthorizedSpeaker& b) {
                      if (a.routeId != b.routeId) {
                          return a.routeId < b.routeId;
                      }
                      return a.talkerId < b.talkerId;
                  });
    }

    for (std::unordered_map<std::uint64_t, StoredTicket>::iterator itr = m_tickets.begin();
         itr != m_tickets.end(); ++itr) {
        std::vector<AuthorizedSpeaker>& current = itr->second.ticket.authorizedSpeakers;
        std::unordered_map<std::uint64_t, std::vector<AuthorizedSpeaker> >::const_iterator found =
            listenerRosters.find(itr->second.ticket.playerGuid);
        static const std::vector<AuthorizedSpeaker> kEmptyRoster;
        const std::vector<AuthorizedSpeaker>& next =
            (found == listenerRosters.end()) ? kEmptyRoster : found->second;
        bool same = (current.size() == next.size());
        for (std::size_t i = 0; same && i < next.size(); ++i) {
            same = current[i].routeId == next[i].routeId &&
                   current[i].talkerId == next[i].talkerId &&
                   current[i].keyId == next[i].keyId &&
                   current[i].mediaKeyHex == next[i].mediaKeyHex;
        }
        if (!same) {
            current = next;
        }
    }
    m_rosterRefreshedVersion = m_rosterStateVersion;
}

} // namespace twow_voice
