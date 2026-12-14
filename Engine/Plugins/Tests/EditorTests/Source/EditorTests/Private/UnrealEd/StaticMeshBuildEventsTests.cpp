// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetCompilingManager.h"
#include "CoreMinimal.h"
#include "DistanceFieldAtlas.h"
#include "Editor/IEditorMeshBuilderProvider.h"
#include "Engine/StaticMesh.h"
#include "Hash/Blake3.h"
#include "Interfaces/ITargetPlatform.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "Materials/Material.h"
#include "MaterialDomain.h"
#include "MeshCardBuild.h"
#include "MeshDescription.h"
#include "MeshUtilities.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "NaniteBuilder.h"
#include "PhysicsEngine/BodySetup.h"
#include "StaticMeshBuild/StaticMeshBuildEvents.h"
#include "StaticMeshCompiler.h"
#include "StaticMeshDescription.h"
#include "StaticMeshResources.h"
#include "UObject/Package.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::Private::StaticMeshBuildEventsTest
{

UStaticMesh* CreateCubeMesh()
{
	const FName MaterialSlotName(TEXT("TestMaterialSlot"));

	UStaticMesh* StaticMesh = NewObject<UStaticMesh>(GetTransientPackage(), NAME_None, RF_Transient);
	StaticMesh->GetStaticMaterials().Add(FStaticMaterial(UMaterial::GetDefaultMaterial(MD_Surface), MaterialSlotName, MaterialSlotName));

	StaticMesh->SetNumSourceModels(1);
	UStaticMeshDescription* StaticMeshDescription = UStaticMesh::CreateStaticMeshDescription();
	const FPolygonGroupID PolygonGroupID = StaticMeshDescription->CreatePolygonGroup();
	StaticMeshDescription->SetPolygonGroupMaterialSlotName(PolygonGroupID, MaterialSlotName);
	FPolygonID PolygonIDs[6];
	StaticMeshDescription->CreateCube(FVector::ZeroVector, FVector(50.0), PolygonGroupID,
		PolygonIDs[0], PolygonIDs[1], PolygonIDs[2], PolygonIDs[3], PolygonIDs[4], PolygonIDs[5]);

	FMeshDescription* MeshDescription = StaticMesh->CreateMeshDescription(0);
	*MeshDescription = StaticMeshDescription->GetMeshDescription();

	// The mesh description id is its content hash rather than a new guid, so the derived data key is the same on every run.
	UStaticMesh::FCommitMeshDescriptionParams Params;
	Params.bUseHashAsGuid = true;
	Params.bMarkPackageDirty = false;
	StaticMesh->CommitMeshDescription(0, Params);
	return StaticMesh;
}

// Counts the build notifications a mesh sends, which the build's first and last steps broadcast.
struct FBuildNotificationCounter
{
	int32 NumPreBuild = 0;
	int32 NumPostBuild = 0;

	void Watch(UStaticMesh* StaticMesh)
	{
		StaticMesh->OnPreMeshBuild().AddLambda([this](UStaticMesh*) { ++NumPreBuild; });
		StaticMesh->OnPostMeshBuild().AddLambda([this](UStaticMesh*) { ++NumPostBuild; });
	}
};

const FString& GetRenderDataKey(const UStaticMesh* StaticMesh)
{
	return StaticMesh->GetPartial<FStaticMeshBuildEvents>().GetRenderDataDerivedDataKey();
}

bool HasBuiltRenderData(const UStaticMesh* StaticMesh)
{
	const FStaticMeshRenderData* RenderData = StaticMesh->GetRenderData();
	return RenderData && RenderData->LODResources.Num() > 0 && !GetRenderDataKey(StaticMesh).IsEmpty() && RenderData->LODResources[0].GetNumVertices() > 0;
}

} // namespace UE::Private::StaticMeshBuildEventsTest

/**
 * Builds static meshes through UStaticMesh::Build and BatchBuild, which forward to the editor events partial, on each path
 * the build takes: synchronous (errors requested), asynchronous through the compiling manager, and the threaded batch of
 * several meshes. Each build must run all three steps: the collision setup of the first step, the render data of the
 * second, and the build notifications that the first and last steps send.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStaticMeshBuildEventsTest, "Editor.Meshes.StaticMesh.BuildEvents", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FStaticMeshBuildEventsTest::RunTest(const FString& Parameters)
{
	using namespace UE::Private::StaticMeshBuildEventsTest;

	// Synchronous: requesting errors keeps the build off the compiling manager.
	{
		UStaticMesh* StaticMesh = CreateCubeMesh();
		FBuildNotificationCounter Counter;
		Counter.Watch(StaticMesh);

		TArray<FText> Errors;
		StaticMesh->Build(/*bInSilent*/ true, &Errors);

		UTEST_FALSE(TEXT("Synchronous build: the mesh is not left compiling"), StaticMesh->IsCompiling());
		UTEST_TRUE(TEXT("Synchronous build: render data was built"), HasBuiltRenderData(StaticMesh));
		UTEST_NOT_NULL(TEXT("Synchronous build: the first step created the body setup"), StaticMesh->GetBodySetup());
		UTEST_EQUAL(TEXT("Synchronous build: one pre-build notification"), Counter.NumPreBuild, 1);
		UTEST_EQUAL(TEXT("Synchronous build: one post-build notification"), Counter.NumPostBuild, 1);
	}

	// Asynchronous: without an error list the build may go through the compiling manager, which finishes it here.
	{
		UStaticMesh* StaticMesh = CreateCubeMesh();
		FBuildNotificationCounter Counter;
		Counter.Watch(StaticMesh);

		StaticMesh->Build(/*bInSilent*/ true);
		FStaticMeshCompilingManager::Get().FinishCompilation({ StaticMesh });

		UTEST_FALSE(TEXT("Asynchronous build: the mesh is not left compiling"), StaticMesh->IsCompiling());
		UTEST_TRUE(TEXT("Asynchronous build: render data was built"), HasBuiltRenderData(StaticMesh));
		UTEST_NOT_NULL(TEXT("Asynchronous build: the first step created the body setup"), StaticMesh->GetBodySetup());
		UTEST_EQUAL(TEXT("Asynchronous build: one pre-build notification"), Counter.NumPreBuild, 1);
		UTEST_EQUAL(TEXT("Asynchronous build: one post-build notification"), Counter.NumPostBuild, 1);
	}

	// Batch of several meshes with errors requested: the threaded path, which reports each mesh to the progress callback.
	{
		TArray<UStaticMesh*> StaticMeshes = { CreateCubeMesh(), CreateCubeMesh(), CreateCubeMesh() };
		FBuildNotificationCounter Counter;
		for (UStaticMesh* StaticMesh : StaticMeshes)
		{
			Counter.Watch(StaticMesh);
		}

		TArray<UStaticMesh*> ReportedMeshes;
		TArray<FText> Errors;
		UStaticMesh::BatchBuild(StaticMeshes, /*bInSilent*/ true,
			[&ReportedMeshes](UStaticMesh* StaticMesh) { ReportedMeshes.Add(StaticMesh); return true; }, &Errors);

		for (UStaticMesh* StaticMesh : StaticMeshes)
		{
			UTEST_TRUE(TEXT("Batch build: render data was built"), HasBuiltRenderData(StaticMesh));
			UTEST_TRUE(TEXT("Batch build: the progress callback saw the mesh"), ReportedMeshes.Contains(StaticMesh));
		}
		UTEST_EQUAL(TEXT("Batch build: one pre-build notification per mesh"), Counter.NumPreBuild, StaticMeshes.Num());
		UTEST_EQUAL(TEXT("Batch build: one post-build notification per mesh"), Counter.NumPostBuild, StaticMeshes.Num());
	}

	// A batch with nothing to build, which includes a null entry and the class default object, builds nothing.
	{
		UStaticMesh* DefaultMesh = GetMutableDefault<UStaticMesh>();
		UStaticMesh::BatchBuild({ nullptr, DefaultMesh }, /*bInSilent*/ true);
		UTEST_FALSE(TEXT("The class default object is not built"), HasBuiltRenderData(DefaultMesh));
	}

	return true;
}

/**
 * The builder version flags of IEditorMeshBuilderProvider::AppendToDDCKey append exactly the builder version that the
 * static mesh derived data key reads from that builder, and nothing else.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStaticMeshBuilderVersionKeyFlagsTest, "Editor.Meshes.StaticMesh.BuilderVersionKeyFlags", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FStaticMeshBuilderVersionKeyFlagsTest::RunTest(const FString& Parameters)
{
	IEditorMeshBuilderProvider* Provider = GetEditorMeshBuilderProvider();
	UTEST_NOT_NULL(TEXT("Mesh builder provider"), Provider);

	const FString Prefix(TEXT("Prefix_"));

	FString StaticMeshKey = Prefix;
	Provider->AppendToDDCKey(nullptr, StaticMeshKey, EMeshBuilderDDCKeyFlags::StaticMeshBuildVersion);
	const FString MeshUtilitiesVersion = FModuleManager::LoadModuleChecked<IMeshUtilities>(TEXT("MeshUtilities")).GetVersionString();
	UTEST_FALSE(TEXT("The mesh utilities version is not empty"), MeshUtilitiesVersion.IsEmpty());
	UTEST_EQUAL(TEXT("StaticMeshBuildVersion appends the mesh utilities version"), StaticMeshKey, Prefix + MeshUtilitiesVersion);

	FString NaniteKey = Prefix;
	Provider->AppendToDDCKey(nullptr, NaniteKey, EMeshBuilderDDCKeyFlags::NaniteBuildVersion);
	const FString NaniteVersion = Nanite::IBuilderModule::Get().GetVersionString();
	UTEST_FALSE(TEXT("The Nanite builder version is not empty"), NaniteVersion.IsEmpty());
	UTEST_EQUAL(TEXT("NaniteBuildVersion appends the Nanite builder version"), NaniteKey, Prefix + NaniteVersion);

	// The version flags ignore the per-platform flags: a combination appends the same version.
	FString CombinedKey = Prefix;
	Provider->AppendToDDCKey(nullptr, CombinedKey, EMeshBuilderDDCKeyFlags::StaticMeshBuildVersion | EMeshBuilderDDCKeyFlags::NoOfflineRayTracingData);
	UTEST_EQUAL(TEXT("StaticMeshBuildVersion ignores the other flags"), CombinedKey, StaticMeshKey);

	return true;
}

/**
 * The whole render data derived data key of a fixed cube mesh, built for the running editor platform, pinned so that any
 * change to the key's inputs or their order fails here. A version bump fails too: update the string with the new key then.
 * The diagnostic key salt must change the key while it is set and leave it unchanged once cleared. The key also holds what the editor loads (the
 * engine config, console variables and the builder plugins' versions), so a failure with no code change points at a local
 * override. The string is a Win64 capture; the ray tracing part at the end of the key depends on the project and isn't pinned.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStaticMeshDerivedDataKeyIsStableTest, "Editor.Meshes.StaticMesh.DerivedDataKeyIsStable", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FStaticMeshDerivedDataKeyIsStableTest::RunTest(const FString& Parameters)
{
	using namespace UE::Private::StaticMeshBuildEventsTest;

#if PLATFORM_WINDOWS
	UStaticMesh* StaticMesh = CreateCubeMesh();
	TArray<FText> Errors;
	StaticMesh->Build(/*bInSilent*/ true, &Errors);
	UTEST_TRUE(TEXT("Render data was built"), HasBuiltRenderData(StaticMesh));

	const FString Key = GetRenderDataKey(StaticMesh);
	AddInfo(FString::Printf(TEXT("Static mesh derived data key: %s"), *Key));

	// The key ends with the ray tracing part, from "_RT" on, which holds the project's ray tracing settings (it reads
	// "_RT00__PLR_IB0" in an engine-only editor and differs in projects that enable ray tracing), so only the part before it
	// is pinned. The whole key must still be the same on every unsalted build below.
	const int32 RayTracingPartIndex = Key.Find(TEXT("_RT"), ESearchCase::CaseSensitive, ESearchDir::FromEnd);
	UTEST_TRUE(TEXT("The key has a ray tracing part"), RayTracingPartIndex != INDEX_NONE);
	const FString ExpectedKeyBeforeRayTracing = FString(TEXT("STATICMESH_47F54CF146E94856A4B2088595534812_228332BAE0224DD294E232B87D83948FQuadricMeshReduction_V2$2e1_"))
		+ TEXT("10D77C1AFE16143292A826B30A80E19F82X010000000100000001000000000000000100000001000000000000000000000000000000010000004000000000")
		+ TEXT("00000001000000000000000000F03F000000000000F03F000000000000F03F0000803F00000000050000004E6F6E65000C00000030000000803FFFFFFFFF")
		+ TEXT("0000803FFFFFFFFF0000000000000041000000000000A0420303030000000000000000");
	UTEST_EQUAL(TEXT("Static mesh derived data key before the ray tracing part"), Key.Left(RayTracingPartIndex), ExpectedKeyBeforeRayTracing);
	const FString ExpectedKey = Key;

	// The diagnostic salt goes into the key while set, and clearing it brings the pinned key back.
	{
		ON_SCOPE_EXIT { UStaticMesh::SetDiagnosticDDCKeySalt(FStringView()); };
		UStaticMesh::SetDiagnosticDDCKeySalt(TEXT("StaticMeshDerivedDataKeyIsStableTest"));
		UTEST_EQUAL(TEXT("The salt reads back"), UStaticMesh::GetDiagnosticDDCKeySalt(), FString(TEXT("StaticMeshDerivedDataKeyIsStableTest")));
		StaticMesh->Build(/*bInSilent*/ true, &Errors);
		UTEST_TRUE(TEXT("Salted: render data was built"), HasBuiltRenderData(StaticMesh));
		UTEST_NOT_EQUAL(TEXT("Salted: the key differs"), GetRenderDataKey(StaticMesh), ExpectedKey);
	}
	UTEST_TRUE(TEXT("The salt is cleared"), UStaticMesh::GetDiagnosticDDCKeySalt().IsEmpty());
	StaticMesh->Build(/*bInSilent*/ true, &Errors);
	UTEST_EQUAL(TEXT("Unsalted again: the pinned key"), GetRenderDataKey(StaticMesh), ExpectedKey);
#endif // PLATFORM_WINDOWS

	return true;
}

/**
 * The class schema hash of UStaticMesh, which decides when cooked static mesh packages are invalidated, pinned so that any
 * change to its inputs fails here: the render data version, the Nanite builder version and the mesh card and distance field
 * constants. A version bump fails too: update the string with the new hash then. The string is a Win64 capture.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStaticMeshClassSchemaIsStableTest, "Editor.Meshes.StaticMesh.ClassSchemaIsStable", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FStaticMeshClassSchemaIsStableTest::RunTest(const FString& Parameters)
{
	FBlake3 Hasher;
	FAppendToClassSchemaContext Context(&Hasher);
	UStaticMesh::StaticClass()->CallAppendToClassSchema(Context);
	const FString Hash = LexToString(Hasher.Finalize());
	AddInfo(FString::Printf(TEXT("Static mesh class schema hash: %s"), *Hash));

	// The static mesh appends its own inputs after its parent's.
	FBlake3 ParentHasher;
	FAppendToClassSchemaContext ParentContext(&ParentHasher);
	UStaticMesh::StaticClass()->GetSuperClass()->CallAppendToClassSchema(ParentContext);
	UTEST_NOT_EQUAL(TEXT("The static mesh adds to its parent's class schema"), LexToString(ParentHasher.Finalize()), Hash);

#if PLATFORM_WINDOWS
	UTEST_EQUAL(TEXT("Static mesh class schema hash"), Hash, FString(TEXT("9a5ec00365efdf01da47485570e63a730ce66405fd8402b24d011446aafcc367")));
#endif // PLATFORM_WINDOWS

	return true;
}

namespace UE::Private::StaticMeshBuildEventsTest
{

// Polls IsCachedCookedPlatformDataLoaded the way the cooker does, finishing the mesh's async work between polls.
bool WaitForCookedPlatformData(UStaticMesh* StaticMesh, const ITargetPlatform* Platform)
{
	const double EndTime = FPlatformTime::Seconds() + 120.0;
	while (!StaticMesh->IsCachedCookedPlatformDataLoaded(Platform))
	{
		if (FPlatformTime::Seconds() > EndTime)
		{
			return false;
		}
		FAssetCompilingManager::Get().ProcessAsyncTasks();
		FPlatformProcess::Sleep(0.01f);
	}
	return true;
}

TArray<FStaticMeshRenderData*> GetCachedPlatformRenderData(UStaticMesh* StaticMesh)
{
	TArray<FStaticMeshRenderData*> CachedRenderData;
	StaticMesh->GetPartial<FStaticMeshBuildEvents>().ForEachCachedPlatformRenderData([&CachedRenderData](FStaticMeshRenderData& RenderData)
	{
		CachedRenderData.Add(&RenderData);
	});
	return CachedRenderData;
}

void FinishDistanceFieldAndMeshCardWork(UStaticMesh* StaticMesh)
{
	if (GDistanceFieldAsyncQueue)
	{
		GDistanceFieldAsyncQueue->BlockUntilBuildComplete(StaticMesh, /*bWarnIfBlocked*/ false);
	}
	if (GCardRepresentationAsyncQueue)
	{
		GCardRepresentationAsyncQueue->BlockUntilBuildComplete(StaticMesh, /*bWarnIfBlocked*/ false);
	}
}

bool HasRenderDataForPlatform(UStaticMesh* StaticMesh, const ITargetPlatform* Platform)
{
	const FStaticMeshBuildEvents& Events = StaticMesh->GetPartial<FStaticMeshBuildEvents>();
	TArray<FStaticMeshRenderData*> RenderData = GetCachedPlatformRenderData(StaticMesh);
	RenderData.Add(StaticMesh->GetRenderData());
	for (const FStaticMeshRenderData* Entry : RenderData)
	{
		const FStaticMeshRenderDataBuildData* BuildData = Entry ? Events.FindBuildData(*Entry) : nullptr;
		if (BuildData && BuildData->SupportedPlatforms.Contains(Platform))
		{
			return true;
		}
	}
	return false;
}

} // namespace UE::Private::StaticMeshBuildEventsTest

/**
 * Caches render data for target platforms through the cook entry points of UStaticMesh, which forward to the editor events
 * partial: the running platform's render data is the editor's own, another platform's goes into the cached list and is
 * dropped by ClearAllCachedCookedPlatformData, the cooker's load poll finishes, and UE::StaticMesh::CacheRenderData builds
 * the same render data as the editor build.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStaticMeshCookedPlatformDataTest, "Editor.Meshes.StaticMesh.CookedPlatformData", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FStaticMeshCookedPlatformDataTest::RunTest(const FString& Parameters)
{
	using namespace UE::Private::StaticMeshBuildEventsTest;

	ITargetPlatformManagerModule& TargetPlatformManager = GetTargetPlatformManagerRef();
	const ITargetPlatform* RunningPlatform = TargetPlatformManager.GetRunningTargetPlatform();
	UTEST_NOT_NULL(TEXT("Running target platform"), RunningPlatform);

	UStaticMesh* StaticMesh = CreateCubeMesh();
	TArray<FText> Errors;
	StaticMesh->Build(/*bInSilent*/ true, &Errors);
	UTEST_TRUE(TEXT("Render data was built"), HasBuiltRenderData(StaticMesh));

	// The running platform shares the editor's render data.
	FStaticMeshRenderData& RunningRenderData = UStaticMesh::GetPlatformStaticMeshRenderData(StaticMesh, RunningPlatform);
	UTEST_TRUE(TEXT("The running platform uses the editor render data"), &RunningRenderData == StaticMesh->GetRenderData());
	const FStaticMeshRenderDataBuildData* RunningBuildData = StaticMesh->GetPartial<FStaticMeshBuildEvents>().FindBuildData(RunningRenderData);
	UTEST_NOT_NULL(TEXT("The editor render data has build data"), RunningBuildData);
	UTEST_TRUE(TEXT("The running platform is a supported platform of it"), RunningBuildData->SupportedPlatforms.Contains(RunningPlatform));

	// The cooker's sequence for the running platform.
	StaticMesh->BeginCacheForCookedPlatformData(RunningPlatform);
	UTEST_TRUE(TEXT("The cooked platform data of the running platform finishes loading"), WaitForCookedPlatformData(StaticMesh, RunningPlatform));
	StaticMesh->ClearCachedCookedPlatformData(RunningPlatform);
	StaticMesh->WillNeverCacheCookedPlatformDataAgain();
	UTEST_TRUE(TEXT("Clearing the running platform keeps the editor render data"), HasBuiltRenderData(StaticMesh));

	// UE::StaticMesh::CacheRenderData builds the running platform's render data again, from the derived data cache.
	{
		FStaticMeshRenderData RenderData;
		FStaticMeshRenderDataBuildData BuildData;
		UE::StaticMesh::CacheRenderData(RenderData, BuildData, RunningPlatform, StaticMesh, RunningPlatform->GetStaticMeshLODSettings());
		// The distance field and mesh card work that CacheRenderData starts writes into this render data, so it must finish
		// before any check can return and destroy it.
		if (GDistanceFieldAsyncQueue)
		{
			GDistanceFieldAsyncQueue->BlockUntilBuildComplete(StaticMesh, /*bWarnIfBlocked*/ false);
		}
		if (GCardRepresentationAsyncQueue)
		{
			GCardRepresentationAsyncQueue->BlockUntilBuildComplete(StaticMesh, /*bWarnIfBlocked*/ false);
		}
		UTEST_EQUAL(TEXT("CacheRenderData: the caller's build data has the same key as the editor build"), BuildData.DerivedDataKey, GetRenderDataKey(StaticMesh));
		UTEST_TRUE(TEXT("CacheRenderData: the caller's build data has an estimated size"), BuildData.EstimatedCompressedSize > 0);
		UTEST_NULL(TEXT("CacheRenderData: the mesh holds no build data for a render data it doesn't own"), StaticMesh->GetPartial<FStaticMeshBuildEvents>().FindBuildData(RenderData));
		UTEST_EQUAL(TEXT("CacheRenderData: same LOD count"), RenderData.LODResources.Num(), StaticMesh->GetRenderData()->LODResources.Num());
		UTEST_TRUE(TEXT("CacheRenderData: has LODs"), RenderData.LODResources.Num() > 0);
		UTEST_EQUAL(TEXT("CacheRenderData: same vertex count"), RenderData.LODResources[0].GetNumVertices(), StaticMesh->GetRenderData()->LODResources[0].GetNumVertices());
	}

	// A platform with a different key gets its own render data in the cached list.
	const ITargetPlatform* OtherPlatform = nullptr;
	for (const ITargetPlatform* Platform : TargetPlatformManager.GetTargetPlatforms())
	{
		if (Platform != RunningPlatform && &UStaticMesh::GetPlatformStaticMeshRenderData(StaticMesh, Platform) != StaticMesh->GetRenderData())
		{
			OtherPlatform = Platform;
			break;
		}
	}
	if (OtherPlatform)
	{
		AddInfo(FString::Printf(TEXT("Other platform: %s"), *OtherPlatform->PlatformName()));
		FStaticMeshRenderData& OtherRenderData = UStaticMesh::GetPlatformStaticMeshRenderData(StaticMesh, OtherPlatform);
		const TArray<FStaticMeshRenderData*> CachedRenderData = GetCachedPlatformRenderData(StaticMesh);
		UTEST_TRUE(TEXT("Other platform: its render data is the only cached one"), CachedRenderData.Num() == 1 && CachedRenderData[0] == &OtherRenderData);
		const FStaticMeshRenderDataBuildData* OtherBuildData = StaticMesh->GetPartial<FStaticMeshBuildEvents>().FindBuildData(OtherRenderData);
		UTEST_NOT_NULL(TEXT("Other platform: its render data has build data"), OtherBuildData);
		UTEST_TRUE(TEXT("Other platform: its render data lists the platform"), OtherBuildData->SupportedPlatforms.Contains(OtherPlatform));
		UTEST_NOT_EQUAL(TEXT("Other platform: its key differs from the editor render data's"), OtherBuildData->DerivedDataKey, GetRenderDataKey(StaticMesh));
		UTEST_TRUE(TEXT("Other platform: its render data has LODs"), OtherRenderData.LODResources.Num() > 0);
		UTEST_TRUE(TEXT("Other platform: a second request returns the same render data"), &UStaticMesh::GetPlatformStaticMeshRenderData(StaticMesh, OtherPlatform) == &OtherRenderData);
		UTEST_TRUE(TEXT("Other platform: the cooked platform data finishes loading"), WaitForCookedPlatformData(StaticMesh, OtherPlatform));

		// A second platform with yet another key goes in front of the first one.
		for (const ITargetPlatform* Platform : TargetPlatformManager.GetTargetPlatforms())
		{
			if (Platform == RunningPlatform || Platform == OtherPlatform)
			{
				continue;
			}
			FStaticMeshRenderData& SecondRenderData = UStaticMesh::GetPlatformStaticMeshRenderData(StaticMesh, Platform);
			if (&SecondRenderData != StaticMesh->GetRenderData() && &SecondRenderData != &OtherRenderData)
			{
				AddInfo(FString::Printf(TEXT("Second platform: %s"), *Platform->PlatformName()));
				const TArray<FStaticMeshRenderData*> BothCached = GetCachedPlatformRenderData(StaticMesh);
				UTEST_TRUE(TEXT("Second platform: the most recently cached render data comes first"), BothCached.Num() == 2 && BothCached[0] == &SecondRenderData && BothCached[1] == &OtherRenderData);
				break;
			}
		}

		// The distance field and mesh card work of the cached render data writes into it, so it must finish before the clear frees it.
		FinishDistanceFieldAndMeshCardWork(StaticMesh);
		const SIZE_T SizeWithCachedPlatforms = StaticMesh->GetResourceSizeBytes(EResourceSizeMode::EstimatedTotal);
		StaticMesh->ClearAllCachedCookedPlatformData();
		UTEST_EQUAL(TEXT("ClearAllCachedCookedPlatformData empties the cached list"), GetCachedPlatformRenderData(StaticMesh).Num(), 0);
		UTEST_TRUE(TEXT("The cached platform render data counts in the mesh's resource size"), SizeWithCachedPlatforms > StaticMesh->GetResourceSizeBytes(EResourceSizeMode::EstimatedTotal));
		const FStaticMeshRenderDataBuildData* ClearedBuildData = StaticMesh->GetPartial<FStaticMeshBuildEvents>().FindBuildData(*StaticMesh->GetRenderData());
		UTEST_NOT_NULL(TEXT("ClearAllCachedCookedPlatformData keeps the running build data"), ClearedBuildData);
		UTEST_EQUAL(TEXT("ClearAllCachedCookedPlatformData resets the attempt count"), ClearedBuildData->NumCacheAttempts, 0);
		UTEST_TRUE(TEXT("ClearAllCachedCookedPlatformData keeps the editor render data"), HasBuiltRenderData(StaticMesh));
	}
	else
	{
		AddInfo(TEXT("No target platform has a different render data key, so the cached list part was skipped."));
	}

	// PrepareDerivedDataForActiveTargetPlatforms caches render data for every active platform.
	StaticMesh->PrepareDerivedDataForActiveTargetPlatforms();
	for (const ITargetPlatform* Platform : TargetPlatformManager.GetActiveTargetPlatforms())
	{
		UTEST_TRUE(*FString::Printf(TEXT("Active platform %s has render data"), *Platform->PlatformName()),
			Platform == RunningPlatform || HasRenderDataForPlatform(StaticMesh, Platform));
	}

	// CacheDerivedData rebuilds the editor render data with the same key.
	const FString KeyBefore = GetRenderDataKey(StaticMesh);
	StaticMesh->CacheDerivedData();
	FStaticMeshCompilingManager::Get().FinishCompilation({ StaticMesh });
	UTEST_TRUE(TEXT("CacheDerivedData: render data was built"), HasBuiltRenderData(StaticMesh));
	UTEST_EQUAL(TEXT("CacheDerivedData: same key"), GetRenderDataKey(StaticMesh), KeyBefore);

	return true;
}

/**
 * Runs UStaticMesh::PostLoad on a built mesh, whose editor steps forward to the editor events partial: the post-load must
 * leave the mesh built, with a body setup and the same render data key.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStaticMeshPostLoadEventsTest, "Editor.Meshes.StaticMesh.PostLoadEvents", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FStaticMeshPostLoadEventsTest::RunTest(const FString& Parameters)
{
	using namespace UE::Private::StaticMeshBuildEventsTest;

	UStaticMesh* StaticMesh = CreateCubeMesh();
	TArray<FText> Errors;
	StaticMesh->Build(/*bInSilent*/ true, &Errors);
	UTEST_TRUE(TEXT("Render data was built"), HasBuiltRenderData(StaticMesh));
	const FString Key = GetRenderDataKey(StaticMesh);

	StaticMesh->SetFlags(RF_NeedPostLoad);
	StaticMesh->ConditionalPostLoad();
	FStaticMeshCompilingManager::Get().FinishCompilation({ StaticMesh });

	UTEST_FALSE(TEXT("The post-load ran"), StaticMesh->HasAnyFlags(RF_NeedPostLoad));
	UTEST_FALSE(TEXT("The mesh is not left compiling"), StaticMesh->IsCompiling());
	UTEST_TRUE(TEXT("Render data was built"), HasBuiltRenderData(StaticMesh));
	UTEST_EQUAL(TEXT("Same render data key"), GetRenderDataKey(StaticMesh), Key);
	UTEST_NOT_NULL(TEXT("Body setup"), StaticMesh->GetBodySetup());

	return true;
}

/**
 * The build data that the editor events partial keeps next to the owner's render data: the running render data's build data
 * belongs to that render data and is dropped once the owner holds another one, and caching the running render data again
 * brings it back. CopyCacheRetryData copies what a cache retry needs, and the mesh builder hands its outputs back through
 * the build parameters.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStaticMeshRenderDataBuildDataTest, "Editor.Meshes.StaticMesh.RenderDataBuildData", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FStaticMeshRenderDataBuildDataTest::RunTest(const FString& Parameters)
{
	using namespace UE::Private::StaticMeshBuildEventsTest;

	const ITargetPlatform* RunningPlatform = GetTargetPlatformManagerRef().GetRunningTargetPlatform();
	UTEST_NOT_NULL(TEXT("Running target platform"), RunningPlatform);

	UStaticMesh* StaticMesh = CreateCubeMesh();
	TArray<FText> Errors;
	StaticMesh->Build(/*bInSilent*/ true, &Errors);
	UTEST_TRUE(TEXT("Render data was built"), HasBuiltRenderData(StaticMesh));

	FStaticMeshBuildEvents& Events = StaticMesh->GetPartial<FStaticMeshBuildEvents>();
	const FString Key = Events.GetRenderDataDerivedDataKey();

	// The running render data's build data.
	{
		const FStaticMeshRenderDataBuildData* BuildData = Events.FindBuildData(*StaticMesh->GetRenderData());
		UTEST_NOT_NULL(TEXT("The running render data has build data"), BuildData);
		UTEST_EQUAL(TEXT("Its key is the running render data key"), BuildData->DerivedDataKey, Key);
		UTEST_TRUE(TEXT("The running render data has an estimated size"), Events.GetEstimatedCompressedSize() > 0);
		UTEST_EQUAL(TEXT("The estimated size is the build data's"), Events.GetEstimatedCompressedSize(), BuildData->EstimatedCompressedSize);
		UTEST_EQUAL(TEXT("Nothing is cached for other platforms after a build"), GetCachedPlatformRenderData(StaticMesh).Num(), 0);
	}

	// Another running render data drops the build data of the previous one. The distance field and mesh card work of the
	// build writes into the running render data, so it must finish first.
	FinishDistanceFieldAndMeshCardWork(StaticMesh);
	StaticMesh->ReleaseResources();
	FlushRenderingCommands();
	StaticMesh->SetRenderData(MakeUnique<FStaticMeshRenderData>());
	UTEST_TRUE(TEXT("Another running render data: no key"), Events.GetRenderDataDerivedDataKey().IsEmpty());
	UTEST_EQUAL(TEXT("Another running render data: no estimated size"), Events.GetEstimatedCompressedSize(), (uint64)0);
	const FStaticMeshRenderDataBuildData* EmptyBuildData = Events.FindBuildData(*StaticMesh->GetRenderData());
	UTEST_NOT_NULL(TEXT("Another running render data: its build data"), EmptyBuildData);
	UTEST_TRUE(TEXT("Another running render data: its build data is empty"), EmptyBuildData->DerivedDataKey.IsEmpty() && EmptyBuildData->SupportedPlatforms.IsEmpty() && EmptyBuildData->NumCacheAttempts == 0);

	// Caching the running render data brings its build data back, with the same key.
	Events.CacheRunningRenderData(RunningPlatform, RunningPlatform->GetStaticMeshLODSettings());
	FinishDistanceFieldAndMeshCardWork(StaticMesh);
	UTEST_EQUAL(TEXT("CacheRunningRenderData: the same key"), Events.GetRenderDataDerivedDataKey(), Key);
	UTEST_NOT_NULL(TEXT("CacheRunningRenderData: the running render data has build data"), Events.FindBuildData(*StaticMesh->GetRenderData()));
	UTEST_TRUE(TEXT("CacheRunningRenderData: the render data has LODs"), StaticMesh->GetRenderData()->LODResources.Num() > 0);
	StaticMesh->InitResources();

	// CopyCacheRetryData copies the key, the platforms and the attempt count, and leaves the estimated size.
	{
		FStaticMeshRenderDataBuildData Source;
		Source.DerivedDataKey = TEXT("Key");
		Source.SupportedPlatforms.Add(RunningPlatform);
		Source.NumCacheAttempts = 2;
		Source.EstimatedCompressedSize = 5;

		FStaticMeshRenderDataBuildData Target;
		Target.CopyCacheRetryData(Source);
		UTEST_EQUAL(TEXT("CopyCacheRetryData: the key"), Target.DerivedDataKey, Source.DerivedDataKey);
		UTEST_TRUE(TEXT("CopyCacheRetryData: the platforms"), Target.SupportedPlatforms.Num() == 1 && Target.SupportedPlatforms.Contains(RunningPlatform));
		UTEST_EQUAL(TEXT("CopyCacheRetryData: the attempt count"), Target.NumCacheAttempts, 2);
		UTEST_EQUAL(TEXT("CopyCacheRetryData: not the estimated size"), Target.EstimatedCompressedSize, (uint64)0);
	}

	// The mesh builder hands its outputs back through the build parameters, and builds without them too.
	{
		const FStaticMeshLODGroup& LODGroup = RunningPlatform->GetStaticMeshLODSettings().GetLODGroup(StaticMesh->GetLODGroup());

		FStaticMeshRenderData RenderData;
		// Outputs the build must overwrite: the cube has no reduced LOD, so the builder hands back the mesh's own maps, unmodified.
		FStaticMeshBuildOutputs BuildOutputs;
		BuildOutputs.SectionInfoMap.Set(5, 0, FMeshSectionInfo());
		BuildOutputs.bSectionInfoMapModified = true;
		FStaticMeshBuildParameters BuildParameters(StaticMesh, RunningPlatform, LODGroup);
		BuildParameters.BuildOutputs = &BuildOutputs;
		UTEST_TRUE(TEXT("BuildMesh with outputs succeeds"), GetEditorMeshBuilderProvider()->BuildMesh(RunningPlatform, RenderData, BuildParameters));
		UTEST_FALSE(TEXT("The build outputs were overwritten: no section info map change"), BuildOutputs.bSectionInfoMapModified);
		UTEST_FALSE(TEXT("The build outputs were overwritten: the placeholder entry is gone"), BuildOutputs.SectionInfoMap.IsValidSection(5, 0));
		UTEST_EQUAL(TEXT("The build outputs hold the mesh's section info map"), BuildOutputs.SectionInfoMap.GetSectionNumber(0), StaticMesh->GetSectionInfoMap().GetSectionNumber(0));

		FStaticMeshRenderData RenderDataWithoutOutputs;
		FStaticMeshBuildParameters BuildParametersWithoutOutputs(StaticMesh, RunningPlatform, LODGroup);
		UTEST_TRUE(TEXT("BuildMesh without outputs succeeds"), GetEditorMeshBuilderProvider()->BuildMesh(RunningPlatform, RenderDataWithoutOutputs, BuildParametersWithoutOutputs));
		UTEST_EQUAL(TEXT("Both builds have the same vertex count"), RenderDataWithoutOutputs.LODResources[0].GetNumVertices(), RenderData.LODResources[0].GetNumVertices());
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
