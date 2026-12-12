// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Containers/UnrealString.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"

#include "DNA3Image.h"
#include "RL5Arrival.h"
#include "RL5Configuration.h"
#include "RL5KeptAlive.h"
#include "RL5ResidencyStats.h"
#include "RL5ResidencyTask.h"
#include "RL5SharedRig.h"

#include <dna3/Types.h>
#include <n2io/PersistentId.h>
#include <riglogic5/riglogic/CompiledUnits.h>
#include <riglogic5/types/Status.h>

class USkeletalMesh;
class USkeletalMeshComponent;
enum class EDNA3ResidencyPolicy : uint8;
enum class EDNA3EvictionPolicy : uint8;

// The rig of one DNA3 image and what of the image is resident for it, decided by the mesh LODs in use and the holders of
// the rig; its states and moves are stated in RL5Residency.cpp. Game thread.
class FRL5Residency
{
public:
	// A mesh LOD past every rig's last: told, it asks the rig's coarsest LOD.
	static constexpr int32 CoarsestLOD = MAX_int32;

	// Configuration: the one every rig of the residency is made with (FRL5Configuration::OfAsset), its composition the one
	// the image's asset names, none for fragments of one asset. Name leads the log lines. Policy and Eviction hold for the
	// residency's life, for a streamed image alone; Representation until a window asked under Compiled does not all come
	// to stand, which turns it to Source. LODLimit: the asset's (UDNA3Asset::GetLODLimit; null: every LOD), held to the
	// rig at the first use, which says once where it is held: no LOD outside it is evaluated or fetched for.
	static RL5MODULE_API TSharedRef<FRL5Residency> Create(const TSharedRef<FDNA3Image>& Image, const FRL5Configuration& Configuration, EDNA3ResidencyPolicy Policy, EDNA3EvictionPolicy Eviction, rl5::UnitRepresentation Representation, const FString& Name, const FDNA3LODLimit* LODLimit = nullptr);
	// Waits for nothing. A task in flight is handed to a game thread task that ends its locked image there, never on a
	// thread a fetch's landing runs the task on; the rest, and the rig, end on the release's worker.
	~FRL5Residency();
	FRL5Residency(const FRL5Residency&) = delete;
	FRL5Residency& operator=(const FRL5Residency&) = delete;
	FRL5Residency(FRL5Residency&&) = delete;
	FRL5Residency& operator=(FRL5Residency&&) = delete;

	RL5MODULE_API TSharedRef<const FDNA3Image> GetImage() const;
	RL5MODULE_API n2io::PersistentId GetComposition() const;
	RL5MODULE_API const FString& GetName() const;
	RL5MODULE_API EDNA3ResidencyPolicy GetPolicy() const;
	RL5MODULE_API EDNA3EvictionPolicy GetEviction() const;
	RL5MODULE_API rl5::UnitRepresentation GetRepresentation() const;
	// The last Advance's finest mesh LOD in use; unset where none is.
	RL5MODULE_API TOptional<FRL5MeshLOD> GetFinestMeshLODInUse() const;
	RL5MODULE_API FRL5ResidencyStats GetStats() const;
	// The rig, null until a task made it; Fetch is Resident once a task validated the units fetched or RefuseRig refused
	// the rig, Failed behind a fetch whose reads failed or were cancelled until a later one brings them, else Pending. No
	// rig, Resident and Ok: the unit layout gate refused the units, for the residency's life.
	RL5MODULE_API FRL5RigResult GetRig() const;
	// GetRig, the rig taken by its caller: no longer evicted for its askers' deaths alone.
	RL5MODULE_API FRL5RigResult TakeRig();
	// Whether anything but the residency holds the rig. The rig is handed out on the game thread alone, so a false answer
	// stands until its next GetRig.
	RL5MODULE_API bool IsRigHeld() const;
	// Mesh LOD MeshLOD in use this frame; unset while the node's mesh LOD is not real, which tells no LOD and launches
	// nothing. An ended first use is taken here first, waiting for nothing, and the generation moves: the Bind behind it
	// finds the rig. A LOD told finer than the last Advance's finest launches its arrival here where one is due. Component
	// and Mesh (optional) are handed by a Bind's slow path alone, a LOD told or not: the asker, whose evaluation the frame
	// end joins, and its mesh, mapped by the task that makes the rig.
	RL5MODULE_API void KeepAlive(TOptional<FRL5MeshLOD> MeshLOD, USkeletalMeshComponent* Component = nullptr, const USkeletalMesh* Mesh = nullptr);
	// a.RigLogic5.ResidencyEvictionDelay.
	static RL5MODULE_API float GetEvictionDelaySeconds();
	// One move at NowSeconds; whether it moved. A move that changes a standing rig or its mappings is made under a
	// FrameEnd alone, with none it waits and its first wait logs one line; a first use changes none.
	RL5MODULE_API bool Advance(double NowSeconds, const FRL5FrameEnd* FrameEnd = nullptr);
	// The frame end's own step, behind every Advance of its walk.
	RL5MODULE_API void OnEndFrame(double NowSeconds);
	// Takes an ended task's result into the residency, or launches an arrival's next pass; whether it took one. An
	// arrival's waits for a FrameEnd and for a join that runs no game code. It reads the last Advance's sample alone. A null
	// FrameEnd is a take outside a frame's end.
	RL5MODULE_API bool TakeCompletedTask(double NowSeconds, const FRL5FrameEnd* FrameEnd);
	// Discards an ended task's result unseen; an arrival's under a FrameEnd alone, null outside a frame's end. Called only where no node evaluates the
	// rig and no arrival is out: a residency pending release, or its destruction.
	RL5MODULE_API void ReleaseCompletedTask(const FRL5FrameEnd* FrameEnd);
	// Advances until no move is made, waiting on the game thread for the task in flight and, with no rig and a LOD told
	// or in use, for a fetch whose locked image ended. With no FrameEnd it waits for no part of an arrival.
	RL5MODULE_API void Finish(double NowSeconds, const FRL5FrameEnd* FrameEnd);
	RL5MODULE_API void WaitForTask();
	// FRL5KeptAlive::JoinEvaluations of its askers: at exit, ahead of ReleaseCompletedTask, so the release finds none.
	bool JoinEvaluations();
	RL5MODULE_API bool HasTaskInFlight() const;
	// What the editor's compile count counts.
	RL5MODULE_API bool HasFirstUseInFlight() const;
	RL5MODULE_API bool IsTaskComplete() const;
	// The bytes of the image's resident units as last counted through a locked image.
	RL5MODULE_API uint64 GetResidentSize() const;
	// Counts them where a locked image is to be had, and hands the count to the image.
	RL5MODULE_API void RecordResidentSize();
	// Purges the rig's holders of collected meshes, and the meshes and components that asked of collected ones.
	RL5MODULE_API void Purge();
	// Moves at each change of what a node's Bind finds of the residency.
	RL5MODULE_API uint32 GetBindGeneration() const;
	RL5MODULE_API void AdvanceBindGeneration();
	// Refuses the rig of an image of compiled units only (FDNA3Image::HoldsEveryRigUnit false) as Refused, in one Error:
	// no rig, Refused and Resident stand for the residency's life, nothing is fetched or claimed, the meshes claimed for the
	// first use are released, their captures ended on the release's worker, the generation moves.
	void RefuseRig(const rl5::Result& Refused);

	// Ends Released on the release's worker: freeing a rig, a plan, a mapping or names is a hitch on the game thread and on
	// an evaluating thread. Ended in launch order. Any thread.
	template <typename FReleased>
	static void ReleaseOnAWorker(FReleased Released);
	// A node's let-go of what it held of Rig's, and a holder's that Rig's table replaced or dropped: the references among
	// others dropped here, the last ones handed in one launch. Any thread.
	static RL5MODULE_API void ReleaseOnAWorker(const FRL5SharedRig& Rig, TSharedPtr<const FRL5MeshCapture>&& Mesh, TSharedPtr<const FRL5MeshMapping>&& Mapping);
	// Returns once everything handed to the release's worker has ended there; it waits, so never in a frame.
	static RL5MODULE_API void WaitForReleases();

	// Durations in FPlatformTime seconds and numbers, each summed since the residency was made; a result its release
	// discards is not counted.
	struct FStepRecord
	{
		double PublishTakenSeconds = 0.0;
		double FirstUseTakenSeconds = 0.0;
		double FirstUseSeconds = 0.0;
		// Of FirstUseSeconds, the parts of the first uses' tasks: the commit of the fetch's answers, the fragments' LODs with
		// the units filter and the unit layout gate over them, the library's create (each module's restore or compile and
		// the plan's link), and the mappings of the meshes the task was handed; the names' read is NamesSeconds.
		double CommitSeconds = 0.0;
		double UnitLayoutSeconds = 0.0;
		double CreateSeconds = 0.0;
		double MappingsSeconds = 0.0;
		double GateSeconds = 0.0;
		double CompileSeconds = 0.0;
		// The reading of the rig's names: of CompileSeconds an arrival's behind its compile, of FirstUseSeconds a first
		// use's behind the library's create.
		double NamesSeconds = 0.0;
		// The whole reads of the rig's names behind NamesSeconds.
		uint32 NumNamesReads = 0;
		double LinkSeconds = 0.0;
		double MapSeconds = 0.0;
		double UnloadSeconds = 0.0;
		// From each task's launch to its start on its worker; of one behind a fetch, apart, with the fetch's reads.
		double TaskStartSeconds = 0.0;
		double LongestTaskStartSeconds = 0.0;
		double FetchSeconds = 0.0;
		double AdvanceSeconds = 0.0;
		double LongestAdvanceSeconds = 0.0;
		double ReserveSeconds = 0.0;
		double ScheduleSeconds = 0.0;
		double PublishSeconds = 0.0;
		double IssueSeconds = 0.0;
		// Of IssueSeconds, the fragments' LODs and the units filter each fetch is asked through.
		double FilterSeconds = 0.0;
		uint32 NumIssuesOffTheGameThread = 0;
		uint64 NumBytesUnloaded = 0;
		// The units and payload bytes the fetches of the tasks taken read, a fetch that did not land apart.
		uint32 NumUnitsFetched = 0;
		uint64 NumBytesFetched = 0;
		// The fragments' LODs the issues of the tasks taken made, a fetch that did not land among them.
		uint32 NumFragmentLODsMade = 0;
		// Every window handed to an issue; the tasks taken, but a first use's whose fetch did not bring its units.
		uint32 NumFetches = 0;
		uint32 NumFirstUses = 0;
		uint32 NumPublishes = 0;
		uint32 NumUnloads = 0;
		uint32 NumListings = 0;
		uint32 NumReservations = 0;
		uint32 NumReservationsEnded = 0;
		uint32 NumSourceFallbacks = 0;
		uint32 NumComponentsJoined = 0;
		// Of the units the rig holds behind the last task taken, as the library's stats count them: those restored from
		// their compiled unit, those compiled from source behind a refused restore, and of the restored those laid at a
		// joints block layout the run-time instruction set walks and does not lay.
		uint32 NumRestoredUnits = 0;
		uint32 NumRefusedUnits = 0;
		uint32 NumWalkedLayoutUnits = 0;
	};

private:
	friend struct FRL5SharedRigsTestSeam;

	using FTaskResult = FRL5ResidencyTask::FTaskResult;
	using FFirstUse = FRL5ResidencyTask::FFirstUse;
	using FClaimedMesh = FRL5ResidencyTask::FClaimedMesh;
	using EFetch = FRL5ResidencyTask::EFetch;
	using ETask = FRL5ResidencyTask::ETask;

	// What a node or a holder lets go: a capture and a mapping, each the last reference.
	struct FNodeRelease
	{
		TSharedPtr<const FRL5MeshCapture> Mesh;
		TSharedPtr<const FRL5MeshMapping> Mapping;

		template <typename FWrite>
		void ForTestRecord([[maybe_unused]] FWrite&& Write)
		{
#if WITH_DEV_AUTOMATION_TESTS
			Write(Counts);
#endif
		}

#if WITH_DEV_AUTOMATION_TESTS
		// The rig's test record.
		TSharedPtr<FRL5ReleaseCounts> Counts;
#endif
	};

	FRL5Residency(const TSharedRef<FDNA3Image>& InImage, const FRL5Configuration& InConfiguration, EDNA3ResidencyPolicy InPolicy, EDNA3EvictionPolicy InEviction, rl5::UnitRepresentation InRepresentation, const FString& InName, const FDNA3LODLimit& InLODLimit);

	template <typename FWrite>
	void ForTestRecord(FWrite&& Write)
	{
#if WITH_DEV_AUTOMATION_TESTS
		Write(TestRecord);
#endif
	}

	bool AdvanceIdle(double NowSeconds, const FRL5FrameEnd* FrameEnd);
	// The LOD limit held to the rig of Locked's image, the first call's from then on; that call logs one warning where
	// the limit is held.
	const FDNA3LODLimit& HoldLODLimit(const FDNA3LockedImage& Locked);
	bool LaunchFirstUse();
	void LaunchWholeImagesTask();
	void LaunchTask(FDNA3FetchLock&& Locked, EFetch Fetched, TOptional<FFirstUse>&& FirstUse, TOptional<FRL5Arrival>&& Arrival);
	bool LaunchArrival(FRL5RigLOD WindowFirstLOD);
	void LaunchArrivalAt(FRL5MeshLOD MeshLOD);
	// Whether the standing rig has an arrival due at FinestLOD: finer than its first LOD, the image streamed, no arrival refused.
	bool IsArrivalDue(TOptional<FRL5MeshLOD> FinestLOD) const;
	bool IsUnloadDue() const;
	bool EvictUnusedLODs(const FRL5FrameEnd& FrameEnd);
	// The rig itself dropped behind the eviction delay; whether it was. Its callers find no LOD in use.
	bool EvictUnusedRig();
	// Pass Map of Listed's holders, whole from FirstLOD. Behind a fetch of the names' units of the rig's window, which
	// the pass gates and reads the names from, where the rig has read none and a listed holder's record is refused (an
	// image that holds them, no arrival refused); that one not while bRetryWaits holds a miss off or no LOD is in use.
	// Locked is left as it was where nothing is launched.
	bool LaunchMapPass(FDNA3FetchLock&& Locked, FRL5RigLOD FirstLOD, FRL5Arrival&& Listed, bool bRetryWaits);
	// Pass Map's end: Publish, but behind a names fetch that failed or a names gate that refused.
	void OnMapPassCompleted(double NowSeconds, FTaskResult& Result);
	void RecordTake(double NowSeconds, FTaskResult& Result);
	void TakeFirstUse(double NowSeconds, FTaskResult& Result);
	void OnTaskCompleted(FTaskResult& Result);
	void OnArrivalPassCompleted(double NowSeconds, const FRL5FrameEnd& FrameEnd, FTaskResult& Result);
	void OnGatePassCompleted(double NowSeconds, const FRL5FrameEnd& FrameEnd, FTaskResult& Result);
	// Every fragment of the arrival reserved, then pass Compile launched; a refused reserve gives the arrival up.
	void ReserveAndCompile(double NowSeconds, const FRL5FrameEnd& FrameEnd, FTaskResult& Result);
	void OnLinkedPassCompleted(double NowSeconds, const FRL5FrameEnd& FrameEnd, FTaskResult& Result);
	void GiveUpArrival(double NowSeconds, const FRL5FrameEnd& FrameEnd, FTaskResult& Result, const TCHAR* NotResidentWhy);
	void LaunchNextPass(FRL5Arrival::EPass Pass, FTaskResult& Result);
	void EndReservations(const FRL5FrameEnd& FrameEnd, FRL5Arrival& Arrival);
	void RefuseArrival(const FDNA3LockedImage& Locked, const FString& Why);
	void Publish(double NowSeconds, FTaskResult& Result);
	// Sets the holder's SkeletonFrame from its mapping where that mapping is the whole rig's and none is set; a refusal is
	// one warning and one editor load errors message, naming the mesh MeshKey resolves to and the asset, none where it
	// resolves to none. Game thread, where a mapping is taken into its holder.
	void TakeSkeletonFrame(TObjectKey<const USkeletalMesh> MeshKey, FRL5PublishedMapping& Holder) const;
	// Sets the holder's Record from the pass that parsed it, where it is unset, with one Log line for a record its capture
	// carries that was refused; then judges a holder left unmapped behind a refused record under a rig that read no names:
	// mapped by the next pass Map, which reads them, where the image holds them and no arrival is refused; else not
	// driven, bNoNames, with one error naming the mesh and why. Game thread, where a mapping is taken into its holder.
	void TakeRecord(TObjectKey<const USkeletalMesh> MeshKey, FRL5PublishedMapping& Holder, const TOptional<FRL5RecordVerdict>& Record);
	// The rig's non-const face; null unless Idle with a rig standing.
	FRL5RigLogic* GetRigLogic(const FRL5FrameEnd& FrameEnd);
	// The meshes of the rig's holders, each with its capture.
	FRL5Arrival ListLiveHolders(ERL5HolderFilter Filter);
	static void CountTheDestroyed(FRL5Arrival& Released);
	static void CountTheDestroyed(FNodeRelease& Released);
	template <typename FReleased>
	static void CountTheDestroyed(FReleased&)
	{
	}
	void OnUnitNotResident(double NowSeconds, ERL5ImageFetch InFetchState, const FDNA3LockedImage& Locked, const TCHAR* Why);
	// Whether the refusal turned the residency to Source: false where it was not asked under Compiled, for a whole image,
	// and for an image of compiled units only (FDNA3Image::HoldsEveryRigUnit false), whose callers refuse the work.
	bool OnCompiledUnitRefused(rl5::UnitRepresentation AskedIn, const TCHAR* Why);
	// The one Error of a compiled unit refused, Why naming what was refused, Then what the residency does about it. A
	// mismatch the cooked metadata states never reaches it: the units filter keeps that module's source in the same window.
	void LogCompiledUnitRefused(const TCHAR* Why, const TCHAR* Then) const;
	// Its line over an image of compiled units only, where a rig made or an arrival published NumFromSource units its
	// restores refused, compiled from the source the asset holds, of the rig's NumUnits: the rig kept.
	void LogCompiledFromSource(uint32 NumFromSource, uint32 NumUnits) const;
	// An empty Locked leaves the last count standing.
	void CountResidentSize(const FDNA3LockedImage& Locked);

	TSharedRef<FDNA3Image> Image;
	FRL5Configuration Configuration;
	EDNA3ResidencyPolicy Policy;
	EDNA3EvictionPolicy Eviction;
	rl5::UnitRepresentation Representation;
	FString Name;
	// Create's, until HoldLODLimit holds it to the rig.
	FDNA3LODLimit LODLimit;
	bool bLODLimitHeld = false;
	FRL5KeptAlive KeptAlive;
	// A Bind or a caller took the rig since the first use that made it; until then the rig is not evicted while an asker
	// lives, so one asker's fetch is never made twice.
	bool bRigTaken = false;
	FRL5ResidencyTask Task;
	FRL5FetchState Fetch;
	// An Arrival's result waited for a frame's end since its task ended.
	bool bPublishWaitLogged = false;
	// Nothing finer than the rig's first LOD is fetched again.
	bool bArrivalRefused = false;
	// The image holds bytes of every unit the rig's names are read from, as the last first use's launch found: every cook
	// keeps them. False: a holder with no record it accepts is not driven.
	bool bImageHoldsNames = true;
	// The compiled units' Metadata check ran at the first rig made under Compiled, its refusal logged once.
	bool bCompiledUnitsChecked = false;
	dna3::Result ImageResult;
	TSharedPtr<FRL5SharedRig> Rig;
	rl5::Result RigResult;
	// The meshes KeepAlive named ahead of the rig, read for its task.
	TArray<FClaimedMesh> ClaimedMeshes;
	uint32 BindGeneration = 0;
#if WITH_DEV_AUTOMATION_TESTS
	FStepRecord TestRecord;
#endif
};
