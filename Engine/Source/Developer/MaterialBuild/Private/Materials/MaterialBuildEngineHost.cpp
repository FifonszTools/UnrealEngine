// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/IMaterialBuildEngineHost.h"

#include "Materials/Material.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialUpdateScope.h"

#if WITH_EDITOR
#include "MaterialShared.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/Translation/MaterialTranslateParams.h"

namespace UE::MaterialBuild
{

class FNoMaterialBuildEngineHost final : public IMaterialBuildEngineHost
{
public:
	virtual FMaterialUpdateContext* BeginMaterialUpdate(uint32, EShaderPlatform) override { return nullptr; }
	virtual void EndMaterialUpdate(FMaterialUpdateContext&) override {}
	virtual void AddMaterialToUpdate(FMaterialUpdateContext&, UMaterial&) override {}
	virtual void AddMaterialInstanceToUpdate(FMaterialUpdateContext&, UMaterialInstance&) override {}
	virtual bool IsPlayingSessionInEditor() const override { return false; }
	virtual void ModifyMaterialGraph(UMaterial&) override {}
	virtual void RebuildMaterialGraph(UMaterial&) override {}
	virtual void MarkMaterialGraphPackageDirty(UMaterial&) override {}
	virtual void InitExpressions(UMaterial&) override {}
	virtual void RebuildMaterialInstanceEditors(UMaterial*) override {}
	virtual bool CanGetReachableMaterialParameters() const override { return false; }
	virtual void GetReachableMaterialParameters(const UMaterial*, UMaterialInstance&, TArray<FMaterialParameterInfo>&) override {}
	virtual void OnMaterialUsageFlagsChanged(UMaterial&, int32) override {}
	virtual TOptional<bool> IsUserModulePackage(const UPackage*) const override { return {}; }
	virtual void FlushVirtualTextureCache() override {}
	virtual bool HasMaterialOutputExpression(const UMaterial&, EMaterialOutputExpression) const override { return false; }
	virtual void PublishToRenderState(TArrayView<UMaterialInterface*>) override {}
	virtual void RedrawViewports() override {}
	virtual void OnMaterialAggregateCycleCleared(const UMaterialAggregate&, FName) override {}
	virtual void OnMeshPaintDefaultTextureCleared(const UMaterialExpressionTextureBase&) override {}
	virtual void OnNumericParameterDefaultChanged(UMaterialExpression&, EMaterialParameterType, FName, const UE::Shader::FValue&) override {}
	virtual void ReconstructExpressionGraphNode(UMaterialExpression&) override {}
	virtual void RecreateExpressionGraphNode(UMaterialExpression&) override {}
	virtual void ForcePropertyWindowRebuild(UObject&) override {}
	virtual bool IsMaterialCacheExpressionNonUVDerived(const UMaterialExpression&, uint64&) const override { return false; }

	// Without Engine there are no attribute layer expressions, so only function calls are boundaries.
	virtual bool IsMaterialFunctionBoundary(const UMaterialExpression& Expression) const override { return Expression.IsA<UMaterialExpressionMaterialFunctionCall>(); }

	virtual UTexture* GetDefaultTexture() const override { return nullptr; }

	// Without Engine, texture expressions start without a texture, and nothing loads the engine's textures.
	virtual UTexture* GetMaterialExpressionDefaultTexture(EMaterialExpressionDefaultTexture) override { return nullptr; }

	// Like the legacy translator, reports the error on the material, and in Params' error list when it has its own.
	virtual bool TranslateMaterialToHLSLLegacy(const FTranslateMaterialParams& Params, FMaterialCompilationOutput&, TRefCountPtr<FSharedShaderCompilerEnvironment>&, bool& bOutWasCacheHit) override
	{
		static const FString Error = TEXT("The legacy material translator is not available: the material must use the MIR translator.");
		Params.Material->GetCompileErrorsMutable().Add(Error);
		if (Params.OutCompileErrors && Params.OutCompileErrors != &Params.Material->GetCompileErrorsMutable())
		{
			Params.OutCompileErrors->Add(Error);
		}
		bOutWasCacheHit = false;
		return false;
	}

	virtual void ReorderMaterialAttributeInputs(UMaterial&) override {}
	virtual void ApplyLegacyPostLoadFixups(UMaterial&, bool) override {}
	virtual void ApplyPostPropagateFixups(UMaterial&) override {}
	virtual bool FixFeatureLevelNodesForSM6(TConstArrayView<TObjectPtr<UMaterialExpression>>) override { return false; }

	// Without the material attributes nodes, only the material's own refraction input can set refraction: an expression,
	// or a constant other than the default of 1.
	virtual bool IsRefractionPinPluggedIn(UMaterial& Material) override
	{
		const UMaterialEditorOnlyData* EditorOnly = Material.GetEditorOnlyData();
		return EditorOnly && (EditorOnly->Refraction.Expression
			|| (EditorOnly->Refraction.UseConstant && FMath::Abs(EditorOnly->Refraction.Constant - 1.0f) >= UE_KINDA_SMALL_NUMBER));
	}

	virtual void UpdateSubstratePropertyConnectedMask(UMaterialEditorOnlyData&, FMaterialCachedExpressionData&) override {}
};

// Constant-initialized, so a host installed during another module's static initialization is kept.
static IMaterialBuildEngineHost* GEngineHost = nullptr;

IMaterialBuildEngineHost& GetEngineHost()
{
	if (GEngineHost)
	{
		return *GEngineHost;
	}
	static FNoMaterialBuildEngineHost NoEngineHost;
	return NoEngineHost;
}

void SetEngineHost(IMaterialBuildEngineHost* Host)
{
	GEngineHost = Host;
}

} // namespace UE::MaterialBuild

FMaterialUpdateScope::FMaterialUpdateScope(uint32 Options)
	: FMaterialUpdateScope(Options, GMaxRHIShaderPlatform)
{
}

FMaterialUpdateScope::FMaterialUpdateScope(uint32 Options, EShaderPlatform ShaderPlatform)
	: Host(UE::MaterialBuild::GetEngineHost())
	, Context(Host.BeginMaterialUpdate(Options, ShaderPlatform))
{
}

FMaterialUpdateScope::~FMaterialUpdateScope()
{
	if (Context)
	{
		Host.EndMaterialUpdate(*Context);
	}
}

void FMaterialUpdateScope::AddMaterial(UMaterial* Material)
{
	if (Context)
	{
		Host.AddMaterialToUpdate(*Context, *Material);
	}
}

void FMaterialUpdateScope::AddMaterialInstance(UMaterialInstance* Instance)
{
	if (Context)
	{
		Host.AddMaterialInstanceToUpdate(*Context, *Instance);
	}
}

#endif // WITH_EDITOR
