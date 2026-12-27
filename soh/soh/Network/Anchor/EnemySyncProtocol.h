#pragma once

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

namespace EnemySyncProtocol {

inline bool IsSupportedEnemyVariant(uint8_t family, int16_t variant) {
    switch (family) {
        case 1: return variant == -1; // Red Tektite
        case 2: return variant == 0 || variant == 1; // Normal / Big Deku Baba
        case 3: return variant == 0 || variant == 1; // Normal / White Wolfos
        default: return false;
    }
}

struct TargetCandidate {
    uint32_t clientId;
    float distanceSquared;
};

inline uint8_t ToDamagePacketUnits(uint8_t damage) {
    // DAMAGE_PLAYER expands one packet unit into eight health units.
    return static_cast<uint8_t>(damage / 8);
}

inline bool ShouldEnableEnemyDamageCollision(bool encounterActive, bool isAuthority, bool dummyInArea,
                                             bool dummyAvailable, bool isSelectedTarget) {
    return encounterActive && isAuthority && dummyInArea && dummyAvailable && isSelectedTarget;
}

inline bool IsCombatTargetEligible(bool inArea, bool paused, bool alive, bool dummyAvailable) {
    return inArea && !paused && alive && dummyAvailable;
}

inline uint32_t SelectLowestEligibleAuthority(const std::vector<uint32_t>& clientIds) {
    uint32_t selected = 0;
    for (uint32_t clientId : clientIds) {
        if (clientId != 0 && (selected == 0 || clientId < selected)) selected = clientId;
    }
    return selected;
}

inline bool CanAcceptAuthorityTerm(uint64_t incomingTerm, uint64_t currentTerm, bool isInitial, bool isTakeover) {
    // A player joining an already-running area may first see authority term N > 1.
    // Existing members may also miss multiple transitions while paused/out of area.
    // Accept a takeover only from an eligible area member and only at a strictly
    // newer term; delayed lower/equal-term packets remain stale.
    if (isInitial) return currentTerm == 0 && incomingTerm > 0;
    return isTakeover && incomingTerm > currentTerm;
}

inline std::string MakeDynamicEntityId(uint64_t epoch, uint64_t spawnSerial) {
    return "dynamic:" + std::to_string(epoch) + ":" + std::to_string(spawnSerial);
}

inline uint32_t SelectNearestTarget(const std::vector<TargetCandidate>& candidates) {
    uint32_t selectedClientId = 0;
    float nearestDistanceSquared = std::numeric_limits<float>::max();

    for (const TargetCandidate& candidate : candidates) {
        if (candidate.clientId == 0 || !std::isfinite(candidate.distanceSquared) ||
            candidate.distanceSquared < 0.0f) {
            continue;
        }

        if (candidate.distanceSquared < nearestDistanceSquared ||
            (candidate.distanceSquared == nearestDistanceSquared &&
             (selectedClientId == 0 || candidate.clientId < selectedClientId))) {
            selectedClientId = candidate.clientId;
            nearestDistanceSquared = candidate.distanceSquared;
        }
    }

    return selectedClientId;
}

inline uint32_t SelectTargetCandidate(const std::vector<TargetCandidate>& candidates, uint32_t preferredClientId,
                                      bool retainPreferred) {
    if (retainPreferred && preferredClientId != 0) {
        for (const TargetCandidate& candidate : candidates) {
            if (candidate.clientId == preferredClientId && std::isfinite(candidate.distanceSquared) &&
                candidate.distanceSquared >= 0.0f) {
                return preferredClientId;
            }
        }
    }
    return SelectNearestTarget(candidates);
}

inline std::string MakeStaticEntityId(int16_t scene, int8_t room, int16_t actorListIndex, int16_t actorId,
                                      int16_t params) {
    return std::to_string(scene) + ":" + std::to_string(room) + ":" + std::to_string(actorListIndex) + ":" +
           std::to_string(actorId) + ":" + std::to_string(params);
}

inline uint32_t SelectInitialAuthority(uint32_t ownClientId, bool hasOtherAreaMember) {
    return ownClientId != 0 && !hasOtherAreaMember ? ownClientId : 0;
}

inline uint32_t RetainAreaAuthority(uint32_t currentAuthority, uint32_t candidateAuthority) {
    return currentAuthority != 0 ? currentAuthority : candidateAuthority;
}

inline constexpr uint32_t kAuthorityDiscoveryFrames = 90;

inline bool ShouldRequestAreaSnapshot(bool snapshotReceived, bool requestPending, bool isAuthority) {
    return !snapshotReceived && !requestPending && !isAuthority;
}

// A returning client may initially see stale peer area metadata. Give the
// snapshot request one full retry window before it self-elects and fences the
// real area's authority. This preserves the bounded solo fallback.
inline constexpr uint8_t kInitialAuthoritySnapshotRetries = 1;

inline bool ShouldRetryAreaSnapshotBeforeInitialElection(bool snapshotReceived, bool requestPending,
                                                          bool peerRequestedAuthority, uint8_t retryCount,
                                                          uint8_t maxRetries, uint32_t elapsedFrames,
                                                          uint32_t retryFrames) {
    return !snapshotReceived && requestPending && !peerRequestedAuthority && retryCount < maxRetries &&
           elapsedFrames >= retryFrames;
}

inline bool ShouldWinInitialAuthorityTie(uint32_t ownClientId, uint32_t requesterClientId) {
    return ownClientId != 0 && requesterClientId != 0 && ownClientId < requesterClientId;
}

inline bool MatchesArea(const std::string& expectedTeam, int16_t expectedScene, int8_t expectedRoom,
                        const std::string& actualTeam, int16_t actualScene, int8_t actualRoom, bool online,
                        bool saveLoaded) {
    return online && saveLoaded && actualTeam == expectedTeam && actualScene == expectedScene &&
           actualRoom == expectedRoom;
}

inline void ResetSequenceForEpoch(uint64_t incomingEpoch, uint64_t& entryEpoch, uint64_t& sequence) {
    if (incomingEpoch != 0 && entryEpoch != incomingEpoch) {
        entryEpoch = incomingEpoch;
        sequence = 0;
    }
}

inline bool ApplySnapshotSequence(uint64_t incomingEpoch, uint64_t incomingSequence, uint64_t& entryEpoch,
                                  uint64_t& currentSequence) {
    if (incomingEpoch == 0) {
        return false;
    }
    ResetSequenceForEpoch(incomingEpoch, entryEpoch, currentSequence);
    if (incomingSequence < currentSequence) {
        return false;
    }
    currentSequence = incomingSequence;
    return true;
}

inline bool ApplyUpdateSequence(uint64_t incomingEpoch, uint64_t incomingSequence, uint64_t& entryEpoch,
                                uint64_t& currentSequence) {
    if (incomingEpoch == 0) {
        return false;
    }
    ResetSequenceForEpoch(incomingEpoch, entryEpoch, currentSequence);
    if (incomingSequence <= currentSequence) {
        return false;
    }
    currentSequence = incomingSequence;
    return true;
}

inline bool TryGetRequestOutcome(const std::unordered_map<std::string, bool>& outcomes, const std::string& requestId,
                                 bool& accepted) {
    const auto it = outcomes.find(requestId);
    if (it == outcomes.end()) {
        return false;
    }
    accepted = it->second;
    return true;
}

inline void RememberRequest(std::unordered_map<std::string, bool>& outcomes, const std::string& requestId,
                            bool accepted) {
    outcomes[requestId] = accepted;
}

inline bool ShouldTombstoneOnActorDestroy(bool defeated) {
    // Actor-context teardown can happen during a respawn without changing the
    // scene/room IDs. Only confirmed enemy defeat is a permanent tombstone.
    return defeated;
}

inline void ApplyLifecycle(bool incomingDefeated, bool incomingRemoved, bool& defeated, bool& removed) {
    defeated = defeated || incomingDefeated || incomingRemoved;
    removed = removed || incomingRemoved;
}

inline bool ShouldPlayDeathSequence(bool defeated, bool removed) {
    return defeated && !removed;
}

inline bool ShouldRemoveImmediately(bool removed) {
    return removed;
}

} // namespace EnemySyncProtocol
