// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The material build's engine host: without one installed the build behaves as if no world renders materials and
// no editor is open; with one, updates and editor services reach it.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "Materials/IMaterialBuildEngineHost.h"
#include "Materials/Material.h"
#include "Materials/MaterialAggregate.h"
#include "Materials/MaterialInstanceConstant.h"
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
	virtual bool IsMaterialCacheExpressionNonUVDerived(const UMaterialExpression&, uint64&) const override { return false; }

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

} // namespace UE::MaterialBuild::Tests

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
