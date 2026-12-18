// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#include "Containers/ArrayView.h"
#include "Templates/Function.h"
#include "UObject/NameTypes.h"

// TraceServices
#include "TraceServices/Model/AnalysisSession.h"

namespace TraceServices
{

FUtf8String FunctionFlagsToUtf8String(uint32 Flags);

enum class EObjectInfoFlags : uint32
{
	None = 0,
	IsField  = 1 << 0,
	IsStruct = 1 << 1,
	IsClass = 1 << 2,
	IsFunction = 1 << 3,
	IsPackage = 1 << 4,
	/**
	 * A non-package whose outer is not in the snapshot (the walk skipped it, e.g. as garbage) or whose outer chain loops.
	 * The object is a root of the inclusive sizes, like a package.
	 */
	IsOuterMissing = 1 << 5,
};
ENUM_CLASS_FLAGS(EObjectInfoFlags);

struct FObjectInfo
{
	uint32 Id = uint32(-1);
	uint32 ClassId = uint32(-1);
	uint32 OuterId = uint32(-1);
	const TCHAR* Name = nullptr;
	uint32 Flags = 0;
	EObjectInfoFlags FlagsEx = EObjectInfoFlags::None;

	const TCHAR* VersePath = nullptr;

	/** Exclusive estimated memory: the object's own resource size, not its sub-objects'. */
	uint64 SystemMemoryBytes = 0;
	uint64 VideoMemoryBytes = 0;

	/**
	 * Inclusive estimated memory: the exclusive size plus the inclusive sizes of the objects outered to it.
	 * Computed by the analyzer when the snapshot ends; the totals the runtime traced are kept separately (IObjectSnapshot::GetTracedTotalMemorySizes).
	 */
	uint64 TotalSystemMemoryBytes = 0;
	uint64 TotalVideoMemoryBytes = 0;

	uint32 SuperId = uint32(-1);
	uint32 InheritanceSuperId = uint32(-1);
	int32 StructureSize = 0;

	uint32 FunctionFlags = 0;
	uint8 FunctionNumParms = 0;
	uint16 FunctionParmsSize = 0;

	uint64 PackageId = 0;
	const TCHAR* PackagePath = nullptr;
	const TCHAR* SourcePackageName = nullptr; // Editor source package name; set when it differs from the runtime Name (e.g. streamed/instanced level packages)
};

struct FObjectReferenceInfo
{
	/** An object id, or an external referencer id (ObjectExternalReferencerIdBit set) for an FGCObject. */
	uint32 ReferencerId = 0;
	uint32 ObjectId = 0;
	/** Names the member holding the reference (IObjectSnapshot::GetReferenceLabel), or 0 when unknown. */
	uint16 LabelId = 0;
};

/** Referencers that are not objects (FGCObjects) have ids with this bit set. */
inline constexpr uint32 ObjectExternalReferencerIdBit = 0x80000000u;

/** Garbage collection state of an object with a root flag, a refcount or a cluster (the IncludeReferences option). */
/**
 * The garbage collection state the runtime traces for an object, in bits the trace owns: the runtime maps its own
 * EInternalObjectFlags onto them (EObjectGCInfoFlags in CoreUObject's ObjectTraceReferences.h, which must match).
 */
enum class EObjectGCInfoFlags : uint32
{
	None = 0,
	/** Garbage collection keeps the object: one of its root flags is set. The bits below say which. */
	Root = 1 << 0,
	RootSet = 1 << 1,
	Native = 1 << 2,
	/** Created on another thread or still being async loaded. */
	Async = 1 << 3,
	LoaderImport = 1 << 4,
	/** Not owned by this process (remote object handles). */
	Borrowed = 1 << 5,
	ClusterRoot = 1 << 6,
};
ENUM_CLASS_FLAGS(EObjectGCInfoFlags);

struct FObjectGCInfo
{
	uint32 ObjectId = uint32(-1);
	EObjectGCInfoFlags Flags = EObjectGCInfoFlags::None;
	int32 RefCount = 0;
	/** Id of the root of the object's cluster (its own id for a root), or -1. */
	uint32 ClusterRootId = uint32(-1);
};

/** What the runtime reported about the references it traced with a snapshot. */
struct FObjectReferencesSummary
{
	double Seconds = 0.0;
	uint32 NumReferencers = 0;
	uint32 NumReferences = 0;
	uint32 NumReferencesToPermanentObjects = 0;
	uint32 NumReferencersSkipped = 0;
	uint32 NumExternalReferencers = 0;
	uint32 NumGCInfos = 0;
	uint32 NumLabels = 0;
	/** References the analyzer dropped because their object is not in the snapshot. */
	uint32 NumReferencesToUntracedObjects = 0;
};

/** A total the runtime traced for an object (EResourceSizeMode::EstimatedTotal), with the IncludeTotalResourceSizes option. */
struct FObjectTracedTotal
{
	uint32 ObjectId = uint32(-1);
	uint64 SystemMemoryBytes = 0;
	uint64 VideoMemoryBytes = 0;
};

/**
 * A snapshot that GetSnapshot or EnumerateSnapshots returns is published: it never changes again and lives as long as the
 * analysis session. Code that keeps the session alive may read it without the provider's read lock, for example on a
 * worker thread; only finding it needs the lock.
 */
class IObjectSnapshot
{
public:
	virtual ~IObjectSnapshot() = default;
	virtual uint32 GetId() const = 0;
	virtual double GetStartTime() const = 0;
	virtual double GetEndTime() const = 0;
	virtual const FObjectInfo* GetObject(uint32 Id) const = 0;
	virtual uint32 GetObjectArrayNum() const = 0;
	virtual uint32 GetObjectCount() const = 0;
	virtual uint32 GetNumReferences() const = 0;
	virtual uint32 GetTracedObjectArrayNum() const = 0;
	virtual uint32 GetTracedObjectArrayNumMinusAvailable() const = 0;
	virtual uint32 GetTracedObjectArrayNumPermanent() const = 0;
	/** Whether the objects' Total sizes are set. True for every published snapshot, as ending a snapshot computes its inclusive sizes. */
	virtual bool HasTotalMemorySizes() const = 0;
	/** Whether the runtime traced totals with the snapshot (the IncludeTotalResourceSizes option). */
	virtual bool HasTracedTotalMemorySizes() const = 0;
	/** The traced totals, in ascending object id order. Each names an object in the snapshot. Only non-zero totals are traced. */
	virtual TConstArrayView<FObjectTracedTotal> GetTracedTotalMemorySizes() const = 0;
	/** Sums of the objects' exclusive SystemMemoryBytes and VideoMemoryBytes. */
	virtual uint64 GetSystemMemoryBytesSum() const = 0;
	virtual uint64 GetVideoMemoryBytesSum() const = 0;
	/** The objects flagged EObjectInfoFlags::IsOuterMissing, and the sums of their inclusive sizes. */
	virtual uint32 GetOuterMissingObjectCount() const = 0;
	virtual uint64 GetOuterMissingSystemMemoryBytes() const = 0;
	virtual uint64 GetOuterMissingVideoMemoryBytes() const = 0;
	virtual TConstArrayView<FObjectInfo> GetObjectsArray() const = 0;
	virtual TConstArrayView<FObjectReferenceInfo> GetReferencesArray() const = 0;
	/** Id of the metrics collection taken with the snapshot (see IMetricsProvider::FindCollection), or 0 if it has none. */
	virtual uint32 GetMetricsCollectionId() const = 0;
	virtual void SaveAs(const TCHAR* CsvFileName) const = 0;

	/** Whether the runtime traced references with the snapshot (the IncludeReferences option). */
	virtual bool HasReferences() const { return false; }
	virtual FObjectReferencesSummary GetReferencesSummary() const { return FObjectReferencesSummary(); }
	/** The member name a reference label stands for, or nullptr. */
	virtual const TCHAR* GetReferenceLabel(uint16 LabelId) const { return nullptr; }
	/** Number of external referencers; their ids are ObjectExternalReferencerIdBit | [0, Num). */
	virtual uint32 GetNumExternalReferencers() const { return 0; }
	virtual const TCHAR* GetExternalReferencerName(uint32 ReferencerId) const { return nullptr; }
	/** The objects with a root flag, a refcount or a cluster, in ascending object id order. */
	virtual TConstArrayView<FObjectGCInfo> GetGCInfos() const { return {}; }
};

class IObjectEditableSnapshot : public IObjectSnapshot
{
public:
	virtual ~IObjectEditableSnapshot() = default;

	virtual FObjectInfo* GetEditableObject(uint32 ObjectId) = 0;
	/**
	 * Stores a total the runtime traced for an object. Totals must come in ascending object id order, as the snapshot walk
	 * traces them; one that doesn't, or that names no object in the snapshot, is dropped and false is returned.
	 */
	virtual bool AddTracedTotalMemorySize(uint32 ObjectId, uint64 SystemMemoryBytes, uint64 VideoMemoryBytes) = 0;
	UE_DEPRECATED(6.0, "Total sizes are computed when the snapshot ends. Use AddTracedTotalMemorySize to store the totals the runtime traced.")
	virtual void EnableTotalMemorySizes() {}
	virtual void SetTracedObjectArrayNum(uint32 Count) = 0;
	virtual void SetTracedObjectArrayNumMinusAvailable(uint32 Count) = 0;
	virtual void SetTracedObjectArrayNumPermanent(uint32 Count) = 0;
	virtual void SetMetricsCollectionId(uint32 CollectionId) = 0;

	/** Adds a referencer's references. References whose object is not in the snapshot are dropped and counted. */
	virtual void AddObjectReferences(uint32 ReferencerId, TConstArrayView<uint32> ObjectIds, TConstArrayView<uint16> LabelIds) {}
	virtual void AddReferenceLabel(uint16 LabelId, const TCHAR* PersistentName) {}
	/** Ids must come in the order the runtime assigns them; one that doesn't is dropped and false is returned. */
	virtual bool AddExternalReferencer(uint32 ReferencerId, const TCHAR* PersistentName) { return false; }
	/** Infos must come in ascending object id order; one that doesn't, or that names no object in the snapshot, is dropped. */
	virtual bool AddGCInfo(const FObjectGCInfo& Info) { return false; }
	virtual void SetReferencesSummary(const FObjectReferencesSummary& Summary) {}
};

class IObjectProvider : public IProvider
{
public:
	virtual ~IObjectProvider() = default;

	virtual void BeginRead() const override = 0;
	virtual void EndRead() const override = 0;
	virtual void ReadAccessCheck() const override = 0;

	/**
	 * Enumerates the available objects.
	 * The enumeration stops if the callback returns false.
	 */
	virtual void EnumerateObjects(uint32 SnapshotId, TFunctionRef<bool(const FObjectInfo&)> Callback) const = 0;

	/**
	 * Gets the object with the specified Id.
	 * The resulting pointer is valid only under the current read lock.
	 */
	virtual const FObjectInfo* GetObject(uint32 SnapshotId, uint32 ObjectId) const = 0;

	/**
	 * Finds the object with the specified name.
	 * The resulting pointer is valid only under the current read lock.
	 */
	virtual const FObjectInfo* FindObject(uint32 SnapshotId, FStringView Name) const = 0;

	/**
	 * Gets the current number of analyzed objects in the snapshot being currently modified.
	 */
	virtual uint32 GetCurrentSnapshotObjectCount() const = 0;

	/**
	 * Gets the total number of objects traced in the snapshot being currently modified.
	 */
	virtual uint32 GetCurrentSnapshotTotalObjectCount() const = 0;

	/**
	 * Gets the number of available snapshots.
	 */
	virtual uint32 GetNumSnapshots() const = 0;

	/**
	 * Enumerates the available snapshots.
	 * The enumeration stops if the callback returns false.
	 */
	virtual void EnumerateSnapshots(TFunctionRef<bool(const IObjectSnapshot&)> Callback) const = 0;

	/**
	 * Gets the snapshot with the specified Id.
	 * Call it under the read lock. The snapshot stays valid as long as the analysis session (see IObjectSnapshot).
	 */
	virtual const IObjectSnapshot* GetSnapshot(uint32 SnapshotId) const = 0;

	/**
	 * Checks the validity of the snapshot being currently modified.
	 */
	virtual bool IsCurrentSnapshotValid() const = 0;

	/**
	 * Finds the last snapshot with StartTime <= provided Time.
	 * The resulting pointer is valid only under the current read lock.
	 */
	virtual const IObjectSnapshot* GetLowerBoundSnapshot(double Time) const = 0;
};

class IEditableObjectProvider : public IEditableProvider
{
public:
	virtual ~IEditableObjectProvider() = default;

	/**
	 * Gets the current snapshot.
	 * The resulting pointer is valid only under the current edit lock.
	 */
	virtual IObjectEditableSnapshot* GetCurrentSnapshot() = 0;

	/**
	 * Begins a new snapshot.
	 * The resulting pointer is valid only under the current edit lock.
	 */
	virtual IObjectEditableSnapshot* BeginSnapshot(double Time) = 0;

	/**
	 * Ends the current snapshot.
	 * The resulting pointer is valid only under the current edit lock.
	 */
	virtual IObjectEditableSnapshot* EndSnapshot(double Time) = 0;

	/**
	 * Discards the current snapshot without publishing it. Does nothing when no snapshot is open.
	 */
	virtual void DiscardSnapshot() = 0;

	/**
	 * Adds an object declaration, to the current snapshot.
	 * It is only valid to call this between BeginSnapshot() and EndSnapshot() calls.
	 * The resulting pointer is valid only under the current edit lock.
	 */
	virtual FObjectInfo* AddObject(uint32 ObjectId, uint32 ClassId, uint32 OuterId, uint32 Flags, const TCHAR* PersistentName) = 0;

	/**
	 * Gets the object identified by id.
	 * It is only valid to call this between BeginSnapshot() and EndSnapshot() calls.
	 * The resulting pointer is valid only under the current edit lock.
	 */
	virtual FObjectInfo* GetEditableObject(uint32 Id) = 0;

	/**
	 * Adds a dependency between objects, to the current snapshot.
	 * It is only valid to call this between BeginSnapshot() and EndSnapshot() calls.
	 * The resulting pointer is valid only under the current edit lock.
	 */
	virtual FObjectReferenceInfo* AddObjectReference(uint32 ReferencerId, uint32 ObjectId) = 0;

	/**
	 * Gets the read provider.
	 * @returns The read only provider or nullptr if not available.
	 */
	virtual const IObjectProvider* GetReadProvider() const { return nullptr; }
};

TRACESERVICES_API FName GetObjectProviderName();
TRACESERVICES_API const IObjectProvider* ReadObjectProvider(const IAnalysisSession& Session);
TRACESERVICES_API IEditableObjectProvider* EditObjectProvider(IAnalysisSession& Session);

} // namespace TraceServices
