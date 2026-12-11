// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "UObject/WeakObjectPtr.h"

class UObject;

namespace UE::ToolsetRegistry
{

/** Outcome of attempting to restore a single agent undo record. */
enum class EAgentRecordRestoreOutcome : uint8
{
	/** The object's pre-capture state was applied. */
	Restored,
	/** An object created during the capture window was destroyed. */
	DestroyedCreated,
	/**
	 * The record failed validation (unresolvable object, dead class, or a
	 * pre-state captured from a garbage object); nothing was applied.
	 */
	SkippedInvalid,
	/**
	 * A capture made after this one (by another entry, a capturing call, or
	 * work kept for good) still holds the object, so this pre-state would put
	 * back a value that capture has yet to undo; nothing was applied.
	 */
	SkippedSuperseded,
	/** The object's class is excluded from restore (identity-only record); nothing was applied. */
	SkippedExcluded,
	/** A deleted actor/component whose level membership can't be revived here; left removed. */
	SkippedDeletedWorldObject,
	/**
	 * The editor reset undo while the call was capturing, which kept the
	 * call's changes up to then for good; the record was dropped unrestored.
	 */
	SkippedKeptByEditorReset,
	/**
	 * An editor lifecycle event (PIE, a map change, a package reload)
	 * discarded the call's capture before the call failed, so the record was
	 * dropped unrestored.
	 */
	SkippedCaptureDiscarded,
	/**
	 * The object, or the object it belongs to, was created during the capture
	 * window and then taken over by the editor before the window closed:
	 * saved to disk, or flagged transient by an editor cache. It was left as
	 * the window left it, since destroying or restoring only part of it would
	 * leave it broken; nothing was applied.
	 */
	SkippedKeptCreated,
};

/** Restore report for one record. */
struct FAgentRecordRestoreReport
{
	/**
	 * Full path of the recorded object as of the report, or as of its capture
	 * when the object no longer resolves.
	 */
	FString ObjectPath;

	/** What happened to the record during restore. */
	EAgentRecordRestoreOutcome Outcome = EAgentRecordRestoreOutcome::SkippedInvalid;

	/**
	 * For a destroyed created object, whether its name is free for a new
	 * object at once. A destroyed actor or component keeps its name in its
	 * outer until garbage collection takes it.
	 */
	bool bNameReleased = false;

	/**
	 * Whether the agent could refer to the object on its own. False for an
	 * object in the transient package, such as a factory, a call's result
	 * object or a thumbnail world; for an object inside another object the
	 * same call created, which goes with that object or is named by it; and
	 * for a destroyed created package, which its asset names. Always true for
	 * a record dropped before the restore, since no store is left to tell.
	 */
	bool bAddressableByAgent = true;
};

/** A record dropped without being restored, kept so a later rollback can still name its object. */
struct FAgentUnrestoredRecord
{
	/** The recorded object, while it is still alive. */
	TWeakObjectPtr<UObject> Object;

	/** Full path of the object when its record was dropped, for when Object no longer resolves. */
	FString ObjectPathWhenDropped;
};

/**
 * For each object a set of stores holds a restorable record for, the newest
 * capture sequence among those records.
 */
using FAgentHeldCaptures = TMap<const UObject*, uint64>;

} // namespace UE::ToolsetRegistry
