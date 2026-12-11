// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "EditorSubsystem.h"
#include "Templates/SharedPointer.h"
#include "ToolsetCore/ToolsetProvider.h"
#include "ToolsetRegistry/ToolsetPermissionProvider.h"

#include "ChaosVDToolset.generated.h"

class FSubsystemCollectionBase;

namespace UE::ChaosVDToolset
{
struct FLoadedRecording;
}

/**
 * Chaos Visual Debugger (CVD) recording and inspection toolset.
 *
 * Lets an agent record CVD data, load a recording file without the CVD window, discover which data paths it holds,
 * and read the evolution of chosen paths per physics frame, in forward prediction and resim. All results are JSON.
 *
 * Typical workflow:
 *   1. CvdGetRecordCommands() for a process the editor cannot reach (a SEW Server or Client), or
 *      CvdStartRecording() / CvdStopRecording() for this editor and its PIE worlds.
 *   2. CvdLoadRecording(FilePath) to get a RecordingId and the solvers with their frame ranges.
 *   3. CvdListParticles(RecordingId, NameFilter) to find a particle by owner, component or debug name.
 *   4. CvdDescribeData() to list the paths that exist for that particle.
 *   5. CvdQuerySeries() with the paths to follow, optionally against a second recording (server vs client).
 *   To trace a value that is not recorded yet, fill an FChaosVDProbeValues and trace it with
 *   CVD_TRACE_PARTICLE_EXTRA_DATA; it shows up under ExtraData.<Category>.ChaosVDProbeValues.
 *
 * Frame numbers in parameters are solver frame indices (CVD's timeline). Rows also carry the traced internal frame
 * and the server frame: the server solver uses its internal frame, a client adds its NetworkTickOffset.
 * Particles are only traced when dirty, so each row carries the particle's last known state forward.
 */
UCLASS(BlueprintType, MinimalAPI)
class UChaosVDToolset : public UEditorSubsystem, public IToolsetProvider
{
	GENERATED_BODY()

public:

	CHAOSVDTOOLSET_API virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	CHAOSVDTOOLSET_API virtual void Deinitialize() override;

	/** Register or unregister the toolset at runtime. */
	void SetToolsetEnabled(bool bEnabled);

	/** Returns the console commands that make another process (e.g. a SEW Server or Client) record CVD to a file.
	 * Send the start commands to that process's console, run the scenario, then send the stop command.
	 * @param Role      Free label for the process ("Server", "Client"); used in the default file name.
	 * @param Channels  CVD data channel names to enable, e.g. ["MoverNetworkedData", "ResimDetails"]. May be empty.
	 * @param FilePath  Absolute .utrace path without spaces or commas. Empty picks one under Saved/Profiling/ChaosVD.
	 * @return JSON object: {"Role", "FilePath", "StartCommands": [], "StopCommands": [], "UnknownChannels": [], "Notes": []}
	 *         or {"Error": "..."} */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"), Category = "ChaosVDToolset")
	static CHAOSVDTOOLSET_API FString CvdGetRecordCommands(const FString& Role, const TArray<FString>& Channels, const FString& FilePath = TEXT(""));

	/** Loads a CVD recording (.utrace) for querying, without opening the CVD window and without any dialog.
	 * Loading the same path again returns the existing RecordingId and refreshes bComplete.
	 * Safe Loading Mode applies: non-backwards-compatible data types are skipped and listed under
	 * LoadReport.TypesSkippedInSafeMode. Pass bAllowUnsafeData for recordings made by this editor build (its own PIE).
	 * @param FilePath          Absolute path to the .utrace file.
	 * @param WaitSeconds       How long to wait for trace analysis to finish before returning. 0 returns at once.
	 * @param bForceReload      Discard an earlier load of the same file and analyse it again.
	 * @param bAllowUnsafeData  Load non-backwards-compatible data types even in Safe Loading Mode. It doesn't affect particle
	 *                          extra data, which LoadReport.bLoadParticleExtraData (the setting when the load started) turns
	 *                          on or off. Omitting it on a later call with the same FilePath reloads the file with the
	 *                          default (false) and returns a new RecordingId.
	 * @return JSON object: {"RecordingId", "FilePath", "bComplete", "bAllowUnsafeData", "GameFrameCount",
	 *         "Solvers": [{"Id", "Name", "bIsServer", "FrameRange", "FrameCount", "KeyFrameCount", "ResimFrameCount",
	 *         "bHasNetworkTickOffset", "InternalFrameRange"}], "LoadReport"?: {"TypesSkippedInSafeMode",
	 *         "bLoadParticleExtraData", "TypesSkippedByProcessor", "MissingDataProcessors", "TypesFailedToSerialize",
	 *         "UnsafeTypesProcessed"}, "Status"?} or {"Error": "..."}. LoadReport is present once analysis has produced
	 *         it; Status explains a recording without CVD data yet, in which case Solvers is absent. */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"), Category = "ChaosVDToolset")
	static CHAOSVDTOOLSET_API FString CvdLoadRecording(const FString& FilePath, double WaitSeconds = 30.0, bool bForceReload = false, bool bAllowUnsafeData = false);

	/** Lists particles written anywhere in a loaded recording.
	 * @param RecordingId  Id returned by CvdLoadRecording.
	 * @param NameFilter   Case-insensitive substring of the owner, component or debug name, or an exact particle index.
	 *                     Empty lists all.
	 * @param MaxResults   Maximum entries returned. <= 0 means no cap.
	 * @return JSON object: {"RecordingId", "bComplete", "TotalMatches", "bTruncated",
	 *         "Particles": [{"SolverId", "ParticleIndex", "Name", "Owner", "Component", "Type", "FrameRange", "UpdateCount"}]}
	 *         or {"Error": "..."} */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"), Category = "ChaosVDToolset")
	static CHAOSVDTOOLSET_API FString CvdListParticles(int32 RecordingId, const FString& NameFilter = TEXT(""), int32 MaxResults = 50);

	/** Returns the collision constraints (contacts) and optionally the mid-phases that involve a particle, per solver
	 * stage, with the other particle resolved to a name. Contacts are the constraints with manifold points inside the
	 * recorded mid-phases, as CVD draws them. Each contact carries a summary (min Phi, net push-out and impulse sums,
	 * first contact normal, disabled/probe flags) and, when requested, the full reflected constraint.
	 * @param RecordingId          Id returned by CvdLoadRecording.
	 * @param Particle             Particle index or name, as in CvdListParticles.
	 * @param SolverId             Solver to search. -1 searches all solvers.
	 * @param FrameStart           First solver frame (inclusive). Past the last frame is an error.
	 * @param FrameEnd             Last solver frame (inclusive). -1 means the last recorded frame; before FrameStart is
	 *                            an error.
	 * @param MaxRows              Rows (frames) returned inline. <= 0 returns all rows.
	 * @param bIncludeMidPhases    Also list the particle pair mid-phases (broadphase pairs) touching the particle.
	 * @param bFullConstraintData  Include the complete FChaosVDConstraint (manifold points, material) per contact.
	 * @param DumpName             Optional file name such as "contacts"; writes every row as JSON to that file in the
	 *                            toolset dump directory (Saved/ChaosVDToolset/Dumps) and returns its path as DumpPath.
	 * @return JSON object: {"RecordingId", "Particle", "FrameRange", "FramesWithContacts", "FramesWithMidPhases",
	 *         "ContactPartners": [{"ParticleIndex", "Name", "Frames"}], "RowCount", "Rows": [{"SolverFrame", ...,
	 *         "Contacts": [{"Stage", "OtherParticleIndex", "OtherParticle", "bThisIsParticle0", "NumManifoldPoints",
	 *         "MinPhi", "SumNetPushOut", ...}], "MidPhases"?: []}], "Status"?, "DumpPath"?} or {"Error"}. With
	 *         bFullConstraintData each contact is the reflected constraint, and the summary fields (MinPhi, ...) move
	 *         under its "Summary". Status explains an empty result. */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"), Category = "ChaosVDToolset")
	static CHAOSVDTOOLSET_API FString CvdQueryContacts(
		int32 RecordingId,
		const FString& Particle,
		int32 SolverId = -1,
		int32 FrameStart = 0,
		int32 FrameEnd = -1,
		int32 MaxRows = 10,
		bool bIncludeMidPhases = false,
		bool bFullConstraintData = false,
		const FString& DumpName = TEXT(""));

	/** Lists the data paths a recording holds for a particle (or for a solver frame when Particle is empty), read from
	 * the reflected types in the recording. Call this before CvdQuerySeries to learn which paths exist.
	 * Sources: Frame (solver, internal and server frame, tick offset, bResim, bKeyFrame), Particle (Pos cm, Rot quat,
	 * Yaw deg, LinVel cm/s, AngVel deg/s in world space, ObjectState, and the raw solver-space wrapper under Raw),
	 * ExtraData.<Category>.<Struct> (particle extra data, e.g. Mover sync state or FChaosVDProbeValues probes),
	 * GroundConstraint (State, Settings, Data), Custom.<TypeName> (other per-frame containers, frame scope only).
	 * Path syntax: Source.Field.Field, array element Field[3], map entries are object keys. Particle, ExtraData and
	 * Custom values carry forward from their last write; GroundConstraint holds only what each frame recorded.
	 * Array elements are listed once as Field[*].Sub with the array's MaxElements; query them with explicit indices.
	 * Narrow large results with SourceFilter, e.g. "Particle,Sync State".
	 * Extra data is decoded with the struct layouts of this editor, and a recording does not store the layout it was
	 * written with. Extra data recorded before its struct changed can decode as wrong values, and a garbage container size
	 * can block the editor for minutes; this call decodes every source, while CvdQuerySeries decodes only the sources its
	 * paths name.
	 * @param RecordingId    Id returned by CvdLoadRecording.
	 * @param Particle       Particle index or name as in CvdListParticles. Empty describes frame scope of SolverId.
	 * @param SolverId       Solver to search. -1 searches all solvers; required when Particle is empty.
	 * @param FrameStart     First solver frame (inclusive).
	 * @param FrameEnd       Last solver frame (inclusive). -1 means the last recorded frame.
	 * @param ValuesAtFrame  Solver frame whose leaf values to include. -1 includes none.
	 * @param SourceFilter   Comma separated case-insensitive substrings of source names to keep. Empty keeps all.
	 * @return JSON object: {"bComplete", "FrameRange", "Paths": [{"Path", "Type", "FramesPresent", "MaxElements"?}],
	 *         "Undecoded": [{"Source", "TypePath", "Reason"}], "ValuesAtFrame"?: {path: value}, "bValuesTruncated"?}
	 *         or {"Error"}. MaxElements is set on array paths. */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"), Category = "ChaosVDToolset")
	static CHAOSVDTOOLSET_API FString CvdDescribeData(
		int32 RecordingId,
		const FString& Particle = TEXT(""),
		int32 SolverId = -1,
		int32 FrameStart = 0,
		int32 FrameEnd = -1,
		int32 ValuesAtFrame = -1,
		const FString& SourceFilter = TEXT(""));

	/** Returns only the requested paths per solver frame (see CvdDescribeData for sources, units and path syntax).
	 * Particle, ExtraData and Custom values carry forward; each row lists under Stale the paths whose source was not
	 * written on that frame.
	 * Frame.* paths are context: rows appear on frames where another requested path resolves.
	 * Compare mode (CompareRecordingId >= 0): aligns this recording with the compare one by server frame, using each
	 * server frame's first non-resimulated sample on both sides, and returns per-path differences. Frame.* paths are
	 * context there too: they appear in A and B but not in Diff, MaxDiff or the tolerance check, and at least one other
	 * path is required. FrameStart and FrameEnd are solver frames of each recording, so to compare a time window pass
	 * the full range and read the ServerFrame of the rows. bOnlyChanges does not apply.
	 * @param RecordingId         Id returned by CvdLoadRecording.
	 * @param Particle            Particle index or name as in CvdListParticles. Empty queries frame scope of SolverId.
	 * @param Paths               Full paths, e.g. ["Particle.LinVel.Z", "ExtraData.Sync State.MoverDefaultSyncState.Velocity"].
	 * @param SolverId            Solver to search. -1 searches all solvers; required when Particle is empty.
	 * @param FrameStart          First solver frame (inclusive).
	 * @param FrameEnd            Last solver frame (inclusive). -1 means the last recorded frame.
	 * @param Stage               Solver stage name for Particle.* values (e.g. "Evolution Start"). Empty means end of frame.
	 *                            A name that repeats across substeps gives its last occurrence in the frame.
	 * @param bOnlyChanges        Return the first row, then only rows where a value changed. Frame.* paths count only
	 *                            when no other path is requested.
	 * @param Tolerance           Numbers closer than this count as unchanged (and as equal in compare mode).
	 * @param MaxRows             Rows returned inline. <= 0 returns all rows.
	 * @param DumpName            Optional file name such as "rows"; writes every row as JSON to that file in the
	 *                           toolset dump directory (Saved/ChaosVDToolset/Dumps) and returns its path as DumpPath.
	 * @param CompareRecordingId  Second recording for compare mode, e.g. the client when RecordingId is the server. -1 disables.
	 * @param CompareParticle     Particle in the compare recording. Empty uses Particle.
	 * @param CompareSolverId     Solver in the compare recording. -1 searches all solvers.
	 * @return JSON object: {"bComplete", "FrameRange", "RowCount", "bTruncated", "Rows": [{"SolverFrame", "ServerFrame",
	 *         "bResim", "Values": {path: value}, "Stale": []}], "UnknownPaths": [{"Path", "Suggestions"}], "Undecoded": [],
	 *         "ResimFrameCount", "bResimFramesTruncated", "ResimFrames": [{"SolverFrame", "ServerFrame"}],
	 *         "StageNotFoundFrames"?, "DumpPath"?, "RecordingId", "SolverId", "Particle"?, "SkippedAtLoad"?}; compare mode: {"bComplete",
	 *         "AlignedFrameCount", "FramesOverTolerance", "MaxDiff": {path: {"Value", "ServerFrame"}}, "UnalignedFrames":
	 *         {"A", "B"}, "ResimServerFramesB", "Rows": [{"ServerFrame", "A", "B", "Diff"}], "UnknownPaths",
	 *         "Undecoded": {"A", "B"}, "SideA", "SideB", "DumpPath"?}; or {"Error"}. Compare rows list only frames over
	 *         tolerance inline; the dump has every aligned frame. */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"), Category = "ChaosVDToolset")
	static CHAOSVDTOOLSET_API FString CvdQuerySeries(
		int32 RecordingId,
		const FString& Particle,
		const TArray<FString>& Paths,
		int32 SolverId = -1,
		int32 FrameStart = 0,
		int32 FrameEnd = -1,
		const FString& Stage = TEXT(""),
		bool bOnlyChanges = false,
		double Tolerance = 0.0,
		int32 MaxRows = 50,
		const FString& DumpName = TEXT(""),
		int32 CompareRecordingId = -1,
		const FString& CompareParticle = TEXT(""),
		int32 CompareSolverId = -1);

	/** Starts a CVD recording to file in this editor process (covers PIE worlds; not separate SEW processes).
	 * @param Channels  CVD data channel names to enable before recording. May be empty.
	 * @param FilePath  Absolute .utrace path. Empty picks one under Saved/Profiling/ChaosVD.
	 * @return JSON object: {"bRecording", "FilePath", "EnabledChannels": [], "UnknownChannels": []} or {"Error": "..."} */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Write"), Category = "ChaosVDToolset")
	static CHAOSVDTOOLSET_API FString CvdStartRecording(const TArray<FString>& Channels, const FString& FilePath = TEXT(""));

	/** Stops the CVD recording in this editor process.
	 * @return JSON object: {"bWasRecording", "FilePath"} */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Write"), Category = "ChaosVDToolset")
	static CHAOSVDTOOLSET_API FString CvdStopRecording();

	//~ Begin IToolsetProvider Interface
	virtual bool IsToolsetHidden_Implementation(const TScriptInterface<IToolsetPermissionProvider>& Provider) const override;
	//~ End IToolsetProvider Interface

	/** FindRecording for the inspection and navigation tools, which are not members of this class. */
	TSharedPtr<UE::ChaosVDToolset::FLoadedRecording> FindRecordingShared(int32 RecordingId) const;

private:

	static UChaosVDToolset* Get();

	TSharedPtr<UE::ChaosVDToolset::FLoadedRecording> FindRecording(int32 RecordingId) const;

	TMap<int32, TSharedPtr<UE::ChaosVDToolset::FLoadedRecording>> LoadedRecordings;

	int32 NextRecordingId = 1;

	FString ActiveRecordingFilePath;

	bool bToolsetRegistered = false;
};
