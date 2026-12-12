// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MaterialUMSLEditingLibrary.h"

#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialExpressionEditorFunctions.h"
#include "Materials/MaterialExpressionGraphData.h"
#include "Materials/MaterialFunction.h"
#include "ScopedTransaction.h"

#define LOCTEXT_NAMESPACE "MaterialUMSLEditingLibrary"

namespace UE::MaterialUMSLEditingLibrary::Private
{

using FParameter = FMaterialExpressionUMSLParameter;

static const TCHAR* const NoExpressionError = TEXT("Expression must be a UMSL expression.");

// Raises Error as a script error if an edit returned one. Returns whether the edit succeeded.
static bool Report(const FString& Error)
{
	if (Error.IsEmpty())
	{
		return true;
	}
	UKismetSystemLibrary::RaiseScriptError(Error);
	return false;
}

// Returns whether Expression is set, raising a script error if it isn't.
static bool CheckExpression(const UMaterialExpressionUMSL* Expression)
{
	return Expression || Report(NoExpressionError);
}

// Code with its lines ended by a line feed. Text boxes hand it back with the line terminator of the platform.
static FString NormalizeLineEndings(const FString& Code)
{
	return Code.Replace(TEXT("\r\n"), TEXT("\n"), ESearchCase::CaseSensitive).Replace(TEXT("\r"), TEXT("\n"), ESearchCase::CaseSensitive);
}

// Returns the index past the last parameter of Group, or INDEX_NONE if no parameter is in Group.
static int32 FindGroupEnd(TConstArrayView<FParameter> Parameters, FName Group)
{
	for (int32 Index = Parameters.Num() - 1; Index >= 0; --Index)
	{
		if (Parameters[Index].Group == Group)
		{
			return Index + 1;
		}
	}
	return INDEX_NONE;
}

// Whether the parameters of each group are contiguous.
static bool AreGroupsContiguous(TConstArrayView<FParameter> Parameters)
{
	TSet<FName> Groups;
	for (int32 Index = 0; Index < Parameters.Num(); ++Index)
	{
		const FName Group = Parameters[Index].Group;
		if (!Group.IsNone() && (Index == 0 || Parameters[Index - 1].Group != Group))
		{
			bool bAlreadyInSet = false;
			Groups.Add(Group, &bAlreadyInSet);
			if (bAlreadyInSet)
			{
				return false;
			}
		}
	}
	return true;
}

// Updates what shows Expression after PropertyName changed. In the graph of a material editor, the edit is notified like
// an edit in the Details panel, which updates the preview. An expression of an asset is left to the caller, like after
// the edits of UMaterialEditingLibrary: notifying the change would compile the asset after every edit, and refreshing
// the editors that have it open would discard their unapplied changes.
static void NotifyEdited(UMaterialExpressionUMSL* Expression, FName PropertyName, bool bUpdatePreview = true)
{
	if (Expression->GetPartial<FMaterialExpressionGraphData>().GraphNode)
	{
		Expression->GetPartial<FMaterialExpressionEditorFunctions>().ForcePropertyValueChanged(FindFProperty<FProperty>(UMaterialExpressionUMSL::StaticClass(), PropertyName), bUpdatePreview);
	}
}

// Disconnects the inputs reading an output of Expression at or past NumOutputs. In the graph of an editor, rebuilding the
// node drops their links, but without one they would read another output when the graph is next built.
static void DisconnectRemovedOutputs(UMaterialExpressionUMSL* Expression, int32 NumOutputs)
{
	auto Disconnect = [Expression, NumOutputs](UObject* Owner, FExpressionInput* Input)
	{
		if (Input && Input->Expression == Expression && Input->OutputIndex >= NumOutputs)
		{
			Owner->Modify();
			Input->Expression = nullptr;
			Input->OutputIndex = 0;
		}
	};

	UMaterial* Material = Expression->Material;
	UMaterialFunction* Function = Expression->Function ? ToRawPtr(Expression->Function) : Expression->GetTypedOuter<UMaterialFunction>();
	const TConstArrayView<TObjectPtr<UMaterialExpression>> Expressions = Material ? Material->GetPartial<FMaterialBuildData>().GetExpressions() : Function ? Function->GetExpressions() : TConstArrayView<TObjectPtr<UMaterialExpression>>();
	for (UMaterialExpression* Other : Expressions)
	{
		for (FExpressionInputIterator It{ Other }; It; ++It)
		{
			Disconnect(Other, It.Input);
		}
	}
	if (Material)
	{
		for (int32 Property = 0; Property < MP_MAX; ++Property)
		{
			Disconnect(Material, Material->GetPartial<FMaterialBuildData>().GetExpressionInputForProperty(static_cast<EMaterialProperty>(Property)));
		}
	}
}

// Replaces the parameters of Expression in a transaction named TransactionText. The material lists the parameters by name
// again, and gives the value of the parameter named Edited, if any, to the parameters of the same name and type of its
// other expressions, like it does for an edited parameter expression: they are one parameter.
static void SetParameters(UMaterialExpressionUMSL* Expression, TArray<FParameter> Parameters, const FText& TransactionText, FName Edited = NAME_None)
{
	const FScopedTransaction Transaction(TransactionText);
	Expression->Modify();
	Expression->Parameters = MoveTemp(Parameters);

	if (UMaterial* Material = Expression->Material)
	{
		Material->GetPartial<FMaterialBuildEngineData>().UpdateExpressionParameterName(Expression);
		TArray<TPair<FName, FMaterialParameterMetadata>> InnerParameters;
		Expression->GetInnerParameters(InnerParameters);
		if (const TPair<FName, FMaterialParameterMetadata>* EditedParameter = InnerParameters.FindByPredicate([Edited](const TPair<FName, FMaterialParameterMetadata>& Candidate) { return !Edited.IsNone() && Candidate.Key == Edited; }))
		{
			Material->GetPartial<FMaterialBuildEngineData>().PropagateExpressionParameterChanges(EditedParameter->Key, EditedParameter->Value);
		}
	}
	NotifyEdited(Expression, GET_MEMBER_NAME_CHECKED(UMaterialExpressionUMSL, Parameters));
}

static FString MakeNoParameterError(FName Name)
{
	return FString::Printf(TEXT("Expression has no parameter '%s'."), *Name.ToString());
}

static FString MakeNoMaterialCacheTagError(FName Name)
{
	return FString::Printf(TEXT("Expression has no material cache tag '%s'."), *Name.ToString());
}

} // namespace UE::MaterialUMSLEditingLibrary::Private

namespace UE::MaterialUMSLEditing
{

FString SetCode(UMaterialExpressionUMSL* Expression, const FString& Code)
{
	using namespace UE::MaterialUMSLEditingLibrary::Private;

	if (!Expression)
	{
		return NoExpressionError;
	}
	FString NewCode = NormalizeLineEndings(Code);
	if (NewCode.Equals(NormalizeLineEndings(Expression->Code), ESearchCase::CaseSensitive))
	{
		return FString();
	}

	const FScopedTransaction Transaction(LOCTEXT("SetCode", "Edit UMSL Code"));
	Expression->Modify();
	Expression->Code = MoveTemp(NewCode);
	NotifyEdited(Expression, GET_MEMBER_NAME_CHECKED(UMaterialExpressionUMSL, Code));
	return FString();
}

FString SetCodeVisibleOnNode(UMaterialExpressionUMSL* Expression, bool bVisible)
{
	using namespace UE::MaterialUMSLEditingLibrary::Private;

	if (!Expression)
	{
		return NoExpressionError;
	}
	if (Expression->ShowCode == bVisible)
	{
		return FString();
	}

	// The material doesn't depend on it, so the preview isn't updated.
	const FScopedTransaction Transaction(LOCTEXT("SetCodeVisibleOnNode", "Show UMSL Code"));
	Expression->Modify();
	Expression->ShowCode = bVisible;
	NotifyEdited(Expression, GET_MEMBER_NAME_CHECKED(UMaterialExpressionUMSL, ShowCode), false);
	return FString();
}

FString AddInput(UMaterialExpressionUMSL* Expression, FName Name, EMaterialExpressionUMSLType Type, int32* OutIndex)
{
	using namespace UE::MaterialUMSLEditingLibrary::Private;

	if (!Expression)
	{
		return NoExpressionError;
	}
	FMaterialExpressionUMSLInput Input;
	Input.Name = Name;
	Input.Type = Type;
	if (FString Error = Expression->ValidateInput(Input); !Error.IsEmpty())
	{
		return Error;
	}

	const FScopedTransaction Transaction(LOCTEXT("AddInput", "Add UMSL Input"));
	Expression->Modify();
	const int32 Index = Expression->Inputs.Add(MoveTemp(Input));
	NotifyEdited(Expression, GET_MEMBER_NAME_CHECKED(UMaterialExpressionUMSL, Inputs));
	if (OutIndex)
	{
		*OutIndex = Index;
	}
	return FString();
}

FString SetInput(UMaterialExpressionUMSL* Expression, int32 Index, FName Name, EMaterialExpressionUMSLType Type)
{
	using namespace UE::MaterialUMSLEditingLibrary::Private;

	if (!Expression)
	{
		return NoExpressionError;
	}
	if (!Expression->Inputs.IsValidIndex(Index))
	{
		return FString::Printf(TEXT("Input index %d is out of range (have %d inputs)."), Index, Expression->Inputs.Num());
	}
	FMaterialExpressionUMSLInput Input = Expression->Inputs[Index];
	const bool bChanged = !Input.Name.IsEqual(Name, ENameCase::CaseSensitive) || Input.Type != Type;
	Input.Name = Name;
	Input.Type = Type;
	if (FString Error = Expression->ValidateInput(Input, Index); !Error.IsEmpty())
	{
		return Error;
	}
	if (!bChanged)
	{
		return FString();
	}

	const FScopedTransaction Transaction(LOCTEXT("SetInput", "Edit UMSL Input"));

	// The rebuilt node moves the links of an old pin to the new pin of its name, else of its index (see
	// UMaterialGraphNode_Base::ReconstructNode). The new name may be the one made up for the pin of an unnamed input, so
	// the pins, whose indices don't change, are found by their index.
	if (UEdGraphNode* Node = Expression->GetPartial<FMaterialExpressionGraphData>().GraphNode)
	{
		Node->Modify();
		for (UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin->Direction == EGPD_Input && Expression->Inputs.IsValidIndex(Pin->SourceIndex))
			{
				Pin->PinName = NAME_None;
			}
		}
	}
	Expression->Modify();
	Expression->Inputs[Index].Name = Name;
	Expression->Inputs[Index].Type = Type;
	NotifyEdited(Expression, GET_MEMBER_NAME_CHECKED(UMaterialExpressionUMSL, Inputs));
	return FString();
}

FString RemoveInput(UMaterialExpressionUMSL* Expression, int32 Index)
{
	using namespace UE::MaterialUMSLEditingLibrary::Private;

	if (!Expression)
	{
		return NoExpressionError;
	}
	if (!Expression->Inputs.IsValidIndex(Index))
	{
		return FString::Printf(TEXT("Input index %d is out of range (have %d inputs)."), Index, Expression->Inputs.Num());
	}

	const FScopedTransaction Transaction(LOCTEXT("RemoveInput", "Remove UMSL Input"));
	Expression->Modify();
	Expression->RemoveInput(Index);
	NotifyEdited(Expression, GET_MEMBER_NAME_CHECKED(UMaterialExpressionUMSL, Inputs));
	return FString();
}

FString SetNumOutputs(UMaterialExpressionUMSL* Expression, int32 NumOutputs)
{
	using namespace UE::MaterialUMSLEditingLibrary::Private;

	if (!Expression)
	{
		return NoExpressionError;
	}
	if (NumOutputs < 1)
	{
		return FString::Printf(TEXT("NumOutputs must be at least 1, got %d."), NumOutputs);
	}
	if (NumOutputs == Expression->NumOutputs)
	{
		return FString();
	}

	const FScopedTransaction Transaction(LOCTEXT("SetNumOutputs", "Set UMSL Outputs"));
	if (!Expression->GetPartial<FMaterialExpressionGraphData>().GraphNode)
	{
		DisconnectRemovedOutputs(Expression, NumOutputs);
	}
	Expression->Modify();
	Expression->NumOutputs = NumOutputs;

	// Sizes the outputs now, rather than when they are next read.
	Expression->GetOutputs();
	NotifyEdited(Expression, GET_MEMBER_NAME_CHECKED(UMaterialExpressionUMSL, NumOutputs));
	return FString();
}

FString AddParameter(UMaterialExpressionUMSL* Expression, const FMaterialExpressionUMSLParameter& Parameter)
{
	using namespace UE::MaterialUMSLEditingLibrary::Private;

	if (!Expression)
	{
		return NoExpressionError;
	}
	const FParameter Completed = Expression->CompleteParameter(Parameter);
	if (FString Error = Expression->ValidateParameter(Completed); !Error.IsEmpty())
	{
		return Error;
	}

	TArray<FParameter> Parameters = Expression->Parameters;
	const int32 GroupEnd = Completed.Group.IsNone() ? INDEX_NONE : FindGroupEnd(Parameters, Completed.Group);
	const int32 Index = GroupEnd != INDEX_NONE ? GroupEnd : Parameters.Num();
	Parameters.Insert(Completed, Index);
	SetParameters(Expression, MoveTemp(Parameters), LOCTEXT("AddParameter", "Add UMSL Parameter"), Completed.Name);
	return FString();
}

FString SetParameter(UMaterialExpressionUMSL* Expression, FName Name, const FMaterialExpressionUMSLParameter& Parameter)
{
	using namespace UE::MaterialUMSLEditingLibrary::Private;

	if (!Expression)
	{
		return NoExpressionError;
	}
	const int32 Index = Expression->FindParameterIndex(Name);
	if (Index == INDEX_NONE)
	{
		return MakeNoParameterError(Name);
	}
	const FParameter Completed = Expression->CompleteParameter(Parameter, Index);
	if (FString Error = Expression->ValidateParameter(Completed, Index); !Error.IsEmpty())
	{
		return Error;
	}

	TArray<FParameter> Parameters = Expression->Parameters;
	const FName OldGroup = Parameters[Index].Group;
	int32 NewIndex = Index;
	if (Completed.Group == OldGroup)
	{
		Parameters[Index] = Completed;
	}
	else
	{
		// After the parameters of the new group, or else of the former group, so groups stay contiguous.
		Parameters.RemoveAt(Index);
		const int32 NewGroupEnd = Completed.Group.IsNone() ? INDEX_NONE : FindGroupEnd(Parameters, Completed.Group);
		const int32 OldGroupEnd = OldGroup.IsNone() ? INDEX_NONE : FindGroupEnd(Parameters, OldGroup);
		NewIndex = NewGroupEnd != INDEX_NONE ? NewGroupEnd : OldGroupEnd != INDEX_NONE ? OldGroupEnd : Index;
		Parameters.Insert(Completed, NewIndex);
	}
	SetParameters(Expression, MoveTemp(Parameters), LOCTEXT("SetParameter", "Edit UMSL Parameter"), Completed.Name);
	return FString();
}

FString RemoveParameter(UMaterialExpressionUMSL* Expression, FName Name)
{
	using namespace UE::MaterialUMSLEditingLibrary::Private;

	if (!Expression)
	{
		return NoExpressionError;
	}
	const int32 Index = Expression->FindParameterIndex(Name);
	if (Index == INDEX_NONE)
	{
		return MakeNoParameterError(Name);
	}

	TArray<FParameter> Parameters = Expression->Parameters;
	Parameters.RemoveAt(Index);
	SetParameters(Expression, MoveTemp(Parameters), LOCTEXT("RemoveParameter", "Remove UMSL Parameter"));
	return FString();
}

FString MoveParameter(UMaterialExpressionUMSL* Expression, FName Name, int32 NewIndex)
{
	using namespace UE::MaterialUMSLEditingLibrary::Private;

	if (!Expression)
	{
		return NoExpressionError;
	}
	const int32 Index = Expression->FindParameterIndex(Name);
	if (Index == INDEX_NONE)
	{
		return MakeNoParameterError(Name);
	}
	if (!Expression->Parameters.IsValidIndex(NewIndex))
	{
		return FString::Printf(TEXT("NewIndex %d is out of range (have %d parameters)."), NewIndex, Expression->Parameters.Num());
	}
	if (NewIndex == Index)
	{
		return FString();
	}

	TArray<FParameter> Parameters = Expression->Parameters;
	const FParameter Moved = Parameters[Index];
	Parameters.RemoveAt(Index);
	Parameters.Insert(Moved, NewIndex);
	if (!AreGroupsContiguous(Parameters))
	{
		return FString::Printf(TEXT("Moving parameter '%s' to index %d would split a group: a parameter only moves within its group, or between groups when it has none. Change its group with SetParameter."), *Name.ToString(), NewIndex);
	}
	SetParameters(Expression, MoveTemp(Parameters), LOCTEXT("MoveParameter", "Move UMSL Parameter"));
	return FString();
}

FString RenameParameterGroup(UMaterialExpressionUMSL* Expression, FName Group, FName NewGroup)
{
	using namespace UE::MaterialUMSLEditingLibrary::Private;

	if (!Expression)
	{
		return NoExpressionError;
	}
	if (Group.IsNone() || FindGroupEnd(Expression->Parameters, Group) == INDEX_NONE)
	{
		return FString::Printf(TEXT("Expression has no parameter group '%s'."), *Group.ToString());
	}

	// A rename may only change the case of the name, which FName equality ignores.
	if (NewGroup.IsEqual(Group, ENameCase::CaseSensitive))
	{
		return FString();
	}

	const FScopedTransaction Transaction(LOCTEXT("RenameParameterGroup", "Rename UMSL Parameter Group"));
	Expression->Modify();
	for (FParameter& Parameter : Expression->Parameters)
	{
		if (Parameter.Group == Group)
		{
			Parameter.Group = NewGroup;
		}
	}

	// Merged with the parameters of NewGroup, if it had some.
	Expression->SortParametersByGroup();
	NotifyEdited(Expression, GET_MEMBER_NAME_CHECKED(UMaterialExpressionUMSL, Parameters));
	return FString();
}

FString MoveParameterGroup(UMaterialExpressionUMSL* Expression, FName Group, int32 NewIndex)
{
	using namespace UE::MaterialUMSLEditingLibrary::Private;

	if (!Expression)
	{
		return NoExpressionError;
	}
	const int32 GroupEnd = Group.IsNone() ? INDEX_NONE : FindGroupEnd(Expression->Parameters, Group);
	if (GroupEnd == INDEX_NONE)
	{
		return FString::Printf(TEXT("Expression has no parameter group '%s'."), *Group.ToString());
	}

	TArray<FParameter> Parameters = Expression->Parameters;
	TArray<FParameter> Moved;
	for (int32 Index = GroupEnd - 1; Index >= 0 && Parameters[Index].Group == Group; --Index)
	{
		Moved.Insert(Parameters[Index], 0);
		Parameters.RemoveAt(Index);
	}
	if (NewIndex < 0 || NewIndex > Parameters.Num())
	{
		return FString::Printf(TEXT("NewIndex %d is out of range (have %d parameters besides those of group '%s')."), NewIndex, Parameters.Num(), *Group.ToString());
	}
	if (NewIndex == GroupEnd - Moved.Num())
	{
		return FString();
	}

	Parameters.Insert(Moved, NewIndex);
	if (!AreGroupsContiguous(Parameters))
	{
		return FString::Printf(TEXT("Moving group '%s' to index %d would place it inside another group."), *Group.ToString(), NewIndex);
	}
	SetParameters(Expression, MoveTemp(Parameters), LOCTEXT("MoveParameterGroup", "Move UMSL Parameter Group"));
	return FString();
}

FString SetMaterialCacheTag(UMaterialExpressionUMSL* Expression, const FMaterialExpressionUMSLMaterialCacheTag& Tag)
{
	using namespace UE::MaterialUMSLEditingLibrary::Private;

	if (!Expression)
	{
		return NoExpressionError;
	}
	const int32 Index = Expression->FindMaterialCacheTagIndex(Tag.Name);
	if (FString Error = Expression->ValidateMaterialCacheTag(Tag, Index); !Error.IsEmpty())
	{
		return Error;
	}

	const FScopedTransaction Transaction(LOCTEXT("SetMaterialCacheTag", "Set UMSL Material Cache Tag"));
	Expression->Modify();
	if (Index == INDEX_NONE)
	{
		Expression->MaterialCacheTags.Add(Tag);
	}
	else
	{
		Expression->MaterialCacheTags[Index] = Tag;
	}
	NotifyEdited(Expression, GET_MEMBER_NAME_CHECKED(UMaterialExpressionUMSL, MaterialCacheTags));
	return FString();
}

FString RenameMaterialCacheTag(UMaterialExpressionUMSL* Expression, FName OldName, FName NewName)
{
	using namespace UE::MaterialUMSLEditingLibrary::Private;

	if (!Expression)
	{
		return NoExpressionError;
	}
	const int32 Index = Expression->FindMaterialCacheTagIndex(OldName);
	if (Index == INDEX_NONE)
	{
		return MakeNoMaterialCacheTagError(OldName);
	}
	FMaterialExpressionUMSLMaterialCacheTag Renamed = Expression->MaterialCacheTags[Index];
	Renamed.Name = NewName;
	if (FString Error = Expression->ValidateMaterialCacheTag(Renamed, Index); !Error.IsEmpty())
	{
		return Error;
	}

	const FScopedTransaction Transaction(LOCTEXT("RenameMaterialCacheTag", "Rename UMSL Material Cache Tag"));
	Expression->Modify();
	Expression->MaterialCacheTags[Index] = Renamed;
	NotifyEdited(Expression, GET_MEMBER_NAME_CHECKED(UMaterialExpressionUMSL, MaterialCacheTags));
	return FString();
}

FString RemoveMaterialCacheTag(UMaterialExpressionUMSL* Expression, FName Name)
{
	using namespace UE::MaterialUMSLEditingLibrary::Private;

	if (!Expression)
	{
		return NoExpressionError;
	}
	const int32 Index = Expression->FindMaterialCacheTagIndex(Name);
	if (Index == INDEX_NONE)
	{
		return MakeNoMaterialCacheTagError(Name);
	}

	const FScopedTransaction Transaction(LOCTEXT("RemoveMaterialCacheTag", "Remove UMSL Material Cache Tag"));
	Expression->Modify();
	Expression->MaterialCacheTags.RemoveAt(Index);
	NotifyEdited(Expression, GET_MEMBER_NAME_CHECKED(UMaterialExpressionUMSL, MaterialCacheTags));
	return FString();
}

} // namespace UE::MaterialUMSLEditing

FString UMaterialUMSLEditingLibrary::GetCode(const UMaterialExpressionUMSL* Expression)
{
	using namespace UE::MaterialUMSLEditingLibrary::Private;

	return CheckExpression(Expression) ? Expression->Code : FString();
}

bool UMaterialUMSLEditingLibrary::SetCode(UMaterialExpressionUMSL* Expression, const FString& Code)
{
	return UE::MaterialUMSLEditingLibrary::Private::Report(UE::MaterialUMSLEditing::SetCode(Expression, Code));
}

bool UMaterialUMSLEditingLibrary::IsCodeVisibleOnNode(const UMaterialExpressionUMSL* Expression)
{
	using namespace UE::MaterialUMSLEditingLibrary::Private;

	return CheckExpression(Expression) && Expression->ShowCode;
}

bool UMaterialUMSLEditingLibrary::SetCodeVisibleOnNode(UMaterialExpressionUMSL* Expression, bool bVisible)
{
	return UE::MaterialUMSLEditingLibrary::Private::Report(UE::MaterialUMSLEditing::SetCodeVisibleOnNode(Expression, bVisible));
}

TArray<FMaterialExpressionUMSLInput> UMaterialUMSLEditingLibrary::GetInputs(const UMaterialExpressionUMSL* Expression)
{
	using namespace UE::MaterialUMSLEditingLibrary::Private;

	return CheckExpression(Expression) ? Expression->Inputs : TArray<FMaterialExpressionUMSLInput>();
}

int32 UMaterialUMSLEditingLibrary::AddInput(UMaterialExpressionUMSL* Expression, FName Name, EMaterialExpressionUMSLType Type)
{
	int32 Index = INDEX_NONE;
	UE::MaterialUMSLEditingLibrary::Private::Report(UE::MaterialUMSLEditing::AddInput(Expression, Name, Type, &Index));
	return Index;
}

bool UMaterialUMSLEditingLibrary::SetInput(UMaterialExpressionUMSL* Expression, int32 Index, FName Name, EMaterialExpressionUMSLType Type)
{
	return UE::MaterialUMSLEditingLibrary::Private::Report(UE::MaterialUMSLEditing::SetInput(Expression, Index, Name, Type));
}

bool UMaterialUMSLEditingLibrary::RemoveInput(UMaterialExpressionUMSL* Expression, int32 Index)
{
	return UE::MaterialUMSLEditingLibrary::Private::Report(UE::MaterialUMSLEditing::RemoveInput(Expression, Index));
}

bool UMaterialUMSLEditingLibrary::SetNumOutputs(UMaterialExpressionUMSL* Expression, int32 NumOutputs)
{
	return UE::MaterialUMSLEditingLibrary::Private::Report(UE::MaterialUMSLEditing::SetNumOutputs(Expression, NumOutputs));
}

TArray<FMaterialExpressionUMSLParameter> UMaterialUMSLEditingLibrary::GetParameters(const UMaterialExpressionUMSL* Expression)
{
	using namespace UE::MaterialUMSLEditingLibrary::Private;

	return CheckExpression(Expression) ? Expression->Parameters : TArray<FParameter>();
}

bool UMaterialUMSLEditingLibrary::AddParameter(UMaterialExpressionUMSL* Expression, const FMaterialExpressionUMSLParameter& Parameter)
{
	return UE::MaterialUMSLEditingLibrary::Private::Report(UE::MaterialUMSLEditing::AddParameter(Expression, Parameter));
}

bool UMaterialUMSLEditingLibrary::SetParameter(UMaterialExpressionUMSL* Expression, FName Name, const FMaterialExpressionUMSLParameter& Parameter)
{
	return UE::MaterialUMSLEditingLibrary::Private::Report(UE::MaterialUMSLEditing::SetParameter(Expression, Name, Parameter));
}

bool UMaterialUMSLEditingLibrary::RemoveParameter(UMaterialExpressionUMSL* Expression, FName Name)
{
	return UE::MaterialUMSLEditingLibrary::Private::Report(UE::MaterialUMSLEditing::RemoveParameter(Expression, Name));
}

bool UMaterialUMSLEditingLibrary::MoveParameter(UMaterialExpressionUMSL* Expression, FName Name, int32 NewIndex)
{
	return UE::MaterialUMSLEditingLibrary::Private::Report(UE::MaterialUMSLEditing::MoveParameter(Expression, Name, NewIndex));
}

bool UMaterialUMSLEditingLibrary::RenameParameterGroup(UMaterialExpressionUMSL* Expression, FName Group, FName NewGroup)
{
	return UE::MaterialUMSLEditingLibrary::Private::Report(UE::MaterialUMSLEditing::RenameParameterGroup(Expression, Group, NewGroup));
}

bool UMaterialUMSLEditingLibrary::MoveParameterGroup(UMaterialExpressionUMSL* Expression, FName Group, int32 NewIndex)
{
	return UE::MaterialUMSLEditingLibrary::Private::Report(UE::MaterialUMSLEditing::MoveParameterGroup(Expression, Group, NewIndex));
}

TArray<FMaterialExpressionUMSLMaterialCacheTag> UMaterialUMSLEditingLibrary::GetMaterialCacheTags(const UMaterialExpressionUMSL* Expression)
{
	using namespace UE::MaterialUMSLEditingLibrary::Private;

	return CheckExpression(Expression) ? Expression->MaterialCacheTags : TArray<FMaterialExpressionUMSLMaterialCacheTag>();
}

bool UMaterialUMSLEditingLibrary::SetMaterialCacheTag(UMaterialExpressionUMSL* Expression, const FMaterialExpressionUMSLMaterialCacheTag& Tag)
{
	return UE::MaterialUMSLEditingLibrary::Private::Report(UE::MaterialUMSLEditing::SetMaterialCacheTag(Expression, Tag));
}

bool UMaterialUMSLEditingLibrary::RenameMaterialCacheTag(UMaterialExpressionUMSL* Expression, FName OldName, FName NewName)
{
	return UE::MaterialUMSLEditingLibrary::Private::Report(UE::MaterialUMSLEditing::RenameMaterialCacheTag(Expression, OldName, NewName));
}

bool UMaterialUMSLEditingLibrary::RemoveMaterialCacheTag(UMaterialExpressionUMSL* Expression, FName Name)
{
	return UE::MaterialUMSLEditingLibrary::Private::Report(UE::MaterialUMSLEditing::RemoveMaterialCacheTag(Expression, Name));
}

#undef LOCTEXT_NAMESPACE
