// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialExpressionDynamicLayers.h"

#if WITH_EDITOR
#include "EdGraph/EdGraphNode.h"
#include "MaterialCompiler.h"
#include "Materials/MaterialAggregate.h"
#include "Materials/MaterialAttributesAggregate.h"
#include "Materials/MaterialExpressionGraphData.h"
#include "Materials/MaterialLayerSignature.h"
#include "Materials/MaterialLayerSlotTable.h"
#endif // WITH_EDITOR

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialExpressionDynamicLayers)

#define LOCTEXT_NAMESPACE "MaterialExpression"

#if WITH_EDITOR

UMaterialExpressionDynamicLayers::UMaterialExpressionDynamicLayers(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
#if WITH_EDITORONLY_DATA
	MenuCategories.Add(LOCTEXT("Layers", "Layers"));
#endif
}

UE::MaterialLayers::FLayerSignature UMaterialExpressionDynamicLayers::GetSignature() const
{
	// A null payload means MaterialAttributes, the signature never holds the MaterialAttributes aggregate.
	UE::MaterialLayers::FLayerSignature Signature;
	if (PayloadAggregate != MaterialAttributesAggregate::Get())
	{
		Signature.Payload = PayloadAggregate;
	}
	Signature.ReadOnly = ReadOnlyAggregate;
	return Signature;
}

void UMaterialExpressionDynamicLayers::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	// The type of the Input pin and of the output follows PayloadAggregate.
	const FName MemberPropertyName = PropertyChangedEvent.GetMemberPropertyName();
	if (MemberPropertyName != GET_MEMBER_NAME_CHECKED(UMaterialExpressionDynamicLayers, PayloadAggregate)
		&& MemberPropertyName != GET_MEMBER_NAME_CHECKED(UMaterialExpressionDynamicLayers, ReadOnlyAggregate))
	{
		return;
	}

	// The ReadOnly pin exists only when ReadOnlyAggregate is set, and nothing reads a connection left on it.
	if (!ReadOnlyAggregate)
	{
		ReadOnly = FExpressionInput();
	}
	if (UEdGraphNode* GraphNode = GetPartial<FMaterialExpressionGraphData>().GraphNode)
	{
		GraphNode->ReconstructNode();
	}
}

int32 UMaterialExpressionDynamicLayers::Compile(FMaterialCompiler* Compiler, int32 OutputIndex)
{
	return Compiler->Errorf(TEXT("Dynamic Layers requires the new material translator."));
}

void UMaterialExpressionDynamicLayers::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("Dynamic Layers"));
}

FExpressionInput* UMaterialExpressionDynamicLayers::GetInput(int32 InputIndex)
{
	switch (InputIndex)
	{
		case 0: return &Input;
		case 1: return ReadOnlyAggregate ? &ReadOnly : nullptr;
		default: return nullptr;
	}
}

FName UMaterialExpressionDynamicLayers::GetInputName(int32 InputIndex) const
{
	switch (InputIndex)
	{
		case 0: return TEXT("Input");
		case 1: return TEXT("ReadOnly");
		default: return NAME_None;
	}
}

void UMaterialExpressionDynamicLayers::GetIncludeFilePaths(TSet<FString>& OutIncludeFilePaths) const
{
	// The generated code of the material includes the layer accessors when it runs a palette. The generated code is not
	// a file the shader map id hashes, so the accessors are keyed as an include of the expression.
	OutIncludeFilePaths.Add(UE::MaterialLayers::AccessorShaderFilePath);
}

EMaterialValueType UMaterialExpressionDynamicLayers::GetInputValueType(int32 InputIndex)
{
	if (InputIndex == 0)
	{
		return GetOutputValueType(0);
	}
	return InputIndex == 1 && ReadOnlyAggregate == MaterialAttributesAggregate::Get() ? MCT_MaterialAttributes : MCT_Unknown;
}

EMaterialValueType UMaterialExpressionDynamicLayers::GetOutputValueType(int32 OutputIndex)
{
	return !PayloadAggregate || PayloadAggregate == MaterialAttributesAggregate::Get() ? MCT_MaterialAttributes : MCT_Unknown;
}

bool UMaterialExpressionDynamicLayers::IsResultMaterialAttributes(int32 OutputIndex, TMaterialRecursionGuard<UMaterialExpression> RecursionGuard)
{
	return GetOutputValueType(OutputIndex) == MCT_MaterialAttributes;
}

#endif // WITH_EDITOR

#undef LOCTEXT_NAMESPACE
