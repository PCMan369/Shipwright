#ifdef NDEBUG
#undef NDEBUG
#endif

#include "EnemySyncProtocol.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

int main() {
    using namespace EnemySyncProtocol;

    const auto identityA = MakeStaticEntityId(96, 2, 17, 42, -1);
    assert(identityA == MakeStaticEntityId(96, 2, 17, 42, -1));
    assert(identityA != MakeStaticEntityId(96, 3, 17, 42, -1));
    assert(identityA != MakeStaticEntityId(96, 2, 18, 42, -1));
    assert(identityA != MakeStaticEntityId(96, 2, 17, 43, -1));

    // Only the TASK-005 supported families and their native actor variants are accepted.
    assert(IsSupportedEnemyVariant(1, -1)); // Red Tektite
    assert(!IsSupportedEnemyVariant(1, -2)); // Blue Tektite is outside this batch
    assert(IsSupportedEnemyVariant(2, 0));   // Normal Deku Baba
    assert(IsSupportedEnemyVariant(2, 1));   // Big Deku Baba
    assert(!IsSupportedEnemyVariant(2, 2));  // no third "withered" actor variant
    assert(IsSupportedEnemyVariant(3, 0));   // Normal Wolfos
    assert(IsSupportedEnemyVariant(3, 1));   // White Wolfos
    assert(!IsSupportedEnemyVariant(3, 2));
    assert(!IsSupportedEnemyVariant(0, 0));
    assert(!IsSupportedEnemyVariant(4, 0));

    // Enemy contact damage is sent in packet units (the receiver multiplies by eight).
    assert(ToDamagePacketUnits(0) == 0);
    assert(ToDamagePacketUnits(7) == 0);
    assert(ToDamagePacketUnits(8) == 1); // Tektite contact = half a heart
    assert(ToDamagePacketUnits(16) == 2);

    assert(ShouldEnableEnemyDamageCollision(true, true, true, true, true));
    assert(!ShouldEnableEnemyDamageCollision(false, true, true, true, true));
    assert(!ShouldEnableEnemyDamageCollision(true, false, true, true, true));
    assert(!ShouldEnableEnemyDamageCollision(true, true, false, true, true));
    assert(!ShouldEnableEnemyDamageCollision(true, true, true, false, true));
    assert(!ShouldEnableEnemyDamageCollision(true, true, true, true, false));

    assert(IsCombatTargetEligible(true, false, true, true));
    assert(!IsCombatTargetEligible(true, true, true, true)); // paused players stay in area, not in combat
    assert(!IsCombatTargetEligible(true, false, false, true));
    assert(!IsCombatTargetEligible(true, false, true, false));
    assert(SelectLowestEligibleAuthority({ 12, 80, 21 }) == 12);
    assert(SelectLowestEligibleAuthority({ 80, 21 }) == 21);
    assert(SelectLowestEligibleAuthority({}) == 0);
    assert(CanAcceptAuthorityTerm(1, 0, true, false));
    assert(CanAcceptAuthorityTerm(2, 0, true, false)); // late join after earlier handoffs
    assert(!CanAcceptAuthorityTerm(0, 0, true, false));
    assert(CanAcceptAuthorityTerm(2, 1, false, true));
    assert(CanAcceptAuthorityTerm(3, 1, false, true)); // catch up after missed handoffs
    assert(!CanAcceptAuthorityTerm(1, 1, false, true));
    assert(!CanAcceptAuthorityTerm(2, 3, false, true)); // delayed old owner packet
    assert(MakeDynamicEntityId(1234, 1) == "dynamic:1234:1");
    assert(MakeDynamicEntityId(1234, 1) != MakeDynamicEntityId(1234, 2));

    assert(MatchesArea("team-a", 96, 2, "team-a", 96, 2, true, true));
    assert(!MatchesArea("team-a", 96, 2, "team-b", 96, 2, true, true));
    assert(!MatchesArea("team-a", 96, 2, "team-a", 96, 3, true, true));
    assert(!MatchesArea("team-a", 96, 2, "team-a", 96, 2, false, true));
    assert(!MatchesArea("team-a", 96, 2, "team-a", 96, 2, true, false));
    const uint32_t firstAuthority = RetainAreaAuthority(0, SelectInitialAuthority(80, false));
    assert(firstAuthority == 80);
    assert(RetainAreaAuthority(firstAuthority, SelectInitialAuthority(12, true)) == 80);
    assert(ShouldWinInitialAuthorityTie(12, 80));
    assert(!ShouldWinInitialAuthorityTie(80, 12));
    assert(SelectInitialAuthority(12, true) == 0);
    assert(kAuthorityDiscoveryFrames == 90);
    assert(ShouldRequestAreaSnapshot(false, false, false));
    assert(!ShouldRequestAreaSnapshot(false, true, false));
    assert(!ShouldRequestAreaSnapshot(true, false, false));
    assert(!ShouldRequestAreaSnapshot(false, false, true));

    assert(kInitialAuthoritySnapshotRetries == 1);
    assert(ShouldRetryAreaSnapshotBeforeInitialElection(false, true, false, 0, 1, 90, 90));
    assert(!ShouldRetryAreaSnapshotBeforeInitialElection(true, true, false, 0, 1, 90, 90));
    assert(!ShouldRetryAreaSnapshotBeforeInitialElection(false, false, false, 0, 1, 90, 90));
    assert(!ShouldRetryAreaSnapshotBeforeInitialElection(false, true, true, 0, 1, 90, 90));
    assert(!ShouldRetryAreaSnapshotBeforeInitialElection(false, true, false, 1, 1, 90, 90));
    assert(!ShouldRetryAreaSnapshotBeforeInitialElection(false, true, false, 0, 1, 89, 90));

    // One authority selects the nearest eligible player; ties are deterministic.
    assert(SelectNearestTarget({ { 12, 400.0f }, { 81, 100.0f } }) == 81);
    assert(SelectNearestTarget({ { 12, 25.0f }, { 81, 100.0f } }) == 12);

    // A single player is a valid complete encounter; no party quorum is required.
    assert(SelectNearestTarget({ { 12, 144.0f } }) == 12); // local player alone
    assert(SelectNearestTarget({ { 81, 144.0f } }) == 81); // remote player alone
    assert(SelectNearestTarget({ { 81, 49.0f }, { 12, 49.0f } }) == 12);
    assert(SelectNearestTarget({ { 12, 49.0f }, { 81, 49.0f } }) == 12);
    assert(SelectNearestTarget({ { 0, 1.0f }, { 12, std::numeric_limits<float>::infinity() },
                                 { 81, -1.0f } }) == 0);
    assert(SelectNearestTarget({}) == 0);

    // A Deku Baba keeps its chosen player throughout one attack cycle.
    const std::vector<TargetCandidate> twoTargets = { { 12, 400.0f }, { 81, 100.0f } };
    assert(SelectTargetCandidate(twoTargets, 12, true) == 12); // don't switch mid-lunge
    assert(SelectTargetCandidate(twoTargets, 12, false) == 81); // waiting selects the nearest
    assert(SelectTargetCandidate({ { 81, 100.0f } }, 12, true) == 81); // invalidated target falls back
    assert(SelectTargetCandidate(twoTargets, 0, true) == 81); // no prior target selects nearest

    uint64_t epoch = 0;
    uint64_t sequence = 99;
    assert(ApplySnapshotSequence(1001, 1, epoch, sequence));
    assert(epoch == 1001);
    assert(sequence == 1);
    assert(!ApplyUpdateSequence(1001, 1, epoch, sequence)); // duplicate
    assert(ApplyUpdateSequence(1001, 2, epoch, sequence));
    assert(!ApplyUpdateSequence(1001, 1, epoch, sequence)); // stale
    assert(ApplySnapshotSequence(2002, 1, epoch, sequence)); // new epoch resets sequence
    assert(epoch == 2002);
    assert(sequence == 1);

    std::unordered_map<std::string, bool> outcomes;
    bool accepted = false;
    assert(!TryGetRequestOutcome(outcomes, "client-1:1", accepted));
    RememberRequest(outcomes, "client-1:1", true);
    assert(TryGetRequestOutcome(outcomes, "client-1:1", accepted) && accepted);
    RememberRequest(outcomes, "client-1:2", false);
    assert(TryGetRequestOutcome(outcomes, "client-1:2", accepted) && !accepted);
    assert(!TryGetRequestOutcome(outcomes, "client-2:1", accepted));

    assert(ShouldTombstoneOnActorDestroy(true));
    // A live actor teardown is recoverable, even when scene/room IDs stay the same
    // (for example, a death/respawn that rebuilds the local actor context).
    assert(!ShouldTombstoneOnActorDestroy(false));

    bool defeated = false;
    bool removed = false;
    ApplyLifecycle(true, false, defeated, removed);
    assert(defeated && !removed);
    assert(ShouldPlayDeathSequence(defeated, removed));
    assert(!ShouldRemoveImmediately(removed));
    ApplyLifecycle(false, true, defeated, removed);
    assert(defeated && removed);
    assert(!ShouldPlayDeathSequence(defeated, removed));
    assert(ShouldRemoveImmediately(removed));
    ApplyLifecycle(false, false, defeated, removed); // stale live state cannot resurrect a tombstone
    assert(defeated && removed);

    return 0;
}
