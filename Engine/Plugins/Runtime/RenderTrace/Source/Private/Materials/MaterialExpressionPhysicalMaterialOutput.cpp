// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialExpressionPhysicalMaterialOutput.h"

#if WITH_EDITOR
#include "EdGraph/EdGraphNode.h"
#include "Editor/IEditorMaterialGraphProvider.h"
#include "MaterialCompiler.h"
#include "Materials/Material.h"
#include "Materials/MaterialEngineData.h"
#include "Materials/MaterialExpressionEditorFunctions.h"
#include "Materials/MaterialExpressionGraphData.h"
#include "Materials/MaterialInterfaceEngineData.h"
#include "Materials/Translation/MaterialEmitter.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#endif // WITH_EDITOR

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialExpressionPhysicalMaterialOutput)

#define LOCTEXT_NAMESPACE "RenderTrace"

#if WITH_EDITOR

UMaterialExpressionPhysicalMaterialOutput::UMaterialExpressionPhysicalMaterialOutput(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	struct FConstructorStatics
	{
		FText NAME_RenderTrace;
		FConstructorStatics()
			: NAME_RenderTrace(LOCTEXT("RenderTrace", "Render Trace"))
		{
		}
	};
	static FConstructorStatics ConstructorStatics;

	MenuCategories.Add(ConstructorStatics.NAME_RenderTrace);

	// No outputs
	Outputs.Reset();
}

const UPhysicalMaterial* UMaterialExpressionPhysicalMaterialOutput::GetInputMaterialFromMap(int32 Index) const
{
	if (Material != nullptr)
	{
		return Material->GetPartial<FMaterialInterfaceEngineData>().GetPhysicalMaterialFromMap(Index);
	}
	return nullptr;
}

void UMaterialExpressionPhysicalMaterialOutput::FillMaterialNames()
{
	if (Material)
	{
		TArray<TObjectPtr<class UPhysicalMaterial>> MaterialArray;
		MaterialArray.Empty(Inputs.Num());
		for (auto& Input : Inputs)
		{
			MaterialArray.Add(Input.PhysicalMaterial);
		}
		Material->GetPartial<FMaterialEngineData>().SetRenderTracePhysicalMaterialOutputs(MaterialArray);
	}
}

void UMaterialExpressionPhysicalMaterialOutput::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(FString(TEXT("Physical Material Output")));
}

TArrayView<FExpressionInput*> UMaterialExpressionPhysicalMaterialOutput::GetInputsView()
{
	CachedInputs.Empty();
	CachedInputs.Reserve(Inputs.Num());
	for (auto& Input : Inputs)
	{
		CachedInputs.Add(&Input.Input);
	}
	return CachedInputs;
}

FExpressionInput* UMaterialExpressionPhysicalMaterialOutput::GetInput(int32 InputIndex)
{
	return Inputs.IsValidIndex(InputIndex) ? &Inputs[InputIndex].Input : nullptr;
}

FName UMaterialExpressionPhysicalMaterialOutput::GetInputName(int32 InputIndex) const
{
	UPhysicalMaterial* PhysicalMaterial = Inputs[InputIndex].PhysicalMaterial;
	if (PhysicalMaterial != nullptr)
	{
		return PhysicalMaterial->GetFName();
	}
	return NAME_None;
}

int32 UMaterialExpressionPhysicalMaterialOutput::Compile(class FMaterialCompiler* Compiler, int32 OutputIndex)
{
	// In PhysicalMaterialSampler.usf
	if (OutputIndex >= 16)
	{
		return UE::Materials::CompilerError(*this, Compiler, TEXT("PhysicalMaterialSampler.usf only supports 16 inputs."));
	}

	if (Inputs.IsValidIndex(OutputIndex))
	{
		if (Inputs[OutputIndex].PhysicalMaterial == nullptr)
		{
			return UE::Materials::CompilerError(*this, Compiler, TEXT("Physical material not set."));
		}

		if (Inputs[OutputIndex].Input.Expression == nullptr)
		{
			return UE::Materials::CompilerError(*this, Compiler, TEXT("Input missing."));
		}

		return Compiler->CustomOutput(this, OutputIndex, Inputs[OutputIndex].Input.Compile(Compiler));
	}

	return INDEX_NONE;
}

void UMaterialExpressionPhysicalMaterialOutput::Build(FMaterialEmitter& Em)
{
	TArray<MIR::FValueRef, TInlineAllocator<16>> OutputValues;
	OutputValues.Reserve(Inputs.Num());

	// PhysicalMaterialSampler.usf hardcodes calls to GetRenderTracePhysicalMaterial0..15.
	// Flow errors through the custom output slots so they report only if this output is live.
	if (Inputs.Num() > 16)
	{
		OutputValues.Add(Em.Error(TEXTVIEW("PhysicalMaterialSampler.usf only supports 16 inputs.")));
		Em.SetCustomOutputs(TEXTVIEW("RenderTracePhysicalMaterial"), OutputValues, EMaterialOutputFrequency::PerPixel);
		return;
	}

	for (FPhysicalMaterialTraceInput const& Slot : Inputs)
	{
		if (Slot.PhysicalMaterial == nullptr)
		{
			OutputValues.Add(Em.Error(TEXTVIEW("Physical material not set.")));
			continue;
		}

		if (Slot.Input.Expression == nullptr)
		{
			OutputValues.Add(Em.Error(TEXTVIEW("Input missing.")));
			continue;
		}

		// The shader treats each output as a scalar float contribution weight.
		OutputValues.Add(Em.CastToFloat(Em.Input(&Slot.Input), 1));
	}

	Em.SetCustomOutputs(TEXTVIEW("RenderTracePhysicalMaterial"), OutputValues, EMaterialOutputFrequency::PerPixel);
}

void UMaterialExpressionPhysicalMaterialOutput::PostLoad()
{
	Super::PostLoad();
	FillMaterialNames();
}

void UMaterialExpressionPhysicalMaterialOutput::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	if (PropertyChangedEvent.MemberProperty)
	{
		const FName PropertyName = PropertyChangedEvent.MemberProperty->GetFName();
		if (PropertyName == GET_MEMBER_NAME_CHECKED(UMaterialExpressionPhysicalMaterialOutput, Inputs))
		{
			FillMaterialNames();

			if (UEdGraphNode* GraphNode = GetPartial<FMaterialExpressionGraphData>().GraphNode)
			{
				GEditorMaterialGraphProvider->RecreateAndLinkMaterialGraphNode(GraphNode);
			}
		}
	}
}

int32 UMaterialExpressionPhysicalMaterialOutput::GetNumOutputs() const 
{ 
	return Inputs.Num(); 
}
#endif // WITH_EDITOR

#undef LOCTEXT_NAMESPACE

