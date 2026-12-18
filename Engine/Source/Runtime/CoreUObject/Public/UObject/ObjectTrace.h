// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Trace/Config.h"

#ifndef UE_UOBJECT_TRACE_ENABLED
#define UE_UOBJECT_TRACE_ENABLED UE_TRACE_MINIMAL_ENABLED
#endif

#ifndef UE_UOBJECT_TRACE_REFERENCES_ENABLED
#define UE_UOBJECT_TRACE_REFERENCES_ENABLED UE_UOBJECT_TRACE_ENABLED
#endif

namespace UE::Trace
{
enum class EUObjectTraceFlags : uint32
{
	None = 0,
	IncludeTotalResourceSizes = 1 << 0,
	IncludePackageTotalResourceSizes = 1 << 1,
	/**
	 * Also trace the objects the engine's object iterators hide: unreachable, pending construction, or being
	 * async loaded. Their id, class, outer, flags and name are always safe to read and are traced; the extra
	 * events that call virtuals or read members (resource sizes, Verse path, struct/package details) are withheld.
	 * Intended for debugging UObject bookkeeping, not for memory snapshots.
	 */
	IncludeSkipped = 1 << 2,
	/** Also trace objects flagged Garbage. They are fully constructed and are traced in full. */
	IncludeGarbage = 1 << 3,
	/**
	 * Also trace the strong references the garbage collector follows between non-permanent objects, the FGCObjects
	 * that reference objects, and each object's root, refcount and cluster state, so the analysis can tell what keeps
	 * an object alive. Ignored where UE_UOBJECT_TRACE_REFERENCES_ENABLED is 0.
	 */
	IncludeReferences = 1 << 4,
	/**
	 * Run a full garbage collection before the snapshot, so objects that are already unreachable aren't measured and
	 * repeated snapshots agree. It hitches the game thread for as long as a full collection takes.
	 */
	CollectGarbageFirst = 1 << 5,
};
} // namespace UE::Trace

#if UE_UOBJECT_TRACE_ENABLED

#include "Containers/UnrealString.h"
#include "Trace/Trace.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include <atomic>

UE_TRACE_MINIMAL_CHANNEL_EXTERN(CoreUObjectChannel, COREUOBJECT_API)

class UObject;

namespace UE::Trace
{

class FUObjectTrace
{
public:
	static bool IsCapturingSnapshot() { return bIsCapturingSnapshot; }
	COREUOBJECT_API static void StartCapturingSnapshot(EUObjectTraceFlags Options = EUObjectTraceFlags::None);
	COREUOBJECT_API static void OutputBeginSnapshot(EUObjectTraceFlags Options = EUObjectTraceFlags::None);
	COREUOBJECT_API static void OutputEndSnapshot(EUObjectTraceFlags Options = EUObjectTraceFlags::None, uint32 MetricsCollectionId = 0);
	/**
	 * Traces one object. Objects the engine's object iterators hide (unreachable, pending construction, being
	 * async loaded) get only the base event, since calling their virtuals or reading their members is not safe.
	 */
	COREUOBJECT_API static bool OutputObjectSpec(UObjectBase* Object, EUObjectTraceFlags Options = EUObjectTraceFlags::None);
	COREUOBJECT_API static void OutputObjectRef(UObjectBase* Referencer, UObjectBase* Object);

	COREUOBJECT_API static FName GetSnapshotMetricsReason();

private:
	static std::atomic<bool> bIsCapturingSnapshot;

	/** Internal flags of objects that only get the base event. Cached for the duration of a capture. */
	static EInternalObjectFlags UnsafeObjectFlags;
};

} // namespace UE::Trace

#endif // UE_UOBJECT_TRACE_ENABLED
