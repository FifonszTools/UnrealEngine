// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/ObjectTrace.h"

#if UE_UOBJECT_TRACE_REFERENCES_ENABLED

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Misc/EnumClassFlags.h"
#include "UObject/NameTypes.h"

class UObject;

namespace UE::Trace::ObjectTracePrivate
{

/**
 * The garbage collection state an ObjectGCInfo event carries, in bits the trace owns: the runtime maps its own
 * EInternalObjectFlags onto them, so a trace reads the same whatever build analyses it. TraceServices'
 * EObjectGCInfoFlags must match.
 */
enum class EObjectGCInfoFlags : uint32
{
	None = 0,
	/** Any of EInternalObjectFlags_RootFlags: garbage collection keeps the object. The bits below say which. */
	Root = 1 << 0,
	RootSet = 1 << 1,
	Native = 1 << 2,
	/** Async, AsyncLoadingPhase1 or AsyncLoadingPhase2. */
	Async = 1 << 3,
	LoaderImport = 1 << 4,
	Borrowed = 1 << 5,
	ClusterRoot = 1 << 6,
};
ENUM_CLASS_FLAGS(EObjectGCInfoFlags);

/** Receives what CollectObjectReferences finds: trace events for a snapshot, or a test's records. */
class IObjectReferenceSink
{
public:
	virtual ~IObjectReferenceSink() = default;

	/** A label is a member name; label 0, unlabelled, is never sent. */
	virtual void OnLabel(uint16 LabelId, FName Name) = 0;
	/** Id has ObjectExternalReferencerIdBit set: an FGCObject, named by its GetReferencerName. */
	virtual void OnExternalReferencer(uint32 Id, const FString& Name) = 0;
	/** Part of a referencer's references; a referencer with many is split over several calls. */
	virtual void OnReferences(uint32 ReferencerId, TConstArrayView<uint32> ObjectIds, TConstArrayView<uint16> LabelIds) = 0;
	/** For a referencer with a root flag, a refcount or a cluster. */
	virtual void OnGCInfo(uint32 ObjectId, EObjectGCInfoFlags Flags, int32 RefCount, uint32 ClusterRootId) = 0;
};

struct FObjectReferenceStats
{
	uint32 NumReferencers = 0;
	uint32 NumReferences = 0;
	uint32 NumReferencesToPermanentObjects = 0;
	uint32 NumExternalReferencers = 0;
	uint32 NumGCInfos = 0;
	uint32 NumLabels = 0;
};

/** The bit that marks an external referencer id. */
inline constexpr uint32 ExternalReferencerIdBit = 0x80000000u;

/**
 * Collects the strong references garbage collection would follow from Referencers, one per referencer, object and label, as a
 * snapshot traces them, each labelled with the member that holds it. References to permanent objects and the Class,
 * Outer and external package references are left out. Include FGCObject::GGCObjectReferencer to get the FGCObjects.
 * Call it on the game thread, under the GC lock. The collector pads Referencers for its own use.
 */
FObjectReferenceStats CollectObjectReferences(TArray<UObject*>& Referencers, IObjectReferenceSink& Sink);

} // namespace UE::Trace::ObjectTracePrivate

#endif // UE_UOBJECT_TRACE_REFERENCES_ENABLED
