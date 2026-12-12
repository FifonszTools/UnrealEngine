// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The material async cache tracker and the MIR translation cache in a process without Engine: a translation stored under a
// key reads back from the cache; a pending translation lookup is cancelled by an edit of its material's graph and by no other
// edit, and is idle again once its material caches; and a tracker with no cache in flight stays idle through edits and ticks.
// A pending cache finishes through FMaterial::FinishCacheShaders, which the installed material build host implements; the
// host this process has does not cache shaders, so Engine's MaterialAsyncCacheRecoveryTests cover finishing and recaching.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "MaterialAsyncCacheTracker.h"
#include "MaterialShared.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialFunction.h"
#include "Materials/Translation/MaterialTranslatorDDC.h"
#include "Misc/Guid.h"
#include "RHIGlobals.h"
#include "ShaderCore.h"
#include "TestHarness.h"
#include "UObject/Package.h"

namespace UE::MaterialBuild::Tests
{

TEST_CASE("MaterialBuild::AsyncCacheTracker::TranslationCacheGraphOwnersAndIdleTracker", "[MaterialBuild][AsyncCacheTracker]")
{
	// A material in a package of its own: transient and preview materials never use the translation cache.
	UPackage* Package = CreatePackage(*FString::Printf(TEXT("/Temp/MaterialAsyncCacheTrackerTests_%s"), *FGuid::NewGuid().ToString()));
	UMaterial* Material = NewObject<UMaterial>(Package, TEXT("M_Tracked"), RF_Public | RF_Standalone);
	UMaterial* OtherMaterial = NewObject<UMaterial>(GetTransientPackage());
	UMaterialFunction* Function = NewObject<UMaterialFunction>(GetTransientPackage());

	SECTION("A translation stored under a key reads back, and an unknown key misses")
	{
		FMaterialResource Resource;
		Resource.SetMaterial(Material, nullptr, GMaxRHIShaderPlatform);
		REQUIRE(MaterialTranslation::IsMIRTranslationDDCAllowed(Resource));

		const FIoHash Key = FIoHash::HashBuffer(*FGuid::NewGuid().ToString(), 32 * sizeof(TCHAR));
		FMaterialCompilationOutput StoredOutput;
		TMap<FString, FString> StoredParameters{ { TEXT("MATERIAL_TEST_PARAMETER"), TEXT("42") } };
		FShaderCompilerEnvironment StoredEnvironment;
		MaterialTranslation::PutMIRTranslationToDDC(Key, Resource, StoredOutput, StoredParameters, StoredEnvironment);

		// The write is not waited for, so read until it is visible.
		FMaterialCompilationOutput ReadOutput;
		TMap<FString, FString> ReadParameters;
		FShaderCompilerEnvironment ReadEnvironment;
		bool bPrefetched = true;
		double DeserializeSeconds = 0.0;
		bool bHit = false;
		for (const double Deadline = FPlatformTime::Seconds() + 10.0; !bHit && FPlatformTime::Seconds() < Deadline; )
		{
			bHit = MaterialTranslation::GetMIRTranslationFromDDC(Key, Resource, nullptr, ReadOutput, ReadParameters, ReadEnvironment, bPrefetched, DeserializeSeconds);
		}
		CHECK(bHit);
		CHECK_FALSE(bPrefetched);
		CHECK(ReadParameters.OrderIndependentCompareEqual(StoredParameters));

		const FIoHash UnknownKey = FIoHash::HashBuffer(*FGuid::NewGuid().ToString(), 32 * sizeof(TCHAR));
		CHECK_FALSE(MaterialTranslation::GetMIRTranslationFromDDC(UnknownKey, Resource, nullptr, ReadOutput, ReadParameters, ReadEnvironment, bPrefetched, DeserializeSeconds));
	}

	SECTION("A pending cache is cancelled only by an edit of its material's graph, and is idle again once cached")
	{
		FMaterialAsyncCacheTracker& Tracker = FMaterialAsyncCacheTracker::Get();
		FMaterialResource Resource;
		Resource.SetMaterial(Material, nullptr, GMaxRHIShaderPlatform);
		FMaterialShaderMapId ShaderMapId;
		ShaderMapId.bUsingNewHLSLGenerator = true;
		ShaderMapId.BaseMaterialId = Material->StateId;
		ShaderMapId.LayoutParams.InitializeForCurrent();
		const auto BeginLookup = [&Tracker, &Resource, &ShaderMapId, Material]
		{
			REQUIRE(Tracker.BeginTranslationLookup(Resource, ShaderMapId));
			CHECK(Tracker.IsPending(Resource));
			CHECK(Tracker.HasPendingDependency(*Material));
			CHECK(Tracker.GetNumPending() == 1);

			// The lookup misses, since nothing stored a translation under its key.
			for (const double Deadline = FPlatformTime::Seconds() + 10.0; !Tracker.IsAsyncWorkComplete(Resource) && FPlatformTime::Seconds() < Deadline; )
			{
				FPlatformProcess::Sleep(0.001f);
			}
			CHECK(Tracker.IsAsyncWorkComplete(Resource));
		};

		// Edits of other graphs cancel nothing: an expression outside any graph; an expression in a function, which is the
		// function's graph even though it names the material; an expression in the material that names another material.
		// Untracking the resource afterwards leaves no unfinished state, which a cancel would have left.
		BeginLookup();
		UMaterialExpressionConstant* FunctionExpression = NewObject<UMaterialExpressionConstant>(Function);
		FunctionExpression->Material = Material;
		UMaterialExpressionConstant* NamingExpression = NewObject<UMaterialExpressionConstant>(Material);
		NamingExpression->Material = OtherMaterial;
		Tracker.CancelForEdit(*NewObject<UMaterialExpressionConstant>(GetTransientPackage()));
		Tracker.CancelForEdit(*FunctionExpression);
		Tracker.CancelForEdit(*NamingExpression);
		Tracker.CancelForEdit(*OtherMaterial);
		CHECK(Tracker.IsPending(Resource));
		Tracker.Remove(Resource);
		CHECK(Tracker.FindUnfinishedState(*Material) == nullptr);
		CHECK(Tracker.GetNumPending() == 0);

		// An expression in the material is an edit of its graph and cancels the cache. The material build host of this process
		// does not stop tracking a cancelled resource, so the test does what Engine's host does.
		BeginLookup();
		Tracker.CancelForEdit(*NewObject<UMaterialExpressionConstant>(Material));
		Tracker.Remove(Resource);
		CHECK_FALSE(Tracker.HasPendingDependency(*Material));
		CHECK(Tracker.FindUnfinishedState(*Material) != nullptr);
		CHECK(Tracker.GetNumPending() == 1);

		// Caching the material again ends the cancelled state.
		Tracker.NotifyResourcesCached(*Material);
		CHECK(Tracker.FindUnfinishedState(*Material) == nullptr);
		CHECK(Tracker.GetNumPending() == 0);
	}

	SECTION("A tracker with no cache in flight stays idle through edits and ticks")
	{
		UMaterialExpressionConstant* FunctionExpression = NewObject<UMaterialExpressionConstant>(Function);
		UMaterialExpressionConstant* MaterialExpression = NewObject<UMaterialExpressionConstant>(Material);

		// No cache began, so nothing is pending, unfinished or deferred.
		FMaterialAsyncCacheTracker& Tracker = FMaterialAsyncCacheTracker::Get();
		CHECK(Tracker.GetNumPending() == 0);
		CHECK_FALSE(Tracker.HasPendingDependency(*Material));
		CHECK(Tracker.FindUnfinishedState(*Material) == nullptr);
		CHECK_FALSE(Tracker.IsDerivedDataDeferred(*Material));

		// Edits of the sources cancel nothing, and ticking and finishing leave the tracker idle.
		Tracker.CancelForEdit(*MaterialExpression);
		Tracker.CancelForEdit(*FunctionExpression);
		Tracker.CancelForEdit(*Material);
		Tracker.CancelForEdit(*Function);
		Tracker.RecacheCancelledFor(*Material);
		Tracker.ProcessReady();
		Tracker.FinishAll();
		CHECK(Tracker.GetNumPending() == 0);
		CHECK_FALSE(Tracker.HasPendingDependency(*Material));
		CHECK(Tracker.FindUnfinishedState(*Material) == nullptr);
	}

	Material->ClearFlags(RF_Public | RF_Standalone);
}

} // namespace UE::MaterialBuild::Tests

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
