// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	PSOPrecache.h
=============================================================================*/

#pragma once

#include "RHIDefinitions.h"
#include "RHIFeatureLevel.h"
#include "RHIResources.h"
#include "Engine/EngineTypes.h"
#include "PipelineStateCache.h"
#include "PSOPrecacheEnabled.h"
#include "PSOPrecacheFwd.h"
#include "PSOPrecacheParams.h"
#include "Shader.h"

class FVertexFactoryType;
struct FSceneTexturesConfig;

enum class EPSOPrecacheType : uint8 
{
	Global = 0,
	MeshPass,
};

extern ENGINE_API void AddMaterialInterfacePSOPrecacheParamsToList(const FMaterialInterfacePSOPrecacheParams& EntryToAdd, FMaterialInterfacePSOPrecacheParamsList& List);

struct FShaderPreloadData
{
	FShaderPreloadData() = default;

	FShaderPreloadData(const TShaderRef<FShader>& InShader)
	{
		Shaders.Emplace(InShader);
	}

	FShaderPreloadData(TArray<TShaderRef<FShader>, TInlineAllocator<3>>&& InShaders)
		: Shaders(MoveTemp(InShaders))
	{
	}

	// Can have 3 shaders at most (vertex, geometry, pixel).
	TArray<TShaderRef<FShader>, TInlineAllocator<3>> Shaders;
};

/**
 * Wrapper class around the initializer to collect some extra validation data during PSO collection on the different collectors
 */
struct FPSOPrecacheData
{
	enum class EType : uint8
	{
		Graphics,
		Compute,
	};
	EType Type = EType::Graphics;
	
	// Is the PSO required to be able render the object or can it provide a fallback path
	// (proxy creation won't wait for these PSOs if enabled)
	bool bRequired = true;

	// Precache priority mode
	EPSOPrecachePriority Priority = EPSOPrecachePriority::Medium;

	// Keep the PSO in memory until the owning material is request deleted
	EPSOPrecacheInMemoryMode InMemoryMode = EPSOPrecacheInMemoryMode::Cached;

	FGraphicsPipelineStateInitializer GraphicsPSOInitializer;
	FComputePipelineStateInitializer ComputeInitializer;

	FShaderPreloadData ShaderPreloadData;

	bool SetComputeShader(const TShaderRef<FShader>& InComputeShader)
	{
		if (GetPSOPrecacheMode() == EPSOPrecacheMode::PreloadShader)
		{
			ShaderPreloadData.Shaders.Emplace(InComputeShader);
		}
		else
		{
			FRHIComputeShader* ComputeShaderRHI = InComputeShader.GetComputeShader(false);
			if (!ComputeShaderRHI)
			{
				return false;
			}
			ComputeInitializer = FComputePipelineStateInitializer(ComputeShaderRHI, InComputeShader.GetSpecializationConstants());
		}
		return true;
	}

#if PSO_PRECACHING_VALIDATE
	FString ResourceName;
	int32 PSOCollectorIndex : 31 = INDEX_NONE;
	int32 bDefaultMaterial : 1 = 0;
	const FVertexFactoryType* VertexFactoryType = nullptr;
	// Tag with the feature level in case an RFLS switch occurs during precaching.
	ERHIFeatureLevel::Type CollectionFeatureLevel = ERHIFeatureLevel::Num;
#endif // PSO_PRECACHING_VALIDATE
};

struct FMaterialPSOPrecacheParams
{
	ERHIFeatureLevel::Type FeatureLevel = ERHIFeatureLevel::Num;
	FMaterial* Material = nullptr;
	FPSOPrecacheVertexFactoryData VertexFactoryData;
	FPSOPrecacheParams PrecachePSOParams;

	bool operator==(const FMaterialPSOPrecacheParams& Other) const
	{
		return FeatureLevel == Other.FeatureLevel &&
			Material == Other.Material &&
			VertexFactoryData == Other.VertexFactoryData &&
			PrecachePSOParams == Other.PrecachePSOParams;
	}

	bool operator!=(const FMaterialPSOPrecacheParams& rhs) const
	{
		return !(*this == rhs);
	}

	friend uint32 GetTypeHash(const FMaterialPSOPrecacheParams& Params)
	{
		return HashCombine(GetTypeHash(Params.FeatureLevel), HashCombine(PointerHash(Params.Material),
			HashCombine(GetTypeHash(Params.VertexFactoryData), GetTypeHash(Params.PrecachePSOParams))));
	}
};

/**
* Predeclared global PSOCollector function
*/
typedef void (*GlobalPSOCollectorFunction)(const FSceneTexturesConfig& SceneTexturesConfig, int32 GlobalPSOCollectorIndex, TArray<FPSOPrecacheData>& PSOInitializers);

/**
* Fixed-capacity index allocator shared by PSO collector registries
*/
template<uint32 Capacity>
struct TPSOCollectorIndexAllocator
{
	int32 Allocate()
	{
		if (FreeCount > 0)
		{
			return FreeIndices[--FreeCount];
		}
		check(HighWaterMark < (int32)Capacity);
		return HighWaterMark++;
	}

	void Release(int32 Index)
	{
		check(FreeCount < (int32)Capacity);
		FreeIndices[FreeCount++] = Index;
	}

	int32 Num() const { return HighWaterMark; }

private:
	int32 HighWaterMark = 0;
	int32 FreeCount = 0;
	int32 FreeIndices[Capacity] = {};
};

/**
* Manages all collect functions of the globally declared PSOCollectorCreateFunction
*/
class FGlobalPSOCollectorManager
{
public:
	constexpr static uint32 MaxPSOCollectorCount = 8;

	static int32 GetPSOCollectorCount() { return IndexAllocator.Num(); }
	static GlobalPSOCollectorFunction GetCollectFunction(int32 Index)
	{
		check(Index < MaxPSOCollectorCount);
		return PSOCollectors[Index].CollectFunction;
	}
	static const TCHAR* GetName(int32 Index)
	{
		if (Index == INDEX_NONE)
		{
			return TEXT("Unknown");
		}
		check(Index < MaxPSOCollectorCount);
		return PSOCollectors[Index].Name;
	}
	static ENGINE_API int32 GetIndex(const TCHAR* Name);

private:

	// Have to used fixed size array instead of TArray because of order of initialization of static member variables
	static ENGINE_API TPSOCollectorIndexAllocator<MaxPSOCollectorCount> IndexAllocator;

	struct FPSOCollectorData
	{
		GlobalPSOCollectorFunction CollectFunction;
		const TCHAR* Name = nullptr;
	};
	static ENGINE_API FPSOCollectorData PSOCollectors[MaxPSOCollectorCount];

	friend class FRegisterGlobalPSOCollectorFunction;
};

/**
* Helper class used to register/unregister the GlobalPSOCollectorFunction to the manager at static startup time
*/
class FRegisterGlobalPSOCollectorFunction
{
public:
	FRegisterGlobalPSOCollectorFunction(GlobalPSOCollectorFunction InCollectFunction, const TCHAR* InName)
	{
		Index = FGlobalPSOCollectorManager::IndexAllocator.Allocate();
		FGlobalPSOCollectorManager::PSOCollectors[Index].CollectFunction = InCollectFunction;
		FGlobalPSOCollectorManager::PSOCollectors[Index].Name = InName;
	}

	~FRegisterGlobalPSOCollectorFunction()
	{
		FGlobalPSOCollectorManager::PSOCollectors[Index].CollectFunction = nullptr;
		FGlobalPSOCollectorManager::PSOCollectors[Index].Name = nullptr;
		FGlobalPSOCollectorManager::IndexAllocator.Release(Index);
	}

	int32 GetIndex() const { return Index; }

private:
	uint32 Index;
};



/**
 * Whether a primitive of this mobility needs the PSOs of the movable path. Stationary primitives do, as their lighting can change.
 */
constexpr bool IsMovableForPSOPrecache(EComponentMobility::Type Mobility)
{
	return Mobility != EComponentMobility::Static;
}

/**
 * Boost drawn PSO precache request priority
 */
extern ENGINE_API bool ShouldBoostPSOPrecachePriorityOnDraw();

/**
 * Bind and unbind the shader preload refresh to the console variables of lower modules, which outlive this one.
 * Init runs at the start of engine pre-init and again from FEngineModule::StartupModule, where it does nothing unless
 * the module was reloaded; Shutdown is called from FEngineModule::ShutdownModule.
 */
void InitPSOShaderPreloadCVarBindings();
void ShutdownPSOShaderPreloadCVarBindings();

/**
 * Boost the primitive's precache PSO jobs to highest priority.
 */
extern ENGINE_API void BoostPrecachedPSORequestsOnDraw(const class FPrimitiveSceneInfo* SceneInfo);

/**
 * Precache graphics PSO and return true if PSO is fully precached
 */
extern ENGINE_API bool PrecachePSO(const FGraphicsPipelineStateInitializer& GraphicsPSO, EPSOPrecachePriority PSOPrecachePriority = EPSOPrecachePriority::Highest);

/**
* Precache compute PSO and return true if PSO is fully precached
 */
extern ENGINE_API bool PrecachePSO(const FComputePipelineStateInitializer& ComputePSO, EPSOPrecachePriority PSOPrecachePriority = EPSOPrecachePriority::Highest);

/**
 * Start the actual async PSO precache request from the given list of initializers - may call RequestPreloadShaders internally
 */
extern ENGINE_API FPSOPrecacheRequestResultArray RequestPrecachePSOs(EPSOPrecacheType PSOPrecacheType, const FPSOPrecacheDataArray& PSOInitializers);

/**
 * Start the actual async shader loading request from the given list of initializers
 */
extern ENGINE_API FGraphEventArray RequestPreloadShaders(const FPSOPrecacheDataArray& PSOInitializers);
