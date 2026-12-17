// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "AsyncFunctionResult/AsyncFunctionResult.h"
#include "DNA3Asset.h"
#include "DNA3CoordinateSystem.h"
#include "DNA3ImportReport.h"
#include "UObject/ObjectMacros.h"
#include "UObject/ObjectPtr.h"
#include "UObject/SoftObjectPath.h"

#include "DNA3ScriptResult.generated.h"

// The outcome of a scripted call of the plugin; its name leads the message of every refusal a call raises.
UENUM(BlueprintType)
enum class EDNA3ScriptStatus : uint8
{
	Ok,
	// A null object, an empty name, a value out of range, an unknown tier, arrays of different lengths.
	InvalidArgument,
	// Reached by a C++ caller alone: Python refuses a call off the game thread before it reaches the function.
	NotOnGameThread,
	// A path or an asset the folder permission lists of IAssetTools do not pass.
	NotPermitted,
	// A platform or a platform group the engine's platform registry does not hold.
	UnknownPlatform,
	// The file is absent, unreadable or empty.
	FileNotRead,
	// Report.Refusal names the gate, Report.Verdict its word, Report.Issues the findings; with Report.Refusal None, an
	// import's step behind the gates refused (the extraction, the asset taking the image, the destination) and Message
	// says which.
	ValidationRefused,
	// The asset still needs its load or its PostLoad.
	AssetNotLoaded,
	// The asset holds no image: none imported, or its stored bytes were refused.
	NoImage,
	// A fetch or another holder has the image locked; nothing waits for it.
	ImageLocked,
	// The call needs a whole image and the image is streamed, or a unit it needs is not resident.
	ImageStreamed,
	// The options name no asset, fragment or composition the file holds.
	NothingSelected,
	// The conversion into the options' coordinate system refuses the file's descriptors or, with Report.Refusal
	// CoordinateSystem, the taken asset's data.
	CoordinateSystemRefused,
	// The destination holds an object of another class or another DNA3 asset.
	DestinationHeldByAnother,
	// The legacy conversion's preflight or conversion refused.
	ConversionRefused,
	// A check-out, a save or a mark for add failed.
	SaveRefused,
	CookRefused,
	// WhenUnused asked where the residency resolves to Eager.
	EagerEvictsNever,
	// The minimum LOD is coarser than the maximum LOD.
	LODLimitReversed,
	// No residency of the asset stands.
	NoResidency,
	// The rig is not made yet: a fetch or a task is in flight.
	RigPending,
	// The rig could not be made; Message carries the library's word.
	RigRefused,
};

// A tier of the validation a script asks for: dna3::ValidationTier's tiers and masks at their values, and
// Semantic, dna3algo::validate, which runs behind the structural mask alone.
UENUM(BlueprintType)
enum class EDNA3ValidationTier : uint8
{
	// dna3::ValidationTier::None: selects no tier, so a list of tiers naming it is InvalidArgument; an empty list asks
	// an import's tiers.
	None = 0 UMETA(Hidden),
	Header = 1,
	IndexTable = 2,
	UnitLayout = 4,
	Hash = 8,
	OrdinalCounters = 16,
	Padding = 32,
	Structural = 7,
	All = 63,
	Semantic = 64,
};

// What a scripted call did: the status, one sentence on what was refused and what would pass (empty for Ok with
// nothing to add), the validation's report where the call validated, and the assets made or changed, in order.
USTRUCT(BlueprintType)
struct FDNA3ScriptResult
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	EDNA3ScriptStatus Status = EDNA3ScriptStatus::Ok;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FString Message;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FDNA3ImportReport Report;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	TArray<TObjectPtr<UObject>> Assets;
};

namespace UE::DNA3Module
{
	// "<StatusName>: <Message>", the text every refusal of a scripted call raises or completes with.
	DNA3MODULE_API FString DescribeScriptResult(const FDNA3ScriptResult& Result);

	// The completion of an awaitable scripted call whose Result is not Ok, on any thread: Value written first, then the
	// error DescribeScriptResult states of Result set by SetError, which is thread safe and publishes on the game
	// thread; the report stays readable beside the error. Result may be a member of InValue.
	template <typename FValue>
	void CompleteRefused(UAsyncFunctionResult& Pending, FValue& Value, FValue&& InValue, const FDNA3ScriptResult& Result)
	{
		const FString Error = DescribeScriptResult(Result);
		Value = MoveTemp(InValue);
		Pending.SetError(Error);
	}
}

// The awaitable result of an import, a reimport or a conversion. Completed exactly once, by Complete.
// An awaitable function of the plugin called off the game thread makes no object and raises nothing: it returns null.
// A UObject made off the game thread races a garbage collection the object constructor refuses to run under
// (UObjectGlobals.cpp, StaticAllocateObject's check), and the script error has no script frame and no exception scope
// there (UKismetSystemLibrary::RaiseScriptError reads a thread-local frame; Python's scope is the game thread's alone).
UCLASS(BlueprintType, MinimalAPI)
class UDNA3AsyncResult : public UAsyncFunctionResult
{
	GENERATED_BODY()

public:
	// Ok completes with the value, on the game thread alone; any other status by UE::DNA3Module::CompleteRefused, on
	// any thread.
	DNA3MODULE_API void Complete(FDNA3ScriptResult&& InValue);

	UPROPERTY(BlueprintReadOnly, Category = "AsyncFunctionResult")
	FDNA3ScriptResult Value;
};

// The effective settings an asset or the project resolves for a platform, read by a scripted call; the defaults where
// Result is not Ok.
USTRUCT(BlueprintType)
struct FDNA3SettingsResult
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FDNA3ScriptResult Result;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FDNA3AssetSettings Settings;
};

// The DNA3 asset a skeletal mesh's user data names, read by a scripted call; null where the mesh carries none, Result
// Ok, and where Result is not Ok.
USTRUCT(BlueprintType)
struct FDNA3AttachedAssetResult
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FDNA3ScriptResult Result;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	TObjectPtr<UDNA3Asset> Asset;
};

// What is known about a DNA3 asset without a read of its image's typed content: its import data, the image's
// header-level numbers and bytes, and what a rig of it is made under on the running platform.
USTRUCT(BlueprintType)
struct FDNA3AssetMetadata
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FDNA3ScriptResult Result;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 DatabaseId = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 AssetId = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FString DatabaseName;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FString AssetName;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int32 NumLODs = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int32 NumRigLODs = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int32 NumFragments = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	TArray<int64> FragmentIds;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FDNA3CoordinateSystem CoordinateSystem;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FString DNA3Revision;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FString DNA3ToolsRevision;

	// The legacy object the asset was converted from; empty for an import of a file.
	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FSoftObjectPath ConvertedFrom;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FString SourceFilename;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FDNA3PersistentId Composition;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	bool bStreamed = false;

	// Of a whole image; 0 for a streamed one.
	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 NumImageBytes = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int32 NumResidentUnits = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 NumResidentBytes = 0;

	// The hex SHA-1 of a whole image's bytes, empty for a streamed one: two assets compare with no export.
	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FString ImageHash;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	bool bHasSchemaFingerprint = false;

	// 16 hex digits: a uint64 is not exact in every script client.
	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FString SchemaFingerprint;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	bool bLoadedFromCookedPackage = false;

	// Float or HalfFloat: the floating point type a rig of the asset is made under on the running platform.
	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FString FloatingPointType;
};

// One object type a fragment of a file defines, with how many of it.
USTRUCT(BlueprintType)
struct FDNA3SourceObjectType
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FString Label;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int32 Num = 0;
};

USTRUCT(BlueprintType)
struct FDNA3SourceFragment
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 FragmentId = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FString Name;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int32 NumLODs = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	TArray<FDNA3SourceObjectType> ObjectTypes;
};

// One DNA3 asset a file holds and its fragments, in the image's order.
USTRUCT(BlueprintType)
struct FDNA3SourceAsset
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 DatabaseId = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	int64 AssetId = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FString DatabaseName;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FString Name;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	TArray<FDNA3SourceFragment> Fragments;
};

// One composition a file holds: the DNA3 assets it names that the file holds, its own first.
USTRUCT(BlueprintType)
struct FDNA3SourceComposition
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FDNA3PersistentId Id;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FString Name;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	TArray<int64> AssetIds;
};

// What a file holds, as the import dialog lists it, and what its read and validation took.
USTRUCT(BlueprintType)
struct FDNA3SourceMetadata
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FDNA3ScriptResult Result;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	TArray<FDNA3SourceAsset> Assets;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	TArray<FDNA3SourceComposition> Compositions;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	FString RotationSequence;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	double ReadSeconds = 0.0;

	UPROPERTY(BlueprintReadOnly, Category = "RigLogic 5")
	double ValidationSeconds = 0.0;
};
