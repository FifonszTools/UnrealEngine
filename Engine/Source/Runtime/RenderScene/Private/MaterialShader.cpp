// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	ShaderBaseClasses.cpp: Shader base classes
=============================================================================*/

#include "MaterialShader.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/ParameterCollectionBufferStore.h"
#include "MeshBatch.h"
#include "MeshDrawShaderBindings.h"
#include "MeshMaterialShader.h"
#include "Misc/ScopeLock.h"
#include "PrimitiveUniformShaderParameters.h"
#include "RenderSceneInterface.h"
#include "VertexFactory.h"
#include "ViewUniformShaderParameters.h"

IMPLEMENT_TYPE_LAYOUT(FMaterialShader);
IMPLEMENT_TYPE_LAYOUT(FMeshMaterialShader);

IMPLEMENT_GLOBAL_SHADER_PARAMETER_STRUCT(FDistanceCullFadeUniformShaderParameters, "PrimitiveFade");

IMPLEMENT_GLOBAL_SHADER_PARAMETER_STRUCT(FDitherUniformShaderParameters, "PrimitiveDither");

#if WITH_EDITORONLY_DATA
IMPLEMENT_TYPE_LAYOUT(FDebugUniformExpressionSet);

FDebugUniformExpressionSet::FDebugUniformExpressionSet()
	: NumPreshaders(0)
{
	FMemory::Memzero(NumTextureExpressions);
}

FDebugUniformExpressionSet::FDebugUniformExpressionSet(const FMaterialUniformView& InUniforms)
{
	InitFromExpressionSet(InUniforms);
}

/** Initialize from the uniforms of a material. */
void FDebugUniformExpressionSet::InitFromExpressionSet(const FMaterialUniformView& InUniforms)
{
	NumPreshaders = InUniforms.GetNumPreshaders();
	for (uint32 TypeIndex = 0u; TypeIndex < NumMaterialTextureParameterTypes; ++TypeIndex)
	{
		NumTextureExpressions[TypeIndex] = InUniforms.GetNumTextures((EMaterialTextureParameterType)TypeIndex);
	}
}

/** Returns true if the number of uniform expressions matches those with which the debug set was initialized. */
bool FDebugUniformExpressionSet::Matches(const FMaterialUniformView& InUniforms) const
{
	for (uint32 TypeIndex = 0u; TypeIndex < NumMaterialTextureParameterTypes; ++TypeIndex)
	{
		if (NumTextureExpressions[TypeIndex] != InUniforms.GetNumTextures((EMaterialTextureParameterType)TypeIndex))
		{
			return false;
		}
	}
	return NumPreshaders == InUniforms.GetNumPreshaders();
}
#endif // WITH_EDITORONLY_DATA

FMaterialShader::FMaterialShader() = default;

FMaterialShader::FMaterialShader(const FMaterialShaderType::CompiledShaderInitializerType& Initializer)
:	FShader(Initializer)
#if WITH_EDITORONLY_DATA
,	DebugUniformExpressionSet(Initializer.Uniforms)
,	DebugDescription(Initializer.DebugDescription)
#endif // WITH_EDITORONLY_DATA
{
#if WITH_EDITORONLY_DATA
	check(UE_BUILD_SHIPPING || !DebugDescription.IsEmpty());
	DebugUniformExpressionUBLayout.CopyFrom(Initializer.Uniforms.GetUniformBufferLayoutInitializer());
#endif // WITH_EDITORONLY_DATA

	// Bind the material uniform buffer parameter.
	MaterialUniformBuffer.Bind(Initializer.ParameterMap,TEXT("Material"));
	MaterialUniformBufferVS.Bind(Initializer.ParameterMap,TEXT("MaterialVS"));

	for (int32 CollectionIndex = 0; CollectionIndex < Initializer.Uniforms.GetParameterCollections().Num(); CollectionIndex++)
	{
		FShaderUniformBufferParameter CollectionParameter;
		CollectionParameter.Bind(Initializer.ParameterMap,*FString::Printf(TEXT("MaterialCollection%u"), CollectionIndex));
		ParameterCollectionUniformBuffers.Add(CollectionParameter);
	}
}

FRHIUniformBuffer* FMaterialShader::GetParameterCollectionBuffer(const FGuid& Id, const FRenderSceneInterface* Scene)
{
	// Per-world buffer from this scene's store, else the global default store (scene-less / default values).
	FMaterialParameterCollectionBufferStore* SceneStore = Scene ? Scene->GetParameterCollectionBufferStore() : nullptr;
	FRHIUniformBuffer* UniformBuffer = SceneStore ? SceneStore->FindBuffer(Id) : nullptr;

	if (!UniformBuffer)
	{
		UniformBuffer = GDefaultParameterCollectionBufferStore.FindBuffer(Id);
	}

#if WITH_EDITOR
	if (!UniformBuffer)
	{
		// In the editor, fall back to a dummy buffer when a collection with the given StateId isn't found, instead of crashing.
		// This could come up if there is a bug where some editor material rendering code path fails to refresh following a collection
		// layout edit (which modifies StateId).  In previous versions of the editor (before the shared uniform buffer refactor)
		// the editor LEAKED a uniform buffer on every edit, as edits didn't remove the previous StateId -- uniform buffers were
		// only removed on destroy of the collection, not edit.  This leak inadvertently prevented crashes on stale StateIds,
		// so this fallback (cleaner -- doesn't continually leak) is needed to avoid potential editor stability regression.  The
		// observed issue that produced a crash during development testing (preview expressions not refreshing) was fixed, and a
		// sweep was done to look for other issues (with none found), but it's possible there is some edge case not considered.
		static FCriticalSection WarnedLock;
		static TSet<FGuid> WarnedGuids;
		bool bAlreadyWarned = false;
		{
			FScopeLock Lock(&WarnedLock);
			WarnedGuids.Add(Id, &bAlreadyWarned);
		}
		if (!bAlreadyWarned)
		{
			UE_LOGF(LogShaders, Warning, "No parameter collection buffer for GUID '%ls'; binding zero fallback.\n"
				"Currently %i registered default collections:%ls",
				*Id.ToString(),
				GDefaultParameterCollectionBufferStore.Num(),
				*GDefaultParameterCollectionBufferStore.GetRegisteredCollectionsDebugString());
		}

		UniformBuffer = GetFallbackParameterCollectionBuffer();
	}
#endif

	return UniformBuffer;
}

#if !(UE_BUILD_TEST || UE_BUILD_SHIPPING || !WITH_EDITOR)
template<typename TLayout>
static void DumpUB(const TLayout& Layout)
{
	UE_LOGF(LogShaders, Warning, "Layout %ls, Hash %08x", *Layout.GetDebugName(), Layout.GetHash());
	FString ResourcesString;
	for (int32 Index = 0; Index < Layout.Resources.Num(); ++Index)
	{
		ResourcesString += FString::Printf(TEXT("%d "), (uint8)Layout.Resources[Index].MemberType);
	}
	UE_LOGF(LogShaders, Warning, "Layout CB Size %d %d Resources: %ls", Layout.ConstantBufferSize, Layout.Resources.Num(), *ResourcesString);
};

void FMaterialShader::VerifyExpressionAndShaderMaps(const FMaterialRenderProxy* MaterialRenderProxy, const FMaterial& Material, const FUniformExpressionCache* UniformExpressionCache) const
{
	// Validate that the shader is being used for a material that matches the uniform expression set the shader was compiled for.
	FMaterialShaderMap* ShaderMap = Material.GetRenderingThreadShaderMap();
	if (ShaderMap->GetShaderMapId().IsCookedId())
	{
		// If this is a cooked shadermap, the debug uniform expression set won't be properly initialized...so skip the verification
		return;
	}

	// A shader imported from a cooked map (FMaterial::TryMakeCookedShaderMapCompilable) has no debug uniform expression set, so for it
	// only whether the uniform expression cache was built for this shader map is verified.
	const FShaderMapResource* ShaderMapResource = ShaderMap->GetResource();
	const bool bImportedShader = ShaderMapResource && ShaderMapResource->IsImportedShader(GetResourceIndex());
	const FMaterialUniformView MaterialUniforms = ShaderMap->GetUniforms();

	const bool bCachedUniformExpressionSetMismatch = UniformExpressionCache->CachedUniformExpressionShaderMap != ShaderMap;
	const bool bDebugUniformExpressionSetMismatch = !bImportedShader && !DebugUniformExpressionSet.Matches(MaterialUniforms);
	bool bUniformExpressionSetMismatch = bCachedUniformExpressionSetMismatch || bDebugUniformExpressionSetMismatch;

	if (!bUniformExpressionSetMismatch && !bImportedShader)
	{
		if (DebugUniformExpressionUBLayout.GetHash() != UniformExpressionCache->UniformBuffer->GetLayout().GetHash())
		{
			UE_LOGF(LogShaders, Warning, "Material Expression UB mismatch!");
			DumpUB(DebugUniformExpressionUBLayout);
			DumpUB(UniformExpressionCache->UniformBuffer->GetLayout());
			bUniformExpressionSetMismatch = true;
		}
	}
	if (bUniformExpressionSetMismatch)
	{
		const FShaderType* ShaderType = GetType(ShaderMap->GetPointerTable());
		const FString ProxyName = *MaterialRenderProxy->GetFriendlyName();
		const FString MaterialName = *Material.GetFriendlyName();
		const TCHAR* ShaderMapDesc = ShaderMap->GetDebugDescription();
		UE_LOGF(
			LogShaders,
			Warning,//Fatal,
			"%ls shader uniform expression set mismatch for material %ls/%ls.\n"
			"Shader compilation info:                %ls\n"
			"Material render proxy compilation info: %ls\n"
			"Shader uniform expression set:   %u preshaders, %u 2D textures, %u cube textures, %u array textures, %u 3D textures, %u virtual textures, shader map %p\n"
			"Material uniform expression set: %u preshaders, %u 2D textures, %u cube textures, %u array textures, %u 3D textures, %u virtual textures, shader map %p\n",
			ShaderType->GetName(),
			*ProxyName,
			*MaterialName,
			*DebugDescription,
			ShaderMapDesc,
			DebugUniformExpressionSet.NumPreshaders,
			DebugUniformExpressionSet.NumTextureExpressions[(uint32)EMaterialTextureParameterType::Standard2D],
			DebugUniformExpressionSet.NumTextureExpressions[(uint32)EMaterialTextureParameterType::Cube],
			DebugUniformExpressionSet.NumTextureExpressions[(uint32)EMaterialTextureParameterType::Array2D],
			DebugUniformExpressionSet.NumTextureExpressions[(uint32)EMaterialTextureParameterType::Volume],
			DebugUniformExpressionSet.NumTextureExpressions[(uint32)EMaterialTextureParameterType::Virtual],
			UniformExpressionCache->CachedUniformExpressionShaderMap,
			MaterialUniforms.GetNumPreshaders(),
			MaterialUniforms.GetNumTextures(EMaterialTextureParameterType::Standard2D),
			MaterialUniforms.GetNumTextures(EMaterialTextureParameterType::Cube),
			MaterialUniforms.GetNumTextures(EMaterialTextureParameterType::Array2D),
			MaterialUniforms.GetNumTextures(EMaterialTextureParameterType::Volume),
			MaterialUniforms.GetNumTextures(EMaterialTextureParameterType::Virtual),
			ShaderMap
		);
	}
}
#endif

void FMaterialShader::SetViewParameters(FRHIBatchedShaderParameters& BatchedParameters, const FViewShaderParameters& View, bool bBindInstancedView)
{
	const auto& ViewUniformBufferParameter = GetUniformBufferParameter<FViewUniformShaderParameters>();
	SetUniformBufferParameter(BatchedParameters, ViewUniformBufferParameter, View.View.GetUniformBuffer());

	if (bBindInstancedView)
	{
		// When drawing an instanced stereo scene, the instanced view UB should be taken from the same view where it will contains a copy of both left and eye values (see FViewInfo::CreateViewUniformBuffers).
		const auto& InstancedViewUniformBufferParameter = GetUniformBufferParameter<FInstancedViewUniformShaderParameters>();
		SetUniformBufferParameter(BatchedParameters, InstancedViewUniformBufferParameter, View.InstancedView.GetUniformBuffer());
	}
}

static void DumpRegisteredMaterialParameterCollections(const FMaterial& Material, const FGuid& ParameterCollectionGuid)
{
	// Dump the currently registered default (scene-less) parameter collections and the ID we failed to find.
	// In a cooked project these IDs are persistent, so the missing one can be tracked back to the original
	// parameter collection that was being referenced and no longer exists.  Note that the editor won't reach this
	// code path, as it returns a zero fallback instead (see FMaterialShader::GetParameterCollectionBuffer above).
	UE_LOGF(LogShaders, Fatal, "Failed to find parameter collection buffer with GUID '%ls' for %ls.\n"
		"Currently %i registered default collections:%ls",
		*ParameterCollectionGuid.ToString(),
		*Material.GetFullPath(),
		GDefaultParameterCollectionBufferStore.Num(),
		*GDefaultParameterCollectionBufferStore.GetRegisteredCollectionsDebugString());
}

void FMaterialShader::SetParameters(
	FRHIBatchedShaderParameters& BatchedParameters,
	const FMaterialRenderProxy* MaterialRenderProxy,
	const FMaterial& Material,
	const FRenderSceneInterface* Scene)
{
	const ERHIFeatureLevel::Type FeatureLevel = Scene ? Scene->GetFeatureLevel() : GMaxRHIFeatureLevel;
	FMaterialShaderMap* ShaderMap = Material.GetRenderingThreadShaderMap();
	checkf(ShaderMap, TEXT("RenderingThreadShaderMap: %i"), ShaderMap ? 1 : 0);
	checkf(ShaderMap->IsValidForRendering(true) && Material.GetFeatureLevel() == FeatureLevel, TEXT("IsValid:%i, MaterialFeatureLevel:%i, FeatureLevel:%i"), ShaderMap->IsValidForRendering() ? 1 : 0, (ERHIFeatureLevel::Type)Material.GetFeatureLevel(), FeatureLevel);

	FUniformExpressionCache* UniformExpressionCache = &MaterialRenderProxy->UniformExpressionCache[FeatureLevel];
	bool bUniformExpressionCacheNeedsDelete = false;

#if DO_CHECK
	if (UniformExpressionCache->CachedUniformExpressionShaderMap != ShaderMap)
	{
		UMaterialInterface* MtlInterface = Material.GetMaterialInterface();
		UMaterialInterface* ProxyInterface = MaterialRenderProxy->GetMaterialInterface();

		const FShaderType* ShaderType = GetType(ShaderMap->GetPointerTable());
		checkf(false,
			TEXT("'%s' shader uniform expression set mismatched shader map for material '%s/%s'.\n")
			TEXT("Material: '%s'\n")
			TEXT("Proxy: '%s'\n"),
			ShaderType->GetName(),
			*MaterialRenderProxy->GetFriendlyName(), *Material.GetFriendlyName(),
			MtlInterface ? *MtlInterface->GetFullName() : TEXT("nullptr"),
			ProxyInterface ? *ProxyInterface->GetFullName() : TEXT("nullptr"));
	}
#endif

	SetUniformBufferParameter(BatchedParameters, MaterialUniformBuffer, UniformExpressionCache->UniformBuffer);
	if (UniformExpressionCache->UniformBufferVS)
	{
		SetUniformBufferParameter(BatchedParameters, MaterialUniformBufferVS, UniformExpressionCache->UniformBufferVS);
	}

#if !(UE_BUILD_TEST || UE_BUILD_SHIPPING || !WITH_EDITOR)
	VerifyExpressionAndShaderMaps(MaterialRenderProxy, Material, UniformExpressionCache);
#endif

	{
		const TArray<FGuid>& ParameterCollections = UniformExpressionCache->ParameterCollections;
		const int32 ParameterCollectionsNum = ParameterCollections.Num();

		// For shipping and test builds the assert above will be compiled out, but we're trying to verify that this condition is never hit.
		if (ParameterCollectionUniformBuffers.Num() < ParameterCollectionsNum)
		{
			UE_LOGF(LogShaders, Warning,
				"ParameterCollectionUniformBuffers.Num() [%u] < ParameterCollectionsNum [%u], this would crash below on SetUniformBufferParameter.\n"
				"RenderProxy=%ls Material=%ls",
				ParameterCollectionUniformBuffers.Num(),
				ParameterCollectionsNum,
				*MaterialRenderProxy->GetFriendlyName(),
				*Material.GetFriendlyName()
				);
		}

		check(ParameterCollectionUniformBuffers.Num() >= ParameterCollectionsNum);
		int32 NumToSet = FMath::Min(ParameterCollectionUniformBuffers.Num(), ParameterCollections.Num());

		// Find each referenced parameter collection's uniform buffer in the scene and set the parameter
		for (int32 CollectionIndex = 0; CollectionIndex < NumToSet; CollectionIndex++)
		{
			FRHIUniformBuffer* UniformBuffer = GetParameterCollectionBuffer(ParameterCollections[CollectionIndex], Scene);

			if (!UniformBuffer)
			{
				DumpRegisteredMaterialParameterCollections(Material, ParameterCollections[CollectionIndex]);
			}

			SetUniformBufferParameter(BatchedParameters, ParameterCollectionUniformBuffers[CollectionIndex], UniformBuffer);
		}
	}

	if (bUniformExpressionCacheNeedsDelete)
	{
		delete UniformExpressionCache;
	}
}

void FMaterialShader::GetShaderBindings(
	const FRenderSceneInterface* Scene,
	const ERHIFeatureLevel::Type FeatureLevel,
	const FMaterialRenderProxy& MaterialRenderProxy,
	const FMaterial& Material,
	FMeshDrawSingleShaderBindings& ShaderBindings) const
{
	check(Material.GetRenderingThreadShaderMap() && Material.GetRenderingThreadShaderMap()->IsValidForRendering() && Material.GetFeatureLevel() == FeatureLevel);

	const FUniformExpressionCache& UniformExpressionCache = MaterialRenderProxy.UniformExpressionCache[FeatureLevel];

	checkf(UniformExpressionCache.CachedUniformExpressionShaderMap == Material.GetRenderingThreadShaderMap(), TEXT("UniformExpressionCache should be up to date, RenderProxy=%s Material=%s FeatureLevel=%d"), *MaterialRenderProxy.GetFriendlyName(), *Material.GetFriendlyName(), FeatureLevel);
	checkf(UniformExpressionCache.UniformBuffer, TEXT("NULL UniformBuffer, RenderProxy=%s Material=%s FeatureLevel=%d"), *MaterialRenderProxy.GetFriendlyName(), *Material.GetFriendlyName(), FeatureLevel);

#if !(UE_BUILD_TEST || UE_BUILD_SHIPPING || !WITH_EDITOR)
	VerifyExpressionAndShaderMaps(&MaterialRenderProxy, Material, &UniformExpressionCache);
#endif

	ShaderBindings.Add(MaterialUniformBuffer, UniformExpressionCache.UniformBuffer);
	if (UniformExpressionCache.UniformBufferVS)
	{
		ShaderBindings.Add(MaterialUniformBufferVS, UniformExpressionCache.UniformBufferVS);
	}

	{
		const TArray<FGuid>& ParameterCollections = UniformExpressionCache.ParameterCollections;
		const int32 ParameterCollectionsNum = ParameterCollections.Num();

		// For shipping and test builds the assert above will be compiled out, but we're trying to verify that this condition is never hit.
		if (ParameterCollectionUniformBuffers.Num() < ParameterCollectionsNum)
		{
			UE_LOGF(LogShaders, Warning,
				"ParameterCollectionUniformBuffers.Num() [%u] < ParameterCollectionsNum [%u], this would crash below on SetUniformBufferParameter.\n"
				"RenderProxy=%ls Material=%ls",
				ParameterCollectionUniformBuffers.Num(),
				ParameterCollectionsNum,
				*MaterialRenderProxy.GetFriendlyName(),
				*Material.GetFriendlyName()
				);
		}

		check(ParameterCollectionUniformBuffers.Num() >= ParameterCollectionsNum);

		const int32 NumToSet = FMath::Min(ParameterCollectionUniformBuffers.Num(), ParameterCollections.Num());

		// Find each referenced parameter collection's uniform buffer in the scene and set the parameter
		for (int32 CollectionIndex = 0; CollectionIndex < NumToSet; CollectionIndex++)
		{			
			FRHIUniformBuffer* UniformBuffer = GetParameterCollectionBuffer(ParameterCollections[CollectionIndex], Scene);

			if (!UniformBuffer)
			{
				DumpRegisteredMaterialParameterCollections(Material, ParameterCollections[CollectionIndex]);
			}

			ShaderBindings.Add(ParameterCollectionUniformBuffers[CollectionIndex], UniformBuffer);		
		}
	}
}

FMeshMaterialShader::FMeshMaterialShader(const FMeshMaterialShaderType::CompiledShaderInitializerType& Initializer)
	: FMaterialShader(Initializer)
{
	VertexFactoryParameters = Initializer.VertexFactoryType->CreateShaderParameters(Initializer.Target.GetFrequency(), Initializer.ParameterMap);
}

void FMeshMaterialShader::GetShaderBindings(
	const FRenderSceneInterface* Scene,
	ERHIFeatureLevel::Type FeatureLevel,
	const FPrimitiveSceneProxy* PrimitiveSceneProxy,
	const FMaterialRenderProxy& MaterialRenderProxy,
	const FMaterial& Material,
	const FMeshMaterialShaderElementDataBase& ShaderElementData,
	FMeshDrawSingleShaderBindings& ShaderBindings) const
{
	FMaterialShader::GetShaderBindings(Scene, FeatureLevel, MaterialRenderProxy, Material, ShaderBindings);
	ShaderBindings.Add(GetUniformBufferParameter<FDistanceCullFadeUniformShaderParameters>(), ShaderElementData.FadeUniformBuffer);
	ShaderBindings.Add(GetUniformBufferParameter<FDitherUniformShaderParameters>(), ShaderElementData.DitherUniformBuffer);
}

void FMeshMaterialShader::GetElementShaderBindings(
	const FShaderMapPointerTable& PointerTable,
	const FRenderSceneInterface* Scene,
	const FSceneView* ViewIfDynamicMeshCommand, 
	const FVertexFactory* VertexFactory,
	const EVertexInputStreamType InputStreamType,
	const FStaticFeatureLevel FeatureLevel,
	const FPrimitiveSceneProxy* PrimitiveSceneProxy,
	const FMeshBatch& MeshBatch,
	const FMeshBatchElement& BatchElement, 
	const FMeshMaterialShaderElementDataBase& ShaderElementData,
	FMeshDrawSingleShaderBindings& ShaderBindings,
	FVertexInputStreamArray& VertexStreams) const
{
	const FVertexFactoryType* VertexFactoryType = GetVertexFactoryType(PointerTable);
	if (VertexFactoryType)
	{
		const FVertexFactoryShaderParameters* VFParameters = VertexFactoryParameters.Get();
		if (VFParameters)
		{
			VertexFactoryType->GetShaderParameterElementShaderBindings(GetFrequency(), VFParameters, Scene, ViewIfDynamicMeshCommand, this, InputStreamType, FeatureLevel, VertexFactory, BatchElement, ShaderBindings, VertexStreams);
		}
	}
		
	if (VertexFactory->SupportsGPUScene(FeatureLevel))
	{
		const FShaderType* ShaderType = GetType(PointerTable);
		ensureMsgf(!GetUniformBufferParameter<FPrimitiveUniformShaderParameters>().IsBound(), TEXT("Shader %s attempted to bind the Primitive uniform buffer even though Vertex Factory computes a PrimitiveId per-instance.  This will break auto-instancing.  Shaders should use GetPrimitiveData(PrimitiveId).Member instead of Primitive.Member."), ShaderType->GetName());
		// Whether the batch element may carry a primitive uniform buffer depends on the primitive scene proxy, so the mesh pass processor checks it (BuildMeshDrawCommands).
	}
	else
	{
		if (BatchElement.PrimitiveUniformBuffer)
		{
			ShaderBindings.Add(GetUniformBufferParameter<FPrimitiveUniformShaderParameters>(), BatchElement.PrimitiveUniformBuffer);
		}
		else
		{
			const FShaderType* ShaderType = GetType(PointerTable);
			checkf(BatchElement.PrimitiveUniformBufferResource, TEXT("%s expected a primitive uniform buffer but none was set on BatchElement.PrimitiveUniformBuffer or BatchElement.PrimitiveUniformBufferResource"), ShaderType->GetName());
			ShaderBindings.Add(GetUniformBufferParameter<FPrimitiveUniformShaderParameters>(), BatchElement.PrimitiveUniformBufferResource->GetUniformBufferRHI());
		}
	}
}

void FMeshMaterialShader::WriteFrozenVertexFactoryParameters(FMemoryImageWriter& Writer, const TMemoryImagePtr<FVertexFactoryShaderParameters>& InVertexFactoryParameters) const
{
	const FVertexFactoryType* VertexFactoryType = GetVertexFactoryType(Writer.TryGetPrevPointerTable());
	InVertexFactoryParameters.WriteMemoryImageWithDerivedType(Writer, VertexFactoryType->GetShaderParameterLayout(GetFrequency()));
}
