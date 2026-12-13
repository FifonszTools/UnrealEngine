// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The material shader compile job manager without Engine. Compiling a material's shaders needs its translation, which
// still goes through Engine; editor runs that compile materials cover it.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "GlobalShader.h"
#include "GlobalShaderMapCompiling.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Materials/IMaterialCompileHost.h"
#include "Materials/Material.h"
#include "Materials/MaterialShaderCompileJobManager.h"
#include "Materials/MaterialShaderMapBuild.h"
#include "MaterialShared.h"
#include "RenderingThread.h"
#include "ShaderCompilerCore.h"
#include "TestHarness.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::MaterialBuild::Tests
{

// No RHI picks a platform here, and the shaders of the RHI's platform would be created on it.
static const EShaderPlatform GPlatform = SP_PCD3D_SM6;

// Counts the hooks a host overrides, and opens the finalize step to the tests.
class FTestManager final : public FMaterialShaderCompileJobManager
{
public:
	int32 NumMaterialUpdates = 0;
	int32 NumGlobalShaderUpdates = 0;

	void Process(TMap<int32, FShaderMapFinalizeResults>& CompiledShaderMaps)
	{
		ProcessCompiledShaderMaps(CompiledShaderMaps, 1.0f);
	}

	const TCHAR* GetName(int32 ShaderMapId, bool& bOutSpecialEngineMaterial) const
	{
		return GetCompilingShaderMapName(ShaderMapId, bOutSpecialEngineMaterial);
	}

	FShaderCommonCompileJobPtr Prepare(uint32 ShaderMapId, const FShaderType& Type)
	{
		FShaderCompileJob* Job = PrepareShaderCompileJob(ShaderMapId, FShaderCompileJobKey(&Type, GPlatform), EShaderCompileJobPriority::Normal);
		REQUIRE(Job != nullptr);
		return Job;
	}

private:
	virtual void OnMaterialShaderMapsUpdated(TMap<TRefCountPtr<FMaterial>, TRefCountPtr<FMaterialShaderMap>>& MaterialsToUpdate) override
	{
		++NumMaterialUpdates;
		ApplyMaterialShaderMaps(MaterialsToUpdate, 0);
	}

	virtual void OnGlobalShadersCompiled() override
	{
		++NumGlobalShaderUpdates;
	}
};

// A worker thread lowers the count just after it hands the last job of a shader map back.
static int32 GetSettledNumOutstandingJobs(const FShaderCompileJobManager& Manager)
{
	const double Deadline = FPlatformTime::Seconds() + 10.0;
	while (Manager.GetNumOutstandingJobs() > 0 && FPlatformTime::Seconds() < Deadline)
	{
		FPlatformProcess::SleepNoStats(0.001f);
	}
	return Manager.GetNumOutstandingJobs();
}

// Calls the protected FMaterialShaderMap::CheckReleaseCompilingId, which ODSC reaches through RemoveCompilingMaterialExternalDependency.
struct FShaderMapAccess : FMaterialShaderMap
{
	static void CallCheckReleaseCompilingId(FMaterialShaderMap& ShaderMap)
	{
		void (FMaterialShaderMap::*CheckRelease)() = &FShaderMapAccess::CheckReleaseCompilingId;
		(ShaderMap.*CheckRelease)();
	}
};

static const FShaderType* FindGlobalPixelShaderType()
{
	for (FShaderType* Type : FShaderType::GetSortedTypes(FShaderType::EShaderTypeForDynamicCast::Global))
	{
		if (Type->GetFrequency() == SF_Pixel)
		{
			return Type;
		}
	}
	return nullptr;
}

TEST_CASE("MaterialBuild::MaterialShaderCompileJobManager::CompilesGlobalShaderMap", "[MaterialBuild][ShaderCompileJobManager]")
{
	FTestManager Manager;
	CompileGlobalShaderMap(GPlatform, nullptr, false);
	Manager.FinishCompilation(TEXT("Global"), { GlobalShaderMapId });

	FGlobalShaderMap* Map = GetGlobalShaderMap(GPlatform);
	REQUIRE(Map != nullptr);
	FString FailureReason;
	const bool bComplete = IsGlobalShaderMapComplete(nullptr, Map, GPlatform, &FailureReason);
	INFO(TCHAR_TO_UTF8(*FailureReason));
	CHECK(bComplete);
	CHECK(Manager.NumGlobalShaderUpdates > 0);
	CHECK(Manager.NumMaterialUpdates == 0);
	CHECK(!Manager.IsCompilingShaderMap(GlobalShaderMapId));
	CHECK(GetSettledNumOutstandingJobs(Manager) == 0);
}

TEST_CASE("MaterialBuild::MaterialShaderCompileJobManager::ResultsWithoutMaterialAreReleased", "[MaterialBuild][ShaderCompileJobManager]")
{
	const FShaderType* Type = FindGlobalPixelShaderType();
	REQUIRE(Type != nullptr);

	// No material is compiling these ids, and the skipped result is dropped whatever its id.
	const int32 UnknownId = 0x7FFF0001;
	const int32 SkippedId = 0x7FFF0002;
	FTestManager Manager;
	TMap<int32, FShaderMapFinalizeResults> CompiledShaderMaps;
	CompiledShaderMaps.Add(UnknownId).FinishedJobs.Add(Manager.Prepare(UnknownId, *Type));
	FShaderMapFinalizeResults& Skipped = CompiledShaderMaps.Add(SkippedId);
	Skipped.bSkipResultProcessing = true;
	Skipped.FinishedJobs.Add(Manager.Prepare(SkippedId, *Type));

	Manager.Process(CompiledShaderMaps);

	CHECK(CompiledShaderMaps.IsEmpty());
	CHECK(Manager.NumMaterialUpdates == 0);
	CHECK(Manager.NumGlobalShaderUpdates == 0);

	bool bSpecialEngineMaterial = false;
	CHECK(Manager.GetName(UnknownId, bSpecialEngineMaterial) == nullptr);
	CHECK(!bSpecialEngineMaterial);
}

TEST_CASE("MaterialBuild::MaterialShaderCompileJobManager::A material shader map gets a compiling id, is found while compiling, and is released", "[MaterialBuild][ShaderCompileJobManager]")
{
	FTestManager Manager;
	TRefCountPtr<FMaterialShaderMap> ShaderMap = new FMaterialShaderMap();
	// Compile gives the map its content; releasing the id names the map from it.
	ShaderMap->AssignContent(new FMaterialShaderMapContent(GPlatform));
	TRefCountPtr<FSharedShaderCompilerEnvironment> Environment = new FSharedShaderCompilerEnvironment();

	// RenderAssets finds a compiling shader map through the compile host MaterialBuild registers; without it the map
	// is never found.
	const uint32 CompilingId = UE::MaterialBuild::AcquireShaderMapCompilingId(*ShaderMap, Environment);
	CHECK(CompilingId != 0u);
	CHECK(ShaderMap->GetCompilingId() == CompilingId);
	CHECK(UE::MaterialBuild::AcquireShaderMapCompilingId(*ShaderMap, Environment) == CompilingId);
	CHECK(FMaterialShaderMap::FindCompilingShaderMap(CompilingId) == ShaderMap.GetReference());

	// No material depends on the map, so the check releases its id.
	FShaderMapAccess::CallCheckReleaseCompilingId(*ShaderMap);
	CHECK(ShaderMap->GetCompilingId() == 0u);
	CHECK(FMaterialShaderMap::FindCompilingShaderMap(CompilingId) == nullptr);

	// An inline shader map saves empty, and an on-demand compile is skipped, only while the job manager skips shader
	// compilation; the compile host follows the job manager both ways.
	Manager.SkipShaderCompilation(true);
	CHECK(UE::Materials::GetMaterialCompileHost().IsShaderCompilationSkipped());
	Manager.SkipShaderCompilation(false);
	CHECK(!UE::Materials::GetMaterialCompileHost().IsShaderCompilationSkipped());
}

// A material resource that waits for a shader map no translation built, so its id is the empty one of such a map. Not
// persistent, so the map it gets has no derived data to save.
class FTestMaterialResource final : public FMaterialResource
{
public:
	using FMaterial::GetGameThreadCompilingShaderMapId;
	using FMaterial::SetCompilingShaderMap;

	virtual FGuid GetMaterialId() const override
	{
		return FGuid();
	}

	virtual bool IsPersistent() const override
	{
		return false;
	}
};

TEST_CASE("MaterialBuild::MaterialShaderCompileJobManager::A material's compiling shader map gets its results applied without Engine", "[MaterialBuild][ShaderCompileJobManager]")
{
	// The manager applies finished material shader maps the way the cook's material compile manager does.
	FTestManager Manager;
	TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
	FTestMaterialResource* Resource = new FTestMaterialResource();
	Resource->SetMaterial(Material.Get(), nullptr, GPlatform, EMaterialQualityLevel::High);

	TRefCountPtr<FMaterialShaderMap> ShaderMap = new FMaterialShaderMap();
	ShaderMap->AssignContent(new FMaterialShaderMapContent(GPlatform));
	const uint32 CompilingId = UE::MaterialBuild::AcquireShaderMapCompilingId(*ShaderMap, new FSharedShaderCompilerEnvironment());
	REQUIRE(CompilingId != 0u);
	Resource->SetCompilingShaderMap(ShaderMap);
	CHECK(Resource->GetGameThreadCompilingShaderMapId() == CompilingId);
	CHECK(Resource->GetGameThreadShaderMap() == nullptr);

	// A stalled cook reports the jobs of the compiling map; this one has none in flight, so nothing is reported, where
	// a material with no compiling map reports that compilation is not executing.
	{
		TGuardValue<bool> CookCommandlet(PRIVATE_GIsRunningCookCommandlet, true);
		TStringBuilder<256> DebugInfo;
		Resource->AppendCompileStateDebugInfo(DebugInfo);
		CHECK(DebugInfo.Len() == 0);
	}

	// The map's jobs finished with nothing to add, which completes a map no shader type needs: the material gets a
	// finalized clone of it, and neither waits for the compiling map any more.
	TMap<int32, FShaderMapFinalizeResults> CompiledShaderMaps;
	CompiledShaderMaps.Add(CompilingId);
	Manager.Process(CompiledShaderMaps);
	CHECK(CompiledShaderMaps.IsEmpty());
	CHECK(Manager.NumMaterialUpdates == 1);
	CHECK(Resource->GetGameThreadShaderMap() != nullptr);
	CHECK(Resource->GetGameThreadShaderMap() != ShaderMap.GetReference());
	CHECK(Resource->GetGameThreadCompilingShaderMapId() == 0u);
	CHECK(ShaderMap->GetCompilingId() == 0u);
	CHECK(FMaterialShaderMap::FindCompilingShaderMap(CompilingId) == nullptr);

	// The applied map holds no shader, so no shader type in it can be out of date.
	TArray<const FShaderType*> OutdatedShaderTypes;
	TArray<const FShaderPipelineType*> OutdatedShaderPipelineTypes;
	TArray<const FVertexFactoryType*> OutdatedFactoryTypes;
	UE::MaterialBuild::GetAllOutdatedShaderMapTypes(OutdatedShaderTypes, OutdatedShaderPipelineTypes, OutdatedFactoryTypes);
	CHECK(OutdatedShaderTypes.IsEmpty());
	CHECK(OutdatedShaderPipelineTypes.IsEmpty());
	CHECK(OutdatedFactoryTypes.IsEmpty());

	FlushRenderingCommands();
	FMaterial::DeferredDelete(Resource);
	FlushRenderingCommands();
}

} // namespace UE::MaterialBuild::Tests

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
