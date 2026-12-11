// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "MaterialCachedData.h"
#include "MaterialQualityLevel.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialExpressionBreakMaterialAttributes.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialExpressionCollectionTransform.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionFunctionInput.h"
#include "Materials/MaterialExpressionFunctionOutput.h"
#include "Materials/MaterialExpressionMakeMaterialAttributes.h"
#include "Materials/MaterialExpressionMaterialAttributeLayers.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialExpressionQualitySwitch.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionSetMaterialAttributes.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialFunctionBuildData.h"
#include "Materials/MaterialLayersFunctions.h"
#include "Materials/MaterialParameterCollection.h"
#include "Misc/Crc.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

/**
 * What UMaterial::UpdateCachedExpressionData learns from the expressions that call functions, stack layers, switch on quality,
 * read parameter collections and build material attributes. Each of these expression types has its own analysis, and a material
 * that holds all of them shows that each one runs and that they don't overwrite each other's results.
 */
namespace MaterialCachedExpressionAnalysisTests
{
	template <typename ExpressionType>
	static ExpressionType* AddMaterialExpression(UMaterial& InOutMaterial)
	{
		ExpressionType* Expression = NewObject<ExpressionType>(&InOutMaterial);
		InOutMaterial.GetPartial<FMaterialBuildData>().GetExpressionCollection().AddExpression(Expression);
		Expression->Material = &InOutMaterial;
		return Expression;
	}

	template <typename ExpressionType>
	static ExpressionType* AddFunctionExpression(UMaterialFunction& InOutFunction)
	{
		ExpressionType* Expression = NewObject<ExpressionType>(&InOutFunction);
		InOutFunction.GetPartial<FMaterialFunctionBuildData>().GetExpressionCollection().AddExpression(Expression);
		Expression->Function = &InOutFunction;
		return Expression;
	}

	static UMaterialExpressionScalarParameter* AddScalarParameter(UMaterialFunction& InOutFunction, FName InName, float InValue)
	{
		UMaterialExpressionScalarParameter* Parameter = AddFunctionExpression<UMaterialExpressionScalarParameter>(InOutFunction);
		Parameter->ParameterName = InName;
		Parameter->DefaultValue = InValue;
		return Parameter;
	}

	static UMaterialExpressionFunctionOutput* AddOutput(UMaterialFunction& InOutFunction, UMaterialExpression* InSource)
	{
		UMaterialExpressionFunctionOutput* Output = AddFunctionExpression<UMaterialExpressionFunctionOutput>(InOutFunction);
		Output->OutputName = TEXT("Result");
		Output->A.Connect(0, InSource);
		Output->ConditionallyGenerateId(true);
		return Output;
	}

	static TStrongObjectPtr<UMaterialFunction> CreateFunction(EMaterialFunctionUsage InUsage)
	{
		TStrongObjectPtr<UMaterialFunction> Function(NewObject<UMaterialFunction>(GetTransientPackage(), NAME_None, RF_Transient));
		Function->SetMaterialFunctionUsage(InUsage);
		Function->StateId = FGuid::NewGuid();
		return Function;
	}

	/** A function whose output is the scalar parameter InParameterName. */
	static TStrongObjectPtr<UMaterialFunction> CreateParameterFunction(FName InParameterName)
	{
		TStrongObjectPtr<UMaterialFunction> Function = CreateFunction(EMaterialFunctionUsage::Default);
		UMaterialExpressionScalarParameter* Parameter = AddScalarParameter(*Function, InParameterName, 1.0f);
		AddOutput(*Function, Parameter);
		return Function;
	}

	/** A function that calls InCalled and holds the scalar parameter InParameterName. */
	static TStrongObjectPtr<UMaterialFunction> CreateCallingFunction(UMaterialFunction& InCalled, FName InParameterName)
	{
		TStrongObjectPtr<UMaterialFunction> Function = CreateFunction(EMaterialFunctionUsage::Default);
		AddScalarParameter(*Function, InParameterName, 2.0f);

		UMaterialExpressionMaterialFunctionCall* Call = AddFunctionExpression<UMaterialExpressionMaterialFunctionCall>(*Function);
		Call->MaterialFunction = &InCalled;
		Call->UpdateFromFunctionResource();
		AddOutput(*Function, Call);

		// The analysis reaches called functions through this list, which the editor refreshes whenever the function changes.
		Function->GetPartial<FMaterialFunctionBuildData>().UpdateDependentFunctionCandidates();
		return Function;
	}

	/** A material layer that writes the scalar parameter InParameterName to Roughness. */
	static TStrongObjectPtr<UMaterialFunction> CreateLayer(FName InParameterName)
	{
		TStrongObjectPtr<UMaterialFunction> Function = CreateFunction(EMaterialFunctionUsage::MaterialLayer);
		UMaterialExpressionScalarParameter* Parameter = AddScalarParameter(*Function, InParameterName, 0.25f);

		UMaterialExpressionMakeMaterialAttributes* Make = AddFunctionExpression<UMaterialExpressionMakeMaterialAttributes>(*Function);
		Make->Roughness.Connect(0, Parameter);
		AddOutput(*Function, Make);
		return Function;
	}

	static UMaterialExpressionBreakMaterialAttributes* AddBlendInput(UMaterialFunction& InOutFunction, FName InName, EBlendInputRelevance InRelevance, int32 InSortPriority)
	{
		UMaterialExpressionFunctionInput* Input = AddFunctionExpression<UMaterialExpressionFunctionInput>(InOutFunction);
		Input->InputName = InName;
		Input->InputType = FunctionInput_MaterialAttributes;
		Input->BlendInputRelevance = InRelevance;
		Input->SortPriority = InSortPriority;
		Input->ConditionallyGenerateId(true);

		UMaterialExpressionBreakMaterialAttributes* Break = AddFunctionExpression<UMaterialExpressionBreakMaterialAttributes>(InOutFunction);
		Break->MaterialAttributes.Connect(0, Input);
		return Break;
	}

	/** A layer blend that keeps the top layer's Roughness and writes the scalar parameter InParameterName to Specular. */
	static TStrongObjectPtr<UMaterialFunction> CreateBlend(FName InParameterName)
	{
		// Break Material Attributes outputs follow its attribute order: BaseColor, Metallic, Specular, Roughness, ...
		constexpr int32 BreakOutputRoughness = 3;

		TStrongObjectPtr<UMaterialFunction> Function = CreateFunction(EMaterialFunctionUsage::MaterialLayerBlend);
		AddBlendInput(*Function, TEXT("Bottom"), EBlendInputRelevance::Bottom, 0);
		UMaterialExpressionBreakMaterialAttributes* Top = AddBlendInput(*Function, TEXT("Top"), EBlendInputRelevance::Top, 1);
		UMaterialExpressionScalarParameter* Parameter = AddScalarParameter(*Function, InParameterName, 0.5f);

		UMaterialExpressionMakeMaterialAttributes* Make = AddFunctionExpression<UMaterialExpressionMakeMaterialAttributes>(*Function);
		Make->Roughness.Connect(BreakOutputRoughness, Top);
		Make->Specular.Connect(0, Parameter);
		AddOutput(*Function, Make);
		return Function;
	}

	static TStrongObjectPtr<UMaterialParameterCollection> CreateCollection()
	{
		TStrongObjectPtr<UMaterialParameterCollection> Collection(NewObject<UMaterialParameterCollection>(GetTransientPackage(), NAME_None, RF_Transient));
		Collection->StateId = FGuid::NewGuid();
		return Collection;
	}

	static TStrongObjectPtr<UMaterial> CreateMaterial()
	{
		TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient));
		Material->bUseMaterialAttributes = true;
		return Material;
	}

	static int32 FindFunctionInfo(const FMaterialCachedExpressionData& InData, const UMaterialFunctionInterface* InFunction)
	{
		return InData.FunctionInfos.IndexOfByPredicate([InFunction](const FMaterialFunctionInfo& Info) { return Info.Function == InFunction; });
	}

	static bool HasScalarParameter(const UMaterialInterface& InMaterial, FName InName, EMaterialParameterAssociation InAssociation, int32 InIndex)
	{
		TArray<FMaterialParameterInfo> Infos;
		TArray<FGuid> Ids;
		InMaterial.GetAllParameterInfoOfType(EMaterialParameterType::Scalar, Infos, Ids);
		return Infos.Contains(FMaterialParameterInfo(InName, InAssociation, InIndex));
	}

	static bool HasCollectionInfo(const FMaterialCachedExpressionData& InData, const UMaterialParameterCollection* InCollection)
	{
		return InData.ParameterCollectionInfos.ContainsByPredicate([InCollection](const FMaterialParameterCollectionInfo& Info)
		{
			return Info.ParameterCollection == InCollection && Info.StateId == InCollection->StateId;
		});
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMaterialCachedExpressionAnalysisTest,
	"System.Engine.Materials.CachedExpressionData.ExpressionAnalysis",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMaterialCachedExpressionAnalysisTest::RunTest(const FString& Parameters)
{
	using namespace MaterialCachedExpressionAnalysisTests;

	// An empty material shows what every material gets whatever its expressions are: the quality levels the platform's
	// Substrate settings mark, and the function state CRC before any function is folded in.
	TStrongObjectPtr<UMaterial> BaselineMaterial = CreateMaterial();
	BaselineMaterial->UpdateCachedExpressionData();
	const TArray<bool> BaselineQualityLevels = BaselineMaterial->GetCachedExpressionData().QualityLevelsUsed;

	TStrongObjectPtr<UMaterial> Material = CreateMaterial();

	// A function call whose function calls another function.
	TStrongObjectPtr<UMaterialFunction> Inner = CreateParameterFunction(TEXT("InnerValue"));
	TStrongObjectPtr<UMaterialFunction> Outer = CreateCallingFunction(*Inner, TEXT("OuterValue"));
	UMaterialExpressionMaterialFunctionCall* OuterCall = AddMaterialExpression<UMaterialExpressionMaterialFunctionCall>(*Material);
	OuterCall->MaterialFunction = Outer.Get();

	// A layer stack that uses one layer function twice.
	TStrongObjectPtr<UMaterialFunction> Layer = CreateLayer(TEXT("LayerValue"));
	TStrongObjectPtr<UMaterialFunction> Blend = CreateBlend(TEXT("BlendValue"));
	FMaterialLayersFunctions Stack;
	Stack.AddDefaultBackgroundLayer();
	Stack.AppendBlendedLayer();
	Stack.Layers[0] = Layer.Get();
	Stack.Layers[1] = Layer.Get();
	Stack.Blends[0] = Blend.Get();
	UMaterialExpressionMaterialAttributeLayers* Layers = AddMaterialExpression<UMaterialExpressionMaterialAttributeLayers>(*Material);
	Layers->DefaultLayers = Stack;

	// A quality switch where Low is wired like Default, one level differs and the others are unconnected. The level that
	// differs is one the baseline leaves unmarked, so seeing it marked proves the switch was analyzed.
	const EMaterialQualityLevel::Type SwitchCandidates[] = { EMaterialQualityLevel::High, EMaterialQualityLevel::Epic, EMaterialQualityLevel::Medium };
	int32 SwitchedLevel = INDEX_NONE;
	for (EMaterialQualityLevel::Type Candidate : SwitchCandidates)
	{
		if (!BaselineQualityLevels[Candidate])
		{
			SwitchedLevel = Candidate;
			break;
		}
	}
	UMaterialExpressionConstant* DefaultValue = AddMaterialExpression<UMaterialExpressionConstant>(*Material);
	UMaterialExpressionConstant* SwitchedValue = AddMaterialExpression<UMaterialExpressionConstant>(*Material);
	UMaterialExpressionQualitySwitch* QualitySwitch = AddMaterialExpression<UMaterialExpressionQualitySwitch>(*Material);
	QualitySwitch->Default.Connect(0, DefaultValue);
	QualitySwitch->Inputs[EMaterialQualityLevel::Low].Connect(0, DefaultValue);
	if (SwitchedLevel != INDEX_NONE)
	{
		QualitySwitch->Inputs[SwitchedLevel].Connect(0, SwitchedValue);
	}

	// Two reads of one collection, a transform with another, and a read with no collection.
	TStrongObjectPtr<UMaterialParameterCollection> ReadCollection = CreateCollection();
	TStrongObjectPtr<UMaterialParameterCollection> TransformCollection = CreateCollection();
	AddMaterialExpression<UMaterialExpressionCollectionParameter>(*Material)->Collection = ReadCollection.Get();
	AddMaterialExpression<UMaterialExpressionCollectionParameter>(*Material)->Collection = ReadCollection.Get();
	AddMaterialExpression<UMaterialExpressionCollectionTransform>(*Material)->Collection = TransformCollection.Get();
	AddMaterialExpression<UMaterialExpressionCollectionParameter>(*Material);

	// Attributes set by a Make node and a Set node, next to a Set pin that is created but left unconnected.
	UMaterialExpressionConstant* AttributeValue = AddMaterialExpression<UMaterialExpressionConstant>(*Material);
	UMaterialExpressionMakeMaterialAttributes* Make = AddMaterialExpression<UMaterialExpressionMakeMaterialAttributes>(*Material);
	Make->BaseColor.Connect(0, AttributeValue);
	UMaterialExpressionSetMaterialAttributes* Set = AddMaterialExpression<UMaterialExpressionSetMaterialAttributes>(*Material);
	Set->ConnectInputAttribute(MP_EmissiveColor, AttributeValue);
	Set->CreateOrGetInputAttribute(MP_Opacity);

	Material->UpdateCachedExpressionData();
	const FMaterialCachedExpressionData& Data = Material->GetCachedExpressionData();

	// Function calls: called functions come before their callers, with their state, and their parameters belong to the material.
	const int32 InnerIndex = FindFunctionInfo(Data, Inner.Get());
	const int32 OuterIndex = FindFunctionInfo(Data, Outer.Get());
	TestTrue(TEXT("The called function is recorded"), OuterIndex != INDEX_NONE);
	TestTrue(TEXT("The function it calls is recorded before it"), InnerIndex != INDEX_NONE && InnerIndex < OuterIndex);
	if (InnerIndex != INDEX_NONE && OuterIndex != INDEX_NONE)
	{
		TestEqual(TEXT("The called function's state is recorded"), Data.FunctionInfos[OuterIndex].StateId, Outer->StateId);
		TestEqual(TEXT("The nested function's state is recorded"), Data.FunctionInfos[InnerIndex].StateId, Inner->StateId);
	}
	// The baseline material calls no functions, so its CRC is the value folding starts from.
	uint32 ExpectedStateCRC = BaselineMaterial->GetCachedExpressionData().FunctionInfosStateCRC;
	for (const FMaterialFunctionInfo& Info : Data.FunctionInfos)
	{
		ExpectedStateCRC = FCrc::TypeCrc32(Info.StateId, ExpectedStateCRC);
	}
	TestEqual(TEXT("Every recorded function's state is folded into the state CRC, in order"), Data.FunctionInfosStateCRC, ExpectedStateCRC);
	TestTrue(TEXT("The called function's parameter is global"), HasScalarParameter(*Material, TEXT("OuterValue"), GlobalParameter, INDEX_NONE));
	TestTrue(TEXT("The nested function's parameter is global"), HasScalarParameter(*Material, TEXT("InnerValue"), GlobalParameter, INDEX_NONE));
	TestEqual(TEXT("The call node takes its outputs from the function"), OuterCall->FunctionOutputs.Num(), 1);

	// Layers: the stack is recorded, and each parameter is keyed by the layer or blend that holds it.
	TestTrue(TEXT("The material has layers"), Data.bHasMaterialLayers);
	TestTrue(TEXT("The stack's layers are recorded"), Data.MaterialLayers.Layers == Stack.GetRuntime().Layers);
	TestTrue(TEXT("The stack's blends are recorded"), Data.MaterialLayers.Blends == Stack.GetRuntime().Blends);
	TestTrue(TEXT("The bottom layer's parameter is a layer parameter"), HasScalarParameter(*Material, TEXT("LayerValue"), LayerParameter, 0));
	TestTrue(TEXT("The top layer's parameter is a layer parameter"), HasScalarParameter(*Material, TEXT("LayerValue"), LayerParameter, 1));
	TestTrue(TEXT("The blend's parameter is a blend parameter"), HasScalarParameter(*Material, TEXT("BlendValue"), BlendParameter, 0));
	TestTrue(TEXT("The layer function is recorded"), FindFunctionInfo(Data, Layer.Get()) != INDEX_NONE);
	TestTrue(TEXT("The blend function is recorded"), FindFunctionInfo(Data, Blend.Get()) != INDEX_NONE);

	// Quality switch: only a level wired differently from Default needs its own resource.
	if (SwitchedLevel == INDEX_NONE)
	{
		AddWarning(TEXT("The platform's Substrate settings mark High, Epic and Medium on every material, so no level can show the switch's effect"));
	}
	for (int32 Level = 0; Level < EMaterialQualityLevel::Num; ++Level)
	{
		const bool bExpectedUsed = BaselineQualityLevels[Level] || Level == SwitchedLevel;
		TestEqual(*FString::Printf(TEXT("%s is used only if wired differently from Default or marked by the platform"), *LexToString(EMaterialQualityLevel::Type(Level))),
			bool(Data.QualityLevelsUsed[Level]), bExpectedUsed);
	}

	// Collections: each collection is recorded once with its state.
	TestEqual(TEXT("Each collection is recorded once"), Data.ParameterCollectionInfos.Num(), 2);
	TestTrue(TEXT("The read collection is recorded"), HasCollectionInfo(Data, ReadCollection.Get()));
	TestTrue(TEXT("The transform's collection is recorded"), HasCollectionInfo(Data, TransformCollection.Get()));

	// Attributes: connected Make and Set pins, here and inside the layer functions, mark their properties connected.
	TestTrue(TEXT("BaseColor from the Make node is connected"), Data.IsPropertyConnected(MP_BaseColor));
	TestTrue(TEXT("EmissiveColor from the Set node is connected"), Data.IsPropertyConnected(MP_EmissiveColor));
	TestTrue(TEXT("Roughness from the layers is connected"), Data.IsPropertyConnected(MP_Roughness));
	TestTrue(TEXT("Specular from the blend is connected"), Data.IsPropertyConnected(MP_Specular));
	TestFalse(TEXT("Opacity, an unconnected Set pin, is not connected"), Data.IsPropertyConnected(MP_Opacity));
	TestFalse(TEXT("Metallic, set nowhere, is not connected"), Data.IsPropertyConnected(MP_Metallic));

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
