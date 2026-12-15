// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessCommandlets.h"
#include "NessCommandletHelpers.h"
#include "NessEngineLog.h"
#include "NessRoundtripTest.h"
#include "Logging/StructuredLog.h"
#include "Misc/AsciiSet.h"
#include "Misc/CommandLine.h"
#include "Misc/CoreDelegates.h"
#include "Misc/CoreMisc.h"
#include "Misc/Optional.h"
#include "Misc/ScopeExit.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "UObject/Package.h"
#include "UObject/PackageReload.h"
#include "UObject/UObjectHash.h"
#include "StateTreeInstanceData.h"

#if WITH_EDITOR
#include "Engine/AssetManager.h"
#include "Engine/Blueprint.h"
#include "Kismet2/KismetEditorUtilities.h"
#endif

namespace Ness::UE { struct FDiffObjectContext; }

static bool DiffStateTreeInstanceData(const void* A, const void* B, const FStructProperty*, Ness::UE::FDiffObjectContext& Ctx)
{
	if (A == B)
	{
		return false;
	}

	if (!A || !B)
	{
		return true;
	}

	return Ness::UE::DiffStructs(
		&static_cast<const FStateTreeInstanceData*>(A)->GetStorage(),
		&static_cast<const FStateTreeInstanceData*>(B)->GetStorage(),
		FStateTreeInstanceStorage::StaticStruct(), Ctx);
}

// Temporary maintained filter to ignore diffs reported by RoundtripViaLinkerBatch
// that currently relies on IsIdentical property comparisons of loaded objects.
// This will be replaced with a more robust and scalable approach that also captures custom bound data.
static const Ness::UE::FLinkerDiffSettings& GetLinkerDiffSettings()
{
	static Ness::UE::FLinkerDiffSettings Settings
	{
		.BypassNativeIdenticalStructs
		{
			"AnimNextVariableReference",			// FAnimNextVariableReference::Identical compares Object pointer
			"BindableObject",						// FBindableObject::Identical (generated) compares ConstantValue object pointer
			"FontData",								// Native FFontData::operator== with object pointers
			"GameplayEffectVersion",				// FGameplayEffectVersion::Identical is hardcoded to return false
			"NiagaraMeshMaterialOverride",			// Native FNiagaraMeshMaterialOverride::operator== with object pointers
			"PoseSearchDatabaseAnimationAsset",		// Native operator== compares AnimAsset object pointer
			"SoundAttenuationSettings",				// FSoundAttenuationSettings::Identical compares PluginSettings object pointers via a property
													// walk in UE::Audio::Private::AreSavedPropertiesIdentical
			
		},
		.IgnoreStructs
		{
			"KeyHandleMap",						// Transient FIndexedCurve handle cache, only serialized when transacting and regenerated lazily on access
			"NiagaraCompileHash",				// FNiagaraCompileHash has just a single uint64 Hash property
			"RigVMByteCode",					// URigVM::ByteCodeStorage; custom-serialized non-deterministic byte code
		},
		.IgnorePropertiesForStructs
		{
			TPair<FName, FName>("LayerUsageDebugColor",				"LandscapeLayerInfoObject"			),
			TPair<FName, FName>("ParameterStateId",					"MaterialInstanceConstant"			),
			TPair<FName, FName>("LightingGuid",						"MaterialInterface"					),
			TPair<FName, FName>("Version",							"NiagaraDataChannelVariable"		),
			TPair<FName, FName>("ExposedVersion",					"NiagaraEmitter"					),
			TPair<FName, FName>("ChangeId",							"NiagaraGraph"						),
			TPair<FName, FName>("LastBuiltTraversalDataChangeId",	"NiagaraGraph"						),
			TPair<FName, FName>("BaseId",							"NiagaraGraphScriptUsageInfo"		),
			TPair<FName, FName>("ChangeId",							"NiagaraNode"						),
			TPair<FName, FName>("PinOutputToPinDefaultPersistentId","NiagaraNodeParameterMapGet"		),
			TPair<FName, FName>("UniqueId",							"NiagaraParameterDefinitionsBase"	),
			TPair<FName, FName>("ChangeId",							"NiagaraScriptVariable"				),
			TPair<FName, FName>("VariableGuid",						"NiagaraVariableMetaData"			),
		},
		.IgnorePropertiesForBases
		{
			{"GraphGuid",	"EdGraph"},
			{"NodeGuid",	"EdGraphNode"},
		},
		.DiffFunctions
		{
			{ FStateTreeInstanceData::StaticStruct(), &DiffStateTreeInstanceData },
		}
	};
	return Settings;
}

static Ness::UE::ESandboxMode ParseSandboxMode(FStringView Params)
{
	using namespace Ness::UE;

	constexpr FStringView SandboxSwitch = TEXTVIEW("-sb=");
	const int32 Index = Params.Find(SandboxSwitch);
	if (Index == INDEX_NONE)
	{
		return ESandboxMode::Wipe;
	}

	const TCHAR* It = Params.GetData() + Index + SandboxSwitch.Len();
	const FStringView Value(It, FAsciiSet::FindFirstOrEnd(It, FAsciiSet(" ")) - It);
	if (Value.Equals(TEXTVIEW("resave"), ESearchCase::IgnoreCase))
	{
		return ESandboxMode::Resave;
	}
	if (Value.Equals(TEXTVIEW("reuse"), ESearchCase::IgnoreCase))
	{
		return ESandboxMode::Reuse;
	}
	if (Value.Equals(TEXTVIEW("bypass"), ESearchCase::IgnoreCase))
	{
		return ESandboxMode::Bypass;
	}
	return ESandboxMode::Wipe;
}

static Ness::UE::EPrint ParsePrintFlags(FStringView Params)
{
	using namespace Ness::UE;
	EPrint PrintFlags = EPrint::None;
	if (Params.Find(TEXT("-text")) != INDEX_NONE)
	{
		PrintFlags |= EPrint::Stringify | EPrint::Yaml | EPrint::Json;
	}
	if (Params.Find(TEXT("-stringify")) != INDEX_NONE)
	{
		PrintFlags |= EPrint::Stringify;
	}
	if (Params.Find(TEXT("-yaml")) != INDEX_NONE)
	{
		PrintFlags |= EPrint::Yaml;
	}
	if (Params.Find(TEXT("-json")) != INDEX_NONE)
	{
		PrintFlags |= EPrint::Json;
	}
	return PrintFlags;
}

static FName GenerateDroppedPackageName(FName Name, int32 NewNumber = INDEX_NONE)
{
	if (NewNumber == INDEX_NONE)
	{
		return MakeUniqueObjectName(nullptr, UPackage::StaticClass(), NAME_TrashedPackage);
	}
	// Transform /Game/Package_01 which is represented as "/Game/Package" and number 1 into being
	// represented as "/Game/Package_01" and number 0, so that number 0 can be replace by the new number.
	// This works for packages named: /Game/Package_01, /Game/Package_02, ..., /Game/Package_10
	if (Name.GetNumber())
	{
		Name = FName(*Name.ToString(), 0);
	}
	return FName(Name, NewNumber + 1);
}

// Code inspired by UPackageTools::ReloadPackages
static void DropPackages(TArray<UPackage*>&& Packages, int32 NewNumber)
{
	// Silence benign per package warning "FPathExistence failed to gather correct capitalization" warning per package.
	// It is triggered from BP->ClearEditorReferences() that forces an AR scan and the GetFilenameOnDisk with the sandbox 
	// active does not match the original GetFilenameOnDisk path cached on boot.
	FSelfRegisteringExec::StaticExec(nullptr, TEXT("log LogAssetRegistry Error"), *GLog);
	ON_SCOPE_EXIT { FSelfRegisteringExec::StaticExec(nullptr, TEXT("log LogAssetRegistry Log"), *GLog); };

	Ness::UE::CommandletHelper::FlushAsyncOperations(TEXT("DropPackages"));

	TArray<UObject*> AllObjects;
	TArray<UObject*> ObjectsInPackage;
	TArray<FName> NewNames;

	SortPackagesForReload(Packages);
	NewNames.Reserve(Packages.Num());
	AllObjects.Reserve(10*Packages.Num());
	for (UPackage* Package : Packages)
	{
		GetObjectsWithPackage(Package, ObjectsInPackage, EGetObjectsFlags::IncludeNestedObjects, RF_Transient, EInternalObjectFlags::Garbage);
		AllObjects.Append(ObjectsInPackage);
		FName NewName = GenerateDroppedPackageName(Package->GetFName(), NewNumber);
		NewNames.Add(NewName);
		UE_LOGFMT(LogNessEngine, Log, " Dropping package {Package} with {Num} objects => {NewName}",
			Package->GetFName(), ObjectsInPackage.Num(), NewName);
		ObjectsInPackage.Reset();
	}

	FCoreDelegates::CleanupUnloadingObjects.Broadcast(AllObjects);

#if WITH_EDITOR
	for (UObject* Obj : AllObjects)
	{
		// Asset manager can hold hard references to this object and prevent GC
		{
			const FPrimaryAssetId PrimaryAssetId = UAssetManager::Get().GetPrimaryAssetIdForObject(Obj);
			if (PrimaryAssetId.IsValid())
			{
				UAssetManager::Get().UnloadPrimaryAsset(PrimaryAssetId);
			}
		}

		if (UBlueprint* BP = Cast<UBlueprint>(Obj))
		{
			BP->ClearEditorReferences();

			// Remove from cached dependent lists.
			for (const TWeakObjectPtr<UBlueprint> Dependency : BP->CachedDependencies)
			{
				if (UBlueprint* ResolvedDependency = Dependency.Get())
				{
					ResolvedDependency->CachedDependents.Remove(BP);
				}
			}

			BP->CachedDependencies.Reset();

			// Remove from cached dependency lists.
			for (const TWeakObjectPtr<UBlueprint> Dependent : BP->CachedDependents)
			{
				if (UBlueprint* ResolvedDependent = Dependent.Get())
				{
					ResolvedDependent->CachedDependencies.Remove(BP);
				}
			}

			BP->CachedDependents.Reset();
		}
		else if (UBlueprintGeneratedClass* BPGC = Cast<UBlueprintGeneratedClass>(Obj))
		{
			FKismetEditorUtilities::OnBlueprintGeneratedClassUnloaded.Broadcast(BPGC);
		}
		// else if (UWorld* World = Cast<UWorld>(Obj))
		// {
		// 	if (World->bIsWorldInitialized)
		// 	{
		// 		World->CleanupWorld();
		// 	}
		// }
	}
#endif

	for (UObject* Obj : AllObjects)
	{
		Obj->SetFlags(RF_NewerVersionExists);
	}

	for (int32 I = 0; I < Packages.Num(); ++I)
	{
		Packages[I]->Rename(*NewNames[I].ToString(), nullptr, REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);
		Packages[I]->SetFlags(RF_NewerVersionExists);
	}
}

//////////////////////////////////////////////////////////////////////////

UNessMemoryRoundtripCommandlet::UNessMemoryRoundtripCommandlet(const FObjectInitializer& Init)
: Super(Init)
{}

int32 UNessMemoryRoundtripCommandlet::Main(const FString& Params)
{
	using namespace Ness::UE;

	TArray<UObject*> Objects = CommandletHelper::LoadObjects(Params);
	TArray<FName> SkipPackages = CommandletHelper::ParseSkipAssets(Params);
	ERoundtrip RoundtripFlags = ERoundtrip::UPS | ERoundtrip::TPS;
	EPrint PrintFlags = ParsePrintFlags(Params);

	CommandletHelper::InitWorlds();

	UE_LOGFMT(LogNessEngine, Display, "Starting memory roundtrip test...");

	const int32 NumDiffs = RoundtripViaPlainBatch(Objects, SkipPackages, RoundtripFlags, PrintFlags);
	const uint8 ExitCode = NumDiffs != 0 ? 1 : 0;
	
	UE_LOGFMT(LogNessEngine, Display, "Done!");
	TRACE_CPUPROFILER_EVENT_FLUSH();
	FPlatformMisc::RequestExitWithStatus(true, ExitCode, TEXT("NessMemoryRoundtrip"));
	return NumDiffs; // never reached
}

UNessLinkerRoundtripCommandlet::UNessLinkerRoundtripCommandlet(const FObjectInitializer& Init)
: Super(Init)
{}

int32 UNessLinkerRoundtripCommandlet::Main(const FString& Params)
{
	using namespace Ness::UE;

	TArray<UObject*> Objects = CommandletHelper::LoadObjects(Params);
	TArray<FName> SkipPackages = CommandletHelper::ParseSkipAssets(Params);
	ESandboxMode SandboxMode = ParseSandboxMode(Params);
	EPrint PrintFlags = ParsePrintFlags(Params);

	CommandletHelper::InitWorlds();

	UE_LOGFMT(LogNessEngine, Display, "Starting linker roundtrip test...");

 	FLinkerRoundtrip Roundtrip(SandboxMode);
	FString SandboxDir = Roundtrip.Save(Objects, SkipPackages, PrintFlags);

	TOptional<CommandletHelper::FScopedSandboxFile> Sandbox;
	if (SandboxMode != ESandboxMode::Bypass)
	{
		Sandbox.Emplace(SandboxDir);
	}
	else
	{
		UE_LOGFMT(LogNessEngine, Display, "Bypassing the sandbox, diffing loads of the original package files");
	}
	const int32 NumDiffs = Roundtrip.LoadAndDiff(GetLinkerDiffSettings(), DropPackages);
	const uint8 ExitCode = NumDiffs != 0 ? 1 : 0;

	UE_LOGFMT(LogNessEngine, Display, "Done!");
	TRACE_CPUPROFILER_EVENT_FLUSH();
	FPlatformMisc::RequestExitWithStatus(true, ExitCode, TEXT("NessLinkerRoundtrip"));
	return NumDiffs; // never reached
}

////////////////////////////////////////////////////////////////////////////////
UNessResaveCommandlet::UNessResaveCommandlet(const FObjectInitializer& Init)
: Super(Init)
{
}

////////////////////////////////////////////////////////////////////////////////
int32 UNessResaveCommandlet::Main(const FString& Params)
{
	using namespace Ness::UE;

	CommandletHelper::InitWorlds();

	TArray<UObject*> Objects = CommandletHelper::LoadObjects(Params);
	TArray<FName> SkipPackages = CommandletHelper::ParseSkipAssets(Params);
	EPrint PrintFlags = ParsePrintFlags(Params);

	return ResavePackages(MoveTemp(Objects), SkipPackages, PrintFlags);
}
