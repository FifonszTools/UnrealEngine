// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "CoreTypes.h"
#include "Misc/EnumClassFlags.h"
#include "UObject/NameTypes.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/**
 * Which automation root a case variant is registered under: the gating root, or the pending root for a variant known to
 * fail. A variant is pending when the pending list names it or when its host lacks a capability the case needs.
 */
namespace UE::NetPhysics::Tests
{

enum class ENetPhysRoot : uint8
{
	/** NetPhysics.: cases expected to pass. */
	Main,
	/** NetPhysicsPending.: cases known to fail, run only on request. */
	Pending,
};

NETPHYSICSTESTKIT_API const TCHAR* LexToString(ENetPhysRoot Root);

/** What a case needs from the host that carries its bodies. */
enum class ENetPhysHostCapability : uint32
{
	None = 0,
	/** A simulated, replicated body. */
	Body = 1 << 0,
	/** A possessed pawn with input and state replication. */
	Pawn = 1 << 1,
	/** A replication mode chosen per body. */
	ModePerBody = 1 << 2,
	/** A body that is an actor of a class another test module brings. */
	ActorClass = 1 << 3,
};
ENUM_CLASS_FLAGS(ENetPhysHostCapability)

enum class ENetPhysPendingKind : uint8
{
	/** The case asserts intended behaviour that the code is read not to have. */
	KnownGap,
	/** The Entity host cannot do what the case needs. */
	EntityGap,
};

/** Whose work would make a pending case pass. */
enum class ENetPhysPendingSide : uint8
{
	SGPhysics,
	SGNetworking,
	SGCharacter,
	SGCore,
	NetPhysics,
	Cadence,
	Other,
};

NETPHYSICSTESTKIT_API const TCHAR* LexToString(ENetPhysPendingSide Side);

struct FNetPhysPendingEntry
{
	const TCHAR* CaseId = nullptr;
	/** NAME_None: every host. */
	FName Host;
	/** NAME_None: every driver. */
	FName Driver;
	ENetPhysPendingKind Kind = ENetPhysPendingKind::KnownGap;
	ENetPhysPendingSide Side = ENetPhysPendingSide::Other;
	const TCHAR* Reason = nullptr;
};

/** The cases routed to the pending root by id. Routing by a missing host capability needs no entry. */
NETPHYSICSTESTKIT_API TConstArrayView<FNetPhysPendingEntry> GetPendingList();

struct FNetPhysRouting
{
	ENetPhysRoot Root = ENetPhysRoot::Main;
	/** The list entry that sent the variant to the pending root, null when a missing capability or nothing did. */
	const FNetPhysPendingEntry* Entry = nullptr;
	ENetPhysHostCapability MissingCapabilities = ENetPhysHostCapability::None;
};

/** The id that leads a case name: "RSM-02" of "RSM-02 One forced divergence". */
NETPHYSICSTESTKIT_API FStringView GetCaseId(FStringView CaseName);

/** Pure: the root of one case variant. Host is NAME_None for a case that names no host. */
NETPHYSICSTESTKIT_API FNetPhysRouting SelectRoot(FStringView CaseId, FName Host, FName Driver, ENetPhysHostCapability Needs, ENetPhysHostCapability HostHas, TConstArrayView<FNetPhysPendingEntry> PendingList);

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
