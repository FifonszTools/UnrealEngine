// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineBaseTypes.h"
#include "Misc/Optional.h"
#include "Stats/Stats.h"
#include "Subsystems/EngineSubsystem.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/ValueOrError.h"
#include "UObject/ObjectKey.h"
#include "UObject/WeakObjectPtr.h"

#include "RL5Configuration.h"
#include "RL5KeptAlive.h"
#include "RL5MeshMapping.h"
#include "RL5MeshNames.h"
#include "RL5ResidencyStats.h"
#include "RL5ScriptResult.h"

#include <dna3/Types.h>
#include <riglogic5/types/Status.h>

#include "RL5SharedRig.generated.h"

class FDNA3LockedImage;
class FDNA3MemoryResources;
class FRL5Residency;
class FRL5RigLogic;
class FRL5SharedRig;
class UDNA3Asset;
class USkeletalMesh;
class UWorld;

namespace UE::RL5Module::Private
{
	class FRigCompilingManager;
}

// What stands between a DNA3 image and its rig: nothing; the fetch of its units and the task behind it, or a whole
// image's first-use task; or a fetch that did not bring them.
enum class ERL5ImageFetch : uint8
{
	Resident,
	Pending,
	Failed,
};

// A residency's rig as it hands it out: null with Result its refusal, or Ok where none was asked for.
struct FRL5RigResult
{
	TSharedPtr<FRL5SharedRig> Rig;
	rl5::Result Result;
	ERL5ImageFetch Fetch = ERL5ImageFetch::Resident;
};

// The right to change a rig that stands and what nodes read of it: made only while no world is inside its tick.
// FRL5Residency::JoinEvaluations covers an evaluation a component's own task runs, never one a caller runs on a
// thread of its own.
class FRL5FrameEnd
{
private:
	friend class URL5SharedRigs;
	FRL5FrameEnd() = default;
};

// One mesh's holder in its rig's table: the capture its mappings are built from, the mapping the rig last published for
// it (null until the first publish, unless the rig's own task mapped the mesh) and the skeleton-frame gate's verdict on
// the pair. The table changes on the game thread alone, a mapping and a verdict under an FRL5FrameEnd; a node keeps a
// copy, taken at its bind.
struct FRL5PublishedMapping
{
	// The skeleton-frame gate's verdict on the pair: true while SkeletonFrame is unset.
	bool IsSkeletonInRigFrame() const
	{
		return !SkeletonFrame.IsSet() || SkeletonFrame->IsSkeletonInRigFrame();
	}

	TSharedPtr<const FRL5MeshMapping> Mapping;
	// Null only in a node bound to no rig.
	TSharedPtr<const FRL5MeshCapture> Mesh;
	// A mesh maps by its cooked record; without a usable one it maps by the image's names, where the image holds them.
	// Mesh's record as a residency's task parsed it, set where a mapping made behind the parse is taken: unset until then;
	// the record's names, over the whole image, good for the rig's life, or why none. Parsed once a holder.
	TOptional<FRL5RecordVerdict> Record;
	// No mapping can be made: the record is refused and the image does not hold every unit the names are read from (every
	// cook keeps them; an image made otherwise may not), or the rig fetches none again. The nodes on the mesh pass the pose
	// through; the residency logged the one error.
	bool bNoNames = false;
	// What the first mapping of the whole rig compared, set where that mapping is taken into the holder and never
	// changed: a mapping whole from a coarser LOD compares a few joints, and the gate's verdict on a pair of an asset and
	// a mesh does not turn with the LODs resident. Unset until then: the pair binds.
	TOptional<FRL5SkeletonFrame> SkeletonFrame;
};

// The test record of one rig: what the release's tasks, which run one at a time, ended of it, and its own end; read on the
// game thread behind FRL5Residency::WaitForReleases. Shared by the rig and what is handed: it outlives every writer.
struct FRL5ReleaseCounts
{
	uint32 NumMappingsDestroyed = 0;
	uint32 NumRigNamesDestroyed = 0;
	uint32 NumNodeReleases = 0;
	uint32 NumRigsDestroyedOnTheGameThread = 0;
};

// The compiled rig of one DNA3 image and its mapping onto each skeletal mesh it drives, shared by every instance of the
// asset; arriving LODs join it. The rig, its names and a mapping are read from any thread and change only under an
// FRL5FrameEnd; holders live on the game thread, mappings are made on the residency's task. It holds none of the image.
class FRL5SharedRig
{
public:
	// One fragment of the image, by its ids, by each rig LOD the LOD limit evaluates its OwnFirstLODOf, and the last own
	// LOD those evaluate it at.
	struct FFragmentLODs
	{
		n2io::AssetId AssetId;
		n2io::FragmentId FragmentId;
		TArray<uint32, TInlineAllocator<8>> OwnFirstLODs;
		uint32 OwnLastLOD = MAX_uint32;
	};

	// The refusal, not logged, for an image the rig refuses. FirstLOD: the finest LOD the locked image holds every unit of,
	// and of each coarser LOD the limit evaluates, that the rig reads. FragmentLODs: every fragment of a streamed image,
	// empty for a whole one. LODLimit: the asset's (null: every LOD), held here to the rig. OnTimed (optional) is handed,
	// once, the seconds of the library's create and of the names' read, 0 for one not reached. bReadsNames: the rig reads
	// its names from the image, behind the library's create, and anew at each arrival; else none until a holder needs
	// them. RecordKey: the image's, what a holder's cooked record is parsed under; unset where its walk was refused, so
	// no record is accepted.
	static RL5MODULE_API TValueOrError<TSharedRef<FRL5SharedRig>, rl5::Result> Create(const FDNA3LockedImage& Locked, const FRL5Configuration& Configuration, FRL5RigLOD FirstLOD, TArray<FFragmentLODs>&& FragmentLODs, const FDNA3LODLimit* LODLimit = nullptr, TFunction<void(double CreateSeconds, double NamesSeconds)> OnTimed = nullptr, bool bReadsNames = true, TOptional<FRL5RecordKey> RecordKey = TOptional<FRL5RecordKey>());
	FRL5SharedRig(const FRL5SharedRig&) = delete;
	FRL5SharedRig& operator=(const FRL5SharedRig&) = delete;
	FRL5SharedRig(FRL5SharedRig&&) = delete;
	FRL5SharedRig& operator=(FRL5SharedRig&&) = delete;
	RL5MODULE_API ~FRL5SharedRig();

	RL5MODULE_API const FRL5RigLogic& GetRigLogic() const;
	// The finest LOD the rig and its mappings are whole from: Create's until a publish moves it.
	RL5MODULE_API FRL5RigLOD GetFirstLOD() const;
	// The LODs the rig evaluates, held to it; never changes.
	RL5MODULE_API const FDNA3LODLimit& GetLODLimit() const;
	// Null while the rig has read no names: every holder maps by its cooked record.
	const FRL5RigNames* GetNames() const
	{
		return Names.GetPtrOrNull();
	}
	const TOptional<FRL5RecordKey>& GetRecordKey() const
	{
		return RecordKey;
	}
	// An arrival's window is issued from these and its pass names the units from them.
	const TArray<FFragmentLODs>& GetFragmentLODs() const
	{
		return FragmentLODs;
	}
	// A copy of the mesh's holder: the rig's task made it where KeepAlive named the mesh ahead of the rig; else made here,
	// unmapped, on first use and again, in place of the one that stood, once FRL5MeshCapture::IsCurrent fails. Game thread.
	RL5MODULE_API FRL5PublishedMapping GetMapping(const USkeletalMesh& Mesh, ERL5NameCheck NameCheck);
	// Drops the holders of the meshes that were collected; whether one was dropped. Game thread.
	RL5MODULE_API bool Purge();

private:
	friend class FRL5Residency;
#if WITH_DEV_AUTOMATION_TESTS
	friend struct FRL5SharedRigsTestSeam;
#endif

	FRL5SharedRig(const TSharedRef<FRL5RigLogic>& InRig, TOptional<FRL5RigNames>&& InNames, TOptional<FRL5RecordKey> InRecordKey, uint32 InFirstLOD, const FDNA3LODLimit& InLODLimit, TArray<FFragmentLODs>&& InFragmentLODs);

	// The rig's non-const face, the residency's under a frame end.
	FRL5RigLogic& GetRigLogic(const FRL5FrameEnd& FrameEnd);
	// The mesh's holder from here on, over Mapping made from Capture, or none yet; what the holder it replaces held is let
	// go as a node lets go. The reference stands until the table's next change. Game thread.
	FRL5PublishedMapping& AddHolder(const USkeletalMesh& Mesh, const TSharedRef<const FRL5MeshCapture>& Capture, const TSharedPtr<const FRL5MeshMapping>& Mapping);

#if WITH_DEV_AUTOMATION_TESTS
	template <typename FWrite>
	void ForTestRecord(FWrite&& Write) const
	{
		Write(TestRecord);
	}
#else
	template <typename FWrite>
	void ForTestRecord(FWrite&&) const
	{
	}
#endif

	TSharedRef<FRL5RigLogic> Rig;
	// Set once read: by the first use, or by the first pass that maps a holder with no record; never unset again.
	TOptional<FRL5RigNames> Names;
	// Never changes.
	TOptional<FRL5RecordKey> RecordKey;
	uint32 FirstLOD = 0;
	FDNA3LODLimit LODLimit;
	// Every fragment of the image, as the task that makes the rig pairs them. Empty for a whole image, which has no
	// arrival. Never changes.
	TArray<FFragmentLODs> FragmentLODs;
	// An entry while its mesh stands. Nothing outside a game-thread function body holds a pointer or reference into it.
	TMap<TObjectKey<const USkeletalMesh>, FRL5PublishedMapping> Holders;
	// AddHolder made one with no mapping since the residency's last listing of those, which clears it where it finds none
	// or launches their pass Map. Game thread.
	bool bHolderAddedUnmapped = false;
#if WITH_DEV_AUTOMATION_TESTS
	const TSharedRef<FRL5ReleaseCounts> TestRecord = MakeShared<FRL5ReleaseCounts>();
#endif
};

// The residency of every DNA3 asset a node keeps a LOD alive of or a caller asks the rig of, released once the asset is
// collected, replaces its image or hands out none. Every engine frame's end advances them; in the editor the asset
// compiling manager also takes each ended task that changes no standing rig. Game thread only.
UCLASS(MinimalAPI)
class URL5SharedRigs : public UEngineSubsystem
{
	GENERATED_BODY()

public:
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

	// The asset's residency, made on first use and again once the asset hands out another image or names
	// another composition; null for an asset that hands out none, or carries no floating point type in a build without
	// the editor (one error line naming it). The residency fetches into the asset's image.
	RL5MODULE_API TSharedPtr<FRL5Residency> GetResidency(UDNA3Asset& Asset);
	// The asset's residency where one stands; makes none. Game thread.
	const FRL5Residency* FindResidency(const UDNA3Asset& Asset) const;

	// The stats of every residency, those pending release last; where Output is given, one line a residency printed from
	// its stats: its name (the asset's path), policy, eviction, representation, the finest LOD in use as the last Advance
	// found it, the finest LOD its rig is whole from, and the instruction set and floating point type its kernels run.
	// Game thread.
	RL5MODULE_API TArray<FRL5ResidencyStats> ListResidencies(FOutputDevice* Output = nullptr) const;

	// Waits for the task in flight of every residency, those pending release included: past it no task reads what its
	// launch handed it. Game thread.
	void WaitForTasks();

private:
	// GetResidency with the platform FRL5Configuration::OfAsset takes for Running: the editor's own, none in a build
	// without the editor.
	TSharedPtr<FRL5Residency> GetResidency(UDNA3Asset& Asset, const ITargetPlatform* Running);
	// Advance of every residency under MakeFrameEnd's frame end, then each one's OnEndFrame.
	void AdvanceFrameEnd(double NowSeconds);
	void AdvanceResidencies(double NowSeconds, const FRL5FrameEnd* FrameEnd);
	// Set only where WorldsInTick is 0. Engine end-frame broadcasters other than the engine loop and a
	// compiling manager's flush reach the frame end too: the count, not the caller, carries the premise.
	TOptional<FRL5FrameEnd> MakeFrameEnd() const;
	// AdvanceFrameEnd at the platform's seconds.
	void OnEndFrame();
	// WorldsInTick's counters, on the game thread as UWorld::Tick.
	void OnWorldTickStart(UWorld* World, ELevelTick TickType, float DeltaSeconds);
	void OnWorldTickEnd(UWorld* World, ELevelTick TickType, float DeltaSeconds);
	// After a garbage collection: drops what the collected assets and meshes held.
	void OnPostGarbageCollect();
	// Keeps a residency taken out of Residencies in PendingRelease: nothing needs the units its fetch in flight brings,
	// which no read cancels - its task ends behind them.
	void QueueForRelease(const TSharedRef<FRL5Residency>& Residency);

	TMap<TObjectKey<const UDNA3Asset>, TSharedRef<FRL5Residency>> Residencies;
	// Taken out of Residencies: each makes one move, the Advance behind its task's end taking what the task made, unseen.
	// Destroyed at the first Advance with no task or fetch in flight and its rig held by nothing else - never inside a
	// node's Bind, never ahead of a node holding the rig; Deinitialize destroys them as they stand.
	TArray<TSharedRef<FRL5Residency>> PendingRelease;
	FDelegateHandle PostGarbageCollect;
	FDelegateHandle EndFrame;
	FDelegateHandle WorldTickStart;
	FDelegateHandle WorldTickEnd;
	// The worlds between their tick's start and end broadcasts, the only span a worker evaluates a node in.
	int32 WorldsInTick = 0;
#if STATS
	// The DNA3 module's, from Initialize to Deinitialize - behind a hot reload's abandon of that module, the abandoned
	// one's: the live bytes of its Image, Rig and Instance categories, set as the three stats of these ids at each Advance.
	TSharedPtr<FDNA3MemoryResources> MemoryResources;
	TStatId ImageAllocatedBytesStat;
	TStatId RigAllocatedBytesStat;
	TStatId InstanceAllocatedBytesStat;
#endif
	// The test record: the calls of GetResidency so far.
	struct FTestRecord
	{
		uint32 NumResidencyLookups = 0;
	};
#if WITH_DEV_AUTOMATION_TESTS
	template <typename FWrite>
	void ForTestRecord(FWrite&& Write)
	{
		Write(TestRecord);
	}

	FTestRecord TestRecord;
	friend struct FRL5SharedRigsTestSeam;
#else
	template <typename FWrite>
	void ForTestRecord(FWrite&&)
	{
	}
#endif
#if WITH_EDITOR
	// The module's compiling manager walks these rigs from TakeCompilingManager, in Initialize, to
	// LetGoOfCompilingManager, in Deinitialize. Game thread.
	void TakeCompilingManager();
	void LetGoOfCompilingManager();

	// Not owned: FRL5Module's, held between those two calls for the frame's end, with no lookup of the module a frame.
	UE::RL5Module::Private::FRigCompilingManager* CompilingManager = nullptr;
	friend class UE::RL5Module::Private::FRigCompilingManager;
#endif

#if WITH_EDITOR
public:
	// The script-facing evaluation: a one-off on the game thread, never per frame; it reads or writes no node's instance.
	// A refusal is the returned status, an evaluation's also its result's error; the stats calls raise a null asset as a
	// script error besides. Off the game thread an evaluation is null, as every awaitable call of the plugin is.

	// One evaluation of the asset's rig on an instance of its own with one lane at rig LOD LOD, the named raw controls, by
	// the curves an anim graph drives them by, set to ControlValues clamped to [0, 1] as a node reads them, the rest at
	// their defaults. Complete inside the call where the rig stands at LOD; else it keeps LOD alive and completes from
	// the core ticker once the rig stands there or is refused (RigRefused). InvalidArgument: a null asset, a negative LOD,
	// unequal lengths, a value not finite, a name the rig holds no raw control of, a LOD the rig does not evaluate.
	UFUNCTION(meta = (PythonCallable), Category = "RigLogic 5")
	RL5MODULE_API URL5EvaluationResult* EvaluateOnce(UDNA3Asset* Asset, const TArray<FName>& ControlNames, const TArray<float>& ControlValues, int32 LOD);

	// The standing rig's rl5::Stats; NoResidency where none stands (none is made), RigPending, RigRefused.
	UFUNCTION(meta = (PythonCallable), Category = "RigLogic 5")
	RL5MODULE_API FRL5RigStats GetRigStats(UDNA3Asset* Asset);

	// What the standing rig's units are made from, from its rl5::Stats; NoResidency, RigPending, RigRefused as GetRigStats.
	UFUNCTION(meta = (PythonCallable), Category = "RigLogic 5")
	RL5MODULE_API FRL5CompiledUnitsStatus GetCompiledUnitsStatus(UDNA3Asset* Asset);
#endif
};
