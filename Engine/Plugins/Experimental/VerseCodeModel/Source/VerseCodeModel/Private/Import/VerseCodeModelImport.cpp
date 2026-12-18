// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Import/VerseCodeModelImport.h"

#include "Compiler/VerseCodeModelProgramReader.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/VersePath.h"
#include "Math/NumericLimits.h"
#include "Misc/CString.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelBuilder.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Read/VerseCodeModelExtractBody.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "ULangUEUtils.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelLog.h"
#include "VerseCodeModelRefusal.h"
#include "Write/VerseCodeModelWrite.h"

#include "uLang/Parser/ReservedSymbols.h"
#include "uLang/Semantics/Definition.h"
#include "uLang/Semantics/SemanticClass.h"
#include "uLang/Semantics/SemanticProgram.h"
#include "uLang/Syntax/VstNode.h"
#include "uLang/Syntax/VstPrint.h"
#include "uLang/Syntax/vsyntax_types.h"

namespace UE::VerseCodeModel
{

static FString GetIdentifierText(const Verse::Vst::Node& Node)
{
	return Private::ToFString(Node.As<Verse::Vst::Identifier>().GetSourceText());
}

static bool IsNegationVst(const Verse::Vst::Node& Node)
{
	return Node.GetElementType() == Verse::Vst::NodeType::BinaryOpAddSub
		&& Node.GetChildCount() == 2
		&& Node.GetChildren()[0]->GetElementType() == Verse::Vst::NodeType::Operator
		&& Node.GetChildren()[0]->As<Verse::Vst::Operator>().GetSourceText() == "-";
}

static const Verse::Vst::Node& GetMagnitudeVst(const Verse::Vst::Node& Node)
{
	return IsNegationVst(Node) ? *Node.GetChildren()[1] : Node;
}

static const Verse::Vst::Node& GetDefinitionValueVst(const Verse::Vst::Definition& Definition)
{
	const Verse::Vst::Node* Node = &*Definition.GetOperandRight();
	while (Node->GetElementType() == Verse::Vst::NodeType::Clause && Node->GetChildCount() == 1)
	{
		Node = &*Node->GetChildren()[0];
	}

	return *Node;
}

static FString GetMacroNameText(const Verse::Vst::Macro& Macro)
{
	return Private::ToFString(Verse::PrettyPrintVst(Macro.GetName())).TrimStartAndEnd();
}

static FString GetLeafName(const FString& NameText)
{
	int32 LastDot = INDEX_NONE;
	return NameText.FindLastChar(TEXT('.'), LastDot) ? NameText.Mid(LastDot + 1) : NameText;
}

/** The qualified name a macro is called by, `(/Verse.org/Colors:)color`; null for a name spelled any other way. */
static const Verse::Vst::Identifier* GetQualifiedMacroNameVst(const Verse::Vst::Macro& Macro)
{
	const Verse::Vst::Node& NameVst = *Macro.GetName();
	return NameVst.GetElementType() == Verse::Vst::NodeType::Identifier && NameVst.As<Verse::Vst::Identifier>().IsQualified()
		? &NameVst.As<Verse::Vst::Identifier>()
		: nullptr;
}

static bool IsMacroNamed(const Verse::Vst::Node& Node, const FString& Name)
{
	if (Node.GetElementType() != Verse::Vst::NodeType::Macro || Node.GetChildCount() != 2)
	{
		return false;
	}

	// Trap: a qualifier holds a path, whose dots are not the dots of `module.name`.
	const Verse::Vst::Macro& Macro = Node.As<Verse::Vst::Macro>();
	const Verse::Vst::Identifier* QualifiedName = GetQualifiedMacroNameVst(Macro);
	return (QualifiedName != nullptr ? Private::ToFString(QualifiedName->GetSourceText()) : GetLeafName(GetMacroNameText(Macro))) == Name;
}

static bool IsMakeAssetCall(const Verse::Vst::Node& Node)
{
	if (Node.GetElementType() != Verse::Vst::NodeType::PrePostCall || !Node.As<Verse::Vst::PrePostCall>().IsSimpleCall())
	{
		return false;
	}

	const Verse::Vst::Node& Callee = *Node.GetChildren()[0];
	const Verse::Vst::Node& Arguments = *Node.GetChildren()[1];
	return Callee.GetElementType() == Verse::Vst::NodeType::Identifier
		&& GetIdentifierText(Callee) == GetVersePathLeaf(Private::MakeAssetVersePath())
		&& Arguments.GetChildCount() == 2
		&& Arguments.GetChildren()[0]->GetElementType() == Verse::Vst::NodeType::Identifier
		&& Arguments.GetChildren()[1]->GetElementType() == Verse::Vst::NodeType::StringLiteral;
}

static bool CanApplyExpression(const Verse::Vst::Node& Node, const FVerseCodeModelValue& Target, Private::FRefusalReasons& OutReasons);

/** A literal the compiler reads as a `char`: the forms other than a code point, which are char32. */
static bool IsChar8LiteralVst(const Verse::Vst::Node& Node)
{
	using EFormat = Verse::Vst::CharLiteral::EFormat;

	const Verse::Vst::CharLiteral* Char = Node.AsNullable<Verse::Vst::CharLiteral>();
	return Char != nullptr
		&& Char->_Value <= 0xFF
		&& (Char->_Format == EFormat::ASCII || Char->_Format == EFormat::UTF8CodeUnit || Char->_Format == EFormat::EscapedCode);
}

/** A literal the compiler reads as a `char32`: a code point, quoted or in its `0u` form, that is a scalar value. */
static bool IsChar32LiteralVst(const Verse::Vst::Node& Node)
{
	using EFormat = Verse::Vst::CharLiteral::EFormat;

	const Verse::Vst::CharLiteral* Char = Node.AsNullable<Verse::Vst::CharLiteral>();
	return Char != nullptr
		&& FVerseCodeModelChar32Value::IsUnicodeScalar(Char->_Value)
		&& (Char->_Format == EFormat::UnicodeScalar || Char->_Format == EFormat::UnicodeScalarCode);
}

/**
 * The fraction a rational's text spells with integer literals: `3`, `-3`, `2/3` and `2/3 or X`. A bare division is taken
 * here though it is no initializer: text typed for a value is not a declaration, and the writer adds the `or`. Unset for
 * anything else, a zero denominator included.
 */
static TOptional<FVerseCodeModelRational> ReadFractionVst(const Verse::Vst::Node& Node)
{
	if (IsNegationVst(Node))
	{
		const TOptional<FVerseCodeModelRational> Operand = ReadFractionVst(*Node.GetChildren()[1]);
		if (!Operand.IsSet() || Operand->Numerator == MIN_int64)
		{
			return TOptional<FVerseCodeModelRational>();
		}

		return FVerseCodeModelRational{ -Operand->Numerator, Operand->Denominator };
	}

	if (Node.GetElementType() == Verse::Vst::NodeType::IntLiteral)
	{
		return FVerseCodeModelRational{ FCString::Atoi64(*Private::ToFString(Node.As<Verse::Vst::IntLiteral>().GetSourceText())), 1 };
	}

	if (Node.GetElementType() == Verse::Vst::NodeType::BinaryOpLogicalOr && Node.GetChildCount() == 2)
	{
		return ReadFractionVst(*Node.GetChildren()[0]);
	}

	const bool bIsDivision = Node.GetElementType() == Verse::Vst::NodeType::BinaryOpMulDivInfix
		&& Node.GetChildCount() == 3
		&& Node.GetChildren()[1]->GetElementType() == Verse::Vst::NodeType::Operator
		&& Node.GetChildren()[1]->As<Verse::Vst::Operator>().GetSourceText() == "/";
	if (bIsDivision)
	{
		const TOptional<FVerseCodeModelRational> Numerator = ReadFractionVst(*Node.GetChildren()[0]);
		const TOptional<FVerseCodeModelRational> Denominator = ReadFractionVst(*Node.GetChildren()[2]);
		if (Numerator.IsSet() && Denominator.IsSet() && Numerator->Denominator == 1 && Denominator->Denominator == 1 && Denominator->Numerator != 0)
		{
			return FVerseCodeModelRational{ Numerator->Numerator, Denominator->Numerator };
		}
	}

	return TOptional<FVerseCodeModelRational>();
}

static bool CanApplyLiteral(const Verse::Vst::Node& Node, const FVerseCodeModelValue& Target)
{
	const Verse::Vst::Node& Magnitude = GetMagnitudeVst(Node);
	switch (Target.GetNodeKind())
	{
	case EVerseCodeModelNodeKind::Int:
		return Magnitude.GetElementType() == Verse::Vst::NodeType::IntLiteral;

	case EVerseCodeModelNodeKind::Rational:
		return ReadFractionVst(Node).IsSet();

	case EVerseCodeModelNodeKind::Float:
		return Magnitude.GetElementType() == Verse::Vst::NodeType::FloatLiteral;

	case EVerseCodeModelNodeKind::Logic:
		return Node.GetElementType() == Verse::Vst::NodeType::Identifier
			&& (GetIdentifierText(Node) == Private::GetReservedSymbolText(uLang::EReservedSymbol::True)
				|| GetIdentifierText(Node) == Private::GetReservedSymbolText(uLang::EReservedSymbol::False));

	case EVerseCodeModelNodeKind::String:
		return Node.GetElementType() == Verse::Vst::NodeType::StringLiteral;

	case EVerseCodeModelNodeKind::Char8:
		return IsChar8LiteralVst(Node);

	case EVerseCodeModelNodeKind::Char32:
		return IsChar32LiteralVst(Node);

	default:
		return false;
	}
}

/**
 * Trap: a parametric class's type arguments are a clause of their own, the macro's first: `name(t){...}` holds its
 * members in the second, where `name{...}` holds them in its only one.
 */
static const Verse::Vst::Clause& GetArchetypeMembersVst(const Verse::Vst::Macro& Macro)
{
	return *Macro.GetClause(Macro.GetChildCount() - 2);
}

/** Whether Node spells an archetype of what Target instantiates, type arguments included: `name{...}` or `name(t){...}`. */
static bool IsArchetypeMacroOf(const Verse::Vst::Node& Node, const FVerseCodeModelArchetypeValue& Target)
{
	const TConstArrayView<FVerseCodeModelType> TypeArguments = Target.GetInstantiatedType().GetTypeArguments();
	const FString TypeName = GetVersePathLeaf(Target.GetTypeVersePath());
	if (TypeArguments.IsEmpty())
	{
		return IsMacroNamed(Node, TypeName);
	}

	if (Node.GetElementType() != Verse::Vst::NodeType::Macro || Node.GetChildCount() != 3)
	{
		return false;
	}

	const Verse::Vst::Macro& Macro = Node.As<Verse::Vst::Macro>();
	if (GetQualifiedMacroNameVst(Macro) != nullptr || GetLeafName(GetMacroNameText(Macro)) != TypeName)
	{
		return false;
	}

	// Choice: type arguments are matched as the model displays them, with no scope here to resolve the text's own in:
	// an argument spelled any other way, `module.name`, is refused rather than taken for the target's.
	TArray<FString> ArgumentTexts;
	for (const FVerseCodeModelType& TypeArgument : TypeArguments)
	{
		ArgumentTexts.Add(TypeArgument.ToDisplayText().Replace(TEXT(" "), TEXT("")));
	}

	FString WrittenText = Private::ToFString(Verse::PrettyPrintVst(Macro.GetClause(0))).Replace(TEXT(" "), TEXT("")).TrimStartAndEnd();
	WrittenText.RemoveFromStart(TEXT("("));
	WrittenText.RemoveFromEnd(TEXT(")"));
	return WrittenText == FString::Join(ArgumentTexts, TEXT(","));
}

static bool CanApplyArchetype(const Verse::Vst::Node& Node, const FVerseCodeModelArchetypeValue& Target, Private::FRefusalReasons& OutReasons)
{
	if (!IsArchetypeMacroOf(Node, Target))
	{
		return false;
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Argument : GetArchetypeMembersVst(Node.As<Verse::Vst::Macro>()).GetChildren())
	{
		if (Argument->GetElementType() != Verse::Vst::NodeType::Definition
			|| Argument->GetChildCount() != 2
			|| Argument->GetChildren()[0]->GetElementType() != Verse::Vst::NodeType::Identifier)
		{
			return false;
		}

		const Verse::Vst::Definition& Definition = Argument->As<Verse::Vst::Definition>();
		const TSharedPtr<const FVerseCodeModelValue> Child = Target.GetElementValueByName(FName(*GetIdentifierText(*Definition.GetOperandLeft()))).Pin();
		if (!Child.IsValid() || !CanApplyExpression(GetDefinitionValueVst(Definition), *Child, OutReasons))
		{
			return false;
		}
	}

	return true;
}

static bool CanApplyArray(const Verse::Vst::Node& Node, const FVerseCodeModelArrayValue& Target, Private::FRefusalReasons& OutReasons)
{
	if (!IsMacroNamed(Node, Private::GetReservedSymbolText(uLang::EReservedSymbol::Array)) || !Target.CanInstantiate())
	{
		return false;
	}

	const FVerseCodeModelValue& DefaultElement = Target.GetDefaultElement();
	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Element : Node.As<Verse::Vst::Macro>().GetClause(0)->GetChildren())
	{
		if (!CanApplyExpression(*Element, DefaultElement, OutReasons))
		{
			return false;
		}
	}

	return true;
}

static bool IsUnsetOptionVst(const Verse::Vst::Node& Node)
{
	return Node.GetElementType() == Verse::Vst::NodeType::Identifier
		&& GetIdentifierText(Node) == Private::GetReservedSymbolText(uLang::EReservedSymbol::False);
}

/** The `x` of `option{x}`; null for anything else. */
static const Verse::Vst::Node* GetOptionPayloadVst(const Verse::Vst::Node& Node)
{
	if (!IsMacroNamed(Node, Private::GetReservedSymbolText(uLang::EReservedSymbol::Option)))
	{
		return nullptr;
	}

	const Verse::Vst::Macro& Macro = Node.As<Verse::Vst::Macro>();
	if (Macro.GetChildCount() != 2)
	{
		return nullptr;
	}

	const Verse::Vst::Clause& Clause = *Macro.GetClause(0);
	return Clause.GetChildCount() == 1 ? &*Clause.GetChildren()[0] : nullptr;
}

static bool CanApplyOption(const Verse::Vst::Node& Node, const FVerseCodeModelOptionValue& Target, Private::FRefusalReasons& OutReasons)
{
	if (IsUnsetOptionVst(Node))
	{
		return true;
	}

	const Verse::Vst::Node* Payload = GetOptionPayloadVst(Node);
	if (Payload == nullptr)
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelValue> Held = Target.GetHeldValue().Pin();
	return CanApplyExpression(*Payload, Held.IsValid() ? *Held : Target.GetDefaultValue(), OutReasons);
}

/** The `k => v` entries of `map{...}`; null for anything else. */
static const Verse::Vst::Clause* GetMapEntriesVst(const Verse::Vst::Node& Node)
{
	if (!IsMacroNamed(Node, Private::GetReservedSymbolText(uLang::EReservedSymbol::Map)) || Node.GetChildCount() != 2)
	{
		return nullptr;
	}

	const Verse::Vst::Clause& Entries = *Node.As<Verse::Vst::Macro>().GetClause(0);
	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Entry : Entries.GetChildren())
	{
		if (Entry->GetElementType() != Verse::Vst::NodeType::Lambda || Entry->GetChildCount() != 2 || Entry->As<Verse::Vst::Lambda>().GetRange()->GetChildCount() != 1)
		{
			return nullptr;
		}
	}

	return &Entries;
}

static bool CanApplyMap(const Verse::Vst::Node& Node, const FVerseCodeModelMapValue& Target, Private::FRefusalReasons& OutReasons)
{
	const Verse::Vst::Clause* Entries = GetMapEntriesVst(Node);
	if (Entries == nullptr)
	{
		return false;
	}

	const FVerseCodeModelTupleValue& DefaultEntry = Target.GetDefaultEntry();
	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Entry : Entries->GetChildren())
	{
		const Verse::Vst::Lambda& Pair = Entry->As<Verse::Vst::Lambda>();
		if (!CanApplyExpression(*Pair.GetDomain(), *DefaultEntry.GetElementValue(0).Pin(), OutReasons)
			|| !CanApplyExpression(*Pair.GetRange()->GetChildren()[0], *DefaultEntry.GetElementValue(1).Pin(), OutReasons))
		{
			return false;
		}
	}

	return true;
}

static bool CanApplyTuple(const Verse::Vst::Node& Node, const FVerseCodeModelTupleValue& Target, Private::FRefusalReasons& OutReasons)
{
	if (Node.GetElementType() != Verse::Vst::NodeType::Parens || Node.GetChildCount() != Target.GetElementNum() || !Target.CanInstantiate())
	{
		return false;
	}

	for (int32 Index = 0; Index < Target.GetElementNum(); ++Index)
	{
		if (!CanApplyExpression(*Node.GetChildren()[Index], *Target.GetElementValue(Index).Pin(), OutReasons))
		{
			return false;
		}
	}

	return true;
}

static bool CanApplyAsset(const Verse::Vst::Node& Node, const FVerseCodeModelAssetValue& Target)
{
	return IsMakeAssetCall(Node)
		&& GetIdentifierText(*Node.GetChildren()[1]->GetChildren()[0]) == GetVersePathLeaf(Target.GetTypeVersePath());
}

/** The text of a syntax node, as the printer spells it. */
static FString GetVstText(const Verse::Vst::Node& Node)
{
	return Private::ToFString(Verse::PrettyPrintVst(Node.GetSharedSelf())).TrimStartAndEnd();
}

static bool CanApplyExpression(const Verse::Vst::Node& Node, const FVerseCodeModelValue& Target, Private::FRefusalReasons& OutReasons)
{
	// Any initializer the parser reads: what its names resolve to is the next build's to say.
	if (Target.IsA<FVerseCodeModelExpressionValue>())
	{
		const FVerseCodeModelResult Check = FVerseCodeModelExpressionValue::CheckInitializerText(GetVstText(Node));
		if (!Check.bOk)
		{
			OutReasons.Add(Check.Reason.ToString());
		}
		return Check.bOk;
	}

	if (const FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(&Target))
	{
		return CanApplyArchetype(Node, *Archetype, OutReasons);
	}

	if (const FVerseCodeModelArrayValue* Array = CastNode<FVerseCodeModelArrayValue>(&Target))
	{
		return CanApplyArray(Node, *Array, OutReasons);
	}

	if (const FVerseCodeModelAssetValue* Asset = CastNode<FVerseCodeModelAssetValue>(&Target))
	{
		return CanApplyAsset(Node, *Asset);
	}

	if (const FVerseCodeModelOptionValue* Option = CastNode<FVerseCodeModelOptionValue>(&Target))
	{
		return CanApplyOption(Node, *Option, OutReasons);
	}

	if (const FVerseCodeModelTupleValue* Tuple = CastNode<FVerseCodeModelTupleValue>(&Target))
	{
		return CanApplyTuple(Node, *Tuple, OutReasons);
	}

	if (const FVerseCodeModelMapValue* Map = CastNode<FVerseCodeModelMapValue>(&Target))
	{
		return CanApplyMap(Node, *Map, OutReasons);
	}

	return CanApplyLiteral(Node, Target);
}

static void ApplyExpression(const Verse::Vst::Node& Node, FVerseCodeModelValue& Target);

static void ApplyLiteral(const Verse::Vst::Node& Node, FVerseCodeModelValue& Target)
{
	const Verse::Vst::Node& Magnitude = GetMagnitudeVst(Node);
	const int64 Sign = IsNegationVst(Node) ? -1 : 1;

	if (FVerseCodeModelIntValue* Int = CastNode<FVerseCodeModelIntValue>(&Target))
	{
		Int->SetValue(Sign * FCString::Atoi64(*Private::ToFString(Magnitude.As<Verse::Vst::IntLiteral>().GetSourceText())));
	}
	else if (FVerseCodeModelRationalValue* Rational = CastNode<FVerseCodeModelRationalValue>(&Target))
	{
		Rational->SetValue(ReadFractionVst(Node).Get(FVerseCodeModelRational()));
	}
	else if (FVerseCodeModelFloatValue* Float = CastNode<FVerseCodeModelFloatValue>(&Target))
	{
		Float->SetValue(static_cast<double>(Sign) * FCString::Atod(*Private::ToFString(Magnitude.As<Verse::Vst::FloatLiteral>().GetSourceText())));
	}
	else if (FVerseCodeModelLogicValue* Logic = CastNode<FVerseCodeModelLogicValue>(&Target))
	{
		Logic->SetValue(GetIdentifierText(Node) == Private::GetReservedSymbolText(uLang::EReservedSymbol::True));
	}
	else if (FVerseCodeModelChar8Value* Char8 = CastNode<FVerseCodeModelChar8Value>(&Target))
	{
		Char8->SetValue(static_cast<uint8>(Node.As<Verse::Vst::CharLiteral>()._Value));
	}
	else if (FVerseCodeModelChar32Value* Char32 = CastNode<FVerseCodeModelChar32Value>(&Target))
	{
		Char32->SetValue(Node.As<Verse::Vst::CharLiteral>()._Value);
	}
	else
	{
		CastNode<FVerseCodeModelStringValue>(&Target)->SetValue(Private::ToFString(Node.As<Verse::Vst::StringLiteral>().GetSourceText()));
	}
}

static void ApplyArchetype(const Verse::Vst::Node& Node, FVerseCodeModelArchetypeValue& Target)
{
	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Argument : GetArchetypeMembersVst(Node.As<Verse::Vst::Macro>()).GetChildren())
	{
		const Verse::Vst::Definition& Definition = Argument->As<Verse::Vst::Definition>();
		const TSharedRef<FVerseCodeModelValue> Child = Target.GetMutableElementValueByName(FName(*GetIdentifierText(*Definition.GetOperandLeft()))).Pin().ToSharedRef();
		ApplyExpression(GetDefinitionValueVst(Definition), *Child);
	}
}

static void ApplyArray(const Verse::Vst::Node& Node, FVerseCodeModelArrayValue& Target)
{
	for (int32 Index = Target.GetElementNum() - 1; Index >= 0; --Index)
	{
		Target.RemoveElementAt(Index);
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Element : Node.As<Verse::Vst::Macro>().GetClause(0)->GetChildren())
	{
		ApplyExpression(*Element, *Target.AddElement().Pin().ToSharedRef());
	}
}

static void ApplyAsset(const Verse::Vst::Node& Node, FVerseCodeModelAssetValue& Target)
{
	Target.SetObjectPath(Private::ToFString(Node.GetChildren()[1]->GetChildren()[1]->As<Verse::Vst::StringLiteral>().GetSourceText()));
}

static void ApplyOption(const Verse::Vst::Node& Node, FVerseCodeModelOptionValue& Target)
{
	const Verse::Vst::Node* Payload = GetOptionPayloadVst(Node);
	if (Payload == nullptr)
	{
		Target.Unset();
		return;
	}

	if (const TSharedPtr<FVerseCodeModelValue> Held = Target.Set().Pin())
	{
		ApplyExpression(*Payload, *Held);
	}
}

static void ApplyMap(const Verse::Vst::Node& Node, FVerseCodeModelMapValue& Target)
{
	for (int32 Index = Target.GetElementNum() - 1; Index >= 0; --Index)
	{
		Target.RemoveEntryAt(Index);
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Entry : GetMapEntriesVst(Node)->GetChildren())
	{
		const Verse::Vst::Lambda& Pair = Entry->As<Verse::Vst::Lambda>();
		if (const TSharedPtr<FVerseCodeModelTupleValue> Added = Target.AddEntry().Pin())
		{
			ApplyExpression(*Pair.GetDomain(), *Added->GetMutableElementValue(0).Pin());
			ApplyExpression(*Pair.GetRange()->GetChildren()[0], *Added->GetMutableElementValue(1).Pin());
		}
	}
}

static void ApplyTuple(const Verse::Vst::Node& Node, FVerseCodeModelTupleValue& Target)
{
	for (int32 Index = 0; Index < Target.GetElementNum(); ++Index)
	{
		ApplyExpression(*Node.GetChildren()[Index], *Target.GetMutableElementValue(Index).Pin());
	}
}

static void ApplyExpression(const Verse::Vst::Node& Node, FVerseCodeModelValue& Target)
{
	if (FVerseCodeModelExpressionValue* ExpressionValue = CastNode<FVerseCodeModelExpressionValue>(&Target))
	{
		// The same text again is no edit: the tree it holds keeps its referents.
		const TSharedRef<FVerseCodeModelExpr> Expression = FBodyExtractor::ExtractExpressionVst(Node);
		if (!Expression->ToVerseText().Equals(ExpressionValue->ToDisplayString(), ESearchCase::CaseSensitive))
		{
			ExpressionValue->SetExpression(Expression);
		}
	}
	else if (FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(&Target))
	{
		ApplyArchetype(Node, *Archetype);
	}
	else if (FVerseCodeModelTupleValue* Tuple = CastNode<FVerseCodeModelTupleValue>(&Target))
	{
		ApplyTuple(Node, *Tuple);
	}
	else if (FVerseCodeModelMapValue* Map = CastNode<FVerseCodeModelMapValue>(&Target))
	{
		ApplyMap(Node, *Map);
	}
	else if (FVerseCodeModelOptionValue* Option = CastNode<FVerseCodeModelOptionValue>(&Target))
	{
		ApplyOption(Node, *Option);
	}
	else if (FVerseCodeModelArrayValue* Array = CastNode<FVerseCodeModelArrayValue>(&Target))
	{
		ApplyArray(Node, *Array);
	}
	else if (FVerseCodeModelAssetValue* Asset = CastNode<FVerseCodeModelAssetValue>(&Target))
	{
		ApplyAsset(Node, *Asset);
	}
	else
	{
		ApplyLiteral(Node, Target);
	}
}

static bool ImportExpression(const Verse::Vst::Node& Node, FVerseCodeModelValue& Target, Private::FRefusalReasons& OutReasons)
{
	if (!CanApplyExpression(Node, Target, OutReasons))
	{
		OutReasons.Add(FString::Printf(TEXT("The text does not spell a value for a '%s'."), *Target.GetDeclaredType().ToDisplayText()));
		return false;
	}

	ApplyExpression(Node, Target);
	return true;
}

static bool IsDeclarationVst(const Verse::Vst::Node& Node)
{
	return Node.GetElementType() == Verse::Vst::NodeType::Definition
		&& Node.GetChildCount() == 2
		&& FWriter::GetDeclaredNameVst(Node) != nullptr
		&& FWriter::GetDeclaredTypeSpecVst(Node) != nullptr;
}

static bool HasMutationVst(const Verse::Vst::Node& DeclarationVst)
{
	const Verse::Vst::Node* Node = &DeclarationVst;
	while (Node->GetChildCount() > 0
		&& (Node->GetElementType() == Verse::Vst::NodeType::Definition
			|| Node->GetElementType() == Verse::Vst::NodeType::TypeSpec
			|| Node->GetElementType() == Verse::Vst::NodeType::Mutation))
	{
		if (Node->GetElementType() == Verse::Vst::NodeType::Mutation)
		{
			return true;
		}

		Node = &*Node->GetChildren()[0];
	}

	return false;
}

static void CollectAttributeVsts(const Verse::Vst::Node& Node, TArray<const Verse::Vst::Node*>& OutAttributes)
{
	if (Node.GetElementType() == Verse::Vst::NodeType::Clause
		&& Node.As<Verse::Vst::Clause>().GetForm() == Verse::Vst::Clause::EForm::IsPrependAttributeHolder
		&& Node.GetChildCount() == 1)
	{
		OutAttributes.Add(&*Node.GetChildren()[0]);
		return;
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
	{
		CollectAttributeVsts(*Child, OutAttributes);
	}
}

static void AddAttributesFromVst(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelScope& Class,
	TConstArrayView<FString> UsingModulePaths,
	const Verse::Vst::Node& DeclarationVst,
	const Verse::Vst::Node& NameVst,
	FVerseCodeModelMember& Member)
{
	TArray<const Verse::Vst::Node*> AttributeVsts;
	if (DeclarationVst.GetAux().IsValid())
	{
		CollectAttributeVsts(*DeclarationVst.GetAux(), AttributeVsts);
	}
	if (NameVst.GetAux().IsValid())
	{
		CollectAttributeVsts(*NameVst.GetAux(), AttributeVsts);
	}

	Private::FRefusalReasons DroppedAttributes;
	for (const Verse::Vst::Node* AttributeVst : AttributeVsts)
	{
		const Verse::Vst::Node* AttributeNameVst = AttributeVst;
		TOptional<FString> Argument;
		if (AttributeVst->GetElementType() == Verse::Vst::NodeType::PrePostCall && AttributeVst->As<Verse::Vst::PrePostCall>().IsSimpleCall())
		{
			AttributeNameVst = &*AttributeVst->GetChildren()[0];
			const Verse::Vst::Node& Arguments = *AttributeVst->GetChildren()[1];
			if (Arguments.GetChildCount() == 1 && Arguments.GetChildren()[0]->GetElementType() == Verse::Vst::NodeType::StringLiteral)
			{
				Argument = Private::ToFString(Arguments.GetChildren()[0]->As<Verse::Vst::StringLiteral>().GetSourceText());
			}
		}

		if (AttributeNameVst->GetElementType() != Verse::Vst::NodeType::Identifier)
		{
			continue;
		}

		const UE::Core::FVersePath AttributeVersePath = FWriter::ResolveDeclaredType(Reader, Class, GetIdentifierText(*AttributeNameVst), UsingModulePaths, DroppedAttributes);
		if (AttributeVersePath.IsValid())
		{
			Member.AddAttribute(AttributeVersePath, MoveTemp(Argument));
		}
	}

	DroppedAttributes.Log();
}

static TSharedPtr<FVerseCodeModelValue> MakeDeclaredTerminalValue(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelScope& Class,
	TConstArrayView<FString> UsingModulePaths,
	const FVerseCodeModelType& DeclaredType,
	const Verse::Vst::Node* ValueVst,
	Private::FRefusalReasons& OutReasons);

/** A value to declare as DeclaredType, shaped after ValueVst where the shape matters: an asset call, an archetype of a subtype. */
static TSharedPtr<FVerseCodeModelValue> MakeDeclaredValue(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelScope& Class,
	TConstArrayView<FString> UsingModulePaths,
	const FVerseCodeModelType& DeclaredType,
	const Verse::Vst::Node* ValueVst,
	Private::FRefusalReasons& OutReasons)
{
	const TConstArrayView<EVerseCodeModelTypeFormer> Formers = DeclaredType.GetFormers();

	// Down to the innermost expression, which is what shapes the terminal's value: the first element of each
	// nested array literal, the payload of each `option{...}`. A subtype is declared as no value of its own here.
	for (const EVerseCodeModelTypeFormer Former : Formers)
	{
		switch (Former)
		{
		case EVerseCodeModelTypeFormer::Array:
			ValueVst = ValueVst != nullptr
				&& IsMacroNamed(*ValueVst, Private::GetReservedSymbolText(uLang::EReservedSymbol::Array))
				&& ValueVst->As<Verse::Vst::Macro>().GetClause(0)->GetChildCount() > 0
				? &*ValueVst->As<Verse::Vst::Macro>().GetClause(0)->GetChildren()[0]
				: nullptr;
			continue;

		case EVerseCodeModelTypeFormer::Option:
			ValueVst = ValueVst != nullptr ? GetOptionPayloadVst(*ValueVst) : nullptr;
			continue;

		case EVerseCodeModelTypeFormer::Subtype:
			return nullptr;
		}

		checkf(false, TEXT("A type former with no case: %d."), static_cast<int32>(Former));
	}

	TSharedPtr<FVerseCodeModelValue> Value = MakeDeclaredTerminalValue(Reader, Class, UsingModulePaths, DeclaredType, ValueVst, OutReasons);
	for (int32 Index = Formers.Num() - 1; Value.IsValid() && Index >= 0; --Index)
	{
		switch (Formers[Index])
		{
		case EVerseCodeModelTypeFormer::Array:
			Value = FVerseCodeModelValue::Make<FVerseCodeModelArrayValue>(
				TArray<TSharedRef<FVerseCodeModelValue>>(), FVerseCodeModelDefaultValue(Value.ToSharedRef()));
			continue;

		case EVerseCodeModelTypeFormer::Option:
			Value = FVerseCodeModelValue::Make<FVerseCodeModelOptionValue>(
				TSharedPtr<FVerseCodeModelValue>(), FVerseCodeModelDefaultValue(Value.ToSharedRef()));
			continue;

		case EVerseCodeModelTypeFormer::Subtype:
			break;
		}

		checkf(false, TEXT("A type former with no value here: %d."), static_cast<int32>(Formers[Index]));
	}

	return Value;
}

/**
 * Whether ValueVst spells a form the catalog has no value node for, which only an expression value holds: a call, an
 * operator, a parenthesised expression, and with bAcceptLoneName a lone name. A literal or a `name{...}` macro is a form
 * the catalog reads: one that does not fit the type is a mistake to refuse, not an expression to keep.
 */
static bool IsExpressionFormVst(const Verse::Vst::Node& ValueVst, bool bAcceptLoneName)
{
	using namespace Verse::Vst;

	switch (ValueVst.GetElementType())
	{
	case NodeType::Identifier:
		return bAcceptLoneName;

	case NodeType::BinaryOpAddSub:
	case NodeType::BinaryOpMulDivInfix:
	case NodeType::BinaryOpLogicalOr:
	case NodeType::BinaryOpLogicalAnd:
	case NodeType::BinaryOpCompare:
	case NodeType::PrefixOpLogicalNot:
		return true;

	case NodeType::Parens:
		return ValueVst.GetChildCount() == 1;

	// A call, `F(x)` or `F[x]`, anywhere in the chain; a dotted name alone, `kind.Red`, is a reference's to read.
	case NodeType::PrePostCall:
		for (const TNodeRef<Node>& Child : ValueVst.GetChildren())
		{
			const PrePostCall::Op Op = Child->GetTag<PrePostCall::Op>();
			if (Op == PrePostCall::SureCall || Op == PrePostCall::FailCall)
			{
				return true;
			}
		}
		return false;

	default:
		return false;
	}
}
/**
 * Whether ValueVst is an expression form or holds one where a value goes: an element of `array{...}`, a value of
 * `map{...}`, an argument of `name{...}`, an element of a tuple. Such a composite is one the catalog would read but for
 * that element, so it is held whole as an expression until a build reads it element by element.
 */
static bool ContainsExpressionFormVst(const Verse::Vst::Node& ValueVst, bool bAcceptLoneName)
{
	using namespace Verse::Vst;

	if (IsExpressionFormVst(ValueVst, bAcceptLoneName))
	{
		return true;
	}

	const auto AnyChild = [bAcceptLoneName](const Node& Parent, int32 FirstIndex)
	{
		for (int32 Index = FirstIndex; Index < Parent.GetChildCount(); ++Index)
		{
			if (ContainsExpressionFormVst(*Parent.GetChildren()[Index], bAcceptLoneName))
			{
				return true;
			}
		}
		return false;
	};

	switch (ValueVst.GetElementType())
	{
	// The macro's name, `array` or the class, is no value.
	case NodeType::Macro:
		return AnyChild(ValueVst, 1);

	// `Name := Value`, `Key => Value`: the left side names or keys.
	case NodeType::Definition:
		return AnyChild(ValueVst, 1);

	case NodeType::Lambda:
		return AnyChild(ValueVst, 0);

	case NodeType::Clause:
	case NodeType::Parens:
		return AnyChild(ValueVst, 0);

	default:
		return false;
	}
}
/**
 * The value an import of DeclaredType takes from ValueVst: the catalog's value of the type when the text spells one,
 * otherwise an expression value holding the text, when it parses as an initializer. A lone name, `seven`, is taken as an
 * expression when it is the simple name of a constant of the type the class may read (GatherConstantCandidates), and
 * otherwise only with bAcceptLoneName, for a declaration a build compiled. Otherwise what MakeDeclaredValue gives, for the caller to refuse.
 */
static TSharedPtr<FVerseCodeModelValue> MakeImportedValue(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelScope& Class,
	TConstArrayView<FString> UsingModulePaths,
	const FVerseCodeModelType& DeclaredType,
	const Verse::Vst::Node& ValueVst,
	bool bAcceptLoneName,
	Private::FRefusalReasons& OutReasons)
{
	TSharedPtr<FVerseCodeModelValue> Value = MakeDeclaredValue(Reader, Class, UsingModulePaths, DeclaredType, &ValueVst, OutReasons);
	if (Value.IsValid() && CanApplyExpression(ValueVst, *Value, OutReasons))
	{
		return Value;
	}

	// A lone name the class reaches a constant of the type by is a constant, whatever the caller accepts otherwise.
	bool bNamesConstant = false;
	if (ValueVst.GetElementType() == Verse::Vst::NodeType::Identifier && Class.GetCodeModel() != nullptr)
	{
		TArray<UE::Core::FVersePath> Constants;
		Class.GetCodeModel()->Query().GatherConstantCandidates(DeclaredType, Class.GetVersePath(), Constants);
		const FString Name = GetVstText(ValueVst);
		bNamesConstant = Constants.ContainsByPredicate([&Name](const UE::Core::FVersePath& Constant) { return GetVersePathLeaf(Constant) == Name; });
	}

	if (!DeclaredType.IsValid()
		|| !(bNamesConstant || ContainsExpressionFormVst(ValueVst, bAcceptLoneName))
		|| !FVerseCodeModelExpressionValue::CheckInitializerText(GetVstText(ValueVst)).bOk)
	{
		return Value;
	}

	return FVerseCodeModelValue::Make<FVerseCodeModelExpressionValue>(FBodyExtractor::ExtractExpressionVst(ValueVst), DeclaredType);
}

/** The value MakeDeclaredValue builds for the type under the formers, from the expression at that depth. */
static TSharedPtr<FVerseCodeModelValue> MakeDeclaredTerminalValue(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelScope& Class,
	TConstArrayView<FString> UsingModulePaths,
	const FVerseCodeModelType& DeclaredType,
	const Verse::Vst::Node* ValueVst,
	Private::FRefusalReasons& OutReasons)
{
	switch (DeclaredType.GetTerminalKind())
	{
	case EVerseCodeModelTypeKind::Int:
		return FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(static_cast<int64>(0));

	case EVerseCodeModelTypeKind::Float:
		return FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(0.0);

	case EVerseCodeModelTypeKind::Rational:
		return FVerseCodeModelValue::Make<FVerseCodeModelRationalValue>(FVerseCodeModelRational());

	case EVerseCodeModelTypeKind::Logic:
		return FVerseCodeModelValue::Make<FVerseCodeModelLogicValue>(false);

	case EVerseCodeModelTypeKind::String:
		return FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(FString());

	case EVerseCodeModelTypeKind::Char8:
		return FVerseCodeModelValue::Make<FVerseCodeModelChar8Value>(static_cast<uint8>(0));

	case EVerseCodeModelTypeKind::Char32:
		return FVerseCodeModelValue::Make<FVerseCodeModelChar32Value>(static_cast<uint32>(0));

	// The key and the value shaped after the first entry's, as an array's element after its first element.
	case EVerseCodeModelTypeKind::Map:
	{
		const Verse::Vst::Clause* Entries = ValueVst != nullptr ? GetMapEntriesVst(*ValueVst) : nullptr;
		const Verse::Vst::Lambda* FirstEntry = Entries != nullptr && Entries->GetChildCount() > 0 ? &Entries->GetChildren()[0]->As<Verse::Vst::Lambda>() : nullptr;
		const TSharedPtr<FVerseCodeModelValue> Key = MakeDeclaredValue(Reader, Class, UsingModulePaths, DeclaredType.GetKeyType(), FirstEntry != nullptr ? &*FirstEntry->GetDomain() : nullptr, OutReasons);
		const TSharedPtr<FVerseCodeModelValue> Value = MakeDeclaredValue(Reader, Class, UsingModulePaths, DeclaredType.GetValueType(), FirstEntry != nullptr ? &*FirstEntry->GetRange()->GetChildren()[0] : nullptr, OutReasons);
		if (!Key.IsValid() || !Value.IsValid())
		{
			return nullptr;
		}

		const TSharedRef<FVerseCodeModelTupleValue> DefaultEntry = FVerseCodeModelValue::Make<FVerseCodeModelTupleValue>(
			TArray<TSharedRef<FVerseCodeModelValue>>{ Key.ToSharedRef(), Value.ToSharedRef() },
			FVerseCodeModelType::Tuple({ DeclaredType.GetKeyType(), DeclaredType.GetValueType() }));
		return FVerseCodeModelValue::Make<FVerseCodeModelMapValue>(
			TArray<TSharedRef<FVerseCodeModelTupleValue>>(),
			FVerseCodeModelDefaultValue(DefaultEntry),
			FVerseCodeModelType::Map(DeclaredType.GetKeyType(), DeclaredType.GetValueType()));
	}

	// Each element shaped after the expression at its position, as the terminal of an element type.
	case EVerseCodeModelTypeKind::Tuple:
	{
		const TConstArrayView<FVerseCodeModelType> ElementTypes = DeclaredType.GetElementTypes();
		const bool bHasElementVsts = ValueVst != nullptr && ValueVst->GetElementType() == Verse::Vst::NodeType::Parens && ValueVst->GetChildCount() == ElementTypes.Num();
		TArray<TSharedRef<FVerseCodeModelValue>> Elements;
		for (int32 Index = 0; Index < ElementTypes.Num(); ++Index)
		{
			const TSharedPtr<FVerseCodeModelValue> Element = MakeDeclaredValue(Reader, Class, UsingModulePaths, ElementTypes[Index], bHasElementVsts ? &*ValueVst->GetChildren()[Index] : nullptr, OutReasons);
			if (!Element.IsValid())
			{
				return nullptr;
			}
			Elements.Add(Element.ToSharedRef());
		}
		return FVerseCodeModelValue::Make<FVerseCodeModelTupleValue>(MoveTemp(Elements), FVerseCodeModelType::Tuple(TArray<FVerseCodeModelType>(ElementTypes)));
	}

	case EVerseCodeModelTypeKind::Named:
		break;

	default:
		return nullptr;
	}

	const UE::Core::FVersePath& DeclaredTypeVersePath = DeclaredType.GetVersePath();

	// A message is declared with its text, which the string its source spells is applied to.
	if (FVerseCodeModelType::Named(DeclaredTypeVersePath) == FVerseCodeModelType::Message())
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(FString(), FVerseCodeModelType::Message());
	}

	if (ValueVst != nullptr && IsMakeAssetCall(*ValueVst))
	{
		return FVerseCodeModelValue::Make<FVerseCodeModelAssetValue>(DeclaredTypeVersePath, FString());
	}

	UE::Core::FVersePath ValueTypeVersePath = DeclaredTypeVersePath;
	if (ValueVst != nullptr && ValueVst->GetElementType() == Verse::Vst::NodeType::Macro)
	{
		const Verse::Vst::Macro& Macro = ValueVst->As<Verse::Vst::Macro>();
		ValueTypeVersePath = GetQualifiedMacroNameVst(Macro) != nullptr
			? FWriter::ParseDeclaredType(Reader, Class, *Macro.GetName(), UsingModulePaths, OutReasons).GetVersePath()
			: FWriter::ResolveDeclaredType(Reader, Class, GetMacroNameText(Macro), UsingModulePaths, OutReasons);
		if (!ValueTypeVersePath.IsValid())
		{
			return nullptr;
		}
	}

	return Class.GetCodeModel()->MakeValueForClass(
		ValueTypeVersePath, ValueTypeVersePath == DeclaredTypeVersePath ? UE::Core::FVersePath() : DeclaredTypeVersePath);
}

static FVerseCodeModelType GetDeclaredType(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelScope& Class,
	TConstArrayView<FString> UsingModulePaths,
	const Verse::Vst::Node& TypeSpecVst,
	Private::FRefusalReasons& OutReasons)
{
	return FWriter::ParseDeclaredType(Reader, Class, *TypeSpecVst.As<Verse::Vst::TypeSpec>().GetRhs(), UsingModulePaths, OutReasons);
}

static bool IsOverrideDeclaration(const FVerseCodeModelProgramReader& Reader, const Verse::Vst::Node& NameVst)
{
	const uLang::CSemanticProgram* Program = Reader.GetSemanticProgram();
	const uLang::CDefinition* Override = Program != nullptr && Program->_overrideClass != nullptr ? Program->_overrideClass->Definition() : nullptr;
	return Override != nullptr
		&& NameVst.GetAux().IsValid()
		&& Private::FindIdentifierVst(*NameVst.GetAux(), Private::ToFString(Override->GetName().AsString())) != nullptr;
}

/** Whether the call carries the program's native attribute, which is how an imported declaration can say it has no Verse body. */
static bool IsNativeDeclaration(const FVerseCodeModelProgramReader& Reader, const Verse::Vst::Node& DeclarationVst)
{
	const uLang::CSemanticProgram* Program = Reader.GetSemanticProgram();
	const uLang::CDefinition* Native = Program != nullptr && Program->_nativeClass != nullptr ? Program->_nativeClass->Definition() : nullptr;
	const Verse::Vst::Node* CallVst = Private::GetFunctionCallVst(DeclarationVst);
	return Native != nullptr
		&& CallVst != nullptr
		&& CallVst->GetAux().IsValid()
		&& Private::FindIdentifierVst(*CallVst->GetAux(), Private::ToFString(Native->GetName().AsString())) != nullptr;
}

static TSharedPtr<const FVerseCodeModelField> FindFieldToOverride(
	const FVerseCodeModelScope& Class,
	FName Name,
	TConstArrayView<UE::Core::FVersePath> ImportedSupertypeVersePaths)
{
	TSharedPtr<const FVerseCodeModelField> Field = Class.GetField(Name).Pin();
	for (int32 Index = 0; !Field.IsValid() && Index < ImportedSupertypeVersePaths.Num(); ++Index)
	{
		const TSharedPtr<FVerseCodeModelClass> Supertype = Class.GetCodeModel()->FindClass(ImportedSupertypeVersePaths[Index]).Pin();
		Field = Supertype.IsValid() ? Supertype->GetField(Name).Pin() : nullptr;
	}

	return Field;
}

static TSharedPtr<const FVerseCodeModelFunction> FindFunctionToOverride(
	const FVerseCodeModelScope& Class,
	FName Name,
	TConstArrayView<UE::Core::FVersePath> ImportedSupertypeVersePaths)
{
	TSharedPtr<const FVerseCodeModelFunction> Function = Class.GetFunction(Name).Pin();
	for (int32 Index = 0; !Function.IsValid() && Index < ImportedSupertypeVersePaths.Num(); ++Index)
	{
		const TSharedPtr<FVerseCodeModelClass> Supertype = Class.GetCodeModel()->FindClass(ImportedSupertypeVersePaths[Index]).Pin();
		Function = Supertype.IsValid() ? Supertype->GetFunction(Name).Pin() : nullptr;
	}

	return Function;
}

static bool IsFunctionDeclarationFit(
	const FVerseCodeModelProgramReader& Reader,
	const Verse::Vst::Node& DeclarationVst,
	const FVerseCodeModelScope& Class,
	Private::FRefusalReasons& OutReasons,
	TConstArrayView<UE::Core::FVersePath> ImportedSupertypeVersePaths = TConstArrayView<UE::Core::FVersePath>())
{
	const FVerseCodeModelClass* AsClass = CastNode<FVerseCodeModelClass>(&Class);
	if (AsClass != nullptr && AsClass->GetClassKind() == EVerseCodeModelClassKind::Struct)
	{
		OutReasons.Add(FString::Printf(TEXT("'%s' is a struct, which declares no function."), *Class.GetVersePath()));
		return false;
	}

	const Verse::Vst::Node& NameVst = *Private::GetFunctionNameVst(DeclarationVst);
	if (!IsOverrideDeclaration(Reader, NameVst))
	{
		return true;
	}

	if (AsClass == nullptr)
	{
		OutReasons.Add(FString::Printf(TEXT("'%s' is a module, whose members override nothing."), *Class.GetVersePath()));
		return false;
	}

	const FName Name(*GetIdentifierText(NameVst));
	const TSharedPtr<const FVerseCodeModelFunction> Overridden = FindFunctionToOverride(Class, Name, ImportedSupertypeVersePaths);
	if (!Overridden.IsValid())
	{
		OutReasons.Add(FString::Printf(TEXT("'%s' overrides no function '%s' inherits."), *Name.ToString(), *Class.GetVersePath()));
		return false;
	}

	// Checked here rather than in a mutator: the import builds the override itself, without RequestFunctionOverride.
	const FVerseCodeModelAccessCheck Access = Class.GetCodeModel()->Validation().CanOverride(Class.GetVersePath(), Private::GetProgramVersePath(*Overridden));
	if (!Access.bAllowed)
	{
		OutReasons.Add(FString::Printf(TEXT("'%s' cannot override '%s': %s"), *Class.GetVersePath(), *Overridden->GetVersePath(), *Access.Reason));
		return false;
	}

	if (Class.IsNameAmbiguous(Name))
	{
		OutReasons.Add(FString::Printf(TEXT("'%s' has more than one function named '%s', so the text does not say which one it overrides."),
			*Class.GetVersePath(), *Name.ToString()));
		return false;
	}

	const bool bIsDeclaredHere = Class.GetFunctions().ContainsByPredicate(
		[Name](const TSharedRef<const FVerseCodeModelFunction>& Own)
		{
			return Own->GetName().IsEqual(Name, ENameCase::CaseSensitive);
		});
	if (bIsDeclaredHere)
	{
		OutReasons.Add(FString::Printf(TEXT("'%s' already declares '%s'."), *Class.GetVersePath(), *Name.ToString()));
		return false;
	}

	return true;
}

static TWeakPtr<FVerseCodeModelFunction> AddFunctionFromDeclaration(
	const FVerseCodeModelProgramReader& Reader,
	const Verse::Vst::Node& DeclarationVst,
	TConstArrayView<FString> UsingModulePaths,
	FVerseCodeModelScope& Class,
	Private::FRefusalReasons& OutReasons,
	TConstArrayView<UE::Core::FVersePath> ImportedSupertypeVersePaths = TConstArrayView<UE::Core::FVersePath>())
{
	if (!IsFunctionDeclarationFit(Reader, DeclarationVst, Class, OutReasons, ImportedSupertypeVersePaths))
	{
		return nullptr;
	}

	if (const FVerseCodeModelResult CanDeclare = FModelBuilder::CanDeclareNewMember(Class); !CanDeclare)
	{
		OutReasons.Add(CanDeclare.Reason.ToString());
		return nullptr;
	}

	const Verse::Vst::Node& NameVst = *Private::GetFunctionNameVst(DeclarationVst);
	const FName SourceName(*GetIdentifierText(NameVst));

	const TSharedPtr<const FVerseCodeModelFunction> Overridden = IsOverrideDeclaration(Reader, NameVst)
		? FindFunctionToOverride(Class, SourceName, ImportedSupertypeVersePaths)
		: nullptr;
	const FName Name = Overridden.IsValid() ? SourceName : Class.MakeUniqueFieldName(SourceName);

	// Kept as text under the name the class gives it, which a suffix may have changed.
	const Verse::Vst::TNodeRef<Verse::Vst::Node> Renamed = DeclarationVst.CloneNode();
	Private::GetMutableFunctionNameVst(*Renamed)->As<Verse::Vst::Identifier>()._OriginalCode = FULangConversionUtils::FStringToULangStr(Name.ToString());

	const TSharedRef<FVerseCodeModelFunction> Added = FModelBuilder::MakeAddedFunction(
		Name,
		Private::MakeChildVersePath(Class.GetVersePath(), Name.ToString()));
	FModelBuilder::SetFunctionDeclaration(*Added, *Renamed, IsNativeDeclaration(Reader, DeclarationVst));

	if (Overridden.IsValid())
	{
		FModelBuilder::SetMemberOrigin(*Added, EVerseCodeModelMemberOrigin::Override);
		FModelBuilder::SetMemberOverridden(*Added, Overridden->GetVersePath());
		FModelBuilder::GetMutableAccess(*Added).Reset(Overridden->GetAccess().GetSpecifier(), Overridden->GetAccess().IsExplicit());
		FModelBuilder::SetFunctionSignature(*Added, Overridden->GetSignature());
	}
	else
	{
		// Unqualified in the text, unqualified in the source: the class's default rather than the Public a member
		// added through the API takes.
		const Verse::Vst::Node* AccessVst = NameVst.GetAux().IsValid() ? FWriter::FindAccessSpecifierVst(*NameVst.GetAux()) : nullptr;
		const TOptional<EVerseCodeModelAccess> Access = AccessVst != nullptr ? Private::ParseAccess(GetIdentifierText(*AccessVst)) : TOptional<EVerseCodeModelAccess>();
		TOptional<FVerseCodeModelAccessSpecifier> Specifier;
		if (AccessVst != nullptr && Access.IsSet())
		{
			TArray<FString> ScopeTexts;
			FWriter::CollectAccessScopesVst(*AccessVst, ScopeTexts);
			Specifier = Private::ParseAccessSpecifier(*Access, ScopeTexts);
			UE_CLOGF(!Specifier.IsSet(), LogVerseCodeModel, Log, "The access level of '%ls' names no module it can spell; the text's level is dropped.", *Name.ToString());
		}
		FModelBuilder::GetMutableAccess(*Added).Reset(Specifier.Get(FVerseCodeModelAccessSpecifier()), Specifier.IsSet());
	}

	FModelBuilder::GetMutableFunctions(Class).Add(Added);
	FModelBuilder::SetMemberOwner(*Added, &Class);
	FModelBuilder::ResolveFunctionParameterTypes(*Added, [&Reader, &Class](const FString& TypeText)
	{
		Private::FRefusalReasons Reasons;
		TOptional<FVerseCodeModelType> Type = Reader.ParseType(TypeText, Class, Reasons);
		Reasons.Log();
		return Type;
	});
	AddAttributesFromVst(Reader, Class, UsingModulePaths, DeclarationVst, NameVst, *Added);
	return Added;
}

static bool IsDeclarationFit(
	const FVerseCodeModelProgramReader& Reader,
	const Verse::Vst::Node& DeclarationVst,
	TConstArrayView<FString> UsingModulePaths,
	const FVerseCodeModelScope& Class,
	Private::FRefusalReasons& OutReasons,
	TConstArrayView<UE::Core::FVersePath> ImportedSupertypeVersePaths = TConstArrayView<UE::Core::FVersePath>())
{
	const Verse::Vst::Node& NameVst = *FWriter::GetDeclaredNameVst(DeclarationVst);
	const Verse::Vst::Node& ValueVst = GetDefinitionValueVst(DeclarationVst.As<Verse::Vst::Definition>());
	const FName Name(*GetIdentifierText(NameVst));
	const FVerseCodeModelClass* AsClass = CastNode<FVerseCodeModelClass>(&Class);

	// The compiler's ValidateModuleScopedVarDef: a module's var takes a weak_map type, which the model does not declare;
	// and a module's member overrides nothing.
	if (AsClass == nullptr && HasMutationVst(DeclarationVst))
	{
		OutReasons.Add(FString::Printf(TEXT("'%s' would be a var of a module, which must have a weak_map type the model does not declare."), *Name.ToString()));
		return false;
	}

	if (AsClass == nullptr && IsOverrideDeclaration(Reader, NameVst))
	{
		OutReasons.Add(FString::Printf(TEXT("'%s' is a module, whose members override nothing."), *Class.GetVersePath()));
		return false;
	}

	// The rules the compiler has for a struct's members, which the mutators apply to an edit.
	if (AsClass != nullptr && AsClass->GetClassKind() == EVerseCodeModelClassKind::Struct)
	{
		const Verse::Vst::Node* AccessVst = NameVst.GetAux().IsValid() ? FWriter::FindAccessSpecifierVst(*NameVst.GetAux()) : nullptr;
		const TOptional<EVerseCodeModelAccess> Access = AccessVst != nullptr ? Private::ParseAccess(GetIdentifierText(*AccessVst)) : TOptional<EVerseCodeModelAccess>();
		if (Access.IsSet() && Access.GetValue() != EVerseCodeModelAccess::Public)
		{
			OutReasons.Add(FString::Printf(TEXT("'%s' belongs to a struct, whose members can only be public."), *Name.ToString()));
			return false;
		}

		if (HasMutationVst(DeclarationVst))
		{
			OutReasons.Add(FString::Printf(TEXT("'%s' belongs to a struct, whose members cannot be var."), *Name.ToString()));
			return false;
		}
	}

	if (IsOverrideDeclaration(Reader, NameVst) && AsClass != nullptr && AsClass->GetClassKind() == EVerseCodeModelClassKind::Interface)
	{
		OutReasons.Add(FString::Printf(TEXT("'%s' is an interface, which overrides no field."), *Class.GetVersePath()));
		return false;
	}

	if (IsOverrideDeclaration(Reader, NameVst))
	{
		const TSharedPtr<const FVerseCodeModelField> Inherited = FindFieldToOverride(Class, Name, ImportedSupertypeVersePaths);
		if (!Inherited.IsValid())
		{
			OutReasons.Add(FString::Printf(TEXT("'%s' overrides nothing in '%s'."), *Name.ToString(), *Class.GetVersePath()));
			return false;
		}

		const FVerseCodeModelAccessCheck Access = Class.GetCodeModel()->Validation().CanOverride(Class.GetVersePath(), Private::GetProgramVersePath(*Inherited));
		if (!Access.bAllowed)
		{
			OutReasons.Add(FString::Printf(TEXT("'%s' cannot override '%s': %s"), *Class.GetVersePath(), *Inherited->GetVersePath(), *Access.Reason));
			return false;
		}

		const TSharedPtr<const FVerseCodeModelValue> InheritedValue = Inherited->GetValue().Pin();
		if (InheritedValue.IsValid() && CanApplyExpression(ValueVst, *InheritedValue, OutReasons))
		{
			return true;
		}
	}

	const FVerseCodeModelType DeclaredType = GetDeclaredType(Reader, Class, UsingModulePaths, *FWriter::GetDeclaredTypeSpecVst(DeclarationVst), OutReasons);
	const TSharedPtr<FVerseCodeModelValue> InitialValue = MakeImportedValue(Reader, Class, UsingModulePaths, DeclaredType, ValueVst, /*bAcceptLoneName*/ true, OutReasons);
	if (!InitialValue.IsValid() || !CanApplyExpression(ValueVst, *InitialValue, OutReasons))
	{
		OutReasons.Add(FString::Printf(TEXT("The imported declaration of '%s' spells no value this model can write."), *Name.ToString()));
		return false;
	}

	const FVerseCodeModelAccessCheck Access = Private::CheckHoldAccess(*Class.GetCodeModel(), Class.GetVersePath(), *InitialValue);
	if (!Access.bAllowed)
	{
		OutReasons.Add(FString::Printf(TEXT("'%s' cannot be declared in '%s': %s"), *Name.ToString(), *Class.GetVersePath(), *Access.Reason));
		return false;
	}

	return true;
}

static TWeakPtr<FVerseCodeModelField> AddFieldFromDeclaration(
	const FVerseCodeModelProgramReader& Reader,
	const Verse::Vst::Node& DeclarationVst,
	TConstArrayView<FString> UsingModulePaths,
	FVerseCodeModelScope& Class,
	Private::FRefusalReasons& OutReasons)
{
	if (!IsDeclarationFit(Reader, DeclarationVst, UsingModulePaths, Class, OutReasons))
	{
		return nullptr;
	}

	const Verse::Vst::Node& NameVst = *FWriter::GetDeclaredNameVst(DeclarationVst);
	const Verse::Vst::Node& ValueVst = GetDefinitionValueVst(DeclarationVst.As<Verse::Vst::Definition>());
	const FName Name(*GetIdentifierText(NameVst));

	TWeakPtr<FVerseCodeModelField> Field;
	FVerseCodeModelClass* AsClass = CastNode<FVerseCodeModelClass>(&Class);
	if (IsOverrideDeclaration(Reader, NameVst) && AsClass != nullptr)
	{
		Field = AsClass->RequestFieldOverride(Name).Node;
	}
	else
	{
		const FVerseCodeModelType DeclaredType = GetDeclaredType(Reader, Class, UsingModulePaths, *FWriter::GetDeclaredTypeSpecVst(DeclarationVst), OutReasons);
		const TSharedPtr<FVerseCodeModelValue> InitialValue = MakeImportedValue(Reader, Class, UsingModulePaths, DeclaredType, ValueVst, /*bAcceptLoneName*/ true, OutReasons);
		Field = Class.AddField(Class.MakeUniqueFieldName(Name), InitialValue.ToSharedRef()).Node;
	}

	const TSharedPtr<FVerseCodeModelField> Added = Field.Pin();
	if (!Added.IsValid())
	{
		return nullptr;
	}

	if (!CanApplyExpression(ValueVst, *Added->GetValue().Pin().ToSharedRef(), OutReasons))
	{
		const FVerseCodeModelType DeclaredType = GetDeclaredType(Reader, Class, UsingModulePaths, *FWriter::GetDeclaredTypeSpecVst(DeclarationVst), OutReasons);
		const TSharedPtr<FVerseCodeModelValue> DeclaredValue = MakeImportedValue(Reader, Class, UsingModulePaths, DeclaredType, ValueVst, /*bAcceptLoneName*/ true, OutReasons);
		if (!DeclaredValue.IsValid() || !Added->ChangeType(DeclaredValue.ToSharedRef()))
		{
			OutReasons.Add(FString::Printf(TEXT("'%s' could not be retyped to the imported declaration's type."), *Name.ToString()));
			return nullptr;
		}
	}

	ApplyExpression(ValueVst, *Added->GetMutableValue().Pin().ToSharedRef());

	if (HasMutationVst(DeclarationVst))
	{
		Added->SetStorage(EVerseCodeModelFieldStorage::Var);

		// The `var` is the name's parent, and carries who may set it as the name carries who may read it.
		const Verse::Vst::Node* VarVst = NameVst.GetParent();
		const Verse::Vst::Node* VarAccessVst = VarVst != nullptr && VarVst->GetElementType() == Verse::Vst::NodeType::Mutation && VarVst->GetAux().IsValid()
			? FWriter::FindAccessSpecifierVst(*VarVst->GetAux())
			: nullptr;
		if (const TOptional<EVerseCodeModelAccess> VarAccess = VarAccessVst != nullptr ? Private::ParseAccess(GetIdentifierText(*VarAccessVst)) : TOptional<EVerseCodeModelAccess>(); VarAccessVst != nullptr && VarAccess.IsSet())
		{
			TArray<FString> ScopeTexts;
			FWriter::CollectAccessScopesVst(*VarAccessVst, ScopeTexts);
			const TOptional<FVerseCodeModelAccessSpecifier> Specifier = Private::ParseAccessSpecifier(*VarAccess, ScopeTexts);
			if (!Specifier.IsSet() || !Added->SetVarAccess(Specifier.GetValue()))
			{
				UE_LOGF(LogVerseCodeModel, Log, "The level the var of '%ls' states could not be kept; the text's level is dropped.", *Added->GetName().ToString());
			}
		}
	}

	const Verse::Vst::Node* AccessVst = NameVst.GetAux().IsValid() ? FWriter::FindAccessSpecifierVst(*NameVst.GetAux()) : nullptr;
	const TOptional<EVerseCodeModelAccess> Access = AccessVst != nullptr ? Private::ParseAccess(GetIdentifierText(*AccessVst)) : TOptional<EVerseCodeModelAccess>();
	if (Added->IsAccessEditable())
	{
		TOptional<FVerseCodeModelAccessSpecifier> Specifier;
		if (AccessVst != nullptr && Access.IsSet())
		{
			TArray<FString> ScopeTexts;
			FWriter::CollectAccessScopesVst(*AccessVst, ScopeTexts);
			Specifier = Private::ParseAccessSpecifier(*Access, ScopeTexts);
			UE_CLOGF(!Specifier.IsSet(), LogVerseCodeModel, Log, "The access level of '%ls' names no module it can spell; the text's level is dropped.", *Added->GetName().ToString());
		}
		FModelBuilder::GetMutableAccess(*Added).Reset(Specifier.Get(FVerseCodeModelAccessSpecifier()), Specifier.IsSet());
	}

	if (NameVst.GetAux().IsValid() && Private::FindIdentifierVst(*NameVst.GetAux(), Private::FinalAttributeName) != nullptr)
	{
		// A class being imported is not registered yet, so AddSpecifier refuses its fields as unheld; an added declaration is written whole.
		if (FModelBuilder::GetMemberWriteIntent(*Added) == EVerseCodeModelWriteIntent::Insert && Added->GetOwningClass() != nullptr)
		{
			FModelBuilder::SetMemberSpecifiers(*Added, { EVerseCodeModelMemberSpecifier::Final });
		}
		else
		{
			const FVerseCodeModelResult FinalResult = Added->AddSpecifier(EVerseCodeModelMemberSpecifier::Final);
			UE_CLOGF(!FinalResult, LogVerseCodeModel, Log, "The <final> of '%ls' is dropped: %ls",
				*Added->GetName().ToString(), *FinalResult.Reason.ToString());
		}
	}

	AddAttributesFromVst(Reader, Class, UsingModulePaths, DeclarationVst, NameVst, *Added);
	return Field;
}

static const Verse::Vst::Macro* GetClassMacroVst(const Verse::Vst::Node& Node)
{
	if (Node.GetElementType() != Verse::Vst::NodeType::Definition || Node.GetChildCount() != 2)
	{
		return nullptr;
	}

	const Verse::Vst::Node& Right = GetDefinitionValueVst(Node.As<Verse::Vst::Definition>());
	if (Right.GetElementType() != Verse::Vst::NodeType::Macro || Right.GetChildCount() < 2)
	{
		return nullptr;
	}

	const Verse::Vst::Macro& Macro = Right.As<Verse::Vst::Macro>();

	const FString MacroName = GetMacroNameText(Macro);
	return MacroName == Private::GetReservedSymbolText(uLang::EReservedSymbol::Class)
			|| MacroName == Private::GetReservedSymbolText(uLang::EReservedSymbol::Interface)
			|| MacroName == Private::GetReservedSymbolText(uLang::EReservedSymbol::Struct)
		? &Macro
		: nullptr;
}

static EVerseCodeModelClassKind GetClassMacroKind(const Verse::Vst::Macro& ClassMacro)
{
	const FString MacroName = GetMacroNameText(ClassMacro);
	if (MacroName == Private::GetReservedSymbolText(uLang::EReservedSymbol::Interface))
	{
		return EVerseCodeModelClassKind::Interface;
	}
	if (MacroName == Private::GetReservedSymbolText(uLang::EReservedSymbol::Struct))
	{
		return EVerseCodeModelClassKind::Struct;
	}
	return EVerseCodeModelClassKind::Class;
}

static const Verse::Vst::Clause* FindSuperClauseVst(const Verse::Vst::Macro& ClassMacro)
{
	const Verse::Vst::Node& Second = *ClassMacro.GetChildren()[1];
	return Second.GetElementType() == Verse::Vst::NodeType::Clause && Second.GetTag<vsyntax::res_t>() == vsyntax::res_of
		? &Second.As<Verse::Vst::Clause>()
		: nullptr;
}

static void CollectUsingModulePaths(const Verse::Vst::Node& Snippet, TArray<FString>& OutModulePaths)
{
	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Snippet.GetChildren())
	{
		if (!FWriter::IsUsingNode(*Child) || Child->GetChildCount() != 2 || Child->GetChildren()[1]->GetChildCount() != 1)
		{
			continue;
		}

		const Verse::Vst::Node& Path = *Child->GetChildren()[1]->GetChildren()[0];
		if (Path.GetElementType() == Verse::Vst::NodeType::PathLiteral)
		{
			OutModulePaths.Add(Private::ToFString(Path.As<Verse::Vst::PathLiteral>().GetSourceText()));
		}
	}
}

static bool CheckClassImport(
	const FVerseCodeModelProgramReader& Reader,
	const Verse::Vst::Macro& ClassMacro,
	TConstArrayView<FString> UsingModulePaths,
	const FVerseCodeModelClass& Class,
	TArray<UE::Core::FVersePath>& OutSupertypeVersePaths,
	TArray<const Verse::Vst::Node*>& OutDeclarations,
	TArray<const Verse::Vst::Node*>& OutFunctionDeclarations,
	TArray<const Verse::Vst::Node*>& OutBlockClauses,
	Private::FRefusalReasons& OutReasons)
{
	if (const Verse::Vst::Clause* Supers = FindSuperClauseVst(ClassMacro))
	{
		for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Super : Supers->GetChildren())
		{
			const UE::Core::FVersePath SupertypeVersePath = Super->GetElementType() == Verse::Vst::NodeType::Identifier
				? FWriter::ResolveDeclaredType(Reader, Class, GetIdentifierText(*Super), UsingModulePaths, OutReasons)
				: UE::Core::FVersePath();
			if (!SupertypeVersePath.IsValid())
			{
				OutReasons.Add(FString::Printf(TEXT("'%s' names a supertype nothing resolves, so nothing of the imported class was imported."), *Class.GetVersePath()));
				return false;
			}

			// IsSubtypeOf answers for the class itself too, and naming itself as a supertype stays a refusal.
			if (SupertypeVersePath != Class.GetVersePath() && Class.IsSubtypeOf(SupertypeVersePath))
			{
				continue;
			}

			if (!Class.CanAddSupertype(SupertypeVersePath))
			{
				OutReasons.Add(FString::Printf(TEXT("'%s' cannot take a supertype the imported class names, so nothing of it was imported."), *Class.GetVersePath()));
				return false;
			}

			OutSupertypeVersePaths.Add(SupertypeVersePath);
		}
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Member : ClassMacro.GetChildren()[ClassMacro.GetChildCount() - 1]->GetChildren())
	{
		if (IsDeclarationVst(*Member))
		{
			OutDeclarations.Add(&*Member);
		}
		else if (Private::IsFunctionDeclarationVst(*Member))
		{
			OutFunctionDeclarations.Add(&*Member);
		}
		else if (Private::IsBlockClauseVst(*Member))
		{
			OutBlockClauses.Add(&*Member);
		}
	}

	if (!OutBlockClauses.IsEmpty() && Class.GetClassKind() != EVerseCodeModelClassKind::Class)
	{
		OutReasons.Add(FString::Printf(TEXT("The imported class has block clauses, which only a class may hold, and '%s' is not one, so nothing of it was imported."), *Class.GetVersePath()));
		return false;
	}

	for (const Verse::Vst::Node* Declaration : OutDeclarations)
	{
		if (!IsDeclarationFit(Reader, *Declaration, UsingModulePaths, Class, OutReasons, OutSupertypeVersePaths))
		{
			OutReasons.Add(FString::Printf(TEXT("A member of the imported class does not fit '%s', so nothing of it was imported."), *Class.GetVersePath()));
			return false;
		}
	}

	for (const Verse::Vst::Node* Declaration : OutFunctionDeclarations)
	{
		if (!IsFunctionDeclarationFit(Reader, *Declaration, Class, OutReasons, OutSupertypeVersePaths))
		{
			OutReasons.Add(FString::Printf(TEXT("A function of the imported class does not fit '%s', so nothing of it was imported."), *Class.GetVersePath()));
			return false;
		}
	}

	return true;
}

static bool AddMembersFromClass(
	const FVerseCodeModelProgramReader& Reader,
	const Verse::Vst::Macro& ClassMacro,
	TConstArrayView<FString> UsingModulePaths,
	FVerseCodeModelClass& Class,
	Private::FRefusalReasons& OutReasons)
{
	TArray<UE::Core::FVersePath> SupertypeVersePaths;
	TArray<const Verse::Vst::Node*> Declarations;
	TArray<const Verse::Vst::Node*> FunctionDeclarations;
	TArray<const Verse::Vst::Node*> BlockClauses;
	if (!CheckClassImport(Reader, ClassMacro, UsingModulePaths, Class, SupertypeVersePaths, Declarations, FunctionDeclarations, BlockClauses, OutReasons))
	{
		return false;
	}

	const int32 SkippedNum = ClassMacro.GetChildren()[ClassMacro.GetChildCount() - 1]->GetChildCount() - Declarations.Num() - FunctionDeclarations.Num() - BlockClauses.Num();
	UE_CLOGF(SkippedNum > 0, LogVerseCodeModel, Log, "%d member(s) of the imported class, neither a data declaration, a function declaration nor a block clause, were skipped.", SkippedNum);

	for (const UE::Core::FVersePath& SupertypeVersePath : SupertypeVersePaths)
	{
		Class.AddSupertype(SupertypeVersePath);
	}

	for (const Verse::Vst::Node* Declaration : Declarations)
	{
		AddFieldFromDeclaration(Reader, *Declaration, UsingModulePaths, Class, OutReasons);
	}

	for (const Verse::Vst::Node* Declaration : FunctionDeclarations)
	{
		AddFunctionFromDeclaration(Reader, *Declaration, UsingModulePaths, Class, OutReasons, SupertypeVersePaths);
	}

	// In the text's order, after the ones the class has: they run in the order the list holds them.
	for (const Verse::Vst::Node* BlockClauseVst : BlockClauses)
	{
		const TSharedRef<FVerseCodeModelBlockClause>& Added = FModelBuilder::GetMutableBlockClauses(Class).Add_GetRef(
			FModelBuilder::MakeAddedBlockClause(Private::GetBlockClauseBodyText(*BlockClauseVst)));
		FModelBuilder::SetBlockClauseOwner(*Added, &Class);
	}

	return true;
}

static const Verse::Vst::Node* GetValuePayloadVst(const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>>& Snippet, Private::FRefusalReasons& OutReasons)
{
	const Verse::Vst::Node* Payload = Snippet.IsSet() ? Private::GetFilePayloadVst(*(*Snippet), OutReasons) : nullptr;
	return Payload != nullptr && IsDeclarationVst(*Payload)
		? &GetDefinitionValueVst(Payload->As<Verse::Vst::Definition>())
		: Payload;
}

bool FImporter::ImportValueText(const FString& Text, FVerseCodeModelValue& Value, Private::FRefusalReasons& OutReasons)
{
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet = Private::ParseVerseText(Text, OutReasons);
	const Verse::Vst::Node* Payload = GetValuePayloadVst(Snippet, OutReasons);
	return Payload != nullptr && ImportExpression(*Payload, Value, OutReasons);
}

bool FImporter::CanImportValueText(const FString& Text, const FVerseCodeModelValue& Value, Private::FRefusalReasons& OutReasons)
{
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet = Private::ParseVerseText(Text, OutReasons);
	const Verse::Vst::Node* Payload = GetValuePayloadVst(Snippet, OutReasons);
	return Payload != nullptr && CanApplyExpression(*Payload, Value, OutReasons);
}

TSharedPtr<FVerseCodeModelValue> FImporter::ParseValueText(
	const FVerseCodeModelProgramReader& Reader,
	const FString& Text,
	const FVerseCodeModelType& DeclaredType,
	const FVerseCodeModelScope& Class,
	Private::FRefusalReasons& OutReasons)
{
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet = Private::ParseVerseText(Text, OutReasons);
	const Verse::Vst::Node* Payload = GetValuePayloadVst(Snippet, OutReasons);
	if (Payload == nullptr)
	{
		return nullptr;
	}

	TArray<FString> UsingModulePaths;
	CollectUsingModulePaths(*(*Snippet), UsingModulePaths);

	const TSharedPtr<FVerseCodeModelValue> Value = MakeImportedValue(Reader, Class, UsingModulePaths, DeclaredType, *Payload, /*bAcceptLoneName*/ false, OutReasons);
	if (!Value.IsValid())
	{
		OutReasons.Add(FString::Printf(TEXT("No value can be made of a '%s' for the text to spell."), *DeclaredType.ToDisplayText()));
		return nullptr;
	}

	return ImportExpression(*Payload, *Value, OutReasons) ? Value : nullptr;
}

static bool IsMemberDeclarationVst(const Verse::Vst::Node& Payload, Private::FRefusalReasons& OutReasons)
{
	if (GetClassMacroVst(Payload) != nullptr || !IsDeclarationVst(Payload))
	{
		OutReasons.Add(TEXT("The text is not a member declaration with an initializer."));
		return false;
	}

	return true;
}

static const Verse::Vst::Macro* GetImportedClassMacroVst(const Verse::Vst::Node* Payload, Private::FRefusalReasons& OutReasons)
{
	const Verse::Vst::Macro* ClassMacro = Payload != nullptr ? GetClassMacroVst(*Payload) : nullptr;
	if (Payload != nullptr && ClassMacro == nullptr)
	{
		OutReasons.Add(TEXT("The text is not a class."));
	}

	return ClassMacro;
}

TWeakPtr<FVerseCodeModelField> FImporter::ImportFieldVerseText(
	const FVerseCodeModelProgramReader& Reader,
	const FString& Text,
	FVerseCodeModelScope& Class,
	Private::FRefusalReasons& OutReasons)
{
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet = Private::ParseVerseText(Text, OutReasons);
	const Verse::Vst::Node* Payload = Snippet.IsSet() ? Private::GetFilePayloadVst(*(*Snippet), OutReasons) : nullptr;
	if (Payload == nullptr || !IsMemberDeclarationVst(*Payload, OutReasons))
	{
		return nullptr;
	}

	TArray<FString> UsingModulePaths;
	CollectUsingModulePaths(*(*Snippet), UsingModulePaths);

	return AddFieldFromDeclaration(Reader, *Payload, UsingModulePaths, Class, OutReasons);
}

bool FImporter::ImportMembersVerseText(
	const FVerseCodeModelProgramReader& Reader,
	const FString& Text,
	FVerseCodeModelClass& Class,
	Private::FRefusalReasons& OutReasons)
{
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet = Private::ParseVerseText(Text, OutReasons);
	const Verse::Vst::Macro* ClassMacro = GetImportedClassMacroVst(Snippet.IsSet() ? Private::GetFilePayloadVst(*(*Snippet), OutReasons) : nullptr, OutReasons);
	if (ClassMacro == nullptr)
	{
		return false;
	}

	TArray<FString> UsingModulePaths;
	CollectUsingModulePaths(*(*Snippet), UsingModulePaths);

	return AddMembersFromClass(Reader, *ClassMacro, UsingModulePaths, Class, OutReasons);
}

TOptional<FVerseCodeModelType> FImporter::ParseTypeText(
	const FVerseCodeModelProgramReader& Reader,
	const FString& Text,
	const FVerseCodeModelScope& Scope,
	Private::FRefusalReasons& OutReasons)
{
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet = Private::ParseVerseText(Text, OutReasons);
	const Verse::Vst::Node* Payload = Snippet.IsSet() ? Private::GetFilePayloadVst(*(*Snippet), OutReasons) : nullptr;
	if (Payload == nullptr)
	{
		return TOptional<FVerseCodeModelType>();
	}

	if (IsDeclarationVst(*Payload) || Payload->GetElementType() == Verse::Vst::NodeType::TypeSpec)
	{
		OutReasons.Add(TEXT("The text declares something rather than spelling a type."));
		return TOptional<FVerseCodeModelType>();
	}

	TArray<FString> UsingModulePaths;
	CollectUsingModulePaths(*(*Snippet), UsingModulePaths);

	return FWriter::ParseDeclaredType(Reader, Scope, *Payload, UsingModulePaths, OutReasons);
}

bool FImporter::CanImportFieldVerseText(
	const FVerseCodeModelProgramReader& Reader,
	const FString& Text,
	const FVerseCodeModelScope& Class,
	Private::FRefusalReasons& OutReasons)
{
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet = Private::ParseVerseText(Text, OutReasons);
	const Verse::Vst::Node* Payload = Snippet.IsSet() ? Private::GetFilePayloadVst(*(*Snippet), OutReasons) : nullptr;
	if (Payload == nullptr || !IsMemberDeclarationVst(*Payload, OutReasons))
	{
		return false;
	}

	TArray<FString> UsingModulePaths;
	CollectUsingModulePaths(*(*Snippet), UsingModulePaths);

	return IsDeclarationFit(Reader, *Payload, UsingModulePaths, Class, OutReasons);
}

bool FImporter::CanImportMembersVerseText(
	const FVerseCodeModelProgramReader& Reader,
	const FString& Text,
	const FVerseCodeModelClass& Class,
	Private::FRefusalReasons& OutReasons)
{
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet = Private::ParseVerseText(Text, OutReasons);
	const Verse::Vst::Macro* ClassMacro = GetImportedClassMacroVst(Snippet.IsSet() ? Private::GetFilePayloadVst(*(*Snippet), OutReasons) : nullptr, OutReasons);
	if (ClassMacro == nullptr)
	{
		return false;
	}

	TArray<FString> UsingModulePaths;
	CollectUsingModulePaths(*(*Snippet), UsingModulePaths);

	TArray<UE::Core::FVersePath> SupertypeVersePaths;
	TArray<const Verse::Vst::Node*> Declarations;
	TArray<const Verse::Vst::Node*> FunctionDeclarations;
	TArray<const Verse::Vst::Node*> BlockClauses;
	return CheckClassImport(Reader, *ClassMacro, UsingModulePaths, Class, SupertypeVersePaths, Declarations, FunctionDeclarations, BlockClauses, OutReasons);
}

TWeakPtr<FVerseCodeModelFunction> FImporter::ImportFunctionVerseText(
	const FVerseCodeModelProgramReader& Reader,
	const FString& Text,
	FVerseCodeModelScope& Class,
	Private::FRefusalReasons& OutReasons)
{
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet = Private::ParseVerseText(Text, OutReasons);
	const Verse::Vst::Node* Payload = Snippet.IsSet() ? Private::GetFilePayloadVst(*(*Snippet), OutReasons) : nullptr;
	if (Payload == nullptr)
	{
		return nullptr;
	}

	if (!Private::IsFunctionDeclarationVst(*Payload))
	{
		OutReasons.Add(TEXT("The text is not a function declaration."));
		return nullptr;
	}

	TArray<FString> UsingModulePaths;
	CollectUsingModulePaths(*(*Snippet), UsingModulePaths);

	return AddFunctionFromDeclaration(Reader, *Payload, UsingModulePaths, Class, OutReasons);
}

bool FImporter::CanImportFunctionVerseText(
	const FVerseCodeModelProgramReader& Reader,
	const FString& Text,
	const FVerseCodeModelScope& Class,
	Private::FRefusalReasons& OutReasons)
{
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet = Private::ParseVerseText(Text, OutReasons);
	const Verse::Vst::Node* Payload = Snippet.IsSet() ? Private::GetFilePayloadVst(*(*Snippet), OutReasons) : nullptr;
	return Payload != nullptr
		&& Private::IsFunctionDeclarationVst(*Payload)
		&& IsFunctionDeclarationFit(Reader, *Payload, Class, OutReasons);
}

FString FImporter::GetClassNameFromText(const FString& Text)
{
	Private::FRefusalReasons IgnoredReasons;
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet = Private::ParseVerseText(Text, IgnoredReasons);
	const Verse::Vst::Node* Payload = Snippet.IsSet() ? Private::GetFilePayloadVst(*(*Snippet), IgnoredReasons) : nullptr;
	const Verse::Vst::Node* NameVst = Payload != nullptr && GetClassMacroVst(*Payload) != nullptr ? FWriter::GetDeclaredNameVst(*Payload) : nullptr;
	return NameVst != nullptr ? GetIdentifierText(*NameVst) : FString();
}

bool FImporter::ImportClassText(
	const FVerseCodeModelProgramReader& Reader,
	const FString& Text,
	FVerseCodeModelClass& Class,
	Private::FRefusalReasons& OutReasons)
{
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet = Private::ParseVerseText(Text, OutReasons);
	const Verse::Vst::Node* Payload = Snippet.IsSet() ? Private::GetFilePayloadVst(*(*Snippet), OutReasons) : nullptr;
	const Verse::Vst::Macro* ClassMacro = Payload != nullptr ? GetClassMacroVst(*Payload) : nullptr;
	if (ClassMacro == nullptr)
	{
		OutReasons.Add(TEXT("The text is not a class."));
		return false;
	}

	FModelBuilder::SetClassKind(Class, GetClassMacroKind(*ClassMacro));

	FVerseCodeModelEffectSet Effects;
	const Verse::Vst::Node& KeywordVst = *ClassMacro->GetChildren()[0];
	for (int32 Index = 0; Index < static_cast<int32>(EVerseCodeModelEffect::Count); ++Index)
	{
		const EVerseCodeModelEffect Effect = static_cast<EVerseCodeModelEffect>(Index);
		if (KeywordVst.GetAux().IsValid() && Private::FindIdentifierVst(*KeywordVst.GetAux(), LexToString(Effect)) != nullptr)
		{
			Effects.Add(Effect);
		}
	}
	if (const FVerseCodeModelResult Stated = Class.SetEffects(Effects); !Stated)
	{
		OutReasons.Add(FString::Printf(TEXT("The imported class states effects a class may not, so nothing of it was imported: %s"), *Stated.Reason.ToString()));
		return false;
	}

	TArray<FString> UsingModulePaths;
	CollectUsingModulePaths(*(*Snippet), UsingModulePaths);

	return AddMembersFromClass(Reader, *ClassMacro, UsingModulePaths, Class, OutReasons);
}

} // namespace UE::VerseCodeModel
