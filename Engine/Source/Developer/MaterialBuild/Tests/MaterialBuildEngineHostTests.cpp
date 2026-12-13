// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The material build's engine host: without one installed the build behaves as if no world renders materials and
// no editor is open; with one, updates and editor services reach it.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "Materials/IMaterialBuildEngineHost.h"
#include "Materials/Material.h"
#include "Materials/MaterialAggregate.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpressionFunctionInput.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialProperty.h"
#include "Materials/MaterialUpdateScope.h"
#include "Misc/ScopeExit.h"
#include "TestHarness.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

namespace UE::MaterialBuild::Tests
{

// Records the calls; a material update context is opaque to the build, so any address stands for one.
class FRecordingHost final : public IMaterialBuildEngineHost
{
public:
	int32 NumBegun = 0;
	int32 NumEnded = 0;
	uint32 LastOptions = EMaterialUpdateOptions::Default;
	EShaderPlatform LastPlatform = SP_NumPlatforms;
	TArray<UMaterial*> AddedMaterials;
	TArray<UMaterialInstance*> AddedInstances;
	TArray<FMaterialUpdateContext*> AddedTo;
	int32 NumUsageChanges = 0;
	TArray<UMaterialInterface*> Published;
	int32 NumRedraws = 0;
	TArray<FName> ClearedAggregateAttributes;
	int32 NumRecreatedNodes = 0;
	int32 NumPropertyWindowRebuilds = 0;

	FMaterialUpdateContext* GetFakeContext()
	{
		return reinterpret_cast<FMaterialUpdateContext*>(&FakeContextStorage);
	}

	virtual FMaterialUpdateContext* BeginMaterialUpdate(uint32 Options, EShaderPlatform ShaderPlatform) override
	{
		++NumBegun;
		LastOptions = Options;
		LastPlatform = ShaderPlatform;
		return GetFakeContext();
	}
	virtual void EndMaterialUpdate(FMaterialUpdateContext& Context) override
	{
		CHECK(&Context == GetFakeContext());
		++NumEnded;
	}
	virtual void AddMaterialToUpdate(FMaterialUpdateContext& Context, UMaterial& Material) override
	{
		AddedTo.Add(&Context);
		AddedMaterials.Add(&Material);
	}
	virtual void AddMaterialInstanceToUpdate(FMaterialUpdateContext& Context, UMaterialInstance& Instance) override
	{
		AddedTo.Add(&Context);
		AddedInstances.Add(&Instance);
	}
	virtual bool IsPlayingSessionInEditor() const override { return true; }
	virtual void ModifyMaterialGraph(UMaterial&) override {}
	virtual void RebuildMaterialGraph(UMaterial&) override {}
	virtual void MarkMaterialGraphPackageDirty(UMaterial&) override {}
	virtual void InitExpressions(UMaterial&) override {}
	virtual void RebuildMaterialInstanceEditors(UMaterial*) override {}
	virtual bool CanGetReachableMaterialParameters() const override { return true; }
	virtual void GetReachableMaterialParameters(const UMaterial*, UMaterialInstance&, TArray<FMaterialParameterInfo>&) override {}
	virtual void OnMaterialUsageFlagsChanged(UMaterial&, int32) override { ++NumUsageChanges; }
	virtual TOptional<bool> IsUserModulePackage(const UPackage*) const override { return false; }
	virtual void FlushVirtualTextureCache() override {}
	virtual bool HasMaterialOutputExpression(const UMaterial&, EMaterialOutputExpression Output) const override
	{
		return Output == EMaterialOutputExpression::ThinTranslucent;
	}
	virtual void PublishToRenderState(TArrayView<UMaterialInterface*> Owners) override { Published.Append(Owners); }
	virtual void RedrawViewports() override { ++NumRedraws; }
	virtual void OnMaterialAggregateCycleCleared(const UMaterialAggregate&, FName AttributeName) override
	{
		ClearedAggregateAttributes.Add(AttributeName);
	}
	virtual void OnNumericParameterDefaultChanged(UMaterialExpression&, EMaterialParameterType, FName, const UE::Shader::FValue&) override {}
	virtual void ReconstructExpressionGraphNode(UMaterialExpression&) override {}
	virtual void RecreateExpressionGraphNode(UMaterialExpression&) override { ++NumRecreatedNodes; }
	virtual void ForcePropertyWindowRebuild(UObject&) override { ++NumPropertyWindowRebuilds; }
	virtual bool IsMaterialCacheExpressionNonUVDerived(const UMaterialExpression&, uint64&) const override { return false; }
	virtual bool IsMaterialFunctionBoundary(const UMaterialExpression& Expression) const override { return Expression.IsA<UMaterialExpressionMaterialFunctionCall>(); }
	virtual void ReorderMaterialAttributeInputs(UMaterial&) override { LoadSteps.Add(TEXT("Reorder")); }
	virtual void ApplyLegacyPostLoadFixups(UMaterial&, bool) override { LoadSteps.Add(TEXT("Legacy")); }
	virtual void FixTextureSamplerTypes(TConstArrayView<TObjectPtr<UMaterialExpression>>) override { LoadSteps.Add(TEXT("Sampler")); }
	virtual void ApplyPostPropagateFixups(UMaterial&) override { LoadSteps.Add(TEXT("PostPropagate")); }
	virtual bool FixFeatureLevelNodesForSM6(TConstArrayView<TObjectPtr<UMaterialExpression>>) override { LoadSteps.Add(TEXT("SM6")); return false; }
	virtual bool IsRefractionPinPluggedIn(UMaterial&) override { LoadSteps.Add(TEXT("Refraction")); return false; }
	virtual void UpdateSubstratePropertyConnectedMask(UMaterialEditorOnlyData&, FMaterialCachedExpressionData&) override { LoadSteps.Add(TEXT("Substrate")); }

	TArray<FString> LoadSteps;

private:
	uint64 FakeContextStorage = 0;
};

TEST_CASE("MaterialBuild::EngineHost::RoutesUpdatesAndServices", "[MaterialBuild][EngineHost]")
{
	UMaterial* Material = NewObject<UMaterial>(GetTransientPackage());
	UMaterialInstanceConstant* Instance = NewObject<UMaterialInstanceConstant>(GetTransientPackage());
	TArray<UMaterialInterface*> Owners({ Material, Instance });

	// Without a host: no update context, no editor, nothing that can tell module packages apart.
	IMaterialBuildEngineHost& NoHost = GetEngineHost();
	CHECK_FALSE(NoHost.IsPlayingSessionInEditor());
	CHECK_FALSE(NoHost.CanGetReachableMaterialParameters());
	CHECK_FALSE(NoHost.IsUserModulePackage(Material->GetPackage()).IsSet());
	CHECK_FALSE(NoHost.HasMaterialOutputExpression(*Material, EMaterialOutputExpression::SingleLayerWater));
	CHECK_FALSE(NoHost.HasMaterialOutputExpression(*Material, EMaterialOutputExpression::ThinTranslucent));
	CHECK_FALSE(NoHost.HasMaterialOutputExpression(*Material, EMaterialOutputExpression::AbsorptionMedium));
	NoHost.OnMaterialAggregateCycleCleared(*NewObject<UMaterialAggregate>(GetTransientPackage()), TEXT("Attribute"));

	// Refraction is set by the material's own input only: an unplugged input, or the default constant of 1, sets none.
	UMaterialEditorOnlyData* EditorOnly = Material->GetEditorOnlyData();
	REQUIRE(EditorOnly);
	CHECK_FALSE(NoHost.IsRefractionPinPluggedIn(*Material));
	EditorOnly->Refraction.UseConstant = true;
	EditorOnly->Refraction.Constant = 1.0f;
	CHECK_FALSE(NoHost.IsRefractionPinPluggedIn(*Material));
	EditorOnly->Refraction.Constant = 1.33f;
	CHECK(NoHost.IsRefractionPinPluggedIn(*Material));
	EditorOnly->Refraction.UseConstant = false;
	{
		FMaterialUpdateScope Scope;
		CHECK(Scope.GetContext() == nullptr);
		Scope.AddMaterial(Material);
		Scope.AddMaterialInstance(Instance);
	}

	FRecordingHost Recording;
	SetEngineHost(&Recording);
	// A failed REQUIRE leaves the test early; the global must not keep pointing at Recording.
	ON_SCOPE_EXIT { SetEngineHost(nullptr); };
	CHECK(&GetEngineHost() == &Recording);
	{
		FMaterialUpdateScope Scope(EMaterialUpdateOptions::SyncWithRenderingThread, SP_PCD3D_SM6);
		CHECK(Recording.NumBegun == 1);
		CHECK(Recording.LastOptions == EMaterialUpdateOptions::SyncWithRenderingThread);
		CHECK(Recording.LastPlatform == SP_PCD3D_SM6);
		REQUIRE(Scope.GetContext() == Recording.GetFakeContext());

		Scope.AddMaterial(Material);
		Scope.AddMaterialInstance(Instance);
		// A callee that is handed the scope's context adds to the same update.
		GetEngineHost().AddMaterialInstanceToUpdate(*Scope.GetContext(), *Instance);
		CHECK(Recording.NumEnded == 0);
	}
	CHECK(Recording.NumEnded == 1);
	CHECK(Recording.AddedMaterials == TArray<UMaterial*>({ Material }));
	CHECK(Recording.AddedInstances == TArray<UMaterialInstance*>({ Instance, Instance }));
	CHECK(Recording.AddedTo == TArray<FMaterialUpdateContext*>({ Recording.GetFakeContext(), Recording.GetFakeContext(), Recording.GetFakeContext() }));

	{
		FMaterialUpdateScope DefaultScope;
		CHECK(Recording.LastOptions == EMaterialUpdateOptions::Default);
	}
	CHECK(Recording.NumEnded == 2);

	CHECK(GetEngineHost().IsPlayingSessionInEditor());
	CHECK(GetEngineHost().IsUserModulePackage(Material->GetPackage()) == TOptional<bool>(false));
	CHECK(GetEngineHost().HasMaterialOutputExpression(*Material, EMaterialOutputExpression::ThinTranslucent));
	CHECK_FALSE(GetEngineHost().HasMaterialOutputExpression(*Material, EMaterialOutputExpression::AbsorptionMedium));
	GetEngineHost().OnMaterialUsageFlagsChanged(*Material, 0);
	CHECK(Recording.NumUsageChanges == 1);
	GetEngineHost().PublishToRenderState(Owners);
	CHECK(Recording.Published == Owners);
	GetEngineHost().RedrawViewports();
	CHECK(Recording.NumRedraws == 1);

	// An edit that makes an aggregate contain itself clears the reference and tells the host which attribute it was.
	UMaterialAggregate* Aggregate = NewObject<UMaterialAggregate>(GetTransientPackage());
	FMaterialAggregateAttribute& SelfReference = Aggregate->Attributes.AddDefaulted_GetRef();
	SelfReference.Name = TEXT("Self");
	SelfReference.Type = EMaterialAggregateAttributeType::Aggregate;
	SelfReference.Aggregate = Aggregate;
	FPropertyChangedEvent AggregateEdit(FMaterialAggregateAttribute::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FMaterialAggregateAttribute, Aggregate)), EPropertyChangeType::ValueSet);
	Aggregate->PostEditChangeProperty(AggregateEdit);
	CHECK(SelfReference.Aggregate == nullptr);
	CHECK(Recording.ClearedAggregateAttributes == TArray<FName>({ TEXT("Self") }));

	// Uninstalling puts back the host that does nothing; an update already started still ends where it began.
	{
		FMaterialUpdateScope OpenScope;
		SetEngineHost(nullptr);
		CHECK(&GetEngineHost() == &NoHost);
	}
	CHECK(Recording.NumBegun == 3);
	CHECK(Recording.NumEnded == 3);
	{
		FMaterialUpdateScope Scope;
		CHECK(Scope.GetContext() == nullptr);
	}
	CHECK(Recording.NumBegun == 3);
}

// The function call, input and output expressions live in MaterialBuild but keep their Engine paths, which saved
// assets use. Without Engine, a material still finds the input of each property, function input names stay unique,
// and the editor hooks reach the host.
TEST_CASE("MaterialBuild::FunctionExpressions::PathsInputsAndHost", "[MaterialBuild][FunctionExpressions]")
{
	CHECK(UMaterialExpressionMaterialFunctionCall::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionMaterialFunctionCall"));
	CHECK(UMaterialExpressionFunctionInput::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionFunctionInput"));
	CHECK(UMaterialExpressionFunctionOutput::StaticClass()->GetPathName() == TEXT("/Script/Engine.MaterialExpressionFunctionOutput"));
	CHECK(FFunctionExpressionInput::StaticStruct()->GetPathName() == TEXT("/Script/Engine.FunctionExpressionInput"));
	CHECK(FFunctionExpressionOutput::StaticStruct()->GetPathName() == TEXT("/Script/Engine.FunctionExpressionOutput"));
	CHECK(StaticEnum<EFunctionInputType>()->GetPathName() == TEXT("/Script/Engine.EFunctionInputType"));
	CHECK(StaticEnum<EBlendInputRelevance>()->GetPathName() == TEXT("/Script/Engine.EBlendInputRelevance"));

	UMaterial* Material = NewObject<UMaterial>(GetTransientPackage());
	UMaterialEditorOnlyData* EditorOnlyData = Material->GetEditorOnlyData();
	REQUIRE(EditorOnlyData);
	CHECK(EditorOnlyData->GetExpressionInputForProperty(MP_BaseColor) == &EditorOnlyData->BaseColor);
	CHECK(EditorOnlyData->GetExpressionInputForProperty(MP_CustomData0) == &EditorOnlyData->ClearCoat);
	CHECK(EditorOnlyData->GetExpressionInputForProperty(MP_CustomizedUVs2) == &EditorOnlyData->CustomizedUVs[2]);
	CHECK(EditorOnlyData->GetExpressionInputForProperty(MP_MAX) == nullptr);

	UMaterialExpressionFunctionInput* FirstInput = NewObject<UMaterialExpressionFunctionInput>(Material);
	UMaterialExpressionFunctionInput* SameNameInput = NewObject<UMaterialExpressionFunctionInput>(Material);
	for (UMaterialExpressionFunctionInput* Input : { FirstInput, SameNameInput })
	{
		Input->Material = Material;
		EditorOnlyData->ExpressionCollection.AddExpression(Input);
	}
	SameNameInput->ValidateName();
	CHECK(SameNameInput->InputName == FName(TEXT("In"), 2));

	FRecordingHost Recording;
	SetEngineHost(&Recording);
	ON_SCOPE_EXIT { SetEngineHost(nullptr); };

	// Changing the called function changes the node's pins, so the node the editor shows is recreated.
	UMaterialExpressionMaterialFunctionCall* Call = NewObject<UMaterialExpressionMaterialFunctionCall>(Material);
	Call->Material = Material;
	CHECK_FALSE(Call->SetMaterialFunction(nullptr));
	CHECK(Recording.NumRecreatedNodes == 1);
	CHECK(Recording.NumPropertyWindowRebuilds == 0);

	// An edit to a function input can change which of its properties are shown, so the property windows are rebuilt.
	FPropertyChangedEvent DescriptionEdit(UMaterialExpressionFunctionInput::StaticClass()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(UMaterialExpressionFunctionInput, Description)), EPropertyChangeType::ValueSet);
	FirstInput->PostEditChangeProperty(DescriptionEdit);
	CHECK(Recording.NumPropertyWindowRebuilds == 1);
	CHECK(Recording.NumRecreatedNodes == 1);
}

} // namespace UE::MaterialBuild::Tests

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
