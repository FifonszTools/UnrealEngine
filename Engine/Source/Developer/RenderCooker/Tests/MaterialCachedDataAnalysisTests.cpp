// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The analysis of a material's graph into cached expression data, in the cooker process without Engine: parameters of the
// expression classes below Engine and of every kind an expression can declare, duplicate parameters, called functions and
// their dependencies, layer and blend functions, what else expressions report, and the validation after. The probe
// expression lives in this tests module, which compiles its reflected types.
//
// Not run here:
// - The material cache output: the default build engine host never reports a non-UV-derived expression.
// - The Substrate quality level closures: they depend on the shader platform's Substrate settings.
// - Function parameter overrides: only Engine's material function instance overrides a parameter value.
// - Landscape grass outputs: the Landscape module registers the provider that gathers them.

#if WITH_LOW_LEVEL_TESTS && WITH_EDITOR

#include "Engine/Texture2D.h"
#include "Engine/TextureCollection.h"
#include "HAL/IConsoleManager.h"
#include "MaterialCachedData.h"
#include "MaterialCookFixture.h"
#include "MaterialExpressionCookTestTypes.h"
#include "Materials/Material.h"
#include "Materials/MaterialCachedDataAnalysis.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialFunctionBuildData.h"
#include "Materials/MaterialFunctionEditorOnlyData.h"
#include "Materials/MaterialLayersFunctions.h"
#include "Materials/MaterialParameterCollection.h"
#include "Misc/Crc.h"
#include "Misc/Guid.h"
#include "ShaderCompilerCore.h"
#include "TestHarness.h"
#include "UObject/Package.h"

namespace UE::Cook::Tests::MaterialCachedDataAnalysis
{
namespace
{

// Switches the analysis's pedantic checks for the scope. Their console variable is private to the analysis file, so it is
// found by name.
struct FScopedPedanticChecks
{
	explicit FScopedPedanticChecks(bool bEnabled)
		: Variable(IConsoleManager::Get().FindConsoleVariable(TEXT("r.Material.PedanticErrorChecksEnabled")))
	{
		REQUIRE(Variable);
		bWasEnabled = Variable->GetBool();
		Variable->Set(bEnabled, ECVF_SetByCode);
		// A higher priority setter, such as the console, would keep its value.
		REQUIRE(Variable->GetBool() == bEnabled);
	}

	~FScopedPedanticChecks()
	{
		Variable->Set(bWasEnabled, ECVF_SetByCode);
	}

	IConsoleVariable* Variable;
	bool bWasEnabled = false;
};

UMaterialExpressionScalarParameter* NewScalarParameter(UObject& Outer, const TCHAR* Name, float Value)
{
	UMaterialExpressionScalarParameter* Parameter = NewObject<UMaterialExpressionScalarParameter>(&Outer);
	Parameter->ParameterName = Name;
	Parameter->DefaultValue = Value;
	Parameter->ExpressionGUID = FGuid::NewGuid();
	return Parameter;
}

// A function whose graph is a scalar parameter, plus a call of CalledFunction if given.
UMaterialFunction* NewFunction(FMaterialCookFixture& Fixture, const TCHAR* Name, const TCHAR* ParameterName, float Value, UMaterialFunction* CalledFunction = nullptr)
{
	UPackage* Package = Fixture.NewPackage(Name);
	UMaterialFunction* Function = Fixture.NewAsset<UMaterialFunction>(*Package, Name);
	Function->StateId = FGuid::NewGuid();
	TArray<UMaterialExpression*> Expressions = { NewScalarParameter(*Function, ParameterName, Value) };
	if (CalledFunction)
	{
		UMaterialExpressionMaterialFunctionCall* Call = NewObject<UMaterialExpressionMaterialFunctionCall>(Function);
		Call->MaterialFunction = CalledFunction;
		Expressions.Add(Call);
	}
	for (UMaterialExpression* Expression : Expressions)
	{
		Expression->Function = Function;
		Function->GetEditorOnlyData()->ExpressionCollection.AddExpression(Expression);
	}
	// As the editor does after a graph edit: recollect the function calls whose functions this function depends on.
	Function->GetPartial<FMaterialFunctionBuildData>().UpdateDependentFunctionCandidates();
	return Function;
}

int32 FindParameter(const FMaterialCachedExpressionData& CachedData, EMaterialParameterType Type, const FMaterialParameterInfo& Info)
{
	const FSetElementId Id = CachedData.GetParameterTypeEntry(Type).ParameterInfoSet.FindId(Info);
	return Id.IsValidId() ? Id.AsInteger() : INDEX_NONE;
}

void AddInnerParameter(UMaterialExpressionCookTestAnalysisProbe& Probe, const TCHAR* Name, const FMaterialParameterValue& Value)
{
	FMaterialParameterMetadata Meta;
	Meta.Value = Value;
	Probe.InnerParameters.Emplace(Name, Meta);
}

} // namespace

TEST_CASE("RenderCooker::MaterialCachedDataAnalysis::A graph with parameters, functions and layers analyzes into cached data", "[RenderCooker][Materials]")
{
	FMaterialCookFixture Fixture;
	UPackage* Package = Fixture.NewPackage(TEXT("M_Analysis"));
	UMaterial* Material = Fixture.NewAsset<UMaterial>(*Package, TEXT("M_Analysis"));
	REQUIRE(Material);

	// A called function and the function it calls: both set "Shared", and the dependency's value is the one kept, since a
	// function's dependencies are analyzed before its own expressions.
	UMaterialFunction* Dependency = NewFunction(Fixture, TEXT("MF_Dependency"), TEXT("Shared"), 0.9f);
	UMaterialFunction* Called = NewFunction(Fixture, TEXT("MF_Called"), TEXT("Shared"), 0.1f, Dependency);
	UMaterialFunction* FirstLayer = NewFunction(Fixture, TEXT("MF_FirstLayer"), TEXT("FirstLayerParameter"), 0.3f);
	UMaterialFunction* SecondLayer = NewFunction(Fixture, TEXT("MF_SecondLayer"), TEXT("SecondLayerParameter"), 0.35f);
	UMaterialFunction* Blend = NewFunction(Fixture, TEXT("MF_Blend"), TEXT("BlendParameter"), 0.4f);

	// The material's own parameters: "Roughness" twice with different values and editor details, and a vector.
	UMaterialExpressionScalarParameter* Roughness = NewScalarParameter(*Material, TEXT("Roughness"), 0.25f);
	Roughness->SliderMin = 0.1f;
	Roughness->SliderMax = 0.9f;
	UMaterialExpressionScalarParameter* LateRoughness = NewScalarParameter(*Material, TEXT("Roughness"), 0.75f);
	LateRoughness->Group = TEXT("Late");
	LateRoughness->SortPriority = 7;
	UMaterialExpressionVectorParameter* Tint = NewObject<UMaterialExpressionVectorParameter>(Material);
	Tint->ParameterName = TEXT("Tint");
	Tint->DefaultValue = FLinearColor(1.0f, 0.5f, 0.25f, 1.0f);
	Tint->ExpressionGUID = FGuid::NewGuid();

	// The probe declares one inner parameter of each kind, and "ProbeSwitch" twice with different values. The objects they
	// name are in the package, which the fixture keeps.
	UTexture2D* Texture = NewObject<UTexture2D>(Package, TEXT("T_Probe"));
	UTexture2D* ReadTexture = NewObject<UTexture2D>(Package, TEXT("T_Read"));
	UTextureCollection* TextureCollection = NewObject<UTextureCollection>(Package, TEXT("TC_Probe"));
	UTextureCollection* ReadTextureCollection = NewObject<UTextureCollection>(Package, TEXT("TC_Read"));
	UMaterialParameterCollection* ParameterCollection = NewObject<UMaterialParameterCollection>(Package, TEXT("MPC_Probe"));
	ParameterCollection->StateId = FGuid::NewGuid();
	UMaterialExpressionCookTestAnalysisProbe* Probe = NewObject<UMaterialExpressionCookTestAnalysisProbe>(Material);
	Probe->CalledFunction = Called;
	Probe->bAnalyzeLayerOverrides = true;
	Probe->ReadTextureCollection = ReadTextureCollection;
	AddInnerParameter(*Probe, TEXT("ProbeTexture"), Texture);
	AddInnerParameter(*Probe, TEXT("ProbeDoubleVector"), FVector4d(1.0, 2.0, 3.0, 4.0));
	AddInnerParameter(*Probe, TEXT("ProbeTextureCollection"), TextureCollection);
	AddInnerParameter(*Probe, TEXT("ProbeParameterCollection"), ParameterCollection);
	AddInnerParameter(*Probe, TEXT("ProbeMask"), FMaterialParameterValue(true, false, true, false));
	AddInnerParameter(*Probe, TEXT("ProbeFont"), FMaterialParameterValue(static_cast<UFont*>(nullptr), 2));
	AddInnerParameter(*Probe, TEXT("ProbeVirtualTexture"), static_cast<URuntimeVirtualTexture*>(nullptr));
	AddInnerParameter(*Probe, TEXT("ProbeVolumeTexture"), static_cast<USparseVolumeTexture*>(nullptr));
	AddInnerParameter(*Probe, TEXT("ProbeToonProfile"), static_cast<UToonProfile*>(nullptr));
	AddInnerParameter(*Probe, TEXT("ProbeCacheField"), static_cast<UMaterialCacheField*>(nullptr));
	FMaterialParameterMetadata DynamicSwitch;
	DynamicSwitch.Value = true;
	DynamicSwitch.bDynamicSwitchParameter = true;
	Probe->InnerParameters.Emplace(TEXT("ProbeSwitch"), DynamicSwitch);
	AddInnerParameter(*Probe, TEXT("ProbeSwitch"), false);
	FMaterialParameterMetadata AtlasPosition;
	AtlasPosition.Value = 0.5f;
	AtlasPosition.bUsedAsAtlasPosition = true;
	Probe->InnerParameters.Emplace(TEXT("ProbeAtlasPosition"), AtlasPosition);
	UMaterialExpressionScalarParameter* EquivalentParameter = NewScalarParameter(*Material, TEXT("Equivalent"), 0.6f);
	Probe->Equivalent = { EquivalentParameter };

	// A second probe reads textures through CanReferenceTexture.
	UMaterialExpressionCookTestAnalysisProbe* TextureReader = NewObject<UMaterialExpressionCookTestAnalysisProbe>(Material);
	TextureReader->ReadTextures = { ReadTexture };

	const TArray<TObjectPtr<UMaterialExpression>> Expressions = { Roughness, LateRoughness, Tint, Probe, TextureReader, nullptr };
	for (UMaterialExpression* Expression : TArray<UMaterialExpression*>{ Roughness, LateRoughness, Tint, Probe, TextureReader, EquivalentParameter })
	{
		Expression->Material = Material;
	}

	FMaterialLayersFunctions LayerOverrides;
	LayerOverrides.Layers = { FirstLayer, SecondLayer };
	LayerOverrides.Blends = { Blend };

	FMaterialCachedExpressionData CachedData;
	REQUIRE(CachedData.EditorOnlyData);
	{
		FScopedPedanticChecks PedanticChecks(true);
		CHECK(UE::MaterialBuild::IsPedanticErrorChecksEnabled());
		UE::MaterialBuild::AnalyzeMaterialCachedExpressionData(CachedData, Expressions, &LayerOverrides);
	}
	FMaterialCachedExpressionEditorOnlyData& EditorData = *CachedData.EditorOnlyData;
	const FMaterialCachedParameterEditorEntry& ScalarEditor = EditorData.EditorEntries[(int32)EMaterialParameterType::Scalar];

	SECTION("The first value of a parameter is kept; the editor details fill in from later ones")
	{
		// Roughness, Equivalent, Shared, the two layers', the blend's and the atlas position: each once, in step with its
		// editor details.
		REQUIRE(CachedData.ScalarValues.Num() == 7);
		REQUIRE(EditorData.ScalarMinMaxValues.Num() == 7);
		REQUIRE(EditorData.ScalarCurveValues.Num() == 7);
		REQUIRE(EditorData.ScalarCurveAtlasValues.Num() == 7);
		REQUIRE(ScalarEditor.EditorInfo.Num() == 7);

		const int32 Index = FindParameter(CachedData, EMaterialParameterType::Scalar, FMaterialParameterInfo(TEXT("Roughness")));
		REQUIRE(Index != INDEX_NONE);
		CHECK(CachedData.ScalarValues[Index] == 0.25f);
		CHECK(EditorData.ScalarMinMaxValues[Index] == FVector2D(0.1f, 0.9f));
		CHECK(ScalarEditor.EditorInfo[Index].ExpressionGuid == Roughness->ExpressionGUID);
		CHECK(ScalarEditor.EditorInfo[Index].Group == FName(TEXT("Late")));
		CHECK(ScalarEditor.EditorInfo[Index].SortPriority == 7);

		// Both expressions are counted under the material's path, and the pedantic checks record both values.
		const FParameterAssetPathsEntry* Paths = EditorData.AssetPathsMap.Find(TEXT("Roughness"));
		REQUIRE(Paths);
		CHECK(Paths->AssetPaths.FindRef(Material->GetPathName()) == 2);
		const FMaterialCachedExpressionData::FParamExpressionsValues* Values = CachedData.ParameterExpressionsAndValues.Find(TEXT("Roughness"));
		REQUIRE(Values);
		CHECK(Values->bHasDuplicatesWithDifferentValues);
		CHECK(Values->ExpressionsValues.Num() == 2);
		const FMaterialCachedExpressionData::FParamExpressionsValues* SharedValues = CachedData.ParameterExpressionsAndValues.Find(TEXT("Shared"));
		REQUIRE(SharedValues);
		CHECK(SharedValues->bHasDuplicatesWithDifferentValues);
		const FMaterialCachedExpressionData::FParamExpressionsValues* TintValues = CachedData.ParameterExpressionsAndValues.Find(TEXT("Tint"));
		REQUIRE(TintValues);
		CHECK(!TintValues->bHasDuplicatesWithDifferentValues);

		const int32 TintIndex = FindParameter(CachedData, EMaterialParameterType::Vector, FMaterialParameterInfo(TEXT("Tint")));
		REQUIRE(TintIndex != INDEX_NONE);
		CHECK(CachedData.VectorValues.Num() == 1);
		CHECK(CachedData.VectorValues[TintIndex] == FLinearColor(1.0f, 0.5f, 0.25f, 1.0f));
	}

	SECTION("An expression's equivalent expressions and inner parameters of each kind are analyzed with it")
	{
		const int32 EquivalentIndex = FindParameter(CachedData, EMaterialParameterType::Scalar, FMaterialParameterInfo(TEXT("Equivalent")));
		REQUIRE(EquivalentIndex != INDEX_NONE);
		CHECK(CachedData.ScalarValues[EquivalentIndex] == 0.6f);

		const int32 TextureIndex = FindParameter(CachedData, EMaterialParameterType::Texture, FMaterialParameterInfo(TEXT("ProbeTexture")));
		REQUIRE(TextureIndex != INDEX_NONE);
		CHECK(CachedData.TextureValues[TextureIndex] == Texture);

		const int32 DoubleVectorIndex = FindParameter(CachedData, EMaterialParameterType::DoubleVector, FMaterialParameterInfo(TEXT("ProbeDoubleVector")));
		REQUIRE(DoubleVectorIndex != INDEX_NONE);
		CHECK(CachedData.DoubleVectorValues[DoubleVectorIndex] == FVector4d(1.0, 2.0, 3.0, 4.0));

		const int32 CollectionIndex = FindParameter(CachedData, EMaterialParameterType::TextureCollection, FMaterialParameterInfo(TEXT("ProbeTextureCollection")));
		REQUIRE(CollectionIndex != INDEX_NONE);
		CHECK(CachedData.TextureCollectionValues[CollectionIndex] == TextureCollection);

		const int32 ParameterCollectionIndex = FindParameter(CachedData, EMaterialParameterType::ParameterCollection, FMaterialParameterInfo(TEXT("ProbeParameterCollection")));
		REQUIRE(ParameterCollectionIndex != INDEX_NONE);
		CHECK(CachedData.ParameterCollectionValues[ParameterCollectionIndex] == ParameterCollection);
		REQUIRE(CachedData.ParameterCollectionInfos.Num() == 1);
		CHECK(CachedData.ParameterCollectionInfos[0].ParameterCollection == ParameterCollection);
		CHECK(CachedData.ParameterCollectionInfos[0].StateId == ParameterCollection->StateId);

		const int32 MaskIndex = FindParameter(CachedData, EMaterialParameterType::StaticComponentMask, FMaterialParameterInfo(TEXT("ProbeMask")));
		REQUIRE(MaskIndex != INDEX_NONE);
		CHECK(EditorData.StaticComponentMaskValues[MaskIndex] == FStaticComponentMaskValue(true, false, true, false));

		const int32 FontIndex = FindParameter(CachedData, EMaterialParameterType::Font, FMaterialParameterInfo(TEXT("ProbeFont")));
		REQUIRE(FontIndex != INDEX_NONE);
		CHECK(CachedData.FontPageValues[FontIndex] == 2);

		// The object kinds without an object are kept as empty values.
		const int32 VirtualTextureIndex = FindParameter(CachedData, EMaterialParameterType::RuntimeVirtualTexture, FMaterialParameterInfo(TEXT("ProbeVirtualTexture")));
		REQUIRE(VirtualTextureIndex != INDEX_NONE);
		REQUIRE(CachedData.RuntimeVirtualTextureValues.IsValidIndex(VirtualTextureIndex));
		CHECK(CachedData.RuntimeVirtualTextureValues[VirtualTextureIndex].IsNull());
		const int32 VolumeTextureIndex = FindParameter(CachedData, EMaterialParameterType::SparseVolumeTexture, FMaterialParameterInfo(TEXT("ProbeVolumeTexture")));
		REQUIRE(VolumeTextureIndex != INDEX_NONE);
		REQUIRE(CachedData.SparseVolumeTextureValues.IsValidIndex(VolumeTextureIndex));
		CHECK(CachedData.SparseVolumeTextureValues[VolumeTextureIndex].IsNull());
		const int32 ToonProfileIndex = FindParameter(CachedData, EMaterialParameterType::ToonProfile, FMaterialParameterInfo(TEXT("ProbeToonProfile")));
		REQUIRE(ToonProfileIndex != INDEX_NONE);
		REQUIRE(CachedData.ToonProfileValues.IsValidIndex(ToonProfileIndex));
		CHECK(CachedData.ToonProfileValues[ToonProfileIndex].IsNull());
		const int32 CacheFieldIndex = FindParameter(CachedData, EMaterialParameterType::MaterialCacheField, FMaterialParameterInfo(TEXT("ProbeCacheField")));
		REQUIRE(CacheFieldIndex != INDEX_NONE);
		REQUIRE(CachedData.MaterialCacheFieldValues.IsValidIndex(CacheFieldIndex));
		CHECK(CachedData.MaterialCacheFieldValues[CacheFieldIndex].IsNull());
		REQUIRE(CachedData.FontValues.IsValidIndex(FontIndex));
		CHECK(CachedData.FontValues[FontIndex].IsNull());

		// The first switch value is kept with its dynamic flag; the second, different one is a recorded duplicate.
		const int32 SwitchIndex = FindParameter(CachedData, EMaterialParameterType::StaticSwitch, FMaterialParameterInfo(TEXT("ProbeSwitch")));
		REQUIRE(SwitchIndex != INDEX_NONE);
		CHECK(CachedData.StaticSwitchValues.Num() == 1);
		CHECK(CachedData.StaticSwitchValues[SwitchIndex]);
		CHECK(CachedData.DynamicSwitchValues[SwitchIndex]);
		const FMaterialCachedExpressionData::FParamExpressionsValues* SwitchValues = CachedData.ParameterExpressionsAndValues.Find(TEXT("ProbeSwitch"));
		REQUIRE(SwitchValues);
		CHECK(SwitchValues->bHasDuplicatesWithDifferentValues);

		// An atlas position without a curve or atlas records neither.
		const int32 AtlasIndex = FindParameter(CachedData, EMaterialParameterType::Scalar, FMaterialParameterInfo(TEXT("ProbeAtlasPosition")));
		REQUIRE(AtlasIndex != INDEX_NONE);
		CHECK(EditorData.ScalarCurveAtlasValues[AtlasIndex] == nullptr);
		CHECK(EditorData.ScalarCurveValues[AtlasIndex] == nullptr);

		// The inner texture and the texture the second probe reads are referenced; the texture collections both probes name
		// are read.
		CHECK(EditorData.EditorReferencedDefaultTextures.Num() == 2);
		CHECK(EditorData.EditorReferencedDefaultTextures.Contains(Texture));
		CHECK(EditorData.EditorReferencedDefaultTextures.Contains(ReadTexture));
		CHECK(CachedData.ReferencedTextureCollections.Num() == 2);
		CHECK(CachedData.ReferencedTextureCollections.Contains(TextureCollection));
		CHECK(CachedData.ReferencedTextureCollections.Contains(ReadTextureCollection));

		// Each probe adds its tag; the layer name and include file are added once.
		CHECK(EditorData.ShaderTags == TArray<FName>{ TEXT("ProbeTag"), TEXT("ProbeTag") });
		CHECK(EditorData.LandscapeLayerNames == TArray<FName>{ TEXT("ProbeLayer") });
		CHECK(EditorData.ExpressionIncludeFilePaths.Num() == 1);
		CHECK(EditorData.ExpressionIncludeFilePaths.Contains(TEXT("/Engine/Private/MaterialCachedDataAnalysisTestsMissing.ush")));
	}

	SECTION("A called function is analyzed after the functions it calls, and each is recorded with its state")
	{
		const int32 SharedIndex = FindParameter(CachedData, EMaterialParameterType::Scalar, FMaterialParameterInfo(TEXT("Shared")));
		REQUIRE(SharedIndex != INDEX_NONE);
		CHECK(CachedData.ScalarValues[SharedIndex] == 0.9f);

		// The dependency, the called function, then the layers and the blend. The CRC chains each function's state id in that
		// order, from the value a new cached data starts with.
		const TArray<UMaterialFunction*> ExpectedFunctions = { Dependency, Called, FirstLayer, SecondLayer, Blend };
		REQUIRE(CachedData.FunctionInfos.Num() == ExpectedFunctions.Num());
		uint32 ExpectedCRC = FMaterialCachedExpressionData().FunctionInfosStateCRC;
		for (int32 Index = 0; Index < ExpectedFunctions.Num(); ++Index)
		{
			CHECK(CachedData.FunctionInfos[Index].Function == ExpectedFunctions[Index]);
			CHECK(CachedData.FunctionInfos[Index].StateId == ExpectedFunctions[Index]->StateId);
			ExpectedCRC = FCrc::TypeCrc32(ExpectedFunctions[Index]->StateId, ExpectedCRC);
		}
		CHECK(CachedData.FunctionInfosStateCRC == ExpectedCRC);
	}

	SECTION("Layer and blend parameters are associated with their layer and blend")
	{
		CHECK(FindParameter(CachedData, EMaterialParameterType::Scalar, FMaterialParameterInfo(TEXT("FirstLayerParameter"))) == INDEX_NONE);
		CHECK(FindParameter(CachedData, EMaterialParameterType::Scalar, FMaterialParameterInfo(TEXT("FirstLayerParameter"), BlendParameter, 0)) == INDEX_NONE);
		const int32 FirstIndex = FindParameter(CachedData, EMaterialParameterType::Scalar, FMaterialParameterInfo(TEXT("FirstLayerParameter"), LayerParameter, 0));
		REQUIRE(FirstIndex != INDEX_NONE);
		CHECK(CachedData.ScalarValues[FirstIndex] == 0.3f);
		const int32 SecondIndex = FindParameter(CachedData, EMaterialParameterType::Scalar, FMaterialParameterInfo(TEXT("SecondLayerParameter"), LayerParameter, 1));
		REQUIRE(SecondIndex != INDEX_NONE);
		CHECK(CachedData.ScalarValues[SecondIndex] == 0.35f);
		const int32 BlendIndex = FindParameter(CachedData, EMaterialParameterType::Scalar, FMaterialParameterInfo(TEXT("BlendParameter"), BlendParameter, 0));
		REQUIRE(BlendIndex != INDEX_NONE);
		CHECK(CachedData.ScalarValues[BlendIndex] == 0.4f);
	}

	SECTION("Validation keeps include files that exist, sorted, and drops the others")
	{
		// Include files are checked only where shaders can compile from source, as in the cooker process.
		REQUIRE(AllowShaderCompiling());
		REQUIRE(!FPlatformProperties::RequiresCookedData());
		EditorData.ExpressionIncludeFilePaths.Add(TEXT("/Engine/Private/Common.ush"));
		EditorData.ExpressionIncludeFilePaths.Add(TEXT("/Engine/Private/BRDF.ush"));
		UE::MaterialBuild::ValidateMaterialCachedExpressionData(CachedData, *Material);
		CHECK(EditorData.ExpressionIncludeFilePaths.Array() == TArray<FString>{ TEXT("/Engine/Private/BRDF.ush"), TEXT("/Engine/Private/Common.ush") });
	}

	SECTION("A material's own graph analyzes with its connected properties, without pedantic checks or layer overrides")
	{
		UMaterialEditorOnlyData* MaterialData = Material->GetEditorOnlyData();
		for (UMaterialExpression* Expression : TArray<UMaterialExpression*>{ Roughness, Tint, Probe })
		{
			MaterialData->ExpressionCollection.AddExpression(Expression);
		}
		MaterialData->BaseColor.Connect(0, Tint);
		Probe->CalledFunction = nullptr;

		FMaterialCachedExpressionData GraphData;
		{
			FScopedPedanticChecks PedanticChecks(false);
			UE::MaterialBuild::AnalyzeMaterialGraphCachedExpressionData(GraphData, *Material, nullptr);
		}
		CHECK(GraphData.IsPropertyConnected(MP_BaseColor));
		CHECK(!GraphData.IsPropertyConnected(MP_Roughness));
		CHECK(FindParameter(GraphData, EMaterialParameterType::Vector, FMaterialParameterInfo(TEXT("Tint"))) != INDEX_NONE);
		CHECK(GraphData.FunctionInfos.IsEmpty());
		CHECK(GraphData.ParameterExpressionsAndValues.IsEmpty());

		// A material that uses material attributes doesn't record connected properties.
		Material->bUseMaterialAttributes = true;
		FMaterialCachedExpressionData AttributesData;
		UE::MaterialBuild::AnalyzeMaterialGraphCachedExpressionData(AttributesData, *Material, nullptr);
		CHECK(!AttributesData.IsPropertyConnected(MP_BaseColor));
	}
}

} // namespace UE::Cook::Tests::MaterialCachedDataAnalysis

#endif // WITH_LOW_LEVEL_TESTS && WITH_EDITOR
