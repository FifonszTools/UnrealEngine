// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DetailsPanel/DetailsPanelTreeBuilder.h"

#include "Containers/Map.h"
#include "DetailsPanel/DetailsPanelNode.h"
#include "Internationalization/Internationalization.h"
#include "Internationalization/Text.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelScope.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelMember.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelDebuggerLog.h"
#include "VerseCodeModelQueries.h"

namespace UE::VerseCodeModelDebugger
{

namespace
{
	/**
	 * Depth at which the walk is reported.
	 *
	 * Not a limit - truncating would hide the very case worth looking at. The walk follows authored
	 * values, so it cannot run away, and nesting this deep in hand-written Verse would be a finding in
	 * itself. If this ever fires, the log names the row to start from.
	 */
	constexpr int32 ReportedNestingDepth = 20;

	/**
	 * Its own threshold: nested calls and operators take ordinary Verse past the value depth above, and a body
	 * this deep is worth a look in the log but not an ensure.
	 */
	constexpr int32 ReportedBodyNestingDepth = 64;

	/** Trailing element of a Verse path. */
	FString GetLeafName(const UE::Core::FVersePath& VersePath)
	{
		return GetVersePathLeaf(VersePath);
	}

	/** `[3]`, `Then`, or `Parent{child_a}` for an archetype member step; `?` when the parent does not know the child. */
	FString GetStepLabel(const TOptional<FVerseCodeModelNodeStep>& Step)
	{
		if (!Step.IsSet())
		{
			return TEXT("?");
		}
		if (Step->IsIndex())
		{
			return FString::Printf(TEXT("[%d]"), Step->Index);
		}

		FString Text = Step->Slot.ToString();
		if (Step->OwnerTypeVersePath.IsValid())
		{
			Text += FString::Printf(TEXT("{%s}"), *GetLeafName(Step->OwnerTypeVersePath));
		}
		return Text;
	}

	/**
	 * @param SlotName	The element Value is in its enclosing composite, NAME_None for the field's own value.
	 * @return Null when Value has no path, which a value reached from a class's field always should.
	 */
	TSharedPtr<FDetailsPanelFieldNode> MakeFieldNode(
		const TSharedRef<const FVerseCodeModelField>& RootField,
		const FVerseCodeModelValue* Value,
		FName SlotName,
		bool bInherited,
		bool bNameAmbiguous)
	{
		TOptional<FVerseCodeModelNodePath> Path =
			Value != nullptr ? Value->GetNodePath() : TOptional<FVerseCodeModelNodePath>();
		if (!Path.IsSet())
		{
			UE_LOGF(LogVerseCodeModelDebugger, Warning,
				"Slot '%ls' under field '%ls' has %ls, so the details panel leaves its row out.",
				*SlotName.ToString(),
				*RootField->GetVersePath(),
				Value != nullptr ? TEXT("a value with no path") : TEXT("no value"));
			return nullptr;
		}

		return MakeShared<FDetailsPanelFieldNode>(RootField, MoveTemp(Path.GetValue()), bInherited, bNameAmbiguous);
	}

	/**
	 * The row for one slot inside an attribute's arguments. These values are not nodes of the class and have no node
	 * path, so the steps are collected on the way down, each as the composite above reports it.
	 */
	template <typename OwnerType>
	TSharedPtr<FDetailsPanelFieldNode> MakeAttributeArgumentNode(
		const TSharedRef<const OwnerType>& Owner,
		const UE::Core::FVersePath& AttributeClassVersePath,
		const FDetailsPanelFieldNode& ParentNode,
		const FVerseCodeModelCompositeValue& Composite,
		int32 SlotIndex)
	{
		const TSharedPtr<const FVerseCodeModelValue> SlotValue = Composite.GetElementValue(SlotIndex).Pin();
		TOptional<FVerseCodeModelNodeStep> Step =
			SlotValue.IsValid() ? Composite.GetStepTo(*SlotValue) : TOptional<FVerseCodeModelNodeStep>();
		if (!Step.IsSet())
		{
			UE_LOGF(LogVerseCodeModelDebugger, Warning,
				"Slot '%ls' in the arguments of attribute '%ls' on '%ls' has %ls, so the details panel leaves its row out.",
				*Composite.GetElementName(SlotIndex).ToString(),
				*AttributeClassVersePath,
				*Owner->GetVersePath(),
				SlotValue.IsValid() ? TEXT("a value its composite does not report") : TEXT("no value"));
			return nullptr;
		}

		const TConstArrayView<FVerseCodeModelNodeStep> ParentSteps = ParentNode.GetValueSteps();
		TArray<FVerseCodeModelNodeStep> Steps;
		Steps.Reserve(ParentSteps.Num() + 1);
		Steps.Append(ParentSteps.GetData(), ParentSteps.Num());
		Steps.Add(MoveTemp(Step.GetValue()));

		return MakeShared<FDetailsPanelFieldNode>(Owner, AttributeClassVersePath, MoveTemp(Steps));
	}

	void AppendCallArgumentRows(
		FDetailsPanelNode& ParentRow,
		const FDetailsPanelFieldNode& ValueNode,
		const TSharedRef<const FVerseCodeModelField>& RootField,
		const FVerseCodeModelInvocationExpr& Call,
		const FString& ParentIdentity);

	/**
	 * Adds under ParentRow the row of one argument, Expr: a value row for a literal; for an archetype or a call, a group
	 * with the rows of its members or its arguments under it, as `[0] vector3` over `Left`, `Up` and `Forward`. Any
	 * other expression has no row: the row of the call it is in spells it.
	 *
	 * @param Name				What the argument is called where it is: a parameter, a position, a member.
	 * @param ParentIdentity	The identity of the row the argument is under, which a group's own is made from.
	 */
	void AppendArgumentRow(
		FDetailsPanelNode& ParentRow,
		const FDetailsPanelFieldNode& ValueNode,
		const TSharedRef<const FVerseCodeModelField>& RootField,
		const FVerseCodeModelExpr& Expr,
		const FString& Name,
		const FString& ParentIdentity)
	{
		if (const FVerseCodeModelLiteralExpr* Literal = CastNode<FVerseCodeModelLiteralExpr>(&Expr))
		{
			const TSharedPtr<const FVerseCodeModelValue> LiteralValue = Literal->GetValue().Pin();
			TOptional<FVerseCodeModelNodePath> Path = LiteralValue.IsValid() ? LiteralValue->GetNodePath() : TOptional<FVerseCodeModelNodePath>();
			if (Path.IsSet())
			{
				ParentRow.AddChild(MakeShared<FDetailsPanelFieldNode>(
					RootField, MoveTemp(Path.GetValue()), FName(*Name), ValueNode.IsInherited(), ValueNode.IsNameAmbiguous()));
			}
			return;
		}

		const FString Identity = ParentIdentity + TEXT("/") + Name;

		if (const FVerseCodeModelArchetypeExpr* Archetype = CastNode<FVerseCodeModelArchetypeExpr>(&Expr))
		{
			const TSharedRef<FDetailsPanelGroupNode> Group = MakeShared<FDetailsPanelGroupNode>(Name + TEXT(" ") + Archetype->GetTypeText(), Identity);
			for (int32 MemberIndex = 0; MemberIndex < Archetype->GetArgumentNum(); ++MemberIndex)
			{
				if (const TSharedPtr<const FVerseCodeModelExpr> Member = Archetype->GetArgumentValue(MemberIndex).Pin())
				{
					AppendArgumentRow(*Group, ValueNode, RootField, *Member, Archetype->GetArgumentName(MemberIndex).ToString(), Identity);
				}
			}
			ParentRow.AddChild(Group);
			return;
		}

		if (const FVerseCodeModelInvocationExpr* Call = CastNode<FVerseCodeModelInvocationExpr>(&Expr))
		{
			const TSharedPtr<const FVerseCodeModelExpr> Callee = Call->GetCallee().Pin();
			const TSharedRef<FDetailsPanelGroupNode> Group = MakeShared<FDetailsPanelGroupNode>(
				Callee.IsValid() ? Name + TEXT(" ") + Callee->ToVerseText() : Name, Identity);
			AppendCallArgumentRows(*Group, ValueNode, RootField, *Call, Identity);
			ParentRow.AddChild(Group);
			return;
		}

		UE_LOGF(LogVerseCodeModelDebugger, Log, "Argument '%ls' under '%ls' is a %ls expression, which the details panel has no row for.",
			*Name, *ParentIdentity, LexToString(Expr.GetNodeKind()));
	}

	/** Adds under ParentRow the row of each argument of Call, named after the callee's parameter or else by position. */
	void AppendCallArgumentRows(
		FDetailsPanelNode& ParentRow,
		const FDetailsPanelFieldNode& ValueNode,
		const TSharedRef<const FVerseCodeModelField>& RootField,
		const FVerseCodeModelInvocationExpr& Call,
		const FString& ParentIdentity)
	{
		// The model holds the functions of classes, not those of modules, which is what an initializer mostly calls:
		// for those the rows are named by position.
		const FVerseCodeModel* CodeModel = Call.GetCodeModel();
		const UE::Core::FVersePath CalleeVersePath = Call.GetCalleeVersePath();
		const TSharedPtr<const FVerseCodeModelFunction> Callee =
			CodeModel != nullptr && CalleeVersePath.IsValid() ? CodeModel->FindFunction(CalleeVersePath).Pin() : nullptr;

		const TArray<TWeakPtr<const FVerseCodeModelExpr>> Arguments = Call.GetArguments();
		const bool bHasParameterNames = Callee.IsValid() && Callee->GetParameters().Num() == Arguments.Num();
		for (int32 ArgumentIndex = 0; ArgumentIndex < Arguments.Num(); ++ArgumentIndex)
		{
			if (const TSharedPtr<const FVerseCodeModelExpr> Argument = Arguments[ArgumentIndex].Pin())
			{
				const FString ArgumentName = bHasParameterNames
					? Callee->GetParameters()[ArgumentIndex].Name
					: FString::Printf(TEXT("[%d]"), ArgumentIndex);
				AppendArgumentRow(ParentRow, ValueNode, RootField, *Argument, ArgumentName, ParentIdentity);
			}
		}
	}

	/**
	 * Adds under ParentRow the rows of the arguments of the call ValueNode's value is, when it is one: the numbers of
	 * `MakeRotationFromYawPitchRollDegrees(45.0, 0.0, 0.0)`. Nothing for a call in an attribute's arguments, whose
	 * values have no node path.
	 */
	void AppendCallArguments(FDetailsPanelNode& ParentRow, const FDetailsPanelFieldNode& ValueNode, const FVerseCodeModelExpressionValue& Value)
	{
		const TSharedPtr<const FVerseCodeModelField> RootField = ValueNode.GetRootField().Pin();
		const TSharedPtr<const FVerseCodeModelInvocationExpr> Call = CastNode<FVerseCodeModelInvocationExpr>(Value.GetExpression().Pin());
		if (RootField.IsValid() && Call.IsValid())
		{
			AppendCallArgumentRows(ParentRow, ValueNode, RootField.ToSharedRef(), *Call, ValueNode.GetIdentity());
		}
	}

	/**
	 * The group under Parent for members a supertype declares, made on first use.
	 *
	 * @param InheritedVersePath	Path of the inherited member, or of the member it overrides.
	 */
	TSharedRef<FDetailsPanelGroupNode> FindOrAddDeclaringTypeGroup(
		FDetailsPanelGroupNode& Parent,
		TMap<UE::Core::FVersePath, TSharedRef<FDetailsPanelGroupNode>>& Groups,
		const UE::Core::FVersePath& InheritedVersePath,
		EDetailsPanelGroupContent Content)
	{
		const UE::Core::FVersePath DeclaringTypeVersePath = GetVersePathParent(InheritedVersePath);

		if (const TSharedRef<FDetailsPanelGroupNode>* Group = Groups.Find(DeclaringTypeVersePath))
		{
			return *Group;
		}

		TSharedRef<FDetailsPanelGroupNode> NewGroup =
			MakeShared<FDetailsPanelGroupNode>(GetLeafName(DeclaringTypeVersePath), DeclaringTypeVersePath, Content);
		Parent.AddChild(NewGroup);
		return Groups.Add(DeclaringTypeVersePath, NewGroup);
	}
}

TSharedPtr<FDetailsPanelGroupNode> FDetailsPanelTreeBuilder::BuildScopeTree(
	const FVerseCodeModel& CodeModel,
	const UE::Core::FVersePath& InVersePath)
{
	const TSharedPtr<FVerseCodeModelScope> Scope = FindScope(CodeModel, InVersePath);
	if (!Scope.IsValid())
	{
		return nullptr;
	}

	// Null for a module, which has no attribute and inherits nothing.
	const TSharedPtr<FVerseCodeModelClass> Class = CastNode<FVerseCodeModelClass>(Scope);

	TSharedRef<FDetailsPanelGroupNode> RootNode =
		MakeShared<FDetailsPanelGroupNode>(GetLeafName(InVersePath), InVersePath);

	// The headings stand even when empty on a class that can be written: attributes and members are added under them.
	const bool bIsEditable = IsScopeEditable(CodeModel, InVersePath);

	const TArray<FVerseCodeModelAttribute> Attributes = Class.IsValid() ? Class->GetAttributes() : TArray<FVerseCodeModelAttribute>();
	if (Class.IsValid() && (!Attributes.IsEmpty() || bIsEditable))
	{
		const TSharedRef<FDetailsPanelGroupNode> AttributesNode = MakeShared<FDetailsPanelGroupNode>(
			NSLOCTEXT("VerseCodeModelDebugger", "AttributesGroup", "Attributes").ToString(),
			UE::Core::FVersePath(),
			EDetailsPanelGroupContent::Attributes);
		RootNode->AddChild(AttributesNode);

		const TSharedRef<const FVerseCodeModelClass> AttributeOwner = Class.ToSharedRef();
		for (const FVerseCodeModelAttribute& Attribute : Attributes)
		{
			const TSharedRef<FDetailsPanelAttributeNode> AttributeNode = MakeShared<FDetailsPanelAttributeNode>(AttributeOwner, Attribute);
			if (const TSharedPtr<FDetailsPanelFieldNode> ArgumentsNode = AttributeNode->GetArgumentsNode())
			{
				const auto MakeSlotNode = [&AttributeOwner, &Attribute](
					const FDetailsPanelFieldNode& ParentNode, const FVerseCodeModelCompositeValue& Composite, int32 SlotIndex)
				{
					return MakeAttributeArgumentNode(AttributeOwner, Attribute.ClassVersePath, ParentNode, Composite, SlotIndex);
				};
				AppendValueMembers(*AttributeNode, *ArgumentsNode, MakeSlotNode, 0);
			}

			AttributesNode->AddChild(AttributeNode);
		}
	}

	const TArray<TSharedRef<const FVerseCodeModelField>> Fields = Scope->GetFields(EVerseCodeModelFieldFilter::All);
	if (!Fields.IsEmpty() || bIsEditable)
	{
		const TSharedRef<FDetailsPanelGroupNode> FieldsNode = MakeShared<FDetailsPanelGroupNode>(
			NSLOCTEXT("VerseCodeModelDebugger", "FieldsGroup", "Fields").ToString(),
			UE::Core::FVersePath(),
			EDetailsPanelGroupContent::Fields);
		RootNode->AddChild(FieldsNode);

		TMap<UE::Core::FVersePath, TSharedRef<FDetailsPanelGroupNode>> InheritedGroups;

		for (const TSharedRef<const FVerseCodeModelField>& Field : Fields)
		{
			const bool bInherited = Class.IsValid() && Class->IsFieldInherited(Field->GetName());
			const bool bNameAmbiguous = Scope->IsNameAmbiguous(Field->GetName());

			const TSharedPtr<const FVerseCodeModelValue> Value = Field->GetValue().Pin();
			const TSharedPtr<FDetailsPanelFieldNode> FieldNodePtr =
				MakeFieldNode(Field, Value.Get(), NAME_None, bInherited, bNameAmbiguous);
			if (!FieldNodePtr.IsValid())
			{
				continue;
			}

			const TSharedRef<FDetailsPanelFieldNode> FieldNode = FieldNodePtr.ToSharedRef();

			// A field declared by its type alone holds a stand-in the model builds from that type, not a value the
			// source has: rows under it would show members nobody wrote.
			if (Field->GetInitializer() != EVerseCodeModelFieldInitializer::Missing)
			{
				const auto MakeSlotNode = [&Field, bInherited, bNameAmbiguous](
					const FDetailsPanelFieldNode& ParentNode, const FVerseCodeModelCompositeValue& Composite, int32 SlotIndex)
				{
					const TSharedPtr<const FVerseCodeModelValue> SlotValue = Composite.GetElementValue(SlotIndex).Pin();
					return MakeFieldNode(Field, SlotValue.Get(), Composite.GetElementName(SlotIndex), bInherited, bNameAmbiguous);
				};
				AppendValueMembers(*FieldNode, *FieldNode, MakeSlotNode, 0);
			}

			// Only where this class writes the declaration: an inherited field's attributes are its declaring class's to show.
			// One whose class the model does not know yet has nothing to be addressed by.
			for (const FVerseCodeModelAttribute& Attribute : bInherited ? TArray<FVerseCodeModelAttribute>() : Field->GetAttributes())
			{
				if (!Attribute.ClassVersePath.IsValid())
				{
					continue;
				}

				const TSharedRef<FDetailsPanelAttributeNode> AttributeNode = MakeShared<FDetailsPanelAttributeNode>(Field, Attribute);
				if (const TSharedPtr<FDetailsPanelFieldNode> ArgumentsNode = AttributeNode->GetArgumentsNode())
				{
					const auto MakeArgumentSlotNode = [&Field, &Attribute](
						const FDetailsPanelFieldNode& ParentNode, const FVerseCodeModelCompositeValue& Composite, int32 SlotIndex)
					{
						return MakeAttributeArgumentNode(Field, Attribute.ClassVersePath, ParentNode, Composite, SlotIndex);
					};
					AppendValueMembers(*AttributeNode, *ArgumentsNode, MakeArgumentSlotNode, 0);
				}

				FieldNode->AddChild(AttributeNode);
			}

			if (!bInherited && Field->GetOrigin() == EVerseCodeModelMemberOrigin::Declared)
			{
				FieldsNode->AddChild(FieldNode);
				continue;
			}

			const UE::Core::FVersePath& InheritedVersePath =
				bInherited ? Field->GetVersePath() : Field->GetOverriddenVersePath();

			FindOrAddDeclaringTypeGroup(*FieldsNode, InheritedGroups, InheritedVersePath, EDetailsPanelGroupContent::Fields)
				->AddChild(FieldNode);
		}
	}

	const TArray<TSharedRef<const FVerseCodeModelFunction>> Functions = Scope->GetFunctions(EVerseCodeModelFieldFilter::All);
	if (Functions.IsEmpty() && !bIsEditable)
	{
		return RootNode;
	}

	const TSharedRef<FDetailsPanelGroupNode> FunctionsNode = MakeShared<FDetailsPanelGroupNode>(
		NSLOCTEXT("VerseCodeModelDebugger", "FunctionsGroup", "Functions").ToString(),
		UE::Core::FVersePath(),
		EDetailsPanelGroupContent::Functions);
	RootNode->AddChild(FunctionsNode);

	TMap<UE::Core::FVersePath, TSharedRef<FDetailsPanelGroupNode>> InheritedFunctionGroups;

	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Functions)
	{
		const bool bInherited = !Scope->GetFunctions().ContainsByPredicate(
			[&Function](const TSharedRef<const FVerseCodeModelFunction>& Own)
			{
				return &*Own == &*Function;
			});

		const TSharedRef<FDetailsPanelFunctionNode> FunctionNode = MakeShared<FDetailsPanelFunctionNode>(Function, bInherited);

		if (Function->GetImplementation() == EVerseCodeModelFunctionImplementation::Declared)
		{
			if (const TSharedPtr<const FVerseCodeModelBlockExpr> Body = Function->GetBody().Pin())
			{
				AppendBodyNodes(*FunctionNode, *FunctionNode, *Body, UE::VerseCodeModel::Slots::Body.Resolve().ToString(), 0);
			}
		}

		if (!bInherited && Function->GetOrigin() == EVerseCodeModelMemberOrigin::Declared)
		{
			FunctionsNode->AddChild(FunctionNode);
			continue;
		}

		const UE::Core::FVersePath& InheritedVersePath =
			bInherited ? Function->GetVersePath() : Function->GetOverriddenVersePath();

		FindOrAddDeclaringTypeGroup(*FunctionsNode, InheritedFunctionGroups, InheritedVersePath, EDetailsPanelGroupContent::Functions)
			->AddChild(FunctionNode);
	}

	return RootNode;
}

void FDetailsPanelTreeBuilder::AppendValueMembers(
	FDetailsPanelNode& ParentRow,
	const FDetailsPanelFieldNode& ValueNode,
	FMakeSlotNode MakeSlotNode,
	int32 Depth)
{
	const TSharedPtr<const FVerseCodeModelValue> Value = ValueNode.ResolveValue();
	if (const FVerseCodeModelExpressionValue* Expression = CastNode<FVerseCodeModelExpressionValue>(Value.Get()))
	{
		AppendCallArguments(ParentRow, ValueNode, *Expression);
		return;
	}

	const TSharedPtr<const FVerseCodeModelCompositeValue> Composite = CastNode<FVerseCodeModelCompositeValue>(Value);

	const int32 SlotNum = Composite.IsValid() ? Composite->GetElementNum() : 0;
	if (SlotNum == 0)
	{
		return;
	}

	if (Depth >= ReportedNestingDepth)
	{
		UE_LOGF(LogVerseCodeModelDebugger, Warning,
			"Details panel nested %d levels deep under '%ls'; expected far less.",
			Depth,
			*ValueNode.GetIdentity());

		ensureMsgf(false, TEXT("Details panel exceeded %d levels of nesting - see the log for the row."),
			ReportedNestingDepth);
	}

	for (int32 SlotIndex = 0; SlotIndex < SlotNum; ++SlotIndex)
	{
		const TSharedPtr<FDetailsPanelFieldNode> SlotNode = MakeSlotNode(ValueNode, *Composite, SlotIndex);
		if (!SlotNode.IsValid())
		{
			continue;
		}

		// A slot the source does not author reports no slots of its own, so this returns immediately -
		// which is what keeps a self-referential type from recursing forever.
		AppendValueMembers(*SlotNode, *SlotNode, MakeSlotNode, Depth + 1);

		ParentRow.AddChild(SlotNode.ToSharedRef());
	}
}

void FDetailsPanelTreeBuilder::AppendBodyNodes(
	FDetailsPanelNode& ParentRow,
	const FDetailsPanelFunctionNode& FunctionRow,
	const FVerseCodeModelExpr& Expr,
	FString StepLabel,
	int32 Depth)
{
	TOptional<FVerseCodeModelNodePath> Path = Expr.GetNodePath();
	if (!Path.IsSet())
	{
		UE_LOGF(LogVerseCodeModelDebugger, Warning,
			"Expression '%ls' in function '%ls' has no path, so the details panel leaves its row out.",
			*StepLabel,
			*FunctionRow.GetVersePath());
		return;
	}

	if (Depth == ReportedBodyNestingDepth)
	{
		UE_LOGF(LogVerseCodeModelDebugger, Warning,
			"Details panel nested %d levels deep in the body of '%ls'; expected far less.",
			Depth,
			*FunctionRow.GetVersePath());
	}

	const TSharedRef<FDetailsPanelExpressionNode> Row = MakeShared<FDetailsPanelExpressionNode>(
		FunctionRow, MoveTemp(Path.GetValue()), Expr.GetNodeKind(), MoveTemp(StepLabel));
	ParentRow.AddChild(Row);

	TArray<const FVerseCodeModelNode*> Children;
	Expr.GetChildNodes(Children);
	for (const FVerseCodeModelNode* Child : Children)
	{
		if (const FVerseCodeModelExpr* ChildExpr = CastNode<FVerseCodeModelExpr>(Child))
		{
			AppendBodyNodes(*Row, FunctionRow, *ChildExpr, GetStepLabel(Expr.GetStepTo(*Child)), Depth + 1);
		}
	}
}

} // namespace UE::VerseCodeModelDebugger
