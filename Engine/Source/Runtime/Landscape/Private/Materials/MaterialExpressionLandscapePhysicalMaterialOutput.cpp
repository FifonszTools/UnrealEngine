// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialExpressionLandscapePhysicalMaterialOutput.h"

#include "EdGraph/EdGraphNode.h"
#include "Engine/Engine.h"
#include "EngineGlobals.h"
#include "MaterialCompiler.h"
#include "Materials/MaterialExpressionEditorFunctions.h"
#include "Materials/MaterialExpressionGraphData.h"
#include "Materials/Translation/MaterialEmitter.h"
#if WITH_EDITOR
#include "MIR/MIRTypes.h"
#endif
#include "PhysicalMaterials/PhysicalMaterial.h"

#if WITH_EDITOR
#include "Editor/IEditorMaterialGraphProvider.h"
#endif // WITH_EDITOR

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialExpressionLandscapePhysicalMaterialOutput)

#define LOCTEXT_NAMESPACE "Landscape"

#if WITH_EDITOR
UMaterialExpressionLandscapePhysicalMaterialOutput::UMaterialExpressionLandscapePhysicalMaterialOutput(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	// Structure to hold one-time initialization
	struct FConstructorStatics
	{
		FText NAME_Landscape;
		FConstructorStatics()
			: NAME_Landscape(LOCTEXT("Landscape", "Landscape"))
		{
		}
	};
	static FConstructorStatics ConstructorStatics;

#if WITH_EDITORONLY_DATA
	MenuCategories.Add(ConstructorStatics.NAME_Landscape);

	// No outputs
	Outputs.Reset();
#endif
}

void UMaterialExpressionLandscapePhysicalMaterialOutput::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(FString("Landscape Physical Material Output"));
}

TArrayView<FExpressionInput*> UMaterialExpressionLandscapePhysicalMaterialOutput::GetInputsView()
{
	CachedInputs.Empty();
	CachedInputs.Reserve(Inputs.Num());
	for (auto& Input : Inputs)
	{
		CachedInputs.Add(&Input.Input);
	}
	return CachedInputs;
}

FExpressionInput* UMaterialExpressionLandscapePhysicalMaterialOutput::GetInput(int32 InputIndex)
{
	return Inputs.IsValidIndex(InputIndex) ? &Inputs[InputIndex].Input : nullptr;
}


FName UMaterialExpressionLandscapePhysicalMaterialOutput::GetInputName(int32 InputIndex) const
{
	UPhysicalMaterial* PhysicalMaterial = Inputs[InputIndex].PhysicalMaterial;
	if (PhysicalMaterial != nullptr)
	{
		return PhysicalMaterial->GetFName();
	}

	return NAME_None;
}

int32 UMaterialExpressionLandscapePhysicalMaterialOutput::Compile(class FMaterialCompiler* Compiler, int32 OutputIndex)
{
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

void UMaterialExpressionLandscapePhysicalMaterialOutput::Build(FMaterialEmitter& Em)
{
	TArray<MIR::FValueRef, TInlineAllocator<MaxPhysicalMaterials>> PhysicalMaterialRefs;

	for (int32 InputIndex = 0; InputIndex < Inputs.Num(); ++InputIndex)
	{
		const FPhysicalMaterialInput& PhysicalMaterialInput = Inputs[InputIndex];
		if (PhysicalMaterialInput.PhysicalMaterial == nullptr)
		{
			// Flow the error through the custom output slot so it reports only if this output is live.
			PhysicalMaterialRefs.Add(Em.Errorf(TEXT("Physical material not set on input [%i]."), InputIndex));
		}
		else
		{
			PhysicalMaterialRefs.Add(Em.Input(&PhysicalMaterialInput.Input));
		}
	}

	// Only the landscape physical material pass reads these, so keep them out of every other pixel shader.
	Em.SetCustomOutputs(TEXTVIEW("PhysicalMaterial"), PhysicalMaterialRefs, EMaterialOutputFrequency::PerPixel, EMaterialCustomOutputEvaluation::DedicatedEntryPoint);
}

void UMaterialExpressionLandscapePhysicalMaterialOutput::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	if (PropertyChangedEvent.MemberProperty)
	{
		const FName PropertyName = PropertyChangedEvent.MemberProperty->GetFName();
		if (PropertyName == GET_MEMBER_NAME_CHECKED(UMaterialExpressionLandscapePhysicalMaterialOutput, Inputs))
		{
			if (UEdGraphNode* GraphNode = GetPartial<FMaterialExpressionGraphData>().GraphNode)
			{
				GEditorMaterialGraphProvider->RecreateAndLinkMaterialGraphNode(GraphNode);
			}
		}
	}
}
#endif // WITH_EDITOR

#undef LOCTEXT_NAMESPACE

