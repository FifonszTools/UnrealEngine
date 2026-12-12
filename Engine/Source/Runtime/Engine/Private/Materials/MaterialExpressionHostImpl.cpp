// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialExpressionHostImpl.h"

#include "Materials/MaterialSharedBuild.h"
#include "UObject/RenderingObjectVersion.h"
#include "UObject/UE5MainStreamObjectVersion.h"

#if WITH_EDITOR
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "Editor/IEditorMaterialGraphProvider.h"
#include "MaterialCompiler.h"
#include "MaterialExpressionIO.h"
#include "MaterialExpressionSettings.h"
#include "MaterialShared.h"
#include "Materials/Material.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionBreakMaterialAttributes.h"
#include "Materials/MaterialExpressionComment.h"
#include "Materials/MaterialExpressionEditorFunctions.h"
#include "Materials/MaterialExpressionGraphData.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionRerouteBase.h"
#include "Materials/MaterialSharedPrivate.h"
#include "Materials/Translation/MaterialEmitter.h"
#endif // WITH_EDITOR

#if WITH_EDITOR
IEditorMaterialGraphProvider* GEditorMaterialGraphProvider = nullptr;

//Reorder the output index for any FExpressionInput connected to a UMaterialExpressionBreakMaterialAttributes.
//If the order of pins in the material results or the make/break attributes nodes changes
//then the OutputIndex stored in any FExpressionInput coming from UMaterialExpressionBreakMaterialAttributes will be wrong and needs reordering.
void DoMaterialAttributeReorder(FExpressionInput* Input, const FPackageFileVersion& UEVer, int32 RenderObjVer, int32 UE5MainVer)
{
	if (Input && Input->Expression && Input->Expression->IsA(UMaterialExpressionBreakMaterialAttributes::StaticClass()))
	{
		if (UEVer < VER_UE4_MATERIAL_ATTRIBUTES_REORDERING)
		{
			switch (Input->OutputIndex)
			{
			case 4: Input->OutputIndex = 7; break;
			case 5: Input->OutputIndex = 4; break;
			case 6: Input->OutputIndex = 5; break;
			case 7: Input->OutputIndex = 6; break;
			}
		}

		if (UEVer < VER_UE4_FIX_REFRACTION_INPUT_MASKING && Input->OutputIndex == 13)
		{
			Input->Mask = 1;
			Input->MaskR = 1;
			Input->MaskG = 1;
			Input->MaskB = 1;
			Input->MaskA = 0;
		}

		// closest version to the clear coat change
		if (UEVer < VER_UE4_ADD_ROOTCOMPONENT_TO_FOLIAGEACTOR && Input->OutputIndex >= 12)
		{
			Input->OutputIndex += 2;
		}

		if (RenderObjVer < FRenderingObjectVersion::AnisotropicMaterial)
		{
			int32 OutputIdx = Input->OutputIndex;

			if (OutputIdx >= 4)
			{
				++Input->OutputIndex;
			}

			if (OutputIdx >= 8)
			{
				++Input->OutputIndex;
			}
		}

		if (UE5MainVer < FUE5MainStreamObjectVersion::RemovingTessellationParameters)
		{
			// Removing MP_WorldDisplacement (11) and MP_TessellationMultiplier (12)
			if (Input->OutputIndex == 11 || Input->OutputIndex == 12)
			{
				Input->Expression = nullptr;
			}
			else if (Input->OutputIndex >= 13)
			{
				Input->OutputIndex -= 2;
			}
		}
	}
}

namespace UE::Materials::Private
{

struct FConnectionMask
{
	bool Mask;
	bool MaskR;
	bool MaskG;
	bool MaskB;
	bool MaskA;
};

/** Helper function that returns the most restrictive components mask between specified input and its connected output. */
static FConnectionMask GetConnectionMask(const FExpressionInput& Input)
{
	FConnectionMask CM = {
		(bool)Input.Mask,
		(bool)Input.MaskR,
		(bool)Input.MaskG,
		(bool)Input.MaskB,
		(bool)Input.MaskA,
	};

	if (!Input.Mask && Input.Expression->GetOutputs().IsValidIndex(Input.OutputIndex))
	{
		FExpressionOutput& Output = Input.Expression->GetOutputs()[Input.OutputIndex];
		CM.Mask = (bool)Output.Mask;
		CM.MaskR = (bool)Output.MaskR;
		CM.MaskG = (bool)Output.MaskG;
		CM.MaskB = (bool)Output.MaskB;
		CM.MaskA = (bool)Output.MaskA;
	}

	return CM;
}

/** The pin of the graph node of Expression that MemberProperty shows as, or INDEX_NONE if it shows as none. */
static int32 FindInputPinIndexOfProperty(UMaterialExpression& Expression, const FProperty& MemberProperty)
{
	int32 PinIndex = INDEX_NONE;

	// Find the expression input this UPROPERTY points to with OverridingInputProperty meta data
	static FName OverridingInputPropertyMetaData("OverridingInputProperty");
	if (MemberProperty.HasMetaData(OverridingInputPropertyMetaData))
	{
		const FString& OverridingPropertyName = MemberProperty.GetMetaData(OverridingInputPropertyMetaData);
		FStructProperty* StructProp = FindFProperty<FStructProperty>(Expression.GetClass(), *OverridingPropertyName);
		if (StructProp)
		{
			const FExpressionInput* TargetInput = StructProp->ContainerPtrToValuePtr<FExpressionInput>(&Expression);
			for (FExpressionInputIterator It{ &Expression }; It; ++It)
			{
				if (TargetInput == It.Input)
				{
					PinIndex = It.Index;
					break;
				}
			}
		}
	}
	else
	{
		// Not found in explicit expression inputs, so search in property inputs.
		const int32 NumInputs = Expression.CountInputs();
		TArray<FProperty*> PropertyInputs = Expression.GetPartial<FMaterialExpressionEditorFunctions>().GetPropertyInputs();
		for (int32 i = 0; i < PropertyInputs.Num(); ++i)
		{
			if (MemberProperty.GetFName() == PropertyInputs[i]->GetFName())
			{
				PinIndex = NumInputs + i;
			}
		}
	}

	return PinIndex;
}

void MaterialExpression_ReorderMaterialAttributeInputsImpl(UMaterialExpression& Expression, const FPackageFileVersion& UEVer, int32 RenderObjVer, int32 UE5MainVer)
{
	for (FExpressionInputIterator It{ &Expression }; It; ++It)
	{
		DoMaterialAttributeReorder(It.Input, UEVer, RenderObjVer, UE5MainVer);
	}
}

int32 MaterialCompiler_ErrorImpl(FMaterialCompiler& Compiler, const TCHAR* Message)
{
	// Goes through Errorf rather than Error so that the message is capped at Errorf's 2048-character buffer, the same as
	// the errors expressions report through Errorf directly.
	return Compiler.Errorf(TEXT("%s"), Message);
}

FSubstrateOperator* MaterialExpression_SubstrateTopologyFromCompilerImpl(UMaterialExpression& Expression, FMaterialCompiler& Compiler, UMaterialExpression* Parent, int32 OutputIndex)
{
	return Expression.SubstrateGenerateMaterialTopologyTree(Compiler.GetSubstrateTranslatorData(), Parent, OutputIndex);
}

void MaterialExpression_BuildUnsupportedImpl(UMaterialExpression&, FMaterialEmitter& Em)
{
	UE_MIR_ERROR(Em, TEXT("Unsupported material expression."));
}

int32 ExpressionInput_CompileImpl(FExpressionInput& Input, FMaterialCompiler& Compiler)
{
	UMaterialExpression* Expression = Input.Expression;
	Expression->ValidateState();
	int32 ExpressionResult = Compiler.CallExpression(FMaterialExpressionKey(Expression, Input.OutputIndex, Compiler.GetMaterialAttribute(), Compiler.IsCurrentlyCompilingForPreviousFrame()), &Compiler);

	// Early out if compiling expression failed
	if (ExpressionResult == INDEX_NONE)
	{
		return INDEX_NONE;
	}

	// Use the most restrictive components mask between this input and connected output.
	// We do this to make sure that an out-of-date expression input (that most likely caches the mask from its
	// connected output) gets the correct mask if the output mask has changed (for instance because now it
	// specifies a mask where it didn't before when the material was saved)
	FConnectionMask CM = GetConnectionMask(Input);
	if (CM.Mask)
	{
		ExpressionResult = Compiler.ComponentMask(ExpressionResult, CM.MaskR, CM.MaskG, CM.MaskB, CM.MaskA);
	}

	return ExpressionResult;
}

int32 MaterialInput_CompileWithDefaultImpl(FMaterialAttributesInput& Input, FMaterialCompiler& Compiler, const FGuid& AttributeID)
{
	int32 Ret = INDEX_NONE;
	if (Input.Expression)
	{
		FScopedMaterialCompilerAttribute ScopedMaterialCompilerAttribute(&Compiler, AttributeID);
		Ret = ExpressionInput_CompileImpl(Input, Compiler);

		if (Ret != INDEX_NONE && !Input.Expression->IsResultMaterialAttributes(Input.OutputIndex, {}))
		{
			Compiler.Error(TEXT("Cannot connect a non MaterialAttributes node to a MaterialAttributes pin."));
		}
	}

	EMaterialProperty Property = FMaterialAttributeDefinitionMap::GetProperty(AttributeID);
	Input.SetConnectedProperty(Property, Ret != INDEX_NONE);

	if (Ret == INDEX_NONE)
	{
		Ret = FMaterialAttributeDefinitionMap::CompileDefaultExpression(&Compiler, AttributeID);
	}

	return Ret;
}

bool IsExpressionClassPermittedImpl(const UClass& Class)
{
	return ::IsExpressionClassPermitted(&Class);
}

bool MaterialExpression_TraceRerouteImpl(const UMaterialExpression& Expression, FExpressionInput& OutInput)
{
	if (const UMaterialExpressionRerouteBase* Reroute = Cast<UMaterialExpressionRerouteBase>(&Expression))
	{
		OutInput = Reroute->TraceInputsToRealInput();
		return true;
	}
	return false;
}

/**
 * After MemberProperty of Expression changed, updates the default value of the graph node pin it shows as, the same pin of
 * the nodes of the other parameter expressions with the same name, and the node's pins if MemberProperty is an edit
 * condition. Does nothing if Expression has no graph node.
 */
static void SyncGraphNodePins(UMaterialExpression& Expression, const FProperty& MemberProperty)
{
	UEdGraphNode* GraphNode = Expression.GetPartial<FMaterialExpressionGraphData>().GraphNode;
	if (!GraphNode)
	{
		return;
	}

	const int32 PinIndex = FindInputPinIndexOfProperty(Expression, MemberProperty);
	if (PinIndex == INDEX_NONE)
	{
		return;
	}

	const FString& NewDefaultValue = Expression.GetPartial<FMaterialExpressionEditorFunctions>().GetInputPinDefaultValue(PinIndex);

	// Update the pin value of the expression input
	if (UEdGraphPin* Pin = GraphNode->GetPinAt(PinIndex))
	{
		Pin->Modify();
		Pin->DefaultValue = NewDefaultValue;

		// If this expression refers to a parameter, we need to keep the pin state in sync with all other nodes of the same type as this node.
		if (UMaterialExpressionParameter* ThisParameter = Cast<UMaterialExpressionParameter>(&Expression))
		{
			// Remember this expression parameter name.
			const FName& ParameterName = ThisParameter->ParameterName;

			// Fetch all nodes in the material that refer to a parameter.
			TArray<UMaterialExpressionParameter*> ParameterExpressions;
			Expression.Material->GetPartial<FMaterialBuildEngineData>().GetAllExpressionsInMaterialAndFunctionsOfType<UMaterialExpressionParameter>(ParameterExpressions);

			for (UMaterialExpressionParameter* ExpressionParameter : ParameterExpressions)
			{
				// If the other expression type and parameter name are the same as this expression's...
				UEdGraphNode* ParameterGraphNode = ExpressionParameter->GetPartial<FMaterialExpressionGraphData>().GraphNode;
				if (ParameterGraphNode && ExpressionParameter->GetArchetype() == Expression.GetArchetype() && ExpressionParameter->ParameterName == ParameterName)
				{
					// ...modify the pin on other parameter expression node with the new value.
					UEdGraphPin* OtherPin = ParameterGraphNode->GetPinAt(PinIndex);
					if (ensure(OtherPin && Pin && OtherPin->GetName() == Pin->GetName()))
					{
						OtherPin->Modify();
						OtherPin->DefaultValue = NewDefaultValue;
					}
				}
			}

			// Propagate he parameter value change so that it updates the other caches.
			// Note: since this could create a transaction, avoid creating a secondary nested transition.
			if (!GIsTransacting)
			{
				Expression.Material->GetPartial<FMaterialBuildEngineData>().PropagateExpressionParameterChanges(&Expression);
			}
		}
	}

	// If the property is linked as inline toggle to another property, both pins need updating to reflect the change.
	bool bInlineEditConditionToggle = MemberProperty.HasMetaData(TEXT("InlineEditConditionToggle"));
	bool bEditCondition = MemberProperty.HasMetaData(TEXT("EditCondition"));
	if (bInlineEditConditionToggle || bEditCondition)
	{
		GEditorMaterialGraphProvider->RecreateAndLinkMaterialGraphNode(GraphNode);
	}
}

/** Shows Expression's Desc and comment bubble visibility on its graph node, if it has one. */
static void SyncGraphNodeComment(UMaterialExpression& Expression)
{
	if (UEdGraphNode* GraphNode = Expression.GetPartial<FMaterialExpressionGraphData>().GraphNode)
	{
		GraphNode->Modify();
		GraphNode->NodeComment = Expression.Desc;
		GraphNode->bCommentBubbleVisible = Expression.bCommentBubbleVisible;
	}
}

/** Shows a changed property of Comment on its graph node, if it has one. */
static void SyncCommentGraphNode(UMaterialExpressionComment& Comment, FName PropertyName)
{
	UEdGraphNode* GraphNode = Comment.GetPartial<FMaterialExpressionGraphData>().GraphNode;
	if (!GraphNode)
	{
		return;
	}

	IEditorMaterialGraphProvider* MaterialGraphProvider = GEditorMaterialGraphProvider;
	if (PropertyName == GET_MEMBER_NAME_CHECKED(UMaterialExpressionComment, Text))
	{
		GraphNode->Modify();
		GraphNode->NodeComment = Comment.Text;
	}
	else if (PropertyName == GET_MEMBER_NAME_CHECKED(UMaterialExpressionComment, CommentColor))
	{
		GraphNode->Modify();
		MaterialGraphProvider->SetMaterialCommentNodeColor(GraphNode, Comment.CommentColor);
	}
	else if (PropertyName == GET_MEMBER_NAME_CHECKED(UMaterialExpressionComment, FontSize))
	{
		GraphNode->Modify();
		MaterialGraphProvider->SetMaterialCommentNodeFontSize(GraphNode, Comment.FontSize);
	}
	else if (PropertyName == GET_MEMBER_NAME_CHECKED(UMaterialExpressionComment, bColorCommentBubble))
	{
		GraphNode->Modify();
		MaterialGraphProvider->SetMaterialCommentNodeColorBubble(GraphNode, Comment.bColorCommentBubble);
	}
	else if (PropertyName == GET_MEMBER_NAME_CHECKED(UMaterialExpressionComment, bCommentBubbleVisible_InDetailsPanel))
	{
		GraphNode->Modify();
		MaterialGraphProvider->SetMaterialCommentNodeBubbleVisible(GraphNode, Comment.bCommentBubbleVisible_InDetailsPanel);
	}
	else if (PropertyName == GET_MEMBER_NAME_CHECKED(UMaterialExpressionComment, bGroupMode))
	{
		GraphNode->Modify();
		MaterialGraphProvider->SetMaterialCommentNodeGroupMode(GraphNode, Comment.bGroupMode);
	}
	else if (PropertyName == GET_MEMBER_NAME_CHECKED(UMaterialExpressionComment, bLocked))
	{
		GraphNode->Modify();
		MaterialGraphProvider->SetMaterialCommentNodeLocked(GraphNode, Comment.bLocked);
	}
}

void MaterialExpression_PostEditChangePropertyImpl(UMaterialExpression& Expression, FPropertyChangedEvent& PropertyChangedEvent)
{
	// PropertyChangedEvent.MemberProperty is the owner of PropertyChangedEvent.Property so check for MemberProperty
	if (const FProperty* MemberPropertyThatChanged = PropertyChangedEvent.MemberProperty)
	{
		SyncGraphNodePins(Expression, *MemberPropertyThatChanged);
	}

	FProperty* PropertyThatChanged = PropertyChangedEvent.Property;
	if( PropertyThatChanged != nullptr )
	{
		// Update the preview for this node if we adjusted a property
		Expression.bNeedToUpdatePreview = true;

		const FName PropertyName = PropertyThatChanged->GetFName();

		const FName ParameterName = "ParameterName";
		if (PropertyName == ParameterName)
		{
			Expression.ValidateParameterName();
		}

		if (PropertyName == GET_MEMBER_NAME_CHECKED(UMaterialExpression, Desc) && !Expression.IsA<UMaterialExpressionComment>())
		{
			// Match the Material Editor, which shows the bubble whenever a note is typed and hides it when cleared.
			Expression.bCommentBubbleVisible = !Expression.Desc.IsEmpty();
			SyncGraphNodeComment(Expression);
			// Don't need to update preview after changing description
			Expression.bNeedToUpdatePreview = false;
		}
	}

	if (UMaterialExpressionComment* Comment = Cast<UMaterialExpressionComment>(&Expression))
	{
		SyncCommentGraphNode(*Comment, PropertyChangedEvent.GetMemberPropertyName());
	}
}

bool MaterialExpression_GetGraphNodeTitleImpl(const UMaterialExpression& Expression, FString& OutTitle)
{
	if (UEdGraphNode* GraphNode = Expression.GetPartial<FMaterialExpressionGraphData>().GraphNode)
	{
		OutTitle = GraphNode->GetNodeTitle(ENodeTitleType::FullTitle).ToString();
		return true;
	}
	return false;
}

} // namespace UE::Materials::Private

#endif // WITH_EDITOR
