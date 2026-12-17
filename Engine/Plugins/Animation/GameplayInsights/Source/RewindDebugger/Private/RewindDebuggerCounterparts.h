// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "RewindDebuggerTypes.h"

class IGameplayProvider;

namespace UE::RewindDebugger
{

/**
 * Appends, for each id already in InOutObjectIds, the id of the same object in another world of the recording.
 * Lets a client-world selection also surface the server-side copy, which is where server-authoritative systems record.
 *
 * The replication identity is the only matching signal.
 * It is not proof by itself: identities are unique per NetDriver, so a reconnect or travel can hand one to an unrelated object later.
 * A candidate is therefore taken only when it is alive at Time, shares the selection's class, and sits in another played world.
 * The selection itself is not held to Time, so it keeps its counterpart while scrubbed outside its own lifetime.
 * The authority copy is preferred where there is a choice; at most one counterpart is added per id.
 * An id whose identity does not resolve gets no counterpart, including everything that never replicated.
 *
 * Actors and SceneGraph entities (/Script/Entity.BaseEntity) only: other ids are skipped.
 * Components reach the tree as children of their owner's counterpart track.
 * No-op for fewer than two played worlds, or when neither AActor nor /Script/Entity.BaseEntity was traced.
 *
 * The caller must already hold the provider read lock.
 * Split out of FRewindDebugger::AppendCrossWorldCounterparts to be testable.
 */
void AppendCounterpartsFromProvider(const IGameplayProvider& GameplayProvider, double Time, TArray<::RewindDebugger::FObjectId>& InOutObjectIds);

} // namespace UE::RewindDebugger
