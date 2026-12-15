// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DumpNaniteMeshStatsCommandlet.h"
#include "Engine/SkeletalMesh.h"
#include "Interfaces/ITargetPlatform.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Nanite/NaniteMeshDataStats.h"
#include "Rendering/NaniteResources.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "RenderUtils.h"
#include "SkinnedAssetCompiler.h"
#include "UObject/Package.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITORONLY_DATA

/**
 * A plain rebuild of a skeletal mesh whose render data is in the cache reads that render data back, without the Nanite
 * byte breakdown. DumpNaniteMeshStats's rebuild of the same mesh builds from source and fills the breakdown, for the
 * running platform and for a cooked one.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDumpNaniteMeshStatsSkeletalRebuildTest, "Editor.Meshes.SkeletalMesh.DumpNaniteMeshStatsRebuild", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

namespace UE::Private::DumpNaniteMeshStatsSkeletalRebuildTest
{

// Builds the mesh for the running platform under its current derived data key, as loading does, and waits for it.
void BuildKeepingKey(USkeletalMesh& SkeletalMesh)
{
	SkeletalMesh.Build();
	USkinnedAsset* SkinnedAssets[] = { &SkeletalMesh };
	FSkinnedAssetCompilingManager::Get().FinishCompilation(SkinnedAssets);
}

void CheckRebuildFillsBreakdown(FAutomationTestBase& Test, USkeletalMesh& SkeletalMesh, const ITargetPlatform& TargetPlatform)
{
	const FString Platform = TargetPlatform.PlatformName();
	UDumpNaniteMeshStatsCommandlet::RebuildSkeletalMeshRenderData(SkeletalMesh, TargetPlatform, [&Test, &Platform](FSkeletalMeshRenderData* RenderData)
	{
		if (!Test.TestNotNull(*FString::Printf(TEXT("%s: the rebuild makes render data"), *Platform), RenderData))
		{
			return;
		}
		const Nanite::FResources* Resources = RenderData->NaniteResourcesPtr.Get();
		if (!Test.TestTrue(*FString::Printf(TEXT("%s: the rebuild makes Nanite resources"), *Platform), Resources && Resources->RootData.Num() > 0))
		{
			return;
		}
		const Nanite::FNaniteMeshDataStats* Stats = RenderData->NaniteMeshDataStats.Get();
		if (Test.TestNotNull(*FString::Printf(TEXT("%s: the rebuild fills the byte breakdown"), *Platform), Stats))
		{
			Test.TestFalse(*FString::Printf(TEXT("%s: the byte breakdown is not empty"), *Platform), Stats->IsEmpty());
		}
	});
}

} // namespace UE::Private::DumpNaniteMeshStatsSkeletalRebuildTest

bool FDumpNaniteMeshStatsSkeletalRebuildTest::RunTest(const FString& Parameters)
{
	using namespace UE::Private::DumpNaniteMeshStatsSkeletalRebuildTest;

	// The skeletal mesh build leaves the Nanite resources out for a platform without Nanite.
	ITargetPlatformManagerModule& TargetPlatformManager = GetTargetPlatformManagerRef();
	const ITargetPlatform* RunningPlatform = TargetPlatformManager.GetRunningTargetPlatform();
	if (!DoesTargetPlatformSupportNanite(RunningPlatform))
	{
		AddInfo(TEXT("The running platform doesn't support Nanite; nothing to check."));
		return true;
	}

	USkeletalMesh* SourceMesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/Tutorial/SubEditors/TutorialAssets/Character/TutorialTPP.TutorialTPP"));
	if (!TestNotNull(TEXT("The source mesh loads"), SourceMesh))
	{
		return false;
	}

	// The copy must not keep the asset's standalone flag, or it would outlive the test.
	USkeletalMesh* SkeletalMesh = DuplicateObject<USkeletalMesh>(SourceMesh, GetTransientPackage());
	SkeletalMesh->ClearFlags(RF_Standalone | RF_Public);
	SkeletalMesh->SetFlags(RF_Transient);
	ON_SCOPE_EXIT { SkeletalMesh->MarkAsGarbage(); };
	USkinnedAsset* SkinnedAssets[] = { SkeletalMesh };
	FSkinnedAssetCompilingManager::Get().FinishCompilation(SkinnedAssets);

	FMeshNaniteSettings NaniteSettings = SkeletalMesh->GetNaniteSettings();
	NaniteSettings.bEnabled = true;
	SkeletalMesh->SetNaniteSettings(NaniteSettings);

	// The state the commandlet starts from: the first build writes the render data to the cache under the mesh's key, and
	// the second, which keeps that key, reads it back. Cached render data has Nanite resources but no byte breakdown.
	BuildKeepingKey(*SkeletalMesh);
	BuildKeepingKey(*SkeletalMesh);
	const FSkeletalMeshRenderData* CachedRenderData = SkeletalMesh->GetResourceForRendering();
	if (!TestTrue(TEXT("A rebuild that keeps the derived data key reads back Nanite render data without the byte breakdown"),
		CachedRenderData && CachedRenderData->NaniteResourcesPtr.Get() && !CachedRenderData->NaniteMeshDataStats.Get()))
	{
		return false;
	}

	// From that state, the commandlet's rebuild builds from source.
	CheckRebuildFillsBreakdown(*this, *SkeletalMesh, *RunningPlatform);

	// Another platform's render data comes from a separate, scoped build.
	const ITargetPlatform* CookedPlatform = TargetPlatformManager.FindTargetPlatform(TEXT("Windows"));
	if (CookedPlatform && CookedPlatform != RunningPlatform && DoesTargetPlatformSupportNanite(CookedPlatform))
	{
		CheckRebuildFillsBreakdown(*this, *SkeletalMesh, *CookedPlatform);
	}
	else
	{
		AddInfo(TEXT("No cooked Windows platform with Nanite; only the running platform was checked."));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITORONLY_DATA
