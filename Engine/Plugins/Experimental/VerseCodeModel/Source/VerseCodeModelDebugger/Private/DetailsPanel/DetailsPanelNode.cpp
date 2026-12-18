// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DetailsPanel/DetailsPanelNode.h"

#include "Misc/AssertionMacros.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelMember.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSubsystem.h"

namespace DetailsPanelNodePrivate
{

/** A rename moves a member's own path, which the compiled path does not follow until a save and build. */
static UE::Core::FVersePath GetIdentityVersePath(const FVerseCodeModelMember& Member)
{
	UE::Core::FVersePath SourceVersePath = Member.GetSourceVersePath();
	return SourceVersePath.IsValid() ? SourceVersePath : Member.GetVersePath();
}

/** Marked while the member has no compiled path: a member added under the name a renamed one was compiled with is another row. */
static FString GetIdentityKey(const FVerseCodeModelMember& Member)
{
	const FString Key = GetIdentityVersePath(Member).ToString();
	return Member.GetSourceVersePath().IsValid() ? Key : Key + TEXT("+");
}

}

bool FDetailsPanelNode::IsModified() const
{
	for (const TSharedRef<FDetailsPanelNode>& Child : Children)
	{
		if (Child->IsModified())
		{
			return true;
		}
	}

	return false;
}

FString FDetailsPanelGroupNode::GetIdentity() const
{
	if (Content == EDetailsPanelGroupContent::CallArgument)
	{
		return CallArgumentIdentity;
	}

	// The path when it stands for something, since two groups could share a label.
	const FString Identity = VersePath.IsValid() ? VersePath.ToString() : Label;
	return Content == EDetailsPanelGroupContent::Functions ? TEXT("Functions/") + Identity : Identity;
}

FDetailsPanelAttributeNode::FDetailsPanelAttributeNode(const TSharedRef<const FVerseCodeModelClass>& InClass, const FVerseCodeModelAttribute& InAttribute)
	: FDetailsPanelNode(EDetailsPanelNodeKind::Attribute)
	, ClassVersePath(InAttribute.ClassVersePath)
	, Name(GetVersePathLeaf(InAttribute.VersePath))
{
	if (InAttribute.Value.IsValid())
	{
		ArgumentsNode = MakeShared<FDetailsPanelFieldNode>(InClass, ClassVersePath, TArray<FVerseCodeModelNodeStep>());
		bUnsupportedArguments = InAttribute.Value->IsA<FVerseCodeModelUnsupportedValue>();
	}
	else if (InAttribute.VersePath != InAttribute.ClassVersePath)
	{
		// A call the model holds no value for: a constructor of several parameters, or of none.
		bUnsupportedArguments = true;
	}
}

FDetailsPanelAttributeNode::FDetailsPanelAttributeNode(const TSharedRef<const FVerseCodeModelField>& InField, const FVerseCodeModelAttribute& InAttribute)
	: FDetailsPanelNode(EDetailsPanelNodeKind::Attribute)
	, ClassVersePath(InAttribute.ClassVersePath)
	, Name(GetVersePathLeaf(InAttribute.VersePath))
	, OwnerFieldName(InField->GetName())
	, IdentityPrefix(DetailsPanelNodePrivate::GetIdentityKey(*InField) + TEXT("/"))
	, TextArgument(InAttribute.Argument)
{
	if (InAttribute.Value.IsValid())
	{
		ArgumentsNode = MakeShared<FDetailsPanelFieldNode>(InField, ClassVersePath, TArray<FVerseCodeModelNodeStep>());
		bUnsupportedArguments = InAttribute.Value->IsA<FVerseCodeModelUnsupportedValue>();
	}
	else if (ClassVersePath.IsValid() && InAttribute.VersePath != ClassVersePath)
	{
		// A constructor the model reads no value for. One the member's AddAttribute named has no class yet, and no way to tell.
		bUnsupportedArguments = !InAttribute.Argument.IsSet();
	}
}

FString FDetailsPanelAttributeNode::MakeArgumentsText() const
{
	const TSharedPtr<const FVerseCodeModelValue> Value = ArgumentsNode.IsValid() ? ArgumentsNode->ResolveValue() : nullptr;
	if (!Value.IsValid())
	{
		if (TextArgument.IsSet())
		{
			return FString::Printf(TEXT("(\"%s\")"), *TextArgument.GetValue());
		}
		return bUnsupportedArguments ? FString(TEXT("(...)")) : FString();
	}

	if (const TSharedPtr<const FVerseCodeModelArchetypeValue> Arguments = CastNode<FVerseCodeModelArchetypeValue>(Value))
	{
		TArray<FString> Members;
		for (int32 Index = 0; Index < Arguments->GetElementNum(); ++Index)
		{
			const TSharedPtr<const FVerseCodeModelValue> Member = Arguments->GetElementValue(Index).Pin();
			if (Member.IsValid() && Member->IsA<FVerseCodeModelUnknownDefaultValue>())
			{
				continue;
			}

			Members.Add(FString::Printf(TEXT("%s := %s"),
				*Arguments->GetElementName(Index).ToString(),
				Member.IsValid() ? *Member->ToDisplayString() : TEXT("?")));
		}
		return FString::Printf(TEXT("{%s}"), *FString::Join(Members, TEXT(", ")));
	}

	if (Value->IsA<FVerseCodeModelUnsupportedValue>())
	{
		return Value->ToDisplayString();
	}

	return FString::Printf(TEXT("(%s)"), *Value->ToDisplayString());
}

bool FDetailsPanelAttributeNode::IsModified() const
{
	// The arguments node is not among the children, and an argument edited on this row has no row under it.
	return (ArgumentsNode.IsValid() && ArgumentsNode->IsModified()) || FDetailsPanelNode::IsModified();
}

FString FDetailsPanelAttributeNode::GetIdentity() const
{
	return IdentityPrefix + TEXT("Attributes/") + ClassVersePath.ToString();
}

FDetailsPanelFunctionNode::FDetailsPanelFunctionNode(TSharedRef<const FVerseCodeModelFunction> InFunction, bool bInInherited)
	: FDetailsPanelNode(EDetailsPanelNodeKind::Function)
	, Name(InFunction->GetName())
	, VersePath(InFunction->GetVersePath())
	, IdentityKey(DetailsPanelNodePrivate::GetIdentityKey(*InFunction))
	, Signature(InFunction->GetSignature())
	, Function(InFunction)
	, bInherited(bInInherited)
{
}

FString FDetailsPanelFunctionNode::GetIdentity() const
{
	// The compiled path, as a field row uses, so the row survives being renamed. The signature tells overloads
	// apart, which share the path.
	return IdentityKey + Signature;
}

TSharedPtr<const FVerseCodeModelFunction> FDetailsPanelFunctionNode::ResolveFunction() const
{
	return Function.Pin();
}

bool FDetailsPanelFunctionNode::IsInherited() const
{
	return bInherited || IsOverridePending();
}

bool FDetailsPanelFunctionNode::IsOverride() const
{
	// Own declarations only: an inherited row holds the supertype's function, whose origin says whether the
	// supertype overrode it, not whether this class does.
	const TSharedPtr<const FVerseCodeModelFunction> ResolvedFunction = bInherited ? nullptr : Function.Pin();
	return ResolvedFunction.IsValid()
		&& ResolvedFunction->GetOrigin() == EVerseCodeModelMemberOrigin::Override
		&& !ResolvedFunction->IsOverridePending();
}

bool FDetailsPanelFunctionNode::IsOverridePending() const
{
	const TSharedPtr<const FVerseCodeModelFunction> ResolvedFunction = Function.Pin();
	return ResolvedFunction.IsValid() && ResolvedFunction->IsOverridePending();
}

bool FDetailsPanelFunctionNode::IsDeclarationRemoved() const
{
	const TSharedPtr<const FVerseCodeModelFunction> ResolvedFunction = Function.Pin();
	return ResolvedFunction.IsValid() && ResolvedFunction->IsDeclarationRemoved();
}

bool FDetailsPanelFunctionNode::IsFinal() const
{
	const TSharedPtr<const FVerseCodeModelFunction> ResolvedFunction = Function.Pin();
	return ResolvedFunction.IsValid() && ResolvedFunction->IsFinal();
}

bool FDetailsPanelFunctionNode::IsModified() const
{
	const TSharedPtr<const FVerseCodeModelFunction> ResolvedFunction = Function.Pin();
	return ResolvedFunction.IsValid() && ResolvedFunction->IsModified();
}

FDetailsPanelFieldNode::FDetailsPanelFieldNode(
	TSharedRef<const FVerseCodeModelField> InRootField,
	FVerseCodeModelNodePath InPath,
	bool bInInherited,
	bool bInNameAmbiguous)
	: FDetailsPanelNode(EDetailsPanelNodeKind::Field)
	, RootField(InRootField)
	, FieldVersePath(DetailsPanelNodePrivate::GetIdentityVersePath(*InRootField))
	, IdentityKey(DetailsPanelNodePrivate::GetIdentityKey(*InRootField))
	, bInherited(bInInherited)
	, bNameAmbiguous(bInNameAmbiguous)
{
	// A value's path starts with its field's step and the field's implied Value slot; everything below is the value's
	// own. The step spells the field's current name under the class's current path, both of which a rename moves off
	// the compiled path the identity keeps.
	const bool bIsValuePath = InPath.Steps.Num() >= 2 && !InPath.Steps[0].IsIndex() && InPath.Steps[1].bImplied
		&& InPath.Steps[0].Slot == InRootField->GetName()
		&& InPath.Steps[0].OwnerTypeVersePath == GetVersePathParent(InRootField->GetVersePath());
	ensureMsgf(bIsValuePath,
		TEXT("A details panel row for field '%s' was given the path '%s', which is not one of its values."),
		*InRootField->GetVersePath(), *InPath.ToString());

	if (InPath.Steps.Num() > 2)
	{
		ValueSteps.Append(InPath.Steps.GetData() + 2, InPath.Steps.Num() - 2);
	}

	SetNameFromSteps(InRootField->GetName(), InRootField->GetVersePath());
}

FDetailsPanelFieldNode::FDetailsPanelFieldNode(
	TSharedRef<const FVerseCodeModelField> InRootField,
	FVerseCodeModelNodePath InPath,
	FName InArgumentName,
	bool bInInherited,
	bool bInNameAmbiguous)
	: FDetailsPanelFieldNode(InRootField, InPath, bInInherited, bInNameAmbiguous)
{
	// The last step is the literal's implied Value slot, which would name every argument row `Value`.
	Name = InArgumentName;

	InPath.Steps.Pop();
	CallArgumentLiteralPath = MoveTemp(InPath);
}

FDetailsPanelFieldNode::FDetailsPanelFieldNode(
	TSharedRef<const FVerseCodeModelClass> InAttributeOwner,
	UE::Core::FVersePath InAttributeClassVersePath,
	TArray<FVerseCodeModelNodeStep> InValueSteps)
	: FDetailsPanelNode(EDetailsPanelNodeKind::Field)
	, AttributeOwner(InAttributeOwner)
	, AttributeClassVersePath(MoveTemp(InAttributeClassVersePath))
	, ValueSteps(MoveTemp(InValueSteps))
	, IdentityKey(TEXT("Attributes/") + AttributeClassVersePath.ToString())
{
	SetNameFromSteps(FName(*GetVersePathLeaf(AttributeClassVersePath)), UE::Core::FVersePath());
}

FDetailsPanelFieldNode::FDetailsPanelFieldNode(
	TSharedRef<const FVerseCodeModelField> InAttributeField,
	UE::Core::FVersePath InAttributeClassVersePath,
	TArray<FVerseCodeModelNodeStep> InValueSteps)
	: FDetailsPanelNode(EDetailsPanelNodeKind::Field)
	, AttributeField(InAttributeField)
	, AttributeClassVersePath(MoveTemp(InAttributeClassVersePath))
	, ValueSteps(MoveTemp(InValueSteps))
	, IdentityKey(DetailsPanelNodePrivate::GetIdentityKey(*InAttributeField) + TEXT("/Attributes/") + AttributeClassVersePath.ToString())
{
	SetNameFromSteps(FName(*GetVersePathLeaf(AttributeClassVersePath)), UE::Core::FVersePath());
}

void FDetailsPanelFieldNode::SetNameFromSteps(FName RootName, const UE::Core::FVersePath& RootVersePath)
{
	if (ValueSteps.IsEmpty())
	{
		Name = RootName;
		VersePath = RootVersePath;
		return;
	}

	const FVerseCodeModelNodeStep& LastStep = ValueSteps.Last();
	Name = GetStepName(LastStep);

	// Only an archetype's member has a path; an array element has no owner type to compose one from.
	// Exact only while a class reports its own declared members: a member inherited without being
	// overridden is scoped to the *base* class, so composing from the instantiated one would name a
	// path that does not exist. Folding inherited members in means carrying the real path instead.
	if (LastStep.OwnerTypeVersePath.IsValid())
	{
		VersePath = MakeChildVersePath(LastStep.OwnerTypeVersePath, LastStep.Slot);
	}
}

FName FDetailsPanelFieldNode::GetStepName(const FVerseCodeModelNodeStep& Step)
{
	return Step.IsIndex() ? FName(*FString::FromInt(Step.Index)) : Step.Slot;
}

FString FDetailsPanelFieldNode::GetIdentity() const
{
	// The path, which is what makes this unique: the owning field's declaring path plus the chain of steps down to
	// this row. Two `color` fields on one class therefore have distinct R rows. The class is left out: an
	// inherited field is the same row in every class that shows it.
	FString Identity = IdentityKey;
	for (const FVerseCodeModelNodeStep& Step : ValueSteps)
	{
		Identity += TEXT(".");
		Identity += Step.ToString();
	}

	return Identity;
}

TSharedPtr<FVerseCodeModelValue> FDetailsPanelFieldNode::ResolveMutableValue()
{
	return ConstCastSharedPtr<FVerseCodeModelValue>(ResolveValue());
}

TSharedPtr<const FVerseCodeModelValue> FDetailsPanelFieldNode::ResolveValue() const
{
	if (IsCallArgument())
	{
		return ResolveCallArgumentValue();
	}

	if (ValueSteps.IsEmpty())
	{
		return ResolveRootValue();
	}

	const TSharedPtr<const FVerseCodeModelCompositeValue> Enclosing = ResolveEnclosingValue();
	return Enclosing.IsValid() ? Enclosing->GetElementValueByName(GetStepName(ValueSteps.Last())).Pin() : nullptr;
}

TSharedPtr<const FVerseCodeModelValue> FDetailsPanelFieldNode::ResolveRootValue() const
{
	if (!IsAttributeArgument())
	{
		const TSharedPtr<const FVerseCodeModelField> Field = RootField.Pin();
		return Field.IsValid() ? Field->GetValue().Pin() : nullptr;
	}

	const auto IsThisAttribute = [this](const FVerseCodeModelAttribute& Candidate)
	{
		return Candidate.ClassVersePath == AttributeClassVersePath;
	};

	const FVerseCodeModelAttribute* Attribute = nullptr;
	if (const TSharedPtr<const FVerseCodeModelField> Field = AttributeField.Pin())
	{
		Attribute = Field->GetAttributes().FindByPredicate(IsThisAttribute);
	}
	else if (const TSharedPtr<const FVerseCodeModelClass> Class = AttributeOwner.Pin())
	{
		Attribute = Class->GetAttributes().FindByPredicate(IsThisAttribute);
	}
	return Attribute != nullptr ? Attribute->Value : nullptr;
}

TSharedPtr<const FVerseCodeModelValue> FDetailsPanelFieldNode::ResolveCallArgumentValue() const
{
	// Through the class the field is in, not the editor's model: the row may be built over a model of its own.
	const TSharedPtr<const FVerseCodeModelField> Field = RootField.Pin();
	const FVerseCodeModelClass* Class = Field.IsValid() ? Field->GetOwningClass() : nullptr;
	const FVerseCodeModelLiteralExpr* Literal =
		Class != nullptr ? CastNode<FVerseCodeModelLiteralExpr>(Class->FindDescendant(CallArgumentLiteralPath.GetValue())) : nullptr;
	return Literal != nullptr ? Literal->GetValue().Pin() : nullptr;
}

TSharedPtr<const FVerseCodeModelCompositeValue> FDetailsPanelFieldNode::ResolveEnclosingValue() const
{
	if (ValueSteps.IsEmpty() || IsCallArgument())
	{
		return nullptr;
	}

	TSharedPtr<const FVerseCodeModelValue> Value = ResolveRootValue();

	// Every step but the last: that one picks this row out of the composite the walk lands on.
	for (int32 StepIndex = 0; StepIndex < ValueSteps.Num() - 1; ++StepIndex)
	{
		const TSharedPtr<const FVerseCodeModelCompositeValue> Composite =
			CastNode<FVerseCodeModelCompositeValue>(Value);
		if (!Composite.IsValid())
		{
			return nullptr;
		}

		Value = Composite->GetElementValueByName(GetStepName(ValueSteps[StepIndex])).Pin();
	}

	return CastNode<FVerseCodeModelCompositeValue>(Value);
}

TSharedPtr<FVerseCodeModelCompositeValue> FDetailsPanelFieldNode::ResolveMutableEnclosingValue()
{
	return ConstCastSharedPtr<FVerseCodeModelCompositeValue>(ResolveEnclosingValue());
}

bool FDetailsPanelFieldNode::IsInherited() const
{
	return bInherited || IsOverridePending();
}

bool FDetailsPanelFieldNode::IsNameAmbiguous() const
{
	return bNameAmbiguous;
}

bool FDetailsPanelFieldNode::IsOverridePending() const
{
	const TSharedPtr<const FVerseCodeModelField> Field = RootField.Pin();
	return Field.IsValid() && Field->IsOverridePending();
}

bool FDetailsPanelFieldNode::HasAccessors() const
{
	const TSharedPtr<const FVerseCodeModelField> Field = RootField.Pin();
	return Field.IsValid() && Field->HasAccessors();
}

bool FDetailsPanelFieldNode::IsOverride() const
{
	// Own declarations only: an inherited row holds the supertype's field, whose origin says whether the
	// supertype overrode it, not whether this class does.
	const TSharedPtr<const FVerseCodeModelField> Field = bInherited ? nullptr : RootField.Pin();
	return Field.IsValid() && Field->GetOrigin() == EVerseCodeModelMemberOrigin::Override && !Field->IsOverridePending();
}

bool FDetailsPanelFieldNode::IsDeclarationRemoved() const
{
	const TSharedPtr<const FVerseCodeModelField> Field = RootField.Pin();
	return Field.IsValid() && Field->IsDeclarationRemoved();
}

FName FDetailsPanelFieldNode::GetElementName() const
{
	return ValueSteps.IsEmpty() ? NAME_None : GetStepName(ValueSteps.Last());
}

bool FDetailsPanelFieldNode::IsModified() const
{
	const TSharedPtr<const FVerseCodeModelValue> Value = ResolveValue();
	return Value.IsValid() && Value->IsModified();
}

FDetailsPanelExpressionNode::FDetailsPanelExpressionNode(
	const FDetailsPanelFunctionNode& InFunctionRow,
	FVerseCodeModelNodePath InPath,
	EVerseCodeModelNodeKind InExprKind,
	FString InStepLabel)
	: FDetailsPanelNode(EDetailsPanelNodeKind::Expression)
	, Function(InFunctionRow.ResolveFunction())
	, FunctionIdentity(InFunctionRow.GetIdentity())
	, Path(MoveTemp(InPath))
	, StepLabel(MoveTemp(InStepLabel))
	, ExprKind(InExprKind)
	// The function row folds a pending override into IsInherited for its dot; here only a supertype's declaration counts.
	, bInherited(InFunctionRow.IsInherited() && !InFunctionRow.IsOverridePending())
{
	ensureMsgf(Path.Steps.Num() >= 2 && Path.Steps[1].bImplied,
		TEXT("A details panel row for an expression of '%s' was given the path '%s', which is not under a function's body."),
		*FunctionIdentity, *Path.ToString());
}

FString FDetailsPanelExpressionNode::GetIdentity() const
{
	return MakeIdentity(FunctionIdentity, Path);
}

FString FDetailsPanelExpressionNode::MakeIdentity(const FString& InFunctionIdentity, const FVerseCodeModelNodePath& InPath)
{
	// Every step from the Body one on, the implied ones written out: FVerseCodeModelNodePath::ToString leaves those
	// out, which would give the body block the function's own identity.
	FString Identity = InFunctionIdentity + TEXT("/");
	for (int32 StepIndex = 1; StepIndex < InPath.Steps.Num(); ++StepIndex)
	{
		if (StepIndex > 1)
		{
			Identity += TEXT(".");
		}
		Identity += InPath.Steps[StepIndex].ToString();
	}

	return Identity;
}

int32 FDetailsPanelExpressionNode::GetIndexInParent() const
{
	return Path.Steps.IsEmpty() ? INDEX_NONE : Path.Steps.Last().Index;
}

FVerseCodeModelNodePath FDetailsPanelExpressionNode::GetParentPath() const
{
	FVerseCodeModelNodePath ParentPath = Path;
	ParentPath.Steps.Pop();
	return ParentPath;
}

/** The node Path names, from its root through the model. */
static const FVerseCodeModelNode* FindNode(const FVerseCodeModel& CodeModel, const FVerseCodeModelNodePath& Path)
{
	const TSharedPtr<const FVerseCodeModelNode> Root = CodeModel.FindDefinition(Path.RootVersePath).Pin();
	return Root.IsValid() ? Root->FindDescendant(Path) : nullptr;
}

static FVerseCodeModelNode* FindMutableNode(const FVerseCodeModel& CodeModel, const FVerseCodeModelNodePath& Path)
{
	const TSharedPtr<FVerseCodeModelNode> Root = CodeModel.FindDefinition(Path.RootVersePath).Pin();
	return Root.IsValid() ? Root->FindMutableDescendant(Path) : nullptr;
}

TSharedPtr<const FVerseCodeModelFunction> FDetailsPanelExpressionNode::ResolveFunction() const
{
	return Function.Pin();
}

FVerseCodeModelFunction* FDetailsPanelExpressionNode::ResolveMutableFunction()
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr || Path.Steps.IsEmpty())
	{
		return nullptr;
	}

	FVerseCodeModelNodePath FunctionPath = Path;
	FunctionPath.Steps.SetNum(1);
	return CastNode<FVerseCodeModelFunction>(FindMutableNode(CodeModelSubsystem->GetMutableCodeModel(), FunctionPath));
}

const FVerseCodeModelExpr* FDetailsPanelExpressionNode::ResolveExpr() const
{
	const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	return CodeModelSubsystem != nullptr
		? CastNode<FVerseCodeModelExpr>(FindNode(CodeModelSubsystem->GetCodeModel(), Path))
		: nullptr;
}

FVerseCodeModelExpr* FDetailsPanelExpressionNode::ResolveMutableExpr()
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	return CodeModelSubsystem != nullptr
		? CastNode<FVerseCodeModelExpr>(FindMutableNode(CodeModelSubsystem->GetMutableCodeModel(), Path))
		: nullptr;
}

const FVerseCodeModelExpr* FDetailsPanelExpressionNode::ResolveParentExpr() const
{
	const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	return CodeModelSubsystem != nullptr && !IsBodyRoot()
		? CastNode<FVerseCodeModelExpr>(FindNode(CodeModelSubsystem->GetCodeModel(), GetParentPath()))
		: nullptr;
}

FVerseCodeModelExpr* FDetailsPanelExpressionNode::ResolveMutableParentExpr()
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	return CodeModelSubsystem != nullptr && !IsBodyRoot()
		? CastNode<FVerseCodeModelExpr>(FindMutableNode(CodeModelSubsystem->GetMutableCodeModel(), GetParentPath()))
		: nullptr;
}

bool FDetailsPanelExpressionNode::IsModified() const
{
	const FVerseCodeModelExpr* Expr = ResolveExpr();
	return Expr != nullptr && Expr->IsModified();
}
