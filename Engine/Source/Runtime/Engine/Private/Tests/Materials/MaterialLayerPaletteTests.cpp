// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Engine/Texture2D.h"
#include "Engine/TextureCube.h"
#include "Engine/TextureCollection.h"
#include "MaterialShared.h"
#include "Materials/MaterialLayerPalette.h"
#include "Materials/MaterialLayerPaletteUtils.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialExpressionStaticSwitchParameter.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialFunctionBuildData.h"
#include "Materials/MaterialFunctionInstance.h"
#include "Materials/MaterialFunctionMaterialLayer.h"
#include "Materials/MaterialFunctionMaterialLayerBlend.h"
#include "Materials/MaterialFunctionMaterialLayerBlendInstance.h"
#include "Materials/MaterialFunctionMaterialLayerInstance.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInstanceConstantBuildData.h"
#include "Materials/MaterialParameterCollection.h"
#include "RHIShaderPlatform.h"
#include "SparseVolumeTexture/SparseVolumeTexture.h"
#include "StaticParameterSet.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

namespace UE::MaterialLayerPaletteTests
{
	static const FName SwitchName("UseRed");

	template <typename ExpressionType>
	static ExpressionType* AddPaletteFunctionExpression(UMaterialFunction& InOutFunction)
	{
		ExpressionType* Expression = NewObject<ExpressionType>(&InOutFunction);
		InOutFunction.GetPartial<FMaterialFunctionBuildData>().GetExpressionCollection().AddExpression(Expression);
		Expression->Function = &InOutFunction;
		return Expression;
	}

	/** Gives InOutFunction a single output that picks one of two colours with the static switch UseRed. */
	static void BuildFunctionWithStaticSwitch(UMaterialFunction& InOutFunction, FGuid& OutSwitchGuid)
	{
		UMaterialExpressionConstant3Vector* Red = AddPaletteFunctionExpression<UMaterialExpressionConstant3Vector>(InOutFunction);
		Red->Constant = FLinearColor::Red;
		UMaterialExpressionConstant3Vector* Green = AddPaletteFunctionExpression<UMaterialExpressionConstant3Vector>(InOutFunction);
		Green->Constant = FLinearColor::Green;

		UMaterialExpressionStaticSwitchParameter* Switch = AddPaletteFunctionExpression<UMaterialExpressionStaticSwitchParameter>(InOutFunction);
		Switch->ParameterName = SwitchName;
		Switch->DefaultValue = false;
		Switch->UpdateParameterGuid(true, true);
		Switch->A.Connect(0, Red);
		Switch->B.Connect(0, Green);
		OutSwitchGuid = Switch->ExpressionGUID;

		UMaterialExpressionFunctionOutput* Output = AddPaletteFunctionExpression<UMaterialExpressionFunctionOutput>(InOutFunction);
		Output->OutputName = TEXT("Result");
		Output->A.Connect(0, Switch);
		Output->ConditionallyGenerateId(true);

		// Materials using the function key on its state id, two functions never share one.
		InOutFunction.StateId = FGuid::NewGuid();
	}

	template <typename FunctionType>
	static TStrongObjectPtr<FunctionType> CreateFunction(TCHAR const* InName, const EMaterialFunctionUsage InUsage, FGuid& OutSwitchGuid)
	{
		TStrongObjectPtr<FunctionType> Function(NewObject<FunctionType>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), FunctionType::StaticClass(), InName), RF_Transient));
		Function->SetMaterialFunctionUsage(InUsage);
		BuildFunctionWithStaticSwitch(*Function, OutSwitchGuid);
		return Function;
	}

	template <typename InstanceType>
	static TStrongObjectPtr<InstanceType> CreateFunctionInstance(UMaterialFunctionInterface* InParent, TCHAR const* InName, const bool bInFinal)
	{
		TStrongObjectPtr<InstanceType> Instance(NewObject<InstanceType>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), InstanceType::StaticClass(), InName), RF_Transient));
		Instance->SetParent(InParent);
		Instance->bFinal = bInFinal;
		Instance->StateId = FGuid::NewGuid();
		return Instance;
	}

	static TStrongObjectPtr<UMaterial> CreatePaletteMaterial()
	{
		return TStrongObjectPtr<UMaterial>(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
	}

	static TStrongObjectPtr<UMaterialInstanceConstant> CreatePaletteInstance(UMaterial& InParent, const bool bInFinal)
	{
		TStrongObjectPtr<UMaterialInstanceConstant> Instance(NewObject<UMaterialInstanceConstant>(GetTransientPackage(), NAME_None, RF_Transient));
		Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetParentEditorOnly(&InParent, false);
		Instance->bFinal = bInFinal;
		return Instance;
	}

	static FMaterialShaderMapId BuildShaderMapId(UMaterial& InMaterial, UMaterialInstance& InInstance)
	{
		FMaterialResource Resource;
		Resource.SetMaterial(&InMaterial, &InInstance, GMaxRHIShaderPlatform, EMaterialQualityLevel::High);
		FMaterialShaderMapId ShaderMapId;
		Resource.BuildShaderMapId(ShaderMapId, nullptr);
		return ShaderMapId;
	}

	static bool AreIdsEqual(FMaterialShaderMapId const& InA, FMaterialShaderMapId const& InB)
	{
		return InA.ReferencedFunctions == InB.ReferencedFunctions && InA.GetMaterialHash() == InB.GetMaterialHash();
	}

	/** Two final layer instances of two base layers and one final blend instance. */
	struct FPaletteAssets
	{
		FGuid LayerSwitchGuidA;
		FGuid LayerSwitchGuidB;
		FGuid BlendSwitchGuid;
		TStrongObjectPtr<UMaterialFunctionMaterialLayer> LayerA;
		TStrongObjectPtr<UMaterialFunctionMaterialLayer> LayerB;
		TStrongObjectPtr<UMaterialFunctionMaterialLayerBlend> Blend;
		TStrongObjectPtr<UMaterialFunctionMaterialLayerInstance> LayerInstanceA;
		TStrongObjectPtr<UMaterialFunctionMaterialLayerInstance> LayerInstanceB;
		TStrongObjectPtr<UMaterialFunctionMaterialLayerBlendInstance> BlendInstance;

		FPaletteAssets()
		{
			LayerA = CreateFunction<UMaterialFunctionMaterialLayer>(TEXT("ML_PaletteTest_A"), EMaterialFunctionUsage::MaterialLayer, LayerSwitchGuidA);
			LayerB = CreateFunction<UMaterialFunctionMaterialLayer>(TEXT("ML_PaletteTest_B"), EMaterialFunctionUsage::MaterialLayer, LayerSwitchGuidB);
			Blend = CreateFunction<UMaterialFunctionMaterialLayerBlend>(TEXT("MLB_PaletteTest"), EMaterialFunctionUsage::MaterialLayerBlend, BlendSwitchGuid);
			LayerInstanceA = CreateFunctionInstance<UMaterialFunctionMaterialLayerInstance>(LayerA.Get(), TEXT("MLI_PaletteTest_A"), true);
			LayerInstanceB = CreateFunctionInstance<UMaterialFunctionMaterialLayerInstance>(LayerB.Get(), TEXT("MLI_PaletteTest_B"), true);
			BlendInstance = CreateFunctionInstance<UMaterialFunctionMaterialLayerBlendInstance>(Blend.Get(), TEXT("MLBI_PaletteTest"), true);
		}

		FMaterialLayerPalette MakePalette() const
		{
			FMaterialLayerPalette Palette;
			Palette.Layers.Add(LayerInstanceA.Get());
			Palette.Layers.Add(LayerInstanceB.Get());
			Palette.Blends.Add(BlendInstance.Get());
			return Palette;
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialLayerPaletteEqualityTest,
	"System.Engine.Materials.MaterialLayers.Palette.Equality",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMaterialLayerPaletteEqualityTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialLayerPaletteTests;

	// Ordinal order is B, a, c. Ignoring case it is a, B, c.
	auto CreateNamedFunction = [](TCHAR const* InName)
	{
		return TStrongObjectPtr<UMaterialFunction>(NewObject<UMaterialFunction>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UMaterialFunction::StaticClass(), InName), RF_Transient));
	};
	const TStrongObjectPtr<UMaterialFunction> FunctionA = CreateNamedFunction(TEXT("MaterialLayerPaletteSort_a"));
	const TStrongObjectPtr<UMaterialFunction> FunctionB = CreateNamedFunction(TEXT("MaterialLayerPaletteSort_B"));
	const TStrongObjectPtr<UMaterialFunction> FunctionC = CreateNamedFunction(TEXT("MaterialLayerPaletteSort_c"));

	// Palette equality
	{
		FMaterialLayerPalette Palette;
		Palette.Layers = { FunctionA.Get(), FunctionB.Get() };
		Palette.Blends = { FunctionC.Get() };
		UTEST_FALSE(TEXT("A palette with entries is not empty"), Palette.IsEmpty());
		UTEST_TRUE(TEXT("A default palette is empty"), FMaterialLayerPalette().IsEmpty());

		FMaterialLayerPalette Same = Palette;
		UTEST_TRUE(TEXT("Equal palettes hash the same"), GetTypeHash(Same) == GetTypeHash(Palette));

		FMaterialLayerPalette Reordered = Palette;
		Reordered.Layers = { FunctionB.Get(), FunctionA.Get() };
		UTEST_TRUE(TEXT("The order of the entries is part of a palette"), Reordered != Palette);

		FMaterialLayerPalette Moved;
		Moved.Layers = { FunctionA.Get() };
		Moved.Blends = { FunctionB.Get(), FunctionC.Get() };
		UTEST_TRUE(TEXT("A layer is not a blend"), Moved != Palette);
	}

	// Sort order
	{
		FMaterialLayerPalette Palette;
		Palette.Layers = { nullptr, FunctionC.Get(), FunctionB.Get(), nullptr, FunctionA.Get() };
		Palette.Blends = { FunctionB.Get(), nullptr, FunctionA.Get() };
		UE::MaterialLayers::SortPaletteEntries(Palette);

		UTEST_TRUE(TEXT("Sorting keeps every layer"), Palette.Layers.Num() == 5);
		UTEST_TRUE(TEXT("Layers sort by path ignoring case"), Palette.Layers[0] == FunctionA.Get() && Palette.Layers[1] == FunctionB.Get() && Palette.Layers[2] == FunctionC.Get());
		UTEST_TRUE(TEXT("Null layers sort last"), Palette.Layers[3] == nullptr && Palette.Layers[4] == nullptr);
		UTEST_TRUE(TEXT("Sorting keeps every blend"), Palette.Blends.Num() == 3);
		UTEST_TRUE(TEXT("Blends sort by path ignoring case, null last"), Palette.Blends[0] == FunctionA.Get() && Palette.Blends[1] == FunctionB.Get() && Palette.Blends[2] == nullptr);

		FMaterialLayerPalette OtherOrder;
		OtherOrder.Layers = { FunctionA.Get(), nullptr, nullptr, FunctionB.Get(), FunctionC.Get() };
		OtherOrder.Blends = { nullptr, FunctionA.Get(), FunctionB.Get() };
		UE::MaterialLayers::SortPaletteEntries(OtherOrder);
		UTEST_TRUE(TEXT("Sorted palettes with the same entries are equal"), OtherOrder == Palette);
	}

	// Static parameter set
	{
		FStaticParameterSet Set;
		UTEST_TRUE(TEXT("A default set is empty"), Set.IsEmpty());
		UTEST_TRUE(TEXT("A default set has no palette"), Set.MaterialLayerPalette.IsEmpty());

		Set.MaterialLayerPalette.Layers = { FunctionA.Get() };
		Set.MaterialLayerPalette.Blends = { FunctionB.Get() };
		UTEST_FALSE(TEXT("A set with only a palette is not empty"), Set.IsEmpty());
		UTEST_FALSE(TEXT("The runtime data of a set with only a palette is not empty"), Set.GetRuntime().IsEmpty());

		const FStaticParameterSet Constructed(Set);
		UTEST_TRUE(TEXT("Copy construction carries the palette"), Constructed.MaterialLayerPalette == Set.MaterialLayerPalette);
		UTEST_TRUE(TEXT("A copy constructed set is equivalent to its source"), Constructed.Equivalent(Set));

		FStaticParameterSet Assigned;
		Assigned = Set;
		UTEST_TRUE(TEXT("Assignment carries the palette"), Assigned.MaterialLayerPalette == Set.MaterialLayerPalette);

		FStaticParameterSetRuntimeData Runtime;
		Runtime = Set.GetRuntime();
		UTEST_TRUE(TEXT("The runtime data carries the palette"), Runtime.MaterialLayerPalette == Set.MaterialLayerPalette);

		FStaticParameterSet OtherPalette = Set;
		OtherPalette.MaterialLayerPalette.Layers = { FunctionC.Get() };
		UTEST_TRUE(TEXT("Sets with different palettes differ"), OtherPalette != Set);
		UTEST_FALSE(TEXT("Sets with different palettes are not equivalent"), OtherPalette.Equivalent(Set));

		FStaticParameterSet NoPalette = Set;
		NoPalette.MaterialLayerPalette = FMaterialLayerPalette();
		UTEST_TRUE(TEXT("A set without a palette differs from one with a palette"), NoPalette != Set);
		UTEST_FALSE(TEXT("A set without a palette is not equivalent to one with a palette"), NoPalette.Equivalent(Set));
		UTEST_TRUE(TEXT("Sets without a palette are equal"), NoPalette == FStaticParameterSet());

		Assigned.Empty();
		UTEST_TRUE(TEXT("Emptying a set removes the palette"), Assigned.MaterialLayerPalette.IsEmpty());
		UTEST_TRUE(TEXT("An emptied set is empty"), Assigned.IsEmpty());
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialLayerPaletteValidateTest,
	"System.Engine.Materials.MaterialLayers.Palette.Validate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMaterialLayerPaletteValidateTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialLayerPaletteTests;

	const FPaletteAssets Assets;
	const TStrongObjectPtr<UMaterialFunctionMaterialLayerInstance> NonFinalLayerInstance = CreateFunctionInstance<UMaterialFunctionMaterialLayerInstance>(Assets.LayerA.Get(), TEXT("MLI_PaletteTest_NonFinal"), false);

	// The instances are only validated, so they get their parent without the static permutation of SetParentEditorOnly.
	const TStrongObjectPtr<UMaterial> Material = CreatePaletteMaterial();
	const TStrongObjectPtr<UMaterialInstanceConstant> FinalInstance(NewObject<UMaterialInstanceConstant>(GetTransientPackage(), NAME_None, RF_Transient));
	FinalInstance->Parent = Material.Get();
	FinalInstance->bFinal = true;
	const TStrongObjectPtr<UMaterialInstanceConstant> NonFinalInstance(NewObject<UMaterialInstanceConstant>(GetTransientPackage(), NAME_None, RF_Transient));
	NonFinalInstance->Parent = Material.Get();
	const TStrongObjectPtr<UMaterialInstanceConstant> ChildOfFinalInstance(NewObject<UMaterialInstanceConstant>(GetTransientPackage(), NAME_None, RF_Transient));
	ChildOfFinalInstance->Parent = FinalInstance.Get();
	ChildOfFinalInstance->bFinal = true;

	{
		TArray<FText> Errors;
		UTEST_TRUE(TEXT("A final instance with final entries of the right classes is valid"), UE::MaterialLayers::ValidatePalette(*FinalInstance, Assets.MakePalette(), Errors));
		UTEST_TRUE(TEXT("A valid palette reports no error"), Errors.IsEmpty());
	}
	{
		TArray<FText> Errors;
		UTEST_TRUE(TEXT("An empty palette is valid"), UE::MaterialLayers::ValidatePalette(*FinalInstance, FMaterialLayerPalette(), Errors));
	}
	{
		TArray<FText> Errors;
		UTEST_FALSE(TEXT("A palette on an instance that is not final is invalid"), UE::MaterialLayers::ValidatePalette(*NonFinalInstance, Assets.MakePalette(), Errors));
		UTEST_TRUE(TEXT("An instance that is not final reports one error"), Errors.Num() == 1);
	}
	{
		TArray<FText> Errors;
		UTEST_FALSE(TEXT("A palette below a final instance is invalid"), UE::MaterialLayers::ValidatePalette(*ChildOfFinalInstance, Assets.MakePalette(), Errors));
		UTEST_TRUE(TEXT("A parent that forbids static permutations reports one error"), Errors.Num() == 1);
	}
	{
		FMaterialLayerPalette Palette = Assets.MakePalette();
		Palette.Layers.Add(nullptr);
		TArray<FText> Errors;
		UTEST_FALSE(TEXT("A null layer is invalid"), UE::MaterialLayers::ValidatePalette(*FinalInstance, Palette, Errors));
		UTEST_TRUE(TEXT("A null layer reports one error"), Errors.Num() == 1);
	}
	{
		FMaterialLayerPalette Palette = Assets.MakePalette();
		Palette.Blends.Add(nullptr);
		TArray<FText> Errors;
		UTEST_FALSE(TEXT("A null blend is invalid"), UE::MaterialLayers::ValidatePalette(*FinalInstance, Palette, Errors));
		UTEST_TRUE(TEXT("A null blend reports one error"), Errors.Num() == 1);
	}
	{
		FMaterialLayerPalette Palette = Assets.MakePalette();
		Palette.Layers.Add(NonFinalLayerInstance.Get());
		TArray<FText> Errors;
		UTEST_FALSE(TEXT("An entry that is not final is invalid"), UE::MaterialLayers::ValidatePalette(*FinalInstance, Palette, Errors));
		UTEST_TRUE(TEXT("An entry that is not final reports one error"), Errors.Num() == 1);
	}
	{
		FMaterialLayerPalette Palette = Assets.MakePalette();
		Palette.Layers.Add(Assets.BlendInstance.Get());
		TArray<FText> Errors;
		UTEST_FALSE(TEXT("A blend instance in the layers is invalid"), UE::MaterialLayers::ValidatePalette(*FinalInstance, Palette, Errors));
		UTEST_TRUE(TEXT("A blend instance in the layers reports one error"), Errors.Num() == 1);
	}
	{
		FMaterialLayerPalette Palette = Assets.MakePalette();
		Palette.Blends.Add(Assets.LayerInstanceA.Get());
		TArray<FText> Errors;
		UTEST_FALSE(TEXT("A layer instance in the blends is invalid"), UE::MaterialLayers::ValidatePalette(*FinalInstance, Palette, Errors));
		UTEST_TRUE(TEXT("A layer instance in the blends reports one error"), Errors.Num() == 1);
	}
	{
		FMaterialLayerPalette Palette = Assets.MakePalette();
		Palette.Layers.Add(Assets.LayerA.Get());
		TArray<FText> Errors;
		UTEST_FALSE(TEXT("A layer function that is not an instance is invalid"), UE::MaterialLayers::ValidatePalette(*FinalInstance, Palette, Errors));
		UTEST_TRUE(TEXT("A layer function that is not an instance reports one error"), Errors.Num() == 1);
	}
	{
		FMaterialLayerPalette Palette = Assets.MakePalette();
		Palette.Layers.Add(Assets.LayerInstanceA.Get());
		TArray<FText> Errors;
		UTEST_FALSE(TEXT("An entry listed twice is invalid"), UE::MaterialLayers::ValidatePalette(*FinalInstance, Palette, Errors));
		UTEST_TRUE(TEXT("An entry listed twice reports one error"), Errors.Num() == 1);
	}
	{
		TArray<FText> Errors;
		UTEST_FALSE(TEXT("An invalid palette is not declared"), UE::MaterialLayers::SetMaterialLayerPalette(*NonFinalInstance, Assets.MakePalette(), Errors));
		UTEST_TRUE(TEXT("A palette that is not declared reports why"), Errors.Num() == 1);
		UTEST_TRUE(TEXT("A palette that is not declared leaves the instance without one"), NonFinalInstance->GetOwnMaterialLayerPalette() == nullptr);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialLayerPaletteShaderMapIdTest,
	"System.Engine.Materials.MaterialLayers.Palette.ShaderMapId",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMaterialLayerPaletteShaderMapIdTest::RunTest(const FString& Parameters)
{
	using namespace UE::MaterialLayerPaletteTests;

	// Only the shader map ids are compared. Setting the palette recaches the instance, whose empty base material has no
	// Dynamic Layers expression, so its translation fails and logs it. That failure is not what this test checks.
	AddExpectedMessagePlain(TEXT("it must have exactly one Dynamic Layers expression"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

	const FPaletteAssets Assets;
	const TStrongObjectPtr<UMaterial> Material = CreatePaletteMaterial();
	const TStrongObjectPtr<UMaterialInstanceConstant> Instance = CreatePaletteInstance(*Material, true);

	// The base properties the instance inherits are refreshed whenever its static permutation is updated, so they are
	// refreshed here for the ids from before and after to compare.
	Instance->UpdateOverridableBaseProperties();
	const FMaterialShaderMapId IdWithoutPalette = BuildShaderMapId(*Material, *Instance);
	UTEST_TRUE(TEXT("An instance starts without a palette"), Instance->GetOwnMaterialLayerPalette() == nullptr);

	FMaterialLayerPalette SortedPalette = Assets.MakePalette();
	UE::MaterialLayers::SortPaletteEntries(SortedPalette);

	// The palette round trips through the static parameters of the instance
	TArray<FText> PaletteErrors;
	UTEST_TRUE(TEXT("A valid palette is declared"), UE::MaterialLayers::SetMaterialLayerPalette(*Instance, Assets.MakePalette(), PaletteErrors));
	{
		const FStaticParameterSet OwnParameters = Instance->GetStaticParameters();
		UTEST_TRUE(TEXT("The instance stores the palette"), !OwnParameters.MaterialLayerPalette.IsEmpty());
		UTEST_TRUE(TEXT("The instance stores the palette sorted"), OwnParameters.MaterialLayerPalette == SortedPalette);
		UTEST_TRUE(TEXT("The instance reports having static parameters"), Instance->HasStaticParameters());
		UTEST_TRUE(TEXT("A palette alone gives the instance a static permutation"), static_cast<bool>(Instance->bHasStaticPermutationResource));

		FMaterialLayerPalette const* OwnPalette = Instance->GetOwnMaterialLayerPalette();
		UTEST_TRUE(TEXT("The instance returns its own palette"), OwnPalette != nullptr && *OwnPalette == SortedPalette);

		FStaticParameterSet ParameterValues;
		Instance->GetStaticParameterValues(ParameterValues);
		UTEST_TRUE(TEXT("The static parameter values hold the palette"), ParameterValues.MaterialLayerPalette == SortedPalette);

		FStaticParameterSet MaterialParameterValues;
		MaterialParameterValues.MaterialLayerPalette = SortedPalette;
		Material->GetStaticParameterValues(MaterialParameterValues);
		UTEST_TRUE(TEXT("The static parameter values of a material hold no palette"), MaterialParameterValues.MaterialLayerPalette.IsEmpty());
	}

	// A child does not get the palette of its parent
	{
		const TStrongObjectPtr<UMaterialInstanceConstant> Child(NewObject<UMaterialInstanceConstant>(GetTransientPackage(), NAME_None, RF_Transient));
		Child->GetPartial<FMaterialInstanceConstantBuildData>().SetParentEditorOnly(Instance.Get(), false);
		FStaticParameterSet ChildParameterValues;
		Child->GetStaticParameterValues(ChildParameterValues);
		UTEST_TRUE(TEXT("The static parameter values of a child hold no palette"), ChildParameterValues.MaterialLayerPalette.IsEmpty());
	}

	// (a) The palette is part of the id
	const FMaterialShaderMapId IdWithPalette = BuildShaderMapId(*Material, *Instance);
	UTEST_FALSE(TEXT("A palette changes the shader map id"), AreIdsEqual(IdWithPalette, IdWithoutPalette));
	UTEST_TRUE(TEXT("The id is the same when built again"), AreIdsEqual(BuildShaderMapId(*Material, *Instance), IdWithPalette));
	UTEST_TRUE(TEXT("The id holds the state id of the base function of a layer"), IdWithPalette.ReferencedFunctions.Contains(Assets.LayerA->StateId) && IdWithPalette.ReferencedFunctions.Contains(Assets.LayerB->StateId));
	UTEST_TRUE(TEXT("The id holds the state id of the base function of a blend"), IdWithPalette.ReferencedFunctions.Contains(Assets.Blend->StateId));
	UTEST_FALSE(TEXT("The id does not hold the state id of an entry"), IdWithPalette.ReferencedFunctions.Contains(Assets.LayerInstanceA->StateId));

	// (b) The order entries are given in does not matter
	{
		FMaterialLayerPalette Reordered;
		Reordered.Layers.Add(Assets.LayerInstanceB.Get());
		Reordered.Layers.Add(Assets.LayerInstanceA.Get());
		Reordered.Blends.Add(Assets.BlendInstance.Get());
		UTEST_TRUE(TEXT("A reordered palette is declared"), UE::MaterialLayers::SetMaterialLayerPalette(*Instance, Reordered, PaletteErrors));
		UTEST_TRUE(TEXT("The order entries are given in does not change the id"), AreIdsEqual(BuildShaderMapId(*Material, *Instance), IdWithPalette));
	}

	// (d) A value edit of an entry, with the new state id the instance editor gives it
	{
		Assets.LayerInstanceA->ScalarParameterValues.Add(FScalarParameterValue(FMaterialParameterInfo(TEXT("Roughness")), 0.5f));
		Assets.LayerInstanceA->StateId = FGuid::NewGuid();
		UTEST_TRUE(TEXT("A scalar override on an entry does not change the id"), AreIdsEqual(BuildShaderMapId(*Material, *Instance), IdWithPalette));
	}

	// (c) A static switch override on an entry
	{
		Assets.LayerInstanceA->StaticSwitchParameterValues.Emplace(FMaterialParameterInfo(SwitchName), true, true, Assets.LayerSwitchGuidA);
		const FMaterialShaderMapId IdWithSwitch = BuildShaderMapId(*Material, *Instance);
		UTEST_FALSE(TEXT("A static switch override on an entry changes the id"), AreIdsEqual(IdWithSwitch, IdWithPalette));

		Assets.LayerInstanceA->StaticSwitchParameterValues[0].Value = false;
		const FMaterialShaderMapId IdWithOtherValue = BuildShaderMapId(*Material, *Instance);
		UTEST_FALSE(TEXT("The value of a static switch override on an entry changes the id"), AreIdsEqual(IdWithOtherValue, IdWithSwitch));

		Assets.LayerInstanceA->StaticSwitchParameterValues.Reset();
		UTEST_TRUE(TEXT("Removing the static switch override restores the id"), AreIdsEqual(BuildShaderMapId(*Material, *Instance), IdWithPalette));
	}

	// An edit of the base function of an entry
	{
		Assets.LayerB->StateId = FGuid::NewGuid();
		UTEST_FALSE(TEXT("A new state id of the base function of an entry changes the id"), AreIdsEqual(BuildShaderMapId(*Material, *Instance), IdWithPalette));
	}

	// (f) A parameter collection only an entry reads, the base material does not
	{
		const TStrongObjectPtr<UMaterialParameterCollection> Collection(NewObject<UMaterialParameterCollection>(GetTransientPackage(), NAME_None, RF_Transient));
		Collection->StateId = FGuid::NewGuid();
		UMaterialExpressionCollectionParameter* CollectionRead = AddPaletteFunctionExpression<UMaterialExpressionCollectionParameter>(*Assets.LayerA);
		CollectionRead->Collection = Collection.Get();

		const FMaterialShaderMapId IdWithCollection = BuildShaderMapId(*Material, *Instance);
		UTEST_TRUE(TEXT("The id holds the state id of a collection an entry reads"), IdWithCollection.ReferencedParameterCollections.Contains(Collection->StateId));

		Collection->StateId = FGuid::NewGuid();
		UTEST_FALSE(TEXT("A new state id of a collection an entry reads changes the id"), AreIdsEqual(BuildShaderMapId(*Material, *Instance), IdWithCollection));
	}

	// (g) A parameter collection a nested function instance overrides to, the entry has no override for it
	{
		const TStrongObjectPtr<UMaterialParameterCollection> Collection(NewObject<UMaterialParameterCollection>(GetTransientPackage(), NAME_None, RF_Transient));
		Collection->StateId = FGuid::NewGuid();

		const TStrongObjectPtr<UMaterialFunction> Nested(NewObject<UMaterialFunction>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UMaterialFunction::StaticClass(), TEXT("MF_PaletteTest_Nested")), RF_Transient));
		Nested->StateId = FGuid::NewGuid();
		const TStrongObjectPtr<UMaterialFunctionInstance> NestedInstance = CreateFunctionInstance<UMaterialFunctionInstance>(Nested.Get(), TEXT("MFI_PaletteTest_Nested"), false);
		NestedInstance->ParameterCollectionParameterValues.Emplace(FMaterialParameterInfo(TEXT("Collection")), Collection.Get());

		UMaterialExpressionMaterialFunctionCall* Call = AddPaletteFunctionExpression<UMaterialExpressionMaterialFunctionCall>(*Assets.LayerA);
		Call->MaterialFunction = NestedInstance.Get();
		Assets.LayerA->GetPartial<FMaterialFunctionBuildData>().UpdateDependentFunctionCandidates();

		const FMaterialShaderMapId IdWithOverride = BuildShaderMapId(*Material, *Instance);
		UTEST_TRUE(TEXT("The id holds the state id of a collection a nested function instance overrides to"), IdWithOverride.ReferencedParameterCollections.Contains(Collection->StateId));

		Collection->StateId = FGuid::NewGuid();
		UTEST_FALSE(TEXT("A new state id of a collection a nested function instance overrides to changes the id"), AreIdsEqual(BuildShaderMapId(*Material, *Instance), IdWithOverride));
	}

	// (h) The collections an override of an entry binds, which change the code without changing a state id
	{
		const TStrongObjectPtr<UMaterialParameterCollection> CollectionA(NewObject<UMaterialParameterCollection>(GetTransientPackage(), NAME_None, RF_Transient));
		const TStrongObjectPtr<UMaterialParameterCollection> CollectionB(NewObject<UMaterialParameterCollection>(GetTransientPackage(), NAME_None, RF_Transient));
		const FMaterialShaderMapId IdBefore = BuildShaderMapId(*Material, *Instance);

		Assets.LayerInstanceA->ParameterCollectionParameterValues.Emplace(FMaterialParameterInfo(TEXT("Collection")), CollectionA.Get());
		const FMaterialShaderMapId IdWithCollectionA = BuildShaderMapId(*Material, *Instance);
		UTEST_FALSE(TEXT("A parameter collection override on an entry changes the id"), AreIdsEqual(IdWithCollectionA, IdBefore));

		Assets.LayerInstanceA->ParameterCollectionParameterValues[0].ParameterValue = CollectionB.Get();
		UTEST_FALSE(TEXT("The collection a parameter collection override binds changes the id"), AreIdsEqual(BuildShaderMapId(*Material, *Instance), IdWithCollectionA));
		Assets.LayerInstanceA->ParameterCollectionParameterValues.Reset();

		const TStrongObjectPtr<UTextureCollection> TextureCollectionA(NewObject<UTextureCollection>(GetTransientPackage(), NAME_None, RF_Transient));
		const TStrongObjectPtr<UTextureCollection> TextureCollectionB(NewObject<UTextureCollection>(GetTransientPackage(), NAME_None, RF_Transient));
		FTextureCollectionParameterValue TextureCollectionOverride;
		TextureCollectionOverride.ParameterInfo = FMaterialParameterInfo(TEXT("TextureCollection"));
		TextureCollectionOverride.ParameterValue = TextureCollectionA.Get();
		Assets.LayerInstanceA->TextureCollectionParameterValues.Add(TextureCollectionOverride);
		const FMaterialShaderMapId IdWithTextureCollectionA = BuildShaderMapId(*Material, *Instance);
		UTEST_FALSE(TEXT("A texture collection override on an entry changes the id"), AreIdsEqual(IdWithTextureCollectionA, IdBefore));

		Assets.LayerInstanceA->TextureCollectionParameterValues[0].ParameterValue = TextureCollectionB.Get();
		UTEST_FALSE(TEXT("The collection a texture collection override binds changes the id"), AreIdsEqual(BuildShaderMapId(*Material, *Instance), IdWithTextureCollectionA));
		Assets.LayerInstanceA->TextureCollectionParameterValues.Reset();

		UTEST_TRUE(TEXT("Removing the collection overrides restores the id"), AreIdsEqual(BuildShaderMapId(*Material, *Instance), IdBefore));
	}

	// (i) The properties of the texture an override of an entry binds that translation reads, not the texture itself
	{
		const TStrongObjectPtr<UTexture2D> TextureA(NewObject<UTexture2D>(GetTransientPackage(), NAME_None, RF_Transient));
		const TStrongObjectPtr<UTexture2D> TextureB(NewObject<UTexture2D>(GetTransientPackage(), NAME_None, RF_Transient));
		const FMaterialShaderMapId IdBefore = BuildShaderMapId(*Material, *Instance);

		FTextureParameterValue TextureOverride;
		TextureOverride.ParameterInfo = FMaterialParameterInfo(TEXT("Texture"));
		TextureOverride.ParameterValue = TextureA.Get();
		Assets.LayerInstanceA->TextureParameterValues.Add(TextureOverride);
		const FMaterialShaderMapId IdWithTextureA = BuildShaderMapId(*Material, *Instance);
		UTEST_FALSE(TEXT("A texture override on an entry changes the id"), AreIdsEqual(IdWithTextureA, IdBefore));

		Assets.LayerInstanceA->TextureParameterValues[0].ParameterValue = TextureB.Get();
		UTEST_TRUE(TEXT("Binding a texture with the same properties keeps the id"), AreIdsEqual(BuildShaderMapId(*Material, *Instance), IdWithTextureA));

		TextureB->AddressX = TA_Clamp;
		UTEST_FALSE(TEXT("The address mode of the texture an override binds changes the id"), AreIdsEqual(BuildShaderMapId(*Material, *Instance), IdWithTextureA));
		TextureB->AddressX = TextureA->AddressX;

		TextureB->VirtualTextureStreaming = !TextureA->VirtualTextureStreaming;
		UTEST_FALSE(TEXT("Whether the texture an override binds is virtual textured changes the id"), AreIdsEqual(BuildShaderMapId(*Material, *Instance), IdWithTextureA));
		TextureB->VirtualTextureStreaming = TextureA->VirtualTextureStreaming;

		TextureB->CompressionSettings = TC_HDR;
		UTEST_FALSE(TEXT("Whether the texture an override binds is HDR changes the id"), AreIdsEqual(BuildShaderMapId(*Material, *Instance), IdWithTextureA));
		TextureB->CompressionSettings = TextureA->CompressionSettings;

		const TStrongObjectPtr<UTextureCube> CubeTexture(NewObject<UTextureCube>(GetTransientPackage(), NAME_None, RF_Transient));
		Assets.LayerInstanceA->TextureParameterValues[0].ParameterValue = CubeTexture.Get();
		UTEST_FALSE(TEXT("The material type of the texture an override binds changes the id"), AreIdsEqual(BuildShaderMapId(*Material, *Instance), IdWithTextureA));

		Assets.LayerInstanceA->TextureParameterValues.Reset();
		UTEST_TRUE(TEXT("Removing the texture override restores the id"), AreIdsEqual(BuildShaderMapId(*Material, *Instance), IdBefore));

		const TStrongObjectPtr<UStaticSparseVolumeTexture> SparseVolumeTexture(NewObject<UStaticSparseVolumeTexture>(GetTransientPackage(), NAME_None, RF_Transient));
		FSparseVolumeTextureParameterValue SparseVolumeTextureOverride;
		SparseVolumeTextureOverride.ParameterInfo = FMaterialParameterInfo(TEXT("SparseVolumeTexture"));
		SparseVolumeTextureOverride.ParameterValue = SparseVolumeTexture.Get();
		Assets.LayerInstanceA->SparseVolumeTextureParameterValues.Add(SparseVolumeTextureOverride);
		const FMaterialShaderMapId IdWithSparseVolumeTexture = BuildShaderMapId(*Material, *Instance);
		UTEST_FALSE(TEXT("A sparse volume texture override on an entry changes the id"), AreIdsEqual(IdWithSparseVolumeTexture, IdBefore));
		SparseVolumeTexture->AddressX = SparseVolumeTexture->AddressX == TA_Clamp ? TA_Wrap : TA_Clamp;
		UTEST_FALSE(TEXT("The address mode of the sparse volume texture an override binds changes the id"), AreIdsEqual(BuildShaderMapId(*Material, *Instance), IdWithSparseVolumeTexture));
		Assets.LayerInstanceA->SparseVolumeTextureParameterValues.Reset();
		UTEST_TRUE(TEXT("Removing the sparse volume texture override restores the id"), AreIdsEqual(BuildShaderMapId(*Material, *Instance), IdBefore));
	}

	// (e) An empty palette removes it
	UTEST_TRUE(TEXT("An empty palette is declared"), UE::MaterialLayers::SetMaterialLayerPalette(*Instance, FMaterialLayerPalette(), PaletteErrors));
	{
		const FStaticParameterSet OwnParameters = Instance->GetStaticParameters();
		UTEST_TRUE(TEXT("An empty palette removes the palette"), OwnParameters.MaterialLayerPalette.IsEmpty());
		UTEST_TRUE(TEXT("The instance returns no palette"), Instance->GetOwnMaterialLayerPalette() == nullptr);
		UTEST_FALSE(TEXT("Without a palette the instance has no static parameters"), Instance->HasStaticParameters());

		FStaticParameterSet ParameterValues;
		Instance->GetStaticParameterValues(ParameterValues);
		UTEST_TRUE(TEXT("The static parameter values hold no palette"), ParameterValues.MaterialLayerPalette.IsEmpty());
		UTEST_TRUE(TEXT("Without a palette the id is the one of the instance before it had one"), AreIdsEqual(BuildShaderMapId(*Material, *Instance), IdWithoutPalette));
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
