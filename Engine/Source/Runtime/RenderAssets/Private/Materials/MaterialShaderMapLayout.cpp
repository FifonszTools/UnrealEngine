// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialShaderMapLayout.h"
#include "Materials/MaterialSharedInternal.h"
#include "MaterialShared.h"
#include "MaterialShaderType.h"
#include "MeshMaterialShaderType.h"
#include "Async/ManualResetEvent.h"
#include "HAL/IConsoleManager.h"
#include "Hash/CityHash.h"
#include "Misc/ScopeRWLock.h"
#include "ProfilingDebugging/LoadTimeTracker.h"
#include "RenderUtils.h"
#include "Shader.h"
#include "ShaderCompilerCore.h"
#include "VertexFactory.h"

int32 GMaterialExcludeNonPipelinedShaders = 1;
static FAutoConsoleVariableRef CVarMaterialExcludeNonPipelinedShaders(
	TEXT("r.Material.ExcludeNonPipelinedShaders"),
	GMaterialExcludeNonPipelinedShaders,
	TEXT("if != 0, standalone shaders that are also part of FShaderPipeline will not be compiled (default)."),
	ECVF_ReadOnly | ECVF_RenderThreadSafe
);


FPipelinedShaderFilter::FPipelinedShaderFilter(EShaderPlatform ShaderPlatform, TArray<FShaderPipelineType*> Pipelines, const FMaterialShaderMapId& ShaderMapId)
{
	if (ExcludeNonPipelinedShaderTypes(ShaderPlatform))
	{
		for (FShaderPipelineType* Pipeline : Pipelines)
		{
			// A late pipeline the id lacks is not compiled into this map, so its stages stay standalone.
			if (Pipeline->ShouldOptimizeUnusedOutputs(ShaderPlatform) && !IsMissingLateType(ShaderMapId, Pipeline))
			{
				PipelinedShaderTypes.Append(Pipeline->GetStages());
			}
		}

		bAnyTypesExcluded = PipelinedShaderTypes.Num() != 0;
	}
}

void ForEachShaderInMaterialShaderMapLayout(
	const FMaterial& Material,
	EShaderPlatform Platform,
	const FMaterialShaderMapLayout& Layout,
	const FMaterialShaderMapId& ShaderMapId,
	TFunctionRef<void(const FVertexFactoryType* VertexFactoryType, const FShaderType* ShaderType, const FShaderPipelineType* PipelineType, int32 PermutationId)> Visitor)
{
	// The same conditions as UE::MaterialBuild::SubmitShaderMapCompileJobs, so that the visited shaders are the ones a compile puts in the map.
	// A layout only holds pipelines when the platform compiles them (ShouldCompileShaderPipelines).
	auto VisitLayout = [&Material, &Visitor, &ShaderMapId, Platform](const FShaderMapLayout& ShaderMapLayout, const FVertexFactoryType* VertexFactoryType)
	{
		const FPipelinedShaderFilter PipelinedShaderFilter(Platform, ShaderMapLayout.ShaderPipelines, ShaderMapId);
		for (const FShaderLayoutEntry& Shader : ShaderMapLayout.Shaders)
		{
			if (Material.ShouldCache(Shader.ShaderType, VertexFactoryType) && !PipelinedShaderFilter.IsPipelinedType(Shader.ShaderType))
			{
				Visitor(VertexFactoryType, Shader.ShaderType, nullptr, Shader.PermutationId);
			}
		}

		for (const FShaderPipelineType* Pipeline : ShaderMapLayout.ShaderPipelines)
		{
			if (Material.ShouldCachePipeline(Pipeline, VertexFactoryType))
			{
				for (const FShaderType* StageType : Pipeline->GetStages())
				{
					Visitor(VertexFactoryType, StageType, Pipeline, kUniqueShaderPermutationId);
				}
			}
		}
	};

	for (const FMeshMaterialShaderMapLayout& MeshLayout : Layout.MeshShaderMaps)
	{
		VisitLayout(MeshLayout, MeshLayout.VertexFactoryType);
	}
	VisitLayout(Layout, nullptr);
}


uint64 GetMaterialShaderParametersHash(const FMaterialShaderParameters& MaterialParameters, uint64 Seed)
{
	if (MaterialParameters.MaterialShaderTags.Num())
	{
		uint32 ShaderTagsHash = GetArrayHash<FName>(MaterialParameters.MaterialShaderTags.GetData(), MaterialParameters.MaterialShaderTags.Num());
		Seed = Seed ^ (uint64)ShaderTagsHash;
	}

	return CityHash64WithSeed((char*)&static_cast<const FMaterialShaderParametersBase&>(MaterialParameters), sizeof(FMaterialShaderParametersBase), Seed);
}

class FMaterialShaderMapLayoutCache
{
public:
	static FMaterialShaderMapLayoutCache& Get()
	{
		static FMaterialShaderMapLayoutCache Instance;
		return Instance;
	}

	const FMaterialShaderMapLayout& AcquireLayout(EShaderPlatform Platform, EShaderPermutationFlags Flags, const FMaterialShaderParameters& MaterialParameters)
	{
		const uint64 ParameterHash = GetMaterialShaderParametersHash(MaterialParameters, (uint64)Platform | ((uint64)Flags << 32));

		FMaterialShaderMapLayout* Layout = FindOrCreateLayout(Platform, Flags, ParameterHash, MaterialParameters);

		return *Layout;
	}

private:
	FMaterialShaderMapLayout* FindOrCreateLayout(const EShaderPlatform Platform, const EShaderPermutationFlags Flags, const uint64 ParameterHash, const FMaterialShaderParameters& MaterialParameters)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FMaterialShaderMapLayoutCache::FindOrCreateLayout);

		FLayoutEntry* Entry = nullptr;
		{
			FReadScopeLock Locker(LayoutLock);
			Entry = FindEntry(ParameterHash);
		}

		if (!Entry)
		{
			bool bCreatedEntry = false;
			{
				FWriteScopeLock Locker(LayoutLock);
				// Need to check for existing index again once we've taken the write-lock
				Entry = FindEntry(ParameterHash);
				if (!Entry)
				{
					Entry = new FLayoutEntry();

					const int32 Index = ShaderMapLayouts.Add(TUniquePtr<FLayoutEntry>(Entry));
					MaterialParameterHashes.Add(ParameterHash);
					ShaderMapHashTable.Add(ParameterHash, Index);

					check(MaterialParameterHashes.Num() == ShaderMapLayouts.Num());
					bCreatedEntry = true;
				}
			}

			if (bCreatedEntry)
			{
				// Build outside of LayoutLock so layouts for different parameters can be built concurrently (e.g. by the
				// cooker's parallel incremental key computation); only threads that need this same layout wait for it.
				CreateLayout(Entry->Layout, Platform, Flags, MaterialParameters);
				Entry->Layout.Platform = Platform;
				Entry->BuiltEvent.Notify();
				return &Entry->Layout;
			}
		}

		check(Entry);
		Entry->BuiltEvent.Wait();
		return &Entry->Layout;
	}

	struct FLayoutEntry
	{
		FMaterialShaderMapLayout Layout;
		UE::FManualResetEvent BuiltEvent;
	};

	FLayoutEntry* FindEntry(uint64 ParameterHash)
	{
		for (int32 Index = ShaderMapHashTable.First(ParameterHash); ShaderMapHashTable.IsValid(Index); Index = ShaderMapHashTable.Next(Index))
		{
			if (MaterialParameterHashes[Index] == ParameterHash)
			{
				return ShaderMapLayouts[Index].Get();
			}
		}
		return nullptr;
	}

	void CreateLayout(FMaterialShaderMapLayout& Layout, EShaderPlatform Platform, EShaderPermutationFlags Flags, const FMaterialShaderParameters& MaterialParameters)
	{
		SCOPED_LOADTIMER(FMaterialShaderMapLayoutCache_CreateLayout);

		const TArray<FShaderType*>& SortedMaterialShaderTypes = FShaderType::GetSortedTypes(FShaderType::EShaderTypeForDynamicCast::Material);
		const TArray<FShaderType*>& SortedMeshMaterialShaderTypes = FShaderType::GetSortedTypes(FShaderType::EShaderTypeForDynamicCast::MeshMaterial);
		const TArray<FShaderPipelineType*>& SortedMaterialPipelineTypes = FShaderPipelineType::GetSortedTypes(FShaderType::EShaderTypeForDynamicCast::Material);
		const TArray<FShaderPipelineType*>& SortedMeshMaterialPipelineTypes = FShaderPipelineType::GetSortedTypes(FShaderType::EShaderTypeForDynamicCast::MeshMaterial);

		FShaderHashBuilder Hasher;
#if WITH_EDITOR
		// GetSourceHash is only available if AllowShaderCompiling (it asserts otherwise).
		// We only need the hash of sources in the editor, to support incremental cooking's need to know
		// when to recook the Material.
		check(AllowShaderCompiling());
		FShaderHashBuilder ShaderCompileHasher;
#endif

		for (FShaderType* BaseShaderType : SortedMaterialShaderTypes)
		{
			// Find this shader type in the material's shader map.
			FMaterialShaderType* ShaderType = static_cast<FMaterialShaderType*>(BaseShaderType);
			const int32 PermutationCount = ShaderType->GetPermutationCount();
			for (int32 PermutationId = 0; PermutationId < PermutationCount; ++PermutationId)
			{
				if (ShaderType->ShouldCompilePermutation(Platform, MaterialParameters, PermutationId, Flags))
				{
					Layout.Shaders.Add(FShaderLayoutEntry(ShaderType, PermutationId));

					const uint64 TypeNameHash = ShaderType->GetHashedName().GetHash();
					Hasher.Update((uint8*)&TypeNameHash, sizeof(TypeNameHash));
					Hasher.Update((uint8*)&PermutationId, sizeof(PermutationId));
#if WITH_EDITOR
					const FShaderHash& Hash = ShaderType->GetSourceHash(Platform);
					ShaderCompileHasher.Update((uint8*)&Hash, sizeof(Hash));
#endif
				}
			}
		}

		if (ShouldCompileShaderPipelines(Platform))
		{
			// Iterate over all pipeline types
			for (FShaderPipelineType* ShaderPipelineType : SortedMaterialPipelineTypes)
			{
				if (FMaterialShaderType::ShouldCompilePipeline(ShaderPipelineType, Platform, MaterialParameters, Flags))
				{
					Layout.ShaderPipelines.Add(ShaderPipelineType);

					const uint64 TypeNameHash = ShaderPipelineType->GetHashedName().GetHash();
					Hasher.Update((uint8*)&TypeNameHash, sizeof(TypeNameHash));
#if WITH_EDITOR
					const FShaderHash& Hash = ShaderPipelineType->GetSourceHash(Platform);
					ShaderCompileHasher.Update((uint8*)&Hash, sizeof(Hash));
#endif
				}
			}
		}

		for (FVertexFactoryType* VertexFactoryType : FVertexFactoryType::GetSortedMaterialTypes())
		{
			FMeshMaterialShaderMapLayout* MeshLayout = nullptr;
			for (FShaderType* BaseShaderType : SortedMeshMaterialShaderTypes)
			{
				FMeshMaterialShaderType* ShaderType = static_cast<FMeshMaterialShaderType*>(BaseShaderType);

				if (!FMeshMaterialShaderType::ShouldCompileVertexFactoryPermutation(Platform, MaterialParameters, VertexFactoryType, ShaderType, Flags))
				{
					continue;
				}

#if WITH_EDITOR
				const FShaderHash& VertexFactorySourceHash = VertexFactoryType->GetSourceHash(Platform);
				ShaderCompileHasher.Update((uint8*)&VertexFactorySourceHash, sizeof(VertexFactorySourceHash));
#endif

				const int32 PermutationCount = ShaderType->GetPermutationCount();
				for (int32 PermutationId = 0; PermutationId < PermutationCount; ++PermutationId)
				{
					if (ShaderType->ShouldCompilePermutation(Platform, MaterialParameters, VertexFactoryType, PermutationId, Flags))
					{
						if (!MeshLayout)
						{
							MeshLayout = new(Layout.MeshShaderMaps) FMeshMaterialShaderMapLayout(VertexFactoryType);
						}
						MeshLayout->Shaders.Add(FShaderLayoutEntry(ShaderType, PermutationId));

						const uint64 TypeNameHash = ShaderType->GetHashedName().GetHash();
						Hasher.Update((uint8*)&TypeNameHash, sizeof(TypeNameHash));
						Hasher.Update((uint8*)&PermutationId, sizeof(PermutationId));
#if WITH_EDITOR
						const FShaderHash& Hash = ShaderType->GetSourceHash(Platform);
						ShaderCompileHasher.Update((uint8*)&Hash, sizeof(Hash));
#endif
					}
				}
			}

			if (ShouldCompileShaderPipelines(Platform))
			{
				for (FShaderPipelineType* ShaderPipelineType : SortedMeshMaterialPipelineTypes)
				{
					if (!FMeshMaterialShaderType::ShouldCompileVertexFactoryPipeline(ShaderPipelineType, Platform, MaterialParameters, VertexFactoryType, Flags))
					{
						continue;
					}

					if (FMeshMaterialShaderType::ShouldCompilePipeline(ShaderPipelineType, Platform, MaterialParameters, VertexFactoryType, Flags))
					{
						// Now check the completeness of the shader map
						if (!MeshLayout)
						{
							MeshLayout = new(Layout.MeshShaderMaps) FMeshMaterialShaderMapLayout(VertexFactoryType);
						}
						MeshLayout->ShaderPipelines.Add(ShaderPipelineType);

						const uint64 TypeNameHash = ShaderPipelineType->GetHashedName().GetHash();
						Hasher.Update((uint8*)&TypeNameHash, sizeof(TypeNameHash));
#if WITH_EDITOR
						const FShaderHash& Hash = ShaderPipelineType->GetSourceHash(Platform);
						ShaderCompileHasher.Update((uint8*)&Hash, sizeof(Hash));
#endif
					}
				}
			}
		}

		Layout.ShaderMapHash = Hasher.Finalize();
#if WITH_EDITOR
		ShaderCompileHasher.Update((uint8*)&Layout.ShaderMapHash, sizeof(Layout.ShaderMapHash));
		Layout.ShaderCompileHash = ShaderCompileHasher.Finalize();
#endif
	}

#if WITH_EDITOR
public:
	// Callers on other threads may still be reading a layout they acquired, so retire them rather than free them.
	void RetireAllLayouts()
	{
		FWriteScopeLock Locker(LayoutLock);
		for (TUniquePtr<FLayoutEntry>& Entry : ShaderMapLayouts)
		{
			RetiredLayouts.Add(MoveTemp(Entry));
		}
		ShaderMapLayouts.Reset();
		MaterialParameterHashes.Reset();
		ShaderMapHashTable.Clear();
	}

	int32 GetNumRetiredLayouts()
	{
		FReadScopeLock Locker(LayoutLock);
		return RetiredLayouts.Num();
	}
#endif // WITH_EDITOR

private:
	TArray<TUniquePtr<FLayoutEntry>> ShaderMapLayouts;
	TArray<uint64> MaterialParameterHashes;
	FHashTable ShaderMapHashTable;
	FRWLock LayoutLock;
#if WITH_EDITOR
	TArray<TUniquePtr<FLayoutEntry>> RetiredLayouts;
#endif
};

const FMaterialShaderMapLayout& AcquireMaterialShaderMapLayout(EShaderPlatform Platform, EShaderPermutationFlags Flags, const FMaterialShaderParameters& MaterialParameters)
{
	return FMaterialShaderMapLayoutCache::Get().AcquireLayout(Platform, Flags, MaterialParameters);
}

#if WITH_EDITOR
void RetireMaterialShaderMapLayouts()
{
	FMaterialShaderMapLayoutCache::Get().RetireAllLayouts();
}

int32 GetNumRetiredMaterialShaderMapLayouts()
{
	return FMaterialShaderMapLayoutCache::Get().GetNumRetiredLayouts();
}
#endif

