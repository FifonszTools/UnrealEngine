// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Shapes/VerseCodeModelShapes.h"

#include "Api/VerseCodeModelQuery.h"
#include "Containers/Set.h"
#include "Nodes/VerseCodeModelBodyOwner.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Shapes/VerseCodeModelShapeView.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"

namespace UE::VerseCodeModel::ShapesPrivate
{

/** A statement's text under its prefix comment's lines, each written `# ...`: what a text box shows and the parser reads back. */
static FString TextWithComment(const FVerseCodeModelExpr& Statement)
{
	FString Text;
	if (!Statement.GetPrefixComment().IsEmpty())
	{
		TArray<FString> Lines;
		Statement.GetPrefixComment().ParseIntoArrayLines(Lines, /*bCullEmpty*/ false);
		for (const FString& Line : Lines)
		{
			Text += TEXT("# ") + Line + TEXT("\n");
		}
	}
	return Text + Statement.ToVerseText();
}

/** A binding while the match is still being tried: nodes, not paths, since a failed try is thrown away. */
struct FDraft
{
	FName Hole;

	/** The bound expression; for a hole on an attribute, the node carrying it, which is the member for a member pattern's. */
	const FVerseCodeModelNode* Node = nullptr;

	FName Attribute;

	FString AttributeValue;

	bool bSequence = false;

	TArray<const FVerseCodeModelExpr*> Items;

	const FVerseCodeModelExpr* ListOwner = nullptr;

	int32 ListStart = INDEX_NONE;

	/** The nodes of the later uses of a node or attribute hole, which bound the same text. */
	TArray<const FVerseCodeModelNode*> Repeats;

	FString GetText() const
	{
		if (bSequence)
		{
			TArray<FString> Texts;
			for (const FVerseCodeModelExpr* Item : Items)
			{
				Texts.Add(TextWithComment(*Item));
			}
			return FString::Join(Texts, TEXT("\n"));
		}
		const FVerseCodeModelExpr* Expr = CastNode<FVerseCodeModelExpr>(Node);
		return Attribute.IsNone() ? (Expr != nullptr ? Expr->ToVerseText() : FString()) : AttributeValue;
	}
};

using FDrafts = TArray<FDraft>;

/** The structural half of a match: kinds, attributes and slots, holes bound to whatever stands in their place. */
struct FStructuralMatcher
{
	const FVerseShape& Shape;

	/** A hole used twice binds the same text both times. */
	bool Bind(FDraft&& Draft, FDrafts& Drafts) const
	{
		if (FDraft* Earlier = Drafts.FindByPredicate([&Draft](const FDraft& Candidate) { return Candidate.Hole == Draft.Hole; }))
		{
			if (FVerseShapes::NormalizeText(Earlier->GetText()) != FVerseShapes::NormalizeText(Draft.GetText()))
			{
				return false;
			}
			if (!Draft.bSequence && Earlier->Attribute.IsNone() && !Draft.Attribute.IsNone())
			{
				// A name bound both as a definition's name and as a use: Set writes names, so the definition carries it.
				Earlier->Repeats.Add(Earlier->Node);
				Earlier->Node = Draft.Node;
				Earlier->Attribute = Draft.Attribute;
				Earlier->AttributeValue = Draft.AttributeValue;
			}
			else if (!Draft.bSequence)
			{
				Earlier->Repeats.Add(Draft.Node);
			}
			return true;
		}
		Drafts.Add(MoveTemp(Draft));
		return true;
	}

	bool MatchHole(const FVerseShapeNode& Pattern, const FVerseCodeModelExpr& Expr, FDrafts& Drafts) const
	{
		const FVerseShapeHole* Hole = Shape.FindHole(Pattern.HoleName);
		if (Hole != nullptr && !Hole->Kinds.IsEmpty() && !Hole->Kinds.Contains(MakeView(Expr).Kind))
		{
			return false;
		}
		FDraft Draft;
		Draft.Hole = Pattern.HoleName;
		Draft.Node = &Expr;
		return Bind(MoveTemp(Draft), Drafts);
	}

	bool MatchAttributes(const FVerseShapeNode& Pattern, const FExprView& View, const FVerseCodeModelNode& Carrier, FDrafts& Drafts) const
	{
		for (const TPair<FName, FString>& Test : Pattern.Attributes)
		{
			const FString* Value = View.Attributes.Find(Test.Key);
			if (Value == nullptr || *Value != Test.Value)
			{
				return false;
			}
		}
		for (const TPair<FName, FName>& AttributeHole : Pattern.AttributeHoles)
		{
			const FString* Value = View.Attributes.Find(AttributeHole.Key);
			if (Value == nullptr)
			{
				return false;
			}
			FDraft Draft;
			Draft.Hole = AttributeHole.Value;
			Draft.Node = &Carrier;
			Draft.Attribute = AttributeHole.Key;
			Draft.AttributeValue = *Value;
			if (!Bind(MoveTemp(Draft), Drafts))
			{
				return false;
			}
		}
		return true;
	}

	bool MatchSlots(const FVerseShapeNode& Pattern, const FExprView& View, const FVerseCodeModelExpr& Expr, FDrafts& Drafts) const
	{
		for (const FVerseShapeSlot& PatternSlot : Pattern.Slots)
		{
			const FViewSlot* Slot = View.FindSlot(PatternSlot.Name);
			if (Slot == nullptr)
			{
				return false;
			}
			if (PatternSlot.bList)
			{
				if (!MatchList(PatternSlot.Items, 0, Slot->Items, 0, &Expr, Drafts))
				{
					return false;
				}
				continue;
			}
			if (PatternSlot.Items.Num() != Slot->Items.Num() || (Slot->Items.Num() == 1 && !MatchNode(PatternSlot.Items[0], *Slot->Items[0], Drafts)))
			{
				return false;
			}
		}
		return true;
	}

	bool MatchNode(const FVerseShapeNode& Pattern, const FVerseCodeModelExpr& Expr, FDrafts& Drafts) const
	{
		switch (Pattern.Type)
		{
		case EVerseShapeNodeType::Any:
			return true;
		case EVerseShapeNodeType::Hole:
			return MatchHole(Pattern, Expr, Drafts);
		case EVerseShapeNodeType::Sequence:
			// A sequence matches only as an item of a list; MatchList takes it there.
			return false;
		case EVerseShapeNodeType::AnyOf:
			for (const FVerseShapeNode& Option : Pattern.Options)
			{
				FDrafts Tried = Drafts;
				if (MatchNode(Option, Expr, Tried))
				{
					Drafts = MoveTemp(Tried);
					return true;
				}
			}
			return false;
		case EVerseShapeNodeType::Not:
		{
			FDrafts Discarded = Drafts;
			return Pattern.Options.Num() == 1 && !MatchNode(Pattern.Options[0], Expr, Discarded);
		}
		default:
			break;
		}

		const FExprView View = MakeView(Expr);
		return View.Kind == Pattern.Kind
			&& MatchAttributes(Pattern, View, Expr, Drafts)
			&& MatchSlots(Pattern, View, Expr, Drafts);
	}

	/**
	 * A function against a member pattern: its declaration's attributes, then its body's statements against the
	 * Statements slot. A declaration without a body has no statements.
	 */
	bool MatchMember(const FVerseShapeNode& Pattern, const FVerseCodeModelFunction& Function, FDrafts& Drafts) const
	{
		if (Pattern.Type != EVerseShapeNodeType::Node || Pattern.Kind != EVerseCodeModelNodeKind::Function)
		{
			return false;
		}
		const FExprView View = MakeMemberView(Function);
		if (!MatchAttributes(Pattern, View, Function, Drafts))
		{
			return false;
		}
		const TSharedPtr<const FVerseCodeModelBlockExpr> Body = Function.GetBody().Pin();
		for (const FVerseShapeSlot& PatternSlot : Pattern.Slots)
		{
			const FViewSlot* Slot = View.FindSlot(PatternSlot.Name);
			if (Slot == nullptr || !PatternSlot.bList || !MatchList(PatternSlot.Items, 0, Slot->Items, 0, Body.Get(), Drafts))
			{
				return false;
			}
		}
		return true;
	}

	/** Items from PatternIndex on against Candidates from CandidateIndex on; a sequence takes as few items as lets the rest match. Owner is the list's node, null for a body a declaration lacks. */
	bool MatchList(const TArray<FVerseShapeNode>& Items, int32 PatternIndex, const TArray<const FVerseCodeModelExpr*>& Candidates, int32 CandidateIndex, const FVerseCodeModelExpr* Owner, FDrafts& Drafts) const
	{
		if (PatternIndex == Items.Num())
		{
			return CandidateIndex == Candidates.Num();
		}

		const FVerseShapeNode& Item = Items[PatternIndex];
		if (Item.Type == EVerseShapeNodeType::Sequence)
		{
			const int32 MaxRun = FMath::Min(Item.Max, Candidates.Num() - CandidateIndex);
			for (int32 Run = Item.Min; Run <= MaxRun; ++Run)
			{
				FDrafts Tried = Drafts;
				FDraft Draft;
				Draft.Hole = Item.HoleName;
				Draft.bSequence = true;
				Draft.Items.Append(Candidates.GetData() + CandidateIndex, Run);
				Draft.ListOwner = Owner;
				Draft.ListStart = CandidateIndex;
				if ((Item.HoleName.IsNone() || Bind(MoveTemp(Draft), Tried)) && MatchList(Items, PatternIndex + 1, Candidates, CandidateIndex + Run, Owner, Tried))
				{
					Drafts = MoveTemp(Tried);
					return true;
				}
			}
			return false;
		}

		if (CandidateIndex == Candidates.Num())
		{
			return false;
		}
		FDrafts Tried = Drafts;
		if (MatchNode(Item, *Candidates[CandidateIndex], Tried) && MatchList(Items, PatternIndex + 1, Candidates, CandidateIndex + 1, Owner, Tried))
		{
			Drafts = MoveTemp(Tried);
			return true;
		}
		return false;
	}
};

static FString GetLastSegment(const UE::Core::FVersePath& Path)
{
	FString Text = Path.ToString();
	int32 Slash = INDEX_NONE;
	return Text.FindLastChar(TEXT('/'), Slash) ? Text.RightChop(Slash + 1) : Text;
}

static UE::Core::FVersePath GetParentPath(const UE::Core::FVersePath& Path)
{
	FString Text = Path.ToString();
	int32 Slash = INDEX_NONE;
	return Text.FindLastChar(TEXT('/'), Slash) && Slash > 0 ? MakeVersePath(Text.Left(Slash)) : UE::Core::FVersePath();
}

/** Whether the class at ClassPath is BasePath or derives from it, following the classes' own supertype lists. */
static bool IsSubclassOf(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassPath, const UE::Core::FVersePath& BasePath, TSet<FString>& Visited)
{
	if (!ClassPath.IsValid() || Visited.Contains(ClassPath.ToString()))
	{
		return false;
	}
	if (ClassPath == BasePath)
	{
		return true;
	}
	Visited.Add(ClassPath.ToString());

	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ClassPath).Pin();
	if (!Class.IsValid())
	{
		return false;
	}
	for (const FVerseCodeModelSupertype& Supertype : Class->GetSupertypes())
	{
		if (!Supertype.IsRemoved() && IsSubclassOf(CodeModel, Supertype.GetVersePath(), BasePath, Visited))
		{
			return true;
		}
	}
	return false;
}

static bool IsSubclassOf(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassPath, const UE::Core::FVersePath& BasePath)
{
	TSet<FString> Visited;
	return IsSubclassOf(CodeModel, ClassPath, BasePath, Visited);
}

/** The class a type name spells, looked up beside the class reading it. */
static UE::Core::FVersePath ResolveTypeName(const FVerseCodeModel& CodeModel, const FVerseCodeModelClass& Class, const FString& TypeText)
{
	FString Name = TypeText.TrimStartAndEnd();
	int32 Dot = INDEX_NONE;
	if (Name.FindLastChar(TEXT('.'), Dot))
	{
		Name = Name.RightChop(Dot + 1);
	}
	const UE::Core::FVersePath Candidate = MakeChildVersePath(GetParentPath(Class.GetVersePath()), Name);
	return Candidate.IsValid() && CodeModel.Query().HasVersePath(Candidate) ? Candidate : UE::Core::FVersePath();
}

/** The member Name of the class at ClassPath, function or field, own or inherited; empty for none. */
static UE::Core::FVersePath FindMemberByName(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassPath, FName Name)
{
	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ClassPath).Pin();
	if (!Class.IsValid())
	{
		return UE::Core::FVersePath();
	}
	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Class->GetFunctions(EVerseCodeModelFieldFilter::All))
	{
		if (Function->GetName() == Name)
		{
			return Function->GetVersePath();
		}
	}
	for (const TSharedRef<const FVerseCodeModelField>& Field : Class->GetFields(EVerseCodeModelFieldFilter::All))
	{
		if (Field->GetName() == Name)
		{
			return Field->GetVersePath();
		}
	}
	return UE::Core::FVersePath();
}

/** The class a field at FieldPath holds, or the class itself for a class path: what a name read through it is looked up in. */
static UE::Core::FVersePath GetScopeOf(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& Path)
{
	const EVersePathKind Kind = CodeModel.Query().GetVersePathKind(Path);
	if (Kind == EVersePathKind::Class || Kind == EVersePathKind::Interface || Kind == EVersePathKind::Struct)
	{
		return Path;
	}
	const TSharedPtr<FVerseCodeModelNode> Definition = CodeModel.FindDefinition(Path).Pin();
	const FVerseCodeModelField* Field = CastNode<FVerseCodeModelField>(Definition.Get());
	return Field != nullptr ? Field->GetType().GetVersePath() : UE::Core::FVersePath();
}

/**
 * What a name refers to when the tree does not say: a member of the class (or, read through a context, of the context's
 * class), else a class beside it. What a build would bind, for the plain cases a convention spells; empty otherwise.
 */
static UE::Core::FVersePath FindByName(const FVerseCodeModel& CodeModel, const FVerseCodeModelClass& Class, const FVerseCodeModelIdentifierExpr& Identifier)
{
	const TSharedPtr<const FVerseCodeModelExpr> Context = Identifier.GetContext().Pin();
	if (const FVerseCodeModelIdentifierExpr* ContextName = CastNode<FVerseCodeModelIdentifierExpr>(Context.Get()))
	{
		UE::Core::FVersePath ContextPath = ContextName->GetReferentVersePath();
		if (!ContextPath.IsValid())
		{
			ContextPath = FindByName(CodeModel, Class, *ContextName);
		}
		const UE::Core::FVersePath Scope = ContextPath.IsValid() ? GetScopeOf(CodeModel, ContextPath) : UE::Core::FVersePath();
		return Scope.IsValid() ? FindMemberByName(CodeModel, Scope, Identifier.GetName()) : UE::Core::FVersePath();
	}
	if (Context.IsValid() || !Identifier.GetQualifier().IsEmpty())
	{
		return UE::Core::FVersePath();
	}

	const UE::Core::FVersePath Member = FindMemberByName(CodeModel, Class.GetVersePath(), Identifier.GetName());
	return Member.IsValid() ? Member : ResolveTypeName(CodeModel, Class, Identifier.GetName().ToString());
}

struct FReferent
{
	UE::Core::FVersePath Path;

	EVerseShapeResolution Resolution = EVerseShapeResolution::NotApplicable;
};

/** What the bound node names: the build's referent, else a lookup by name. Only a name or a call has one. */
static FReferent ResolveReferent(const FVerseCodeModel& CodeModel, const FVerseCodeModelClass& Class, const FVerseCodeModelExpr* Node)
{
	FReferent Referent;
	const FVerseCodeModelIdentifierExpr* Identifier = CastNode<FVerseCodeModelIdentifierExpr>(Node);
	if (const FVerseCodeModelInvocationExpr* Call = CastNode<FVerseCodeModelInvocationExpr>(Node))
	{
		Referent.Path = Call->GetCalleeVersePath();
		Identifier = CastNode<FVerseCodeModelIdentifierExpr>(Call->GetCallee().Pin().Get());
	}
	else if (const FVerseCodeModelCastExpr* Cast = CastNode<FVerseCodeModelCastExpr>(Node))
	{
		// A cast reads as the call a text-read tree has, so it refers to what that call's callee names: its type.
		Identifier = CastNode<FVerseCodeModelIdentifierExpr>(Cast->GetTypeExpr().Pin().Get());
		Referent.Path = Identifier != nullptr ? Identifier->GetReferentVersePath() : UE::Core::FVersePath();
	}
	else if (Identifier != nullptr)
	{
		Referent.Path = Identifier->GetReferentVersePath();
		const FVerseCodeModelInvocationExpr* Caller = CastNode<FVerseCodeModelInvocationExpr>(Identifier->GetParentNode());
		if (!Referent.Path.IsValid() && Caller != nullptr && Caller->GetCallee().Pin().Get() == Identifier)
		{
			Referent.Path = Caller->GetCalleeVersePath();
		}
	}
	if (Identifier == nullptr)
	{
		return Referent;
	}

	if (Referent.Path.IsValid())
	{
		Referent.Resolution = EVerseShapeResolution::Resolved;
		return Referent;
	}
	Referent.Path = FindByName(CodeModel, Class, *Identifier);
	Referent.Resolution = Referent.Path.IsValid() ? EVerseShapeResolution::ByName : EVerseShapeResolution::Unresolved;
	return Referent;
}

/** Whether Referent is the class at BasePath, one deriving from it, or a function returning such a class. */
static EVerseShapeVerdict IsSubtypeReferent(const FVerseCodeModel& CodeModel, const FVerseCodeModelClass& Class, const UE::Core::FVersePath& Referent, const UE::Core::FVersePath& BasePath)
{
	const EVersePathKind Kind = CodeModel.Query().GetVersePathKind(Referent);
	if (Kind == EVersePathKind::Class || Kind == EVersePathKind::Interface || Kind == EVersePathKind::Struct)
	{
		return IsSubclassOf(CodeModel, Referent, BasePath) ? EVerseShapeVerdict::Yes : EVerseShapeVerdict::No;
	}

	const TSharedPtr<FVerseCodeModelNode> Definition = CodeModel.FindDefinition(Referent).Pin();
	const FVerseCodeModelFunction* Function = CastNode<FVerseCodeModelFunction>(Definition.Get());
	if (Function == nullptr)
	{
		return EVerseShapeVerdict::No;
	}
	const UE::Core::FVersePath ReturnType = ResolveTypeName(CodeModel, Class, Function->GetReturnTypeText());
	return ReturnType.IsValid() && IsSubclassOf(CodeModel, ReturnType, BasePath) ? EVerseShapeVerdict::Yes : EVerseShapeVerdict::No;
}

/** A constraint's path: a Verse path as written, or a bare name looked up beside the class reading it. */
static UE::Core::FVersePath ResolveConstraintPath(const FVerseCodeModel& CodeModel, const FVerseCodeModelClass& Class, const FString& Argument)
{
	return Argument.StartsWith(TEXT("/")) ? MakeVersePath(Argument) : ResolveTypeName(CodeModel, Class, Argument);
}

static bool ApplyFallback(EVerseShapeFallback Fallback, bool bByName)
{
	switch (Fallback)
	{
	case EVerseShapeFallback::Accept:
		return true;
	case EVerseShapeFallback::Reject:
		return false;
	default:
		return bByName;
	}
}

/** Decides one constraint on one binding. A referent constraint without a referent falls back as the constraint says. */
static bool Holds(const FVerseShapeConstraint& Constraint, const FVerseCodeModelClass& Class, const FDraft& Draft, FVerseShapeBinding& Binding, const TArray<FVerseShapeBinding>& Others)
{
	const FVerseCodeModel* CodeModel = Class.GetCodeModel();
	switch (Constraint.Kind)
	{
	case EVerseShapeConstraintKind::Spells:
		return FVerseShapes::NormalizeText(Binding.Text) == FVerseShapes::NormalizeText(Constraint.Argument);
	case EVerseShapeConstraintKind::Same:
	{
		const FVerseShapeBinding* Other = Others.FindByPredicate([&Constraint](const FVerseShapeBinding& Candidate) { return Candidate.Hole == FName(Constraint.Argument); });
		return Other != nullptr && FVerseShapes::NormalizeText(Other->Text) == FVerseShapes::NormalizeText(Binding.Text);
	}
	case EVerseShapeConstraintKind::Native:
	{
		const TSharedPtr<const FVerseShapeNative> Native = FVerseShapeNatives::Find(FName(Constraint.Argument));
		if (!Native.IsValid() || !Native->Predicate)
		{
			return false;
		}
		const EVerseShapeVerdict Verdict = Native->Predicate(FVerseShapeNativeContext{Class, Draft.Node, Binding});
		return Verdict == EVerseShapeVerdict::Unknown ? Constraint.Fallback != EVerseShapeFallback::Reject : Verdict == EVerseShapeVerdict::Yes;
	}
	default:
		break;
	}

	if (CodeModel == nullptr)
	{
		return false;
	}
	const UE::Core::FVersePath Target = ResolveConstraintPath(*CodeModel, Class, Constraint.Argument);
	if (Binding.Referent.IsValid())
	{
		return Constraint.Kind == EVerseShapeConstraintKind::RefersTo
			? Binding.Referent == Target
			: IsSubtypeReferent(*CodeModel, Class, Binding.Referent, Target) == EVerseShapeVerdict::Yes;
	}

	const FVerseCodeModelIdentifierExpr* Identifier = CastNode<FVerseCodeModelIdentifierExpr>(Draft.Node);
	const FString Name = Identifier != nullptr ? Identifier->GetName().ToString() : Binding.Text.TrimStartAndEnd();
	const bool bByName = Constraint.Kind == EVerseShapeConstraintKind::RefersTo
		? Name == GetLastSegment(Target)
		: IsSubclassOf(*CodeModel, ResolveTypeName(*CodeModel, Class, Name), Target);
	return ApplyFallback(Constraint.Fallback, bByName);
}

static FVerseCodeModelNodePath PathOf(const FVerseCodeModelNode* Node)
{
	const TOptional<FVerseCodeModelNodePath> Path = Node != nullptr ? Node->GetNodePath() : TOptional<FVerseCodeModelNodePath>();
	return Path.IsSet() ? *Path : FVerseCodeModelNodePath();
}

static FVerseShapeBinding MakeBinding(const FVerseCodeModelClass& Class, const FDraft& Draft)
{
	FVerseShapeBinding Binding;
	Binding.Hole = Draft.Hole;
	Binding.Attribute = Draft.Attribute;
	Binding.Text = Draft.GetText();
	if (Draft.bSequence)
	{
		for (const FVerseCodeModelExpr* Item : Draft.Items)
		{
			Binding.NodePaths.Add(PathOf(Item));
			Binding.ItemTexts.Add(TextWithComment(*Item));
		}
		Binding.ListPath = PathOf(Draft.ListOwner);
		Binding.ListStart = Draft.ListStart;
		return Binding;
	}

	Binding.NodePaths.Add(PathOf(Draft.Node));
	for (const FVerseCodeModelNode* Repeat : Draft.Repeats)
	{
		Binding.NodePaths.Add(PathOf(Repeat));
	}
	const FVerseCodeModel* CodeModel = Class.GetCodeModel();
	if (Draft.Attribute.IsNone() && CodeModel != nullptr)
	{
		const FReferent Referent = ResolveReferent(*CodeModel, Class, CastNode<FVerseCodeModelExpr>(Draft.Node));
		Binding.Referent = Referent.Path;
		Binding.Resolution = Referent.Resolution;
	}
	// A type attribute names a class too: the one the build gave an archetype the hole binds, else the one its text names.
	else if (UE::VerseCodeModel::ShapeAttributes::IsTypeAttribute(Draft.Attribute) && CodeModel != nullptr)
	{
		TArray<const FVerseCodeModelNode*> Carriers = Draft.Repeats;
		Carriers.Insert(Draft.Node, 0);
		for (const FVerseCodeModelNode* Carrier : Carriers)
		{
			const FVerseCodeModelArchetypeExpr* Archetype = CastNode<FVerseCodeModelArchetypeExpr>(Carrier);
			if (Archetype != nullptr && Archetype->GetTypeVersePath().IsValid())
			{
				Binding.Referent = Archetype->GetTypeVersePath();
				Binding.Resolution = EVerseShapeResolution::Resolved;
				break;
			}
		}
		if (!Binding.Referent.IsValid())
		{
			Binding.Referent = ResolveTypeName(*CodeModel, Class, Binding.Text);
			Binding.Resolution = Binding.Referent.IsValid() ? EVerseShapeResolution::ByName : EVerseShapeResolution::Unresolved;
		}
	}
	return Binding;
}

static const TCHAR* LexConstraint(EVerseShapeConstraintKind Kind)
{
	switch (Kind)
	{
	case EVerseShapeConstraintKind::RefersTo:
		return TEXT("refers_to");
	case EVerseShapeConstraintKind::SubtypeOf:
		return TEXT("subtype_of");
	case EVerseShapeConstraintKind::Same:
		return TEXT("same");
	case EVerseShapeConstraintKind::Native:
		return TEXT("native");
	default:
		return TEXT("spells");
	}
}

/** The bindings of a structural match, when every constraint of every hole holds (or is not asked about); OutFailed, when given, says which did not. */
static bool Finish(const FVerseShape& Shape, const FVerseCodeModelClass& Class, const FDrafts& Drafts, TArray<FVerseShapeBinding>& OutBindings, FString* OutFailed = nullptr, bool bCheckConstraints = true)
{
	for (const FDraft& Draft : Drafts)
	{
		OutBindings.Add(MakeBinding(Class, Draft));
	}
	for (int32 Index = 0; bCheckConstraints && Index < Drafts.Num(); ++Index)
	{
		const FVerseShapeHole* Hole = Shape.FindHole(Drafts[Index].Hole);
		for (const FVerseShapeConstraint& Constraint : Hole != nullptr ? Hole->Constraints : TArray<FVerseShapeConstraint>())
		{
			if (!Holds(Constraint, Class, Drafts[Index], OutBindings[Index], OutBindings))
			{
				if (OutFailed != nullptr)
				{
					*OutFailed = FString::Printf(TEXT("$%s is '%s', for which %s %s does not hold"), *Drafts[Index].Hole.ToString(), *OutBindings[Index].Text,
						LexConstraint(Constraint.Kind), *Constraint.Argument);
				}
				return false;
			}
		}
	}
	return true;
}

static FString MakeKey(const FVerseShape& Shape, const FVerseShapeRow& Row)
{
	TArray<FString> Parts;
	for (const FName Hole : Shape.Key)
	{
		const FVerseShapeBinding* Binding = Row.FindBinding(Hole);
		Parts.Add(Binding != nullptr ? FVerseShapes::NormalizeText(Binding->Text) : FString());
	}
	return Shape.Key.IsEmpty() ? FString::FromInt(Row.Index) : FString::Join(Parts, TEXT("|"));
}

static void AddChoice(TArray<FVerseShapeChoice>& Choices, FString Text, UE::Core::FVersePath VersePath)
{
	FVerseShapeChoice& Choice = Choices.AddDefaulted_GetRef();
	Choice.Label = Text;
	Choice.Text = MoveTemp(Text);
	Choice.VersePath = MoveTemp(VersePath);
}

/** Functions of the class at ScopePath, own and inherited, whose return type satisfies every SubtypeOf of Hole. */
static void GatherFunctionChoices(const FVerseCodeModel& CodeModel, const FVerseCodeModelClass& Reader, const UE::Core::FVersePath& ScopePath, const FString& Prefix, const TArray<UE::Core::FVersePath>& Bases, TArray<FVerseShapeChoice>& OutChoices)
{
	const TSharedPtr<FVerseCodeModelClass> Scope = CodeModel.FindClass(ScopePath).Pin();
	if (!Scope.IsValid())
	{
		return;
	}
	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Scope->GetFunctions(EVerseCodeModelFieldFilter::All))
	{
		// A factory takes nothing: a function with parameters is not one, whatever it returns.
		const FString Text = Prefix + Function->GetName().ToString();
		if (!Function->GetParameters().IsEmpty() || OutChoices.ContainsByPredicate([&Text](const FVerseShapeChoice& Choice) { return Choice.Text == Text; }))
		{
			continue;
		}
		bool bAll = true;
		for (const UE::Core::FVersePath& Base : Bases)
		{
			bAll &= IsSubtypeReferent(CodeModel, Reader, Function->GetVersePath(), Base) == EVerseShapeVerdict::Yes;
		}
		if (bAll)
		{
			AddChoice(OutChoices, Text, Function->GetVersePath());
		}
	}
}

} // namespace UE::VerseCodeModel::ShapesPrivate

namespace UE::VerseCodeModel::ShapesPrivate
{

/** The structural match of one item, a statement against a statement pattern or a function against a member pattern. */
static bool MatchItem(const FStructuralMatcher& Matcher, const FVerseShapeNode& Root, const FVerseCodeModelNode& Item, FDrafts& Drafts)
{
	if (const FVerseCodeModelExpr* Expr = CastNode<FVerseCodeModelExpr>(&Item))
	{
		return Matcher.MatchNode(Root, *Expr, Drafts);
	}
	const FVerseCodeModelFunction* Function = CastNode<FVerseCodeModelFunction>(&Item);
	return Function != nullptr && Matcher.MatchMember(Root, *Function, Drafts);
}

/** A row's text: a statement's Verse, a function's declaration, a field's declaration as its class would write it. */
static FString TextOfItem(const FVerseCodeModelClass& Class, const FVerseCodeModelNode& Item)
{
	if (const FVerseCodeModelExpr* Expr = CastNode<FVerseCodeModelExpr>(&Item))
	{
		return Expr->ToVerseText();
	}
	if (const FVerseCodeModelFunction* Function = CastNode<FVerseCodeModelFunction>(&Item))
	{
		return Function->GetDeclarationText();
	}
	const FVerseCodeModelField* Field = CastNode<FVerseCodeModelField>(&Item);
	return Field != nullptr && Class.GetCodeModel() != nullptr ? Field->ExportVerseText().Get(FString()) : FString();
}

static TOptional<FVerseShapeRow> MatchAlternatives(const FVerseShape& Shape, const FVerseCodeModelClass& Class, const FVerseCodeModelNode& Item, bool bCheckConstraints)
{
	const FStructuralMatcher Matcher{Shape};
	for (int32 Alternative = 0; Alternative < Shape.Alternatives.Num(); ++Alternative)
	{
		FDrafts Drafts;
		FVerseShapeRow Row;
		if (MatchItem(Matcher, Shape.Alternatives[Alternative].Root, Item, Drafts) && Finish(Shape, Class, Drafts, Row.Bindings, nullptr, bCheckConstraints))
		{
			Row.Alternative = Alternative;
			Row.NodePath = PathOf(&Item);
			Row.Text = TextOfItem(Class, Item);
			return Row;
		}
	}
	return TOptional<FVerseShapeRow>();
}

} // namespace UE::VerseCodeModel::ShapesPrivate

TOptional<FVerseShapeRow> FVerseShapes::Match(const FVerseShape& Shape, const FVerseCodeModelClass& Class, const FVerseCodeModelNode& Item)
{
	return UE::VerseCodeModel::ShapesPrivate::MatchAlternatives(Shape, Class, Item, /*bCheckConstraints*/ true);
}

TOptional<FVerseShapeRow> FVerseShapes::MatchStructure(const FVerseShape& Shape, const FVerseCodeModelClass& Class, const FVerseCodeModelNode& Item)
{
	return UE::VerseCodeModel::ShapesPrivate::MatchAlternatives(Shape, Class, Item, /*bCheckConstraints*/ false);
}

bool FVerseShapes::Validate(const FVerseShape& Shape, FText& OutError)
{
	for (const FVerseShapePattern& Pattern : Shape.Alternatives)
	{
		const FVerseShapeHole* Hole = Pattern.Root.Type == EVerseShapeNodeType::Hole ? Shape.FindHole(Pattern.Root.HoleName) : nullptr;
		if (Pattern.Root.Type == EVerseShapeNodeType::Any || (Pattern.Root.Type == EVerseShapeNodeType::Hole && (Hole == nullptr || (Hole->Kinds.IsEmpty() && Hole->Constraints.IsEmpty()))))
		{
			OutError = NSLOCTEXT("VerseCodeModelShapes", "PatternIsHole", "A pattern that is only a hole matches every statement; give it some structure, or give the hole a kind or a constraint.");
			return false;
		}
	}
	return true;
}

TOptional<FVerseCodeModelNodePath> FVerseShapes::GetContainerPath(const FVerseCodeModelClass& Class, const FVerseShape& Shape)
{
	return FVerseCodeModelNodePath::Parse(Class.GetVersePath(), Shape.Within);
}

TSharedPtr<const FVerseShapeNative> FVerseShapes::FindContainerNative(const FVerseShape& Shape)
{
	const TSharedPtr<const FVerseShapeNative> Native = FVerseShapeNatives::Find(FName(*Shape.Within.TrimStartAndEnd()));
	return Native.IsValid() && Native->Container ? Native : nullptr;
}

TSharedPtr<const FVerseCodeModelExpr> FVerseShapes::FindContainer(const FVerseCodeModelClass& Class, const FVerseShape& Shape)
{
	if (IsMemberShape(Shape))
	{
		return nullptr;
	}
	const TSharedPtr<const FVerseShapeNative> Native = FindContainerNative(Shape);
	const TOptional<FVerseCodeModelNodePath> Path = Native.IsValid() ? TOptional<FVerseCodeModelNodePath>() : GetContainerPath(Class, Shape);
	const FVerseCodeModelNode* Node = nullptr;
	if (Native.IsValid())
	{
		Node = Native->Container(Class);
	}
	else if (Path.IsSet())
	{
		Node = Class.FindDescendant(*Path);
	}

	// An inherited function is found from the class too, but its body is the supertype's, not this class's container.
	if (Node == nullptr || Node->GetOwningClass() != &Class)
	{
		return nullptr;
	}
	const FVerseCodeModelBodyOwner* Owner = FVerseCodeModelBodyOwner::FindBodyOwner(*Node);
	const TSharedPtr<const FVerseCodeModelBlockExpr> Body = Owner != nullptr ? Owner->GetBody().Pin() : nullptr;
	if (Owner == nullptr || !Body.IsValid())
	{
		return nullptr;
	}
	if (&Owner->GetBodyOwnerNode() == Node)
	{
		return Body;
	}

	// A list under a body is held through the body: the pointer shares the body's ownership.
	const FVerseCodeModelExpr* List = CastNode<FVerseCodeModelExpr>(Node);
	return List != nullptr ? TSharedPtr<const FVerseCodeModelExpr>(Body, List) : nullptr;
}

TArray<TWeakPtr<const FVerseCodeModelExpr>> FVerseShapes::GetContainerItems(const FVerseCodeModelExpr& Container)
{
	if (const FVerseCodeModelBlockExpr* Block = CastNode<FVerseCodeModelBlockExpr>(&Container))
	{
		return Block->GetStatements();
	}
	if (const FVerseCodeModelArrayExpr* Array = CastNode<FVerseCodeModelArrayExpr>(&Container))
	{
		return Array->GetElements();
	}
	if (const FVerseCodeModelInvocationExpr* Call = CastNode<FVerseCodeModelInvocationExpr>(&Container))
	{
		return Call->GetArguments();
	}
	return TArray<TWeakPtr<const FVerseCodeModelExpr>>();
}

TArray<TWeakPtr<const FVerseCodeModelNode>> FVerseShapes::GetItems(const FVerseCodeModelClass& Class, const FVerseShape& Shape)
{
	TArray<TWeakPtr<const FVerseCodeModelNode>> Items;
	if (IsMemberShape(Shape))
	{
		// A member a removal took out stays in the class until a save drops it; it is no row.
		for (const TSharedRef<const FVerseCodeModelField>& Field : Class.GetFields(EVerseCodeModelFieldFilter::Own))
		{
			if (!Field->IsDeclarationRemoved())
			{
				Items.Add(Field);
			}
		}
		for (const TSharedRef<const FVerseCodeModelFunction>& Function : Class.GetFunctions(EVerseCodeModelFieldFilter::Own))
		{
			if (!Function->IsDeclarationRemoved())
			{
				Items.Add(Function);
			}
		}
		return Items;
	}

	const TSharedPtr<const FVerseCodeModelExpr> Container = FindContainer(Class, Shape);
	for (const TWeakPtr<const FVerseCodeModelExpr>& Item : Container.IsValid() ? GetContainerItems(*Container) : TArray<TWeakPtr<const FVerseCodeModelExpr>>())
	{
		Items.Add(Item);
	}
	return Items;
}

FVerseShapeRead FVerseShapes::Read(const FVerseCodeModelClass& Class, const FVerseShape& Shape)
{
	using namespace UE::VerseCodeModel::ShapesPrivate;

	FVerseShapeRead Read;
	const TSharedPtr<const FVerseCodeModelExpr> Container = FindContainer(Class, Shape);
	if (IsMemberShape(Shape))
	{
		Read.bHasContainer = true;
		Read.ContainerPath.RootVersePath = Class.GetVersePath();
	}
	else if (Container.IsValid())
	{
		Read.bHasContainer = true;
		Read.ContainerPath = PathOf(Container.Get());
	}
	else
	{
		return Read;
	}

	TMap<FString, int32> KeyCounts;
	const TArray<TWeakPtr<const FVerseCodeModelNode>> Items = GetItems(Class, Shape);
	for (int32 Index = 0; Index < Items.Num(); ++Index)
	{
		const TSharedPtr<const FVerseCodeModelNode> Item = Items[Index].Pin();
		if (!Item.IsValid())
		{
			continue;
		}

		TOptional<FVerseShapeRow> Matched = Match(Shape, Class, *Item);
		FVerseShapeRow& Row = Read.Rows.Add_GetRef(Matched.IsSet() ? MoveTemp(*Matched) : FVerseShapeRow());
		Row.Index = Index;
		if (Row.IsOpaque())
		{
			Row.NodePath = PathOf(Item.Get());
			Row.Text = TextOfItem(Class, *Item);
			continue;
		}

		const FString Key = MakeKey(Shape, Row);
		const int32 Count = ++KeyCounts.FindOrAdd(Key);
		Row.Key = Count == 1 ? Key : FString::Printf(TEXT("%s#%d"), *Key, Count);
	}
	return Read;
}

int32 FVerseShapes::GetInsertIndex(const FVerseShape& Shape, const FVerseCodeModelExpr& Container)
{
	using namespace UE::VerseCodeModel;

	const int32 Num = GetContainerItems(Container).Num();
	if (Shape.Insert == ShapeInsert::Start)
	{
		return 0;
	}
	if (Shape.Insert == ShapeInsert::BeforeLast)
	{
		return FMath::Max(Num - 1, 0);
	}
	const TSharedPtr<const FVerseShapeNative> Native = Shape.Insert != ShapeInsert::End ? FVerseShapeNatives::Find(Shape.Insert) : nullptr;
	return Native.IsValid() && Native->Placement ? FMath::Clamp(Native->Placement(Container), 0, Num) : Num;
}

TArray<FVerseShapeChoice> FVerseShapes::GetChoices(const FVerseCodeModelClass& Class, const FVerseShape& Shape, FName HoleName)
{
	using namespace UE::VerseCodeModel::ShapesPrivate;

	TArray<FVerseShapeChoice> Choices;
	const FVerseShapeHole* Hole = Shape.FindHole(HoleName);
	const FVerseCodeModel* CodeModel = Class.GetCodeModel();
	if (Hole == nullptr || Hole->Choices.IsNone() || CodeModel == nullptr)
	{
		return Choices;
	}

	TArray<UE::Core::FVersePath> Bases;
	for (const FVerseShapeConstraint& Constraint : Hole->Constraints)
	{
		if (Constraint.Kind == EVerseShapeConstraintKind::SubtypeOf)
		{
			Bases.Add(ResolveConstraintPath(*CodeModel, Class, Constraint.Argument));
		}
	}

	if (Hole->Choices == TEXT("Types"))
	{
		TArray<UE::Core::FVersePath> Candidates;
		CodeModel->Query().GatherClassVersePaths(GetParentPath(Class.GetVersePath()), Candidates);
		Candidates.Sort(FVersePathLess());
		for (const UE::Core::FVersePath& Candidate : Candidates)
		{
			bool bAll = true;
			for (const UE::Core::FVersePath& Base : Bases)
			{
				bAll &= Candidate != Base && IsSubclassOf(*CodeModel, Candidate, Base);
			}
			if (bAll)
			{
				AddChoice(Choices, GetLastSegment(Candidate), Candidate);
			}
		}
		return Choices;
	}

	if (Hole->Choices == TEXT("Functions"))
	{
		GatherFunctionChoices(*CodeModel, Class, Class.GetVersePath(), FString(), Bases, Choices);
		for (const TSharedRef<const FVerseCodeModelField>& Field : Class.GetFields(EVerseCodeModelFieldFilter::All))
		{
			const UE::Core::FVersePath FieldClass = Field->GetType().GetVersePath();
			if (FieldClass.IsValid() && CodeModel->Query().GetVersePathKind(FieldClass) == EVersePathKind::Class)
			{
				GatherFunctionChoices(*CodeModel, Class, FieldClass, Field->GetName().ToString() + TEXT("."), Bases, Choices);
			}
		}
		return Choices;
	}

	const TSharedPtr<const FVerseShapeNative> Native = FVerseShapeNatives::Find(Hole->Choices);
	return Native.IsValid() && Native->Choices ? Native->Choices(Class) : Choices;
}

FString FVerseShapes::ExplainMismatch(const FVerseShape& Shape, const FVerseCodeModelClass& Class, const FVerseCodeModelNode& Item)
{
	using namespace UE::VerseCodeModel::ShapesPrivate;

	const FStructuralMatcher Matcher{Shape};
	for (const FVerseShapePattern& Pattern : Shape.Alternatives)
	{
		FDrafts Drafts;
		TArray<FVerseShapeBinding> Bindings;
		FString Failed;
		if (MatchItem(Matcher, Pattern.Root, Item, Drafts))
		{
			return Finish(Shape, Class, Drafts, Bindings, &Failed) ? FString() : Failed;
		}
	}
	return TEXT("the statement no longer has the pattern's structure");
}

TOptional<FString> FVerseShapes::FindFailedConstraint(const FVerseShape& Shape, const FVerseCodeModelClass& Class, const FVerseCodeModelNode& Item)
{
	using namespace UE::VerseCodeModel::ShapesPrivate;

	const FStructuralMatcher Matcher{Shape};
	for (const FVerseShapePattern& Pattern : Shape.Alternatives)
	{
		FDrafts Drafts;
		TArray<FVerseShapeBinding> Bindings;
		FString Failed;
		if (MatchItem(Matcher, Pattern.Root, Item, Drafts))
		{
			return Finish(Shape, Class, Drafts, Bindings, &Failed) ? TOptional<FString>() : TOptional<FString>(Failed);
		}
	}
	return TOptional<FString>();
}
