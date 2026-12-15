// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The editor steps of a material's load, which MaterialBuild runs in the cooker process without Engine: a saved material
// loading back through each step and its engine host fixups in order, the move of legacy data into the editor-only data,
// the cleanup and fixups before and after the material proxy update, the fixups that old archive versions record, and the
// build of the cached expression data. Also the sampler type fixup of a material function from an old archive.
//
// Not run here:
// - The refraction conversion, the relaxed runtime virtual texture checks and the half precision revert: they read the
//   versions of the material's linker, so they need a material saved by an older engine.
// - Cached expression data loaded from the package: only a cooked material loads it, and the flag that says so is protected.
// - Material layers linked to their parent: the layers expression is Engine's.
// - The wait for the rendering thread before cached expression data is replaced: it runs only with threaded rendering,
//   which these tests don't start.

#if WITH_LOW_LEVEL_TESTS && WITH_EDITOR

#include "Engine/Texture2D.h"
#include "MaterialCachedData.h"
#include "MaterialCookFixture.h"
#include "MaterialDomain.h"
#include "Materials/IMaterialBuildEngineHost.h"
#include "Materials/Material.h"
#include "Materials/MaterialEditorBuildData.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpressionComment.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialFunctionEditorOnlyData.h"
#include "Materials/MaterialFunctionInterfaceEditorEvents.h"
#include "Materials/MaterialInterfaceEditorEvents.h"
#include "Misc/Guid.h"
#include "Misc/ScopeExit.h"
#include "RenderUtils.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Templates/UnrealTemplate.h"
#include "TestHarness.h"
#include "UObject/ObjectVersion.h"
#include "UObject/Package.h"
#include "UObject/RenderingObjectVersion.h"
#include "UObject/UE5MainStreamObjectVersion.h"
#include "UObject/UE5ReleaseStreamObjectVersion.h"

namespace UE::Cook::Tests::MaterialEditorLoad
{
namespace
{

// Records the load fixups the editor steps hand to the engine host, and passes every call on to the host it replaces.
class FRecordingEngineHost final : public IMaterialBuildEngineHost
{
public:
	TArray<FString> Steps;
	// What FixFeatureLevelNodesForSM6 reports: whether it changed any node.
	bool bFixedFeatureLevelNodes = false;

	explicit FRecordingEngineHost(IMaterialBuildEngineHost& InInner)
		: Inner(InInner)
	{
	}

	virtual FMaterialUpdateContext* BeginMaterialUpdate(uint32 Options, EShaderPlatform ShaderPlatform) override { return Inner.BeginMaterialUpdate(Options, ShaderPlatform); }
	virtual void EndMaterialUpdate(FMaterialUpdateContext& Context) override { Inner.EndMaterialUpdate(Context); }
	virtual void AddMaterialToUpdate(FMaterialUpdateContext& Context, UMaterial& Material) override { Inner.AddMaterialToUpdate(Context, Material); }
	virtual void AddMaterialInstanceToUpdate(FMaterialUpdateContext& Context, UMaterialInstance& Instance) override { Inner.AddMaterialInstanceToUpdate(Context, Instance); }
	virtual bool IsPlayingSessionInEditor() const override { return Inner.IsPlayingSessionInEditor(); }
	virtual void ModifyMaterialGraph(UMaterial& Material) override { Inner.ModifyMaterialGraph(Material); }
	virtual void RebuildMaterialGraph(UMaterial& Material) override { Inner.RebuildMaterialGraph(Material); }
	virtual void MarkMaterialGraphPackageDirty(UMaterial& Material) override { Inner.MarkMaterialGraphPackageDirty(Material); }
	virtual void InitExpressions(UMaterial& Material) override
	{
		Steps.Add(TEXT("InitExpressions"));
		Inner.InitExpressions(Material);
	}
	virtual void RebuildMaterialInstanceEditors(UMaterial* BaseMaterial) override { Inner.RebuildMaterialInstanceEditors(BaseMaterial); }
	virtual bool CanGetReachableMaterialParameters() const override { return Inner.CanGetReachableMaterialParameters(); }
	virtual void GetReachableMaterialParameters(const UMaterial* BaseMaterial, UMaterialInstance& Instance, TArray<FMaterialParameterInfo>& OutParameters) override
	{
		Inner.GetReachableMaterialParameters(BaseMaterial, Instance, OutParameters);
	}
	virtual void OnMaterialUsageFlagsChanged(UMaterial& Material, int32 Usage) override { Inner.OnMaterialUsageFlagsChanged(Material, Usage); }
	virtual TOptional<bool> IsUserModulePackage(const UPackage* Package) const override { return Inner.IsUserModulePackage(Package); }
	virtual void FlushVirtualTextureCache() override { Inner.FlushVirtualTextureCache(); }
	virtual bool HasMaterialOutputExpression(const UMaterial& Material, EMaterialOutputExpression Output) const override { return Inner.HasMaterialOutputExpression(Material, Output); }
	virtual void PublishToRenderState(TArrayView<UMaterialInterface*> Owners) override { Inner.PublishToRenderState(Owners); }
	virtual void RedrawViewports() override { Inner.RedrawViewports(); }
	virtual void OnMaterialAggregateCycleCleared(const UMaterialAggregate& Aggregate, FName AttributeName) override { Inner.OnMaterialAggregateCycleCleared(Aggregate, AttributeName); }
	virtual void OnMeshPaintDefaultTextureCleared(const UMaterialExpressionTextureBase& Expression) override { Inner.OnMeshPaintDefaultTextureCleared(Expression); }
	virtual void OnNumericParameterDefaultChanged(UMaterialExpression& Expression, EMaterialParameterType Type, FName ParameterName, const UE::Shader::FValue& Value) override
	{
		Inner.OnNumericParameterDefaultChanged(Expression, Type, ParameterName, Value);
	}
	virtual void ReconstructExpressionGraphNode(UMaterialExpression& Expression) override { Inner.ReconstructExpressionGraphNode(Expression); }
	virtual void RecreateExpressionGraphNode(UMaterialExpression& Expression) override { Inner.RecreateExpressionGraphNode(Expression); }
	virtual void ForcePropertyWindowRebuild(UObject& Object) override { Inner.ForcePropertyWindowRebuild(Object); }
	virtual bool IsMaterialCacheExpressionNonUVDerived(const UMaterialExpression& Expression, uint64& UVChannelsUsedMask) const override
	{
		return Inner.IsMaterialCacheExpressionNonUVDerived(Expression, UVChannelsUsedMask);
	}
	virtual bool IsMaterialFunctionBoundary(const UMaterialExpression& Expression) const override { return Inner.IsMaterialFunctionBoundary(Expression); }
	virtual UTexture* GetDefaultTexture() const override { return Inner.GetDefaultTexture(); }
	virtual UTexture* GetMaterialExpressionDefaultTexture(EMaterialExpressionDefaultTexture Kind) override { return Inner.GetMaterialExpressionDefaultTexture(Kind); }
	virtual void LoadMaterialExpressionDefaultTextures() override { Inner.LoadMaterialExpressionDefaultTextures(); }
	virtual bool TranslateMaterialToHLSLLegacy(const FTranslateMaterialParams& Params, FMaterialCompilationOutput& OutCompilationOutput, TRefCountPtr<FSharedShaderCompilerEnvironment>& OutMaterialEnvironment, bool& bOutWasCacheHit) override
	{
		return Inner.TranslateMaterialToHLSLLegacy(Params, OutCompilationOutput, OutMaterialEnvironment, bOutWasCacheHit);
	}
	virtual void ReorderMaterialAttributeInputs(UMaterial& Material) override
	{
		Steps.Add(TEXT("ReorderMaterialAttributeInputs"));
		Inner.ReorderMaterialAttributeInputs(Material);
	}
	virtual void ApplyLegacyPostLoadFixups(UMaterial& Material, bool bNeedsDecalFix) override
	{
		Steps.Add(bNeedsDecalFix ? TEXT("ApplyLegacyPostLoadFixups(Decal)") : TEXT("ApplyLegacyPostLoadFixups"));
		Inner.ApplyLegacyPostLoadFixups(Material, bNeedsDecalFix);
	}
	virtual void ApplyPostPropagateFixups(UMaterial& Material) override
	{
		Steps.Add(TEXT("ApplyPostPropagateFixups"));
		Inner.ApplyPostPropagateFixups(Material);
	}
	virtual bool FixFeatureLevelNodesForSM6(TConstArrayView<TObjectPtr<UMaterialExpression>> Expressions) override
	{
		Steps.Add(TEXT("FixFeatureLevelNodesForSM6"));
		Inner.FixFeatureLevelNodesForSM6(Expressions);
		return bFixedFeatureLevelNodes;
	}
	virtual bool IsRefractionPinPluggedIn(UMaterial& Material) override
	{
		Steps.Add(TEXT("IsRefractionPinPluggedIn"));
		return Inner.IsRefractionPinPluggedIn(Material);
	}
	virtual void UpdateSubstratePropertyConnectedMask(UMaterialEditorOnlyData& EditorOnly, FMaterialCachedExpressionData& CachedExpressionData) override
	{
		Steps.Add(TEXT("UpdateSubstratePropertyConnectedMask"));
		Inner.UpdateSubstratePropertyConnectedMask(EditorOnly, CachedExpressionData);
	}

private:
	IMaterialBuildEngineHost& Inner;
};

UMaterialExpressionScalarParameter* NewScalarParameter(UMaterial& Material, const TCHAR* Name, float Value)
{
	UMaterialExpressionScalarParameter* Parameter = NewObject<UMaterialExpressionScalarParameter>(&Material, Name);
	Parameter->ParameterName = Name;
	Parameter->DefaultValue = Value;
	Parameter->ExpressionGUID = FGuid::NewGuid();
	Parameter->Material = &Material;
	return Parameter;
}

int32 FindScalar(const FMaterialCachedExpressionData& CachedData, const TCHAR* Name)
{
	const FSetElementId Id = CachedData.GetParameterTypeEntry(EMaterialParameterType::Scalar).ParameterInfoSet.FindId(FMaterialParameterInfo(Name));
	return Id.IsValidId() ? Id.AsInteger() : INDEX_NONE;
}

// The state id a load conversion gives a material: its state id combined with the conversion's own guid.
FGuid Mutated(const FGuid& StateId, const FGuid& ConversionGuid)
{
	return FGuid(StateId.A ^ ConversionGuid.A, StateId.B ^ ConversionGuid.B, StateId.C ^ ConversionGuid.C, StateId.D ^ ConversionGuid.D);
}

// Runs the editor serialize of a load from an archive of the given engine version, and of the first UE5 main stream
// version if bFirstMainStreamVersion: the load records the fixups those versions call for.
void SerializeEditorFrom(FMaterialInterfaceEditorEvents& Events, int32 UE4Version, bool bFirstMainStreamVersion = false)
{
	TArray<uint8> Empty;
	FMemoryReader Reader(Empty);
	Reader.SetUEVer(FPackageFileVersion::CreateUE4Version(UE4Version));
	if (bFirstMainStreamVersion)
	{
		Reader.SetCustomVersion(FUE5MainStreamObjectVersion::GUID, FUE5MainStreamObjectVersion::BeforeCustomVersionWasAdded, TEXT("UE5MainStream"));
	}
	Events.SerializeEditor(Reader);
}

// Runs the editor-only serialize of a load from an archive of the first rendering object version.
void SerializeEditorOnlyFromFirstRenderingVersion(FMaterialInterfaceEditorEvents& Events)
{
	TArray<uint8> Empty;
	FMemoryReader Reader(Empty);
	Reader.SetCustomVersion(FRenderingObjectVersion::GUID, FRenderingObjectVersion::BeforeCustomVersionWasAdded, TEXT("RenderingObject"));
	Events.SerializeEditorOnly(Reader);
}

} // namespace

TEST_CASE("RenderCooker::MaterialEditorLoad::A material loads through MaterialBuild's editor steps", "[RenderCooker][Materials]")
{
	FMaterialCookFixture Fixture;
	UPackage* Package = Fixture.NewPackage(TEXT("M_EditorLoad"));
	UMaterial* Material = Fixture.NewAsset<UMaterial>(*Package, TEXT("M_EditorLoad"));
	REQUIRE(Material);
	UMaterialEditorOnlyData* EditorOnly = Material->GetEditorOnlyData();
	REQUIRE(EditorOnly);
	FMaterialInterfaceEditorEvents& Events = Material->GetPartial<FMaterialInterfaceEditorEvents>();

	FRecordingEngineHost Host(UE::MaterialBuild::GetEngineHost());
	UE::MaterialBuild::SetEngineHost(&Host);
	// A failed REQUIRE leaves the test early; the global must not keep pointing at Host.
	ON_SCOPE_EXIT { UE::MaterialBuild::SetEngineHost(nullptr); };

	// The Substrate connected mask is updated with each build of the cached expression data where Substrate is on.
	const TArray<FString> SubstrateStep = Substrate::IsSubstrateEnabled() ? TArray<FString>{ TEXT("UpdateSubstratePropertyConnectedMask") } : TArray<FString>{};

	SECTION("A saved material loads through each editor step and its engine host fixups, in order")
	{
		// A parameter wired into base color, an expression whose class went missing, and the referenced texture guids and
		// assumed opaque flag the load reads back.
		UMaterialExpressionScalarParameter* Brightness = NewScalarParameter(*Material, TEXT("Brightness"), 3.0f);
		EditorOnly->ExpressionCollection.Expressions = { Brightness, nullptr };
		EditorOnly->BaseColor.Connect(0, Brightness);
		const FGuid TextureGuid = FGuid::NewGuid();
		Material->GetPartial<FMaterialBuildData>().ReferencedTextureGuids = { TextureGuid };
		Material->bCanMaskedBeAssumedOpaque = true;
		Material->FloatPrecisionMode = EMaterialFloatPrecisionMode::MFPM_Half;

		Host.Steps.Reset();
		UMaterial* Loaded = Fixture.SaveAndReload<UMaterial>(*Package, TEXT("M_EditorLoad"));
		REQUIRE(Loaded);

		// Before the proxy update: the attribute inputs, then the legacy fixups; after it, the cached expression data build,
		// then the fixups that need it. An archive of this engine calls for none of the version fixups.
		TArray<FString> ExpectedSteps = { TEXT("ReorderMaterialAttributeInputs"), TEXT("ApplyLegacyPostLoadFixups") };
		ExpectedSteps.Append(SubstrateStep);
		ExpectedSteps.Add(TEXT("ApplyPostPropagateFixups"));
		CHECK(Host.Steps == ExpectedSteps);

		// The expression whose class went missing is dropped; the parameter is post loaded and analyzed.
		const UMaterialEditorOnlyData* LoadedEditorOnly = Loaded->GetEditorOnlyData();
		REQUIRE(LoadedEditorOnly);
		REQUIRE(LoadedEditorOnly->ExpressionCollection.Expressions.Num() == 1);
		const UMaterialExpression* LoadedBrightness = LoadedEditorOnly->ExpressionCollection.Expressions[0];
		REQUIRE(LoadedBrightness);
		CHECK(LoadedBrightness->Material == Loaded);
		const FMaterialCachedExpressionData& CachedData = Loaded->GetCachedExpressionData();
		REQUIRE(CachedData.EditorOnlyData);
		CHECK(LoadedEditorOnly->CachedExpressionData == CachedData.EditorOnlyData);
		CHECK(CachedData.IsPropertyConnected(MP_BaseColor));
		const int32 BrightnessIndex = FindScalar(CachedData, TEXT("Brightness"));
		REQUIRE(BrightnessIndex != INDEX_NONE);
		CHECK(CachedData.ScalarValues[BrightnessIndex] == 3.0f);

		// The lighting guid chain leads with the saved texture guids, then the material's state.
		TArray<FGuid> WithTextures;
		Loaded->GetLightingGuidChain(true, WithTextures);
		REQUIRE(WithTextures.Num() >= 2);
		CHECK(WithTextures[0] == TextureGuid);
		CHECK(WithTextures[1] == Loaded->StateId);
		TArray<FGuid> WithoutTextures;
		Loaded->GetLightingGuidChain(false, WithoutTextures);
		REQUIRE(!WithoutTextures.IsEmpty());
		CHECK(WithoutTextures[0] == Loaded->StateId);
		CHECK(!WithoutTextures.Contains(TextureGuid));

		// The load records the assumed opaque flag. A material saved by the current engine keeps Half precision and doesn't
		// relax the runtime virtual texture checks.
		CHECK(Loaded->GetPartial<FMaterialBuildData>().bCanMaskedBeAssumedOpaqueWasSet);
		CHECK(Loaded->FloatPrecisionMode == EMaterialFloatPrecisionMode::MFPM_Half);
		CHECK(!Loaded->bRelaxRuntimeVirtualTextureRestrictionsForOldContent);

		// The referenced texture guids are appended to what the caller has.
		const FGuid CallerGuid = FGuid::NewGuid();
		TArray<FGuid> Appended = { CallerGuid };
		Loaded->GetPartial<FMaterialInterfaceEditorEvents>().AppendReferencedTextureGuids(Appended);
		CHECK(Appended == TArray<FGuid>{ CallerGuid, TextureGuid });
	}

	SECTION("Legacy inputs, expressions, comments and groups move into the editor-only data")
	{
		UMaterialExpressionScalarParameter* Legacy = NewScalarParameter(*Material, TEXT("Legacy"), 0.5f);
		UMaterialExpressionComment* Comment = NewObject<UMaterialExpressionComment>(Material, TEXT("Comment"));
		FMaterialLegacyBuildData& LegacyData = Material->GetPartial<FMaterialLegacyBuildData>();

		// Each connected legacy input names its own expression, so an input that lands on another's twin shows.
		TArray<TPair<FExpressionInput*, FExpressionInput*>> ConnectedInputs = {
			{ &LegacyData.BaseColor_DEPRECATED, &EditorOnly->BaseColor },
			{ &LegacyData.Metallic_DEPRECATED, &EditorOnly->Metallic },
			{ &LegacyData.Anisotropy_DEPRECATED, &EditorOnly->Anisotropy },
			{ &LegacyData.Normal_DEPRECATED, &EditorOnly->Normal },
			{ &LegacyData.Tangent_DEPRECATED, &EditorOnly->Tangent },
			{ &LegacyData.EmissiveColor_DEPRECATED, &EditorOnly->EmissiveColor },
			{ &LegacyData.Opacity_DEPRECATED, &EditorOnly->Opacity },
			{ &LegacyData.OpacityMask_DEPRECATED, &EditorOnly->OpacityMask },
			{ &LegacyData.WorldPositionOffset_DEPRECATED, &EditorOnly->WorldPositionOffset },
			{ &LegacyData.SubsurfaceColor_DEPRECATED, &EditorOnly->SubsurfaceColor },
			{ &LegacyData.ClearCoat_DEPRECATED, &EditorOnly->ClearCoat },
			{ &LegacyData.ClearCoatRoughness_DEPRECATED, &EditorOnly->ClearCoatRoughness },
			{ &LegacyData.AmbientOcclusion_DEPRECATED, &EditorOnly->AmbientOcclusion },
			{ &LegacyData.Refraction_DEPRECATED, &EditorOnly->Refraction },
			{ &LegacyData.MaterialAttributes_DEPRECATED, &EditorOnly->MaterialAttributes },
			{ &LegacyData.PixelDepthOffset_DEPRECATED, &EditorOnly->PixelDepthOffset },
			{ &LegacyData.ShadingModelFromMaterialExpression_DEPRECATED, &EditorOnly->ShadingModelFromMaterialExpression },
			{ &LegacyData.FrontMaterial_DEPRECATED, &EditorOnly->FrontMaterial },
		};
		for (int32 UVIndex = 0; UVIndex < 8; ++UVIndex)
		{
			ConnectedInputs.Add({ &LegacyData.CustomizedUVs_DEPRECATED[UVIndex], &EditorOnly->CustomizedUVs[UVIndex] });
		}
		TArray<UMaterialExpressionScalarParameter*> InputExpressions;
		for (int32 Index = 0; Index < ConnectedInputs.Num(); ++Index)
		{
			InputExpressions.Add(NewScalarParameter(*Material, *FString::Printf(TEXT("Input%d"), Index), float(Index)));
			ConnectedInputs[Index].Key->Connect(0, InputExpressions[Index]);
		}
		LegacyData.Roughness_DEPRECATED.UseConstant = true;
		LegacyData.Roughness_DEPRECATED.Constant = 0.25f;
		LegacyData.Expressions_DEPRECATED = { Legacy };
		LegacyData.EditorComments_DEPRECATED = { Comment };
		FParameterGroupData& Group = LegacyData.ParameterGroupData_DEPRECATED.AddDefaulted_GetRef();
		Group.GroupName = TEXT("Surface");
		Group.GroupSortPriority = 4;
		// A legacy input that is neither connected nor constant leaves the editor-only input as it is.
		EditorOnly->Specular.UseConstant = true;
		EditorOnly->Specular.Constant = 0.75f;
		Material->bRelaxRuntimeVirtualTextureRestrictionsForOldContent = true;

		Host.Steps.Reset();
		Events.PostLoadEditorOnlyPre();

		for (int32 Index = 0; Index < ConnectedInputs.Num(); ++Index)
		{
			INFO("Input " << Index);
			CHECK(ConnectedInputs[Index].Value->Expression == InputExpressions[Index]);
		}
		CHECK(EditorOnly->Roughness.UseConstant);
		CHECK(EditorOnly->Roughness.Constant == 0.25f);
		CHECK(EditorOnly->Specular.UseConstant);
		CHECK(EditorOnly->Specular.Constant == 0.75f);
		// A material without a linker counts as saved by the current engine, whose content gets the full checks.
		CHECK(!Material->bRelaxRuntimeVirtualTextureRestrictionsForOldContent);
		CHECK(EditorOnly->ExpressionCollection.Expressions == TArray<TObjectPtr<UMaterialExpression>>{ Legacy });
		CHECK(EditorOnly->ExpressionCollection.EditorComments == TArray<TObjectPtr<UMaterialExpressionComment>>{ Comment });
		REQUIRE(EditorOnly->ParameterGroupData.Num() == 1);
		CHECK(EditorOnly->ParameterGroupData[0].GroupName == TEXT("Surface"));
		CHECK(EditorOnly->ParameterGroupData[0].GroupSortPriority == 4);
		CHECK(LegacyData.Expressions_DEPRECATED.IsEmpty());
		CHECK(LegacyData.EditorComments_DEPRECATED.IsEmpty());
		CHECK(LegacyData.ParameterGroupData_DEPRECATED.IsEmpty());
		CHECK(Host.Steps == TArray<FString>{ TEXT("ReorderMaterialAttributeInputs") });
	}

	SECTION("Before the proxy update, missing expressions are dropped and a material without a state gets one")
	{
		UMaterialExpressionScalarParameter* Kept = NewScalarParameter(*Material, TEXT("Kept"), 1.0f);
		const FGuid StateId = FGuid::NewGuid();
		Material->StateId = StateId;
		Material->bCanMaskedBeAssumedOpaque = false;
		Material->GetPartial<FMaterialBuildData>().bCanMaskedBeAssumedOpaqueWasSet = true;

		// Nothing to drop: the state stays.
		EditorOnly->ExpressionCollection.Expressions = { Kept };
		Host.Steps.Reset();
		Events.PostLoadEditorPrePropagate();
		CHECK(Material->StateId == StateId);
		CHECK(!Material->GetPartial<FMaterialBuildData>().bCanMaskedBeAssumedOpaqueWasSet);
		CHECK(Host.Steps == TArray<FString>{ TEXT("ApplyLegacyPostLoadFixups") });

		// In the editor, dropping expressions converts the state with a fixed guid, the same in every session.
		const FGuid RemovedNullExpressionsGuid(0x7E03AE12, 0x94C64B51, 0xB3F29DA7, 0x5C18D064);
		{
			TGuardValue<bool> InEditor(GIsEditor, true);
			EditorOnly->ExpressionCollection.Expressions = { nullptr, Kept, nullptr };
			Events.PostLoadEditorPrePropagate();
		}
		CHECK(EditorOnly->ExpressionCollection.Expressions == TArray<TObjectPtr<UMaterialExpression>>{ Kept });
		CHECK(Material->StateId == Mutated(StateId, RemovedNullExpressionsGuid));

		// Outside the editor the state stays; a material without one gets a new one.
		{
			TGuardValue<bool> NotInEditor(GIsEditor, false);
			Material->StateId = StateId;
			EditorOnly->ExpressionCollection.Expressions = { Kept, nullptr };
			Events.PostLoadEditorPrePropagate();
			CHECK(Material->StateId == StateId);
			Material->StateId = FGuid();
			Events.PostLoadEditorPrePropagate();
			CHECK(Material->StateId.IsValid());
		}
		CHECK(EditorOnly->ExpressionCollection.Expressions == TArray<TObjectPtr<UMaterialExpression>>{ Kept });
	}

	SECTION("An old archive records the fixups that later load steps apply, once")
	{
		// The first UE5 main stream version predates the decal blend mode removal and the SM6 feature level node fix. A
		// material of another domain needs no decal fix.
		const FGuid StateId = Material->StateId;
		SerializeEditorFrom(Events, VER_UE4_AUTOMATIC_VERSION, true);
		Host.Steps.Reset();
		Events.PostLoadEditorPrePropagate();
		CHECK(Host.Steps == TArray<FString>{ TEXT("ApplyLegacyPostLoadFixups") });
		Material->MaterialDomain = MD_DeferredDecal;
		SerializeEditorFrom(Events, VER_UE4_AUTOMATIC_VERSION, true);
		Host.Steps.Reset();
		Events.PostLoadEditorPrePropagate();
		Events.PostLoadEditorPrePropagate();
		CHECK(Host.Steps == TArray<FString>{ TEXT("ApplyLegacyPostLoadFixups(Decal)"), TEXT("ApplyLegacyPostLoadFixups") });

		// A node fix that changes nothing keeps the state; one that changes nodes converts it.
		Host.Steps.Reset();
		Events.PostLoadEditorPostCollections();
		CHECK(Host.Steps == TArray<FString>{ TEXT("FixFeatureLevelNodesForSM6") });
		CHECK(Material->StateId == StateId);
		Material->MaterialDomain = MD_Surface;
		SerializeEditorFrom(Events, VER_UE4_AUTOMATIC_VERSION, true);
		Host.bFixedFeatureLevelNodes = true;
		Events.PostLoadEditorPostCollections();
		Events.PostLoadEditorPostCollections();
		CHECK(Material->StateId == Mutated(StateId, FGuid(TEXT("FC75DED7-2FB3-463B-B56C-8295871A340C"))));

		// An archive of the current versions records neither.
		SerializeEditorFrom(Events, VER_UE4_AUTOMATIC_VERSION);
		Host.Steps.Reset();
		Events.PostLoadEditorPrePropagate();
		Events.PostLoadEditorPostCollections();
		CHECK(Host.Steps == TArray<FString>{ TEXT("ApplyLegacyPostLoadFixups") });
	}

	SECTION("An archive from before the linear color sampler types fixes the sampler types of texture samples, once")
	{
		// A normal map and an sRGB grayscale texture, both sampled as color, and a sample with no texture and an external sampler.
		UTexture2D* NormalMap = NewObject<UTexture2D>(Package, TEXT("T_Normal"));
		NormalMap->CompressionSettings = TC_Normalmap;
		NormalMap->SRGB = false;
		UTexture2D* Grayscale = NewObject<UTexture2D>(Package, TEXT("T_Grayscale"));
		Grayscale->CompressionSettings = TC_Grayscale;
		Grayscale->SRGB = true;
		UMaterialExpressionTextureSample* NormalSample = NewObject<UMaterialExpressionTextureSample>(Material, TEXT("NormalSample"));
		NormalSample->Texture = NormalMap;
		UMaterialExpressionTextureSample* GrayscaleSample = NewObject<UMaterialExpressionTextureSample>(Material, TEXT("GrayscaleSample"));
		GrayscaleSample->Texture = Grayscale;
		UMaterialExpressionTextureSample* EmptySample = NewObject<UMaterialExpressionTextureSample>(Material, TEXT("EmptySample"));
		EditorOnly->ExpressionCollection.Expressions = { NormalSample, GrayscaleSample, EmptySample };
		const auto SampleAsColor = [&]()
		{
			NormalSample->SamplerType = SAMPLERTYPE_Color;
			GrayscaleSample->SamplerType = SAMPLERTYPE_Color;
			EmptySample->SamplerType = SAMPLERTYPE_External;
		};

		// An archive of the current versions keeps the sampler types.
		SampleAsColor();
		SerializeEditorFrom(Events, VER_UE4_AUTOMATIC_VERSION);
		Events.PostLoadEditorPrePropagate();
		CHECK(NormalSample->SamplerType == SAMPLERTYPE_Color);
		CHECK(GrayscaleSample->SamplerType == SAMPLERTYPE_Color);

		// An older one sets them from the textures, with no engine host step; the sample with no texture keeps its type.
		SerializeEditorFrom(Events, VER_UE4_ADD_LINEAR_COLOR_SAMPLER - 1);
		Host.Steps.Reset();
		Events.PostLoadEditorPrePropagate();
		CHECK(Host.Steps == TArray<FString>{ TEXT("ApplyLegacyPostLoadFixups") });
		CHECK(NormalSample->SamplerType == SAMPLERTYPE_Normal);
		CHECK(GrayscaleSample->SamplerType == SAMPLERTYPE_Grayscale);
		CHECK(EmptySample->SamplerType == SAMPLERTYPE_External);

		// The fixup is recorded for one load only.
		SampleAsColor();
		Events.PostLoadEditorPrePropagate();
		CHECK(NormalSample->SamplerType == SAMPLERTYPE_Color);
		CHECK(GrayscaleSample->SamplerType == SAMPLERTYPE_Color);
	}

	SECTION("An old archive flips the editor positions of expressions and comments")
	{
		UMaterialExpressionScalarParameter* Node = NewScalarParameter(*Material, TEXT("Node"), 1.0f);
		UMaterialExpressionComment* Comment = NewObject<UMaterialExpressionComment>(Material, TEXT("Comment"));
		EditorOnly->ExpressionCollection.Expressions = { Node };
		EditorOnly->ExpressionCollection.EditorComments = { Comment };
		FMaterialBuildData& BuildData = Material->GetPartial<FMaterialBuildData>();
		const auto Place = [&]()
		{
			BuildData.EditorX = 40;
			Node->MaterialExpressionEditorX = 100;
			Node->MaterialExpressionEditorY = 80;
			Comment->MaterialExpressionEditorX = 200;
			Comment->MaterialExpressionEditorY = 40;
			Comment->SizeX = 100;
			Comment->SizeY = 60;
		};

		// Before the coordinate flip: mirrored and scaled for the larger nodes.
		Place();
		SerializeEditorFrom(Events, VER_UE4_FLIP_MATERIAL_COORDS - 1);
		Events.PostLoadEditorPrePropagate();
		Events.PostLoadEditorPostCollections();
		CHECK(BuildData.EditorX == -40);
		CHECK(Node->MaterialExpressionEditorX == -125);
		CHECK(Node->MaterialExpressionEditorY == 100);
		CHECK(Comment->MaterialExpressionEditorX == -375);
		CHECK(Comment->MaterialExpressionEditorY == 50);
		CHECK(Comment->SizeX == 125);
		CHECK(Comment->SizeY == 75);

		// Before the coordinate fix: mirrored only where most inputs sit right of the root, and comments shifted left.
		Place();
		EditorOnly->BaseColor.Connect(0, Node);
		SerializeEditorFrom(Events, VER_UE4_FIX_MATERIAL_COORDS - 1);
		Events.PostLoadEditorPrePropagate();
		Events.PostLoadEditorPostCollections();
		CHECK(BuildData.EditorX == -40);
		CHECK(Node->MaterialExpressionEditorX == -100);
		CHECK(Comment->MaterialExpressionEditorX == -300 - 20);
		Place();
		Node->MaterialExpressionEditorX = 0;
		SerializeEditorFrom(Events, VER_UE4_FIX_MATERIAL_COORDS - 1);
		Events.PostLoadEditorPrePropagate();
		Events.PostLoadEditorPostCollections();
		CHECK(BuildData.EditorX == 40);
		CHECK(Node->MaterialExpressionEditorX == 0);
		CHECK(Comment->MaterialExpressionEditorX == 180);

		// Before the comment fix: comments shifted left only.
		Place();
		SerializeEditorFrom(Events, VER_UE4_FIX_MATERIAL_COMMENTS - 1);
		Events.PostLoadEditorPrePropagate();
		Events.PostLoadEditorPostCollections();
		CHECK(Node->MaterialExpressionEditorX == 100);
		CHECK(Comment->MaterialExpressionEditorX == 180);

		// The flags are cleared: another pass moves nothing.
		Events.PostLoadEditorPostCollections();
		CHECK(Comment->MaterialExpressionEditorX == 180);
	}

	SECTION("A volume material from before RGB extinction moves its opacity to subsurface color")
	{
		UMaterialExpressionScalarParameter* Extinction = NewScalarParameter(*Material, TEXT("Extinction"), 1.0f);
		FMaterialLegacyBuildData& LegacyData = Material->GetPartial<FMaterialLegacyBuildData>();
		LegacyData.Opacity_DEPRECATED.Connect(0, Extinction);
		const FGuid StateId = Material->StateId;
		const FGuid ConvertedStateId = Mutated(StateId, FGuid(TEXT("2768E88D-9B58-4C53-9CB9-75696D1DF0CD")));

		// Only a volume material converts.
		SerializeEditorOnlyFromFirstRenderingVersion(Events);
		CHECK(LegacyData.Opacity_DEPRECATED.Expression == Extinction);
		CHECK(Material->StateId == StateId);

		// An archive of the current version doesn't convert.
		Material->MaterialDomain = MD_Volume;
		{
			TArray<uint8> Empty;
			FMemoryReader Reader(Empty);
			Events.SerializeEditorOnly(Reader);
		}
		CHECK(LegacyData.Opacity_DEPRECATED.Expression == Extinction);
		CHECK(Material->StateId == StateId);

		SerializeEditorOnlyFromFirstRenderingVersion(Events);
		CHECK(LegacyData.SubsurfaceColor_DEPRECATED.Expression == Extinction);
		CHECK(LegacyData.Opacity_DEPRECATED.Expression == nullptr);
		CHECK(Material->StateId == ConvertedStateId);

		// An unconnected opacity has nothing to move.
		SerializeEditorOnlyFromFirstRenderingVersion(Events);
		CHECK(Material->StateId == ConvertedStateId);
	}

	SECTION("Cached expression data saved with an old material is skipped")
	{
		// Saved between the material and the material interface cached data versions: a flag says whether data follows.
		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes);
		Writer.SetCustomVersion(FUE5MainStreamObjectVersion::GUID, FUE5MainStreamObjectVersion::MaterialSavedCachedData, TEXT("UE5MainStream"));
		Writer.SetCustomVersion(FUE5ReleaseStreamObjectVersion::GUID, FUE5ReleaseStreamObjectVersion::MaterialInterfaceSavedCachedData - 1, TEXT("UE5ReleaseStream"));
		bool bSavedData = true;
		Writer << bSavedData;
		FMaterialCachedExpressionData SavedData;
		UScriptStruct* Struct = FMaterialCachedExpressionData::StaticStruct();
		Struct->SerializeTaggedProperties(Writer, (uint8*)&SavedData, Struct, nullptr);
		const int64 FlagAndData = Bytes.Num();

		FMemoryReader Reader(Bytes);
		Reader.SetCustomVersions(Writer.GetCustomVersions());
		Events.SerializeEditor(Reader);
		CHECK(Reader.Tell() == FlagAndData);
		CHECK(!Reader.IsError());

		// A material whose property said data follows skips it as well, and the property is reset.
		TArray<uint8> DataOnly;
		FMemoryWriter DataWriter(DataOnly);
		Struct->SerializeTaggedProperties(DataWriter, (uint8*)&SavedData, Struct, nullptr);
		FMaterialBuildData& BuildData = Material->GetPartial<FMaterialBuildData>();
		BuildData.bSavedCachedExpressionData_DEPRECATED = true;
		FMemoryReader DataReader(DataOnly);
		Events.SerializeEditor(DataReader);
		CHECK(DataReader.Tell() == DataOnly.Num());
		CHECK(!BuildData.bSavedCachedExpressionData_DEPRECATED);
		// The first archive's main stream version predates the node fixup; take it so it doesn't outlive the section.
		Events.PostLoadEditorPrePropagate();
		Events.PostLoadEditorPostCollections();
	}

	SECTION("The expressions are post loaded before the steps that read them")
	{
		UMaterialExpressionScalarParameter* Pending = NewScalarParameter(*Material, TEXT("Pending"), 1.0f);
		Pending->SetFlags(RF_NeedPostLoad);
		EditorOnly->ExpressionCollection.Expressions = { nullptr, Pending };
		Events.PostLoadEditorOnlyExpressions();
		CHECK(!Pending->HasAnyFlags(RF_NeedPostLoad));
	}

	SECTION("After the proxy update, a material without expressions has them made, and a cooked one only relinks its calls")
	{
		REQUIRE(EditorOnly->ExpressionCollection.Expressions.IsEmpty());
		Host.Steps.Reset();
		Events.PostLoadEditorPostPropagate();
		TArray<FString> ExpectedSteps = { TEXT("InitExpressions") };
		ExpectedSteps.Append(SubstrateStep);
		ExpectedSteps.Add(TEXT("ApplyPostPropagateFixups"));
		CHECK(Host.Steps == ExpectedSteps);
		const FMaterialCachedExpressionData* BuiltData = &Material->GetCachedExpressionData();
		REQUIRE(BuiltData->EditorOnlyData);
		CHECK(EditorOnly->CachedExpressionData == BuiltData->EditorOnlyData);

		// A material cooked for the editor keeps the cached expression data it has; a call of a function that is gone loses
		// its outputs.
		UMaterialExpressionMaterialFunctionCall* Call = NewObject<UMaterialExpressionMaterialFunctionCall>(Material, TEXT("Call"));
		Call->Material = Material;
		Call->FunctionOutputs.AddDefaulted();
		EditorOnly->ExpressionCollection.Expressions = { Call };
		Package->bIsCookedForEditor = true;
		ON_SCOPE_EXIT { Package->bIsCookedForEditor = false; };

		Host.Steps.Reset();
		Events.PostLoadEditorPostPropagate();
		CHECK(Host.Steps == TArray<FString>{ TEXT("ApplyPostPropagateFixups") });
		CHECK(&Material->GetCachedExpressionData() == BuiltData);
		CHECK(Call->FunctionOutputs.IsEmpty());

		// A cooked material without expressions doesn't have them made.
		EditorOnly->ExpressionCollection.Expressions.Reset();
		Host.Steps.Reset();
		Events.PostLoadEditorPostPropagate();
		CHECK(Host.Steps == TArray<FString>{ TEXT("ApplyPostPropagateFixups") });
	}

	SECTION("After the parameter collections load, content of this engine needs no conversion")
	{
		EditorOnly->Refraction.UseConstant = true;
		EditorOnly->Refraction.Constant = 1.5f;
		const ERefractionMode RefractionMethod = Material->RefractionMethod;
		const FGuid StateId = Material->StateId;

		Host.Steps.Reset();
		Events.PostLoadEditorPostCollections();
		CHECK(Host.Steps.IsEmpty());
		CHECK(Material->RefractionMethod == RefractionMethod);
		CHECK(Material->StateId == StateId);
	}

	SECTION("The cached expression data is rebuilt from the graph, analyzed on its own and validated")
	{
		UMaterialExpressionScalarParameter* Roughness = NewScalarParameter(*Material, TEXT("Roughness"), 0.4f);
		EditorOnly->ExpressionCollection.Expressions = { Roughness };
		EditorOnly->Roughness.Connect(0, Roughness);

		Host.Steps.Reset();
		Events.UpdateCachedExpressionData();
		CHECK(Host.Steps == SubstrateStep);
		const FMaterialCachedExpressionData& First = Material->GetCachedExpressionData();
		REQUIRE(First.EditorOnlyData);
		CHECK(First.IsPropertyConnected(MP_Roughness));
		CHECK(FindScalar(First, TEXT("Roughness")) != INDEX_NONE);
		CHECK(EditorOnly->CachedExpressionData == First.EditorOnlyData);

		// A second build replaces the data, and the editor-only data follows it.
		Roughness->ParameterName = TEXT("RenamedRoughness");
		Events.UpdateCachedExpressionData();
		const FMaterialCachedExpressionData& Second = Material->GetCachedExpressionData();
		REQUIRE(Second.EditorOnlyData);
		CHECK(EditorOnly->CachedExpressionData == Second.EditorOnlyData);
		CHECK(FindScalar(Second, TEXT("Roughness")) == INDEX_NONE);
		CHECK(FindScalar(Second, TEXT("RenamedRoughness")) != INDEX_NONE);

		// The analysis on its own fills data the caller owns, and the check keeps the include files that exist.
		FMaterialCachedExpressionData Analyzed;
		Events.AnalyzeCachedExpressionData(Analyzed, nullptr);
		CHECK(Analyzed.IsPropertyConnected(MP_Roughness));
		CHECK(FindScalar(Analyzed, TEXT("RenamedRoughness")) != INDEX_NONE);
		REQUIRE(Analyzed.EditorOnlyData);
		Analyzed.EditorOnlyData->ExpressionIncludeFilePaths.Add(TEXT("/Engine/Private/MaterialEditorLoadTestsMissing.ush"));
		Analyzed.EditorOnlyData->ExpressionIncludeFilePaths.Add(TEXT("/Engine/Private/Common.ush"));
		Events.ValidateCachedExpressionData(Analyzed);
		CHECK(Analyzed.EditorOnlyData->ExpressionIncludeFilePaths.Array() == TArray<FString>{ TEXT("/Engine/Private/Common.ush") });
	}
}

TEST_CASE("RenderCooker::MaterialEditorLoad::A material function from before the linear color sampler types fixes the sampler types of its texture samples, once", "[RenderCooker][Materials]")
{
	FMaterialCookFixture Fixture;
	UPackage* Package = Fixture.NewPackage(TEXT("MF_EditorLoad"));
	UMaterialFunction* Function = Fixture.NewAsset<UMaterialFunction>(*Package, TEXT("MF_EditorLoad"));
	REQUIRE(Function);
	UMaterialFunctionEditorOnlyData* EditorOnly = Function->GetEditorOnlyData();
	REQUIRE(EditorOnly);
	FMaterialFunctionInterfaceEditorEvents& Events = Function->GetPartial<FMaterialFunctionInterfaceEditorEvents>();

	// A linear masks texture and a linear grayscale one, both sampled as color.
	UTexture2D* Masks = NewObject<UTexture2D>(Package, TEXT("T_Masks"));
	Masks->CompressionSettings = TC_Masks;
	Masks->SRGB = false;
	UTexture2D* Grayscale = NewObject<UTexture2D>(Package, TEXT("T_LinearGrayscale"));
	Grayscale->CompressionSettings = TC_Grayscale;
	Grayscale->SRGB = false;
	UMaterialExpressionTextureSample* MasksSample = NewObject<UMaterialExpressionTextureSample>(Function, TEXT("MasksSample"));
	MasksSample->Texture = Masks;
	UMaterialExpressionTextureSample* GrayscaleSample = NewObject<UMaterialExpressionTextureSample>(Function, TEXT("GrayscaleSample"));
	GrayscaleSample->Texture = Grayscale;
	EditorOnly->ExpressionCollection.Expressions = { MasksSample, GrayscaleSample };
	const auto SampleAsColor = [&]()
	{
		MasksSample->SamplerType = SAMPLERTYPE_Color;
		GrayscaleSample->SamplerType = SAMPLERTYPE_Color;
	};
	const auto SerializeFrom = [&](int32 UE4Version)
	{
		TArray<uint8> Empty;
		FMemoryReader Reader(Empty);
		Reader.SetUEVer(FPackageFileVersion::CreateUE4Version(UE4Version));
		Events.SerializeEditor(Reader);
	};

	// An archive of the current versions keeps the sampler types.
	SampleAsColor();
	SerializeFrom(VER_UE4_AUTOMATIC_VERSION);
	Events.PostLoadEditorOnly();
	CHECK(MasksSample->SamplerType == SAMPLERTYPE_Color);
	CHECK(GrayscaleSample->SamplerType == SAMPLERTYPE_Color);

	// An older one sets them from the textures.
	SerializeFrom(VER_UE4_ADD_LINEAR_COLOR_SAMPLER - 1);
	Events.PostLoadEditorOnly();
	CHECK(MasksSample->SamplerType == SAMPLERTYPE_Masks);
	CHECK(GrayscaleSample->SamplerType == SAMPLERTYPE_LinearGrayscale);

	// The fixup is recorded for one load only.
	SampleAsColor();
	Events.PostLoadEditorOnly();
	CHECK(MasksSample->SamplerType == SAMPLERTYPE_Color);
	CHECK(GrayscaleSample->SamplerType == SAMPLERTYPE_Color);
}

} // namespace UE::Cook::Tests::MaterialEditorLoad

#endif // WITH_LOW_LEVEL_TESTS && WITH_EDITOR
