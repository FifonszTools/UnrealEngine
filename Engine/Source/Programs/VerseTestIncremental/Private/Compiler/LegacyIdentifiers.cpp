// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/LegacyIdentifiers.h"

#include "Compiler/BuildQueries.h"
#include "Compiler/IdentifierQueries.h"
#include "Compiler/LegacyBuild.h"
#include "Compiler/Legacy/Diagnostics/Diagnostics.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SemanticAnalyzer/Desugarer.h"
#include "Compiler/Legacy/Semantics/Attributable.h"
#include "Compiler/Legacy/Semantics/ClassKind.h"
#include "Compiler/Legacy/Semantics/DataDefinition.h"
#include "Compiler/Legacy/Semantics/Definition.h"
#include "Compiler/Legacy/Semantics/Expression.h"
#include "Compiler/Legacy/Semantics/ModuleAlias.h"
#include "Compiler/Legacy/Semantics/ScopedAccessLevelType.h"
#include "Compiler/Legacy/Semantics/SemanticClass.h"
#include "Compiler/Legacy/Semantics/SemanticEnumeration.h"
#include "Compiler/Legacy/Semantics/SemanticUnion.h"
#include "Compiler/Legacy/Semantics/SemanticFunction.h"
#include "Compiler/Legacy/Semantics/SemanticProgram.h"
#include "Compiler/Legacy/Semantics/SemanticScope.h"
#include "Compiler/Legacy/Semantics/SemanticTypes.h"
#include "Compiler/Legacy/Semantics/SemanticUnion.h"
#include "Compiler/Legacy/Semantics/TypeAlias.h"
#include "Compiler/Legacy/Semantics/TypeVariable.h"
#include "Compiler/Legacy/Syntax/VstNode.h"

#include "HAL/IConsoleManager.h"
#include "uLang/Common/Text/Symbol.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"
#include "uLang/Common/Text/VerseStringEscaping.h"

#include <cstring>

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

uLang::CUTF8String GetSnippetFileName(const uLang::CUTF8String& SnippetPath)
{
	const char* Begin = SnippetPath.AsCString();
	const char* Name = Begin;
	for (const char* Char = Begin; *Char != '\0'; ++Char)
	{
		if (*Char == '/' || *Char == '\\')
		{
			Name = Char + 1;
		}
	}
	return uLang::CUTF8String(Name);
}

namespace
{
namespace Vst = VerseLegacy::Verse::Vst;

// Of an identifier the analyzer left as the desugarer made it, or left no node of
const char* const GUnresolved = "unresolved";

// A definition's node with `var` and `live` taken off, and then the callee of a function's
const VerseLegacy::CExpressionBase* GetDefinedName(const VerseLegacy::CExpressionBase* Element)
{
	while (Element != nullptr && (Element->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Var || Element->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Live))
	{
		Element = static_cast<const VerseLegacy::CExprUnaryOp&>(*Element).Operand().Get();
	}
	if (Element != nullptr && Element->GetNodeType() == VerseLegacy::EAstNodeType::Invoke_Invocation)
	{
		Element = static_cast<const VerseLegacy::CExprInvocation&>(*Element).GetCallee().Get();
	}
	return Element;
}

bool IsDefinitionNode(VerseLegacy::EAstNodeType NodeType)
{
	return NodeType == VerseLegacy::EAstNodeType::Definition
		|| NodeType == VerseLegacy::EAstNodeType::Definition_Data
		|| NodeType == VerseLegacy::EAstNodeType::Definition_IterationPair
		|| NodeType == VerseLegacy::EAstNodeType::Definition_Function
		|| NodeType == VerseLegacy::EAstNodeType::Definition_TypeAlias;
}

// The Vst node of the name that defines Definition: its node is the macro of a class, enumeration, `module{}` or `scoped{}`,
// the definition of a module alias, and the variant of a union. Null of a module, which has parts and no one place, and of what the compiler defines.
const Vst::Node* FindDefinedNameVst(const VerseLegacy::CDefinition& Definition)
{
	if (Definition.GetKind() == VerseLegacy::CDefinition::EKind::Module)
	{
		return nullptr;
	}

	const VerseLegacy::CExpressionBase* AstNode = Definition.GetAstNode();
	if (AstNode == nullptr)
	{
		return nullptr;
	}
	if (AstNode->GetNodeType() == VerseLegacy::EAstNodeType::Definition_IterationPair)
	{
		// The key or the value of `Key -> Value : Domain`: the side of the arrow that is its identifier
		const VerseLegacy::CExprIterationPairDefinition& Pair = static_cast<const VerseLegacy::CExprIterationPairDefinition&>(*AstNode);
		const VerseLegacy::CExprArrow& Arrow = static_cast<const VerseLegacy::CExprArrow&>(*Pair.Element());
		return (Pair._KeyDefinition.Get() == &Definition ? Arrow.Domain() : Arrow.Range())->GetMappedVstNode();
	}
	if (IsDefinitionNode(AstNode->GetNodeType()))
	{
		const VerseLegacy::CExprDefinition& DefinitionNode = static_cast<const VerseLegacy::CExprDefinition&>(*AstNode);
		if (!DefinitionNode.Element() && DefinitionNode.ValueDomain())
		{
			// A binding of the pattern of an arm of a `case`, `u.A(Name : type)`, whose definition is made with its type and
			// no name: the left side of what the type is the right side of, the nearest `:` around where the type is mapped
			const Vst::Node* TypeSpecNode = DefinitionNode.ValueDomain()->GetMappedVstNode();
			while (TypeSpecNode != nullptr && !TypeSpecNode->IsA<Vst::TypeSpec>())
			{
				TypeSpecNode = TypeSpecNode->GetParent();
			}
			return TypeSpecNode != nullptr && TypeSpecNode->IsA<Vst::TypeSpec>() && TypeSpecNode->As<Vst::TypeSpec>().HasLhs() ? TypeSpecNode->As<Vst::TypeSpec>().GetLhs().Get() : nullptr;
		}
		const VerseLegacy::CExpressionBase* Name = GetDefinedName(DefinitionNode.Element().Get());
		return Name != nullptr ? Name->GetMappedVstNode() : nullptr;
	}
	if (AstNode->GetNodeType() == VerseLegacy::EAstNodeType::Literal_Enum)
	{
		return AstNode->GetMappedVstNode();
	}
	if (AstNode->GetNodeType() == VerseLegacy::EAstNodeType::Definition_UnionVariant)
	{
		// The name of a variant, `Name : type`
		const Vst::Node* VariantNode = AstNode->GetMappedVstNode();
		return VariantNode != nullptr && VariantNode->IsA<Vst::TypeSpec>() && VariantNode->As<Vst::TypeSpec>().HasLhs() ? VariantNode->As<Vst::TypeSpec>().GetLhs().Get() : nullptr;
	}

	// The left side of the definition the macro is the value of, which is in a clause
	const Vst::Node* VstNode = AstNode->GetMappedVstNode();
	if (VstNode != nullptr && VstNode->IsA<Vst::Macro>())
	{
		VstNode = VstNode->GetParent();
		if (VstNode != nullptr && VstNode->IsA<Vst::Clause>())
		{
			VstNode = VstNode->GetParent();
		}
	}
	if (VstNode != nullptr && VstNode->IsA<Vst::Definition>())
	{
		return VstNode->As<Vst::Definition>().GetOperandLeft().Get();
	}
	return nullptr;
}

// As the identifier dump says a definition: "class (/p:)c@File.verse:3:1"
void AppendDefinition(uLang::CUTF8StringBuilder& Text, const VerseLegacy::CDefinition& Definition)
{
	Text.Append(VerseLegacy::DefinitionKindAsCString(Definition.GetKind()));
	Text.Append(' ');
	Text.Append(VerseLegacy::GetQualifiedNameString(Definition));
	if (const Vst::Node* Name = FindDefinedNameVst(Definition))
	{
		Text.AppendFormat("@%s:%d:%d", GetSnippetFileName(Name->GetSnippetPath()).AsCString(), Name->Whence().BeginRow() + 1, Name->Whence().BeginColumn() + 1);
	}
}

PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
struct FLegacyIdentifierWalk
{
	// Null while the Ast is as the desugarer made it: its lines are the places of the dump
	const VerseLegacy::CSemanticProgram* Program;

	// Of the snippet being walked
	TArray<FIdentifierLine>* Lines = nullptr;

	// As FLegacySnippetIdentifiers::Dropped of the snippet
	TArray<FLegacyDroppedAttribute>* Dropped = nullptr;

	// The package being walked
	const VerseLegacy::CAstPackage* AstPackage = nullptr;
	uint32 UploadedAtFNVersion = 0;

	// As AreVerseUnionsGloballyEnabled of the legacy analyzer
	bool bEnableUnions = GetEnableUnionsVariable().GetBool();

	FMacroWords MacroWords = MakeMacroWords();

	// The definition an identifier's final node means, as QualifierOf reads it, `_Enumerator` of an enumerator and `_Variant`
	// of a variant of a union
	const VerseLegacy::CDefinition* GetDefinition(const VerseLegacy::CExpressionBase& Node) const
	{
		switch (Node.GetNodeType())
		{
		case VerseLegacy::EAstNodeType::Identifier_Function: return &static_cast<const VerseLegacy::CExprIdentifierFunction&>(Node)._Function;
		case VerseLegacy::EAstNodeType::Identifier_Enum: return static_cast<const VerseLegacy::CExprEnumerationType&>(Node).GetEnumeration(*Program);
		case VerseLegacy::EAstNodeType::Identifier_Union: return static_cast<const VerseLegacy::CExprUnionType&>(Node).GetUnion(*Program);
		case VerseLegacy::EAstNodeType::Identifier_Module: return static_cast<const VerseLegacy::CExprIdentifierModule&>(Node).GetModule(*Program);
		case VerseLegacy::EAstNodeType::Identifier_ModuleAlias: return &static_cast<const VerseLegacy::CExprIdentifierModuleAlias&>(Node)._ModuleAlias;
		case VerseLegacy::EAstNodeType::Identifier_Class: return static_cast<const VerseLegacy::CExprIdentifierClass&>(Node).GetClass(*Program);
		case VerseLegacy::EAstNodeType::Identifier_TypeAlias: return &static_cast<const VerseLegacy::CExprIdentifierTypeAlias&>(Node)._TypeAlias;
		case VerseLegacy::EAstNodeType::Identifier_Data: return &static_cast<const VerseLegacy::CExprIdentifierData&>(Node)._DataDefinition;
		case VerseLegacy::EAstNodeType::Identifier_TypeVariable: return &static_cast<const VerseLegacy::CExprIdentifierTypeVariable&>(Node)._TypeVariable;
		case VerseLegacy::EAstNodeType::Literal_Enum: return static_cast<const VerseLegacy::CExprEnumLiteral&>(Node)._Enumerator;
		case VerseLegacy::EAstNodeType::Literal_UnionVariant: return static_cast<const VerseLegacy::CExprUnionLiteral&>(Node)._Variant;
		case VerseLegacy::EAstNodeType::Definition_Data: return &*static_cast<const VerseLegacy::CExprDataDefinition&>(Node)._DataMember;
		default: return nullptr;
		}
	}

	// The name PrintAst gives the definition of a node that GetDefinition answers for
	static const char* GetDefinitionField(const VerseLegacy::CExpressionBase& Node)
	{
		switch (Node.GetNodeType())
		{
		case VerseLegacy::EAstNodeType::Identifier_Function: return "Function";
		case VerseLegacy::EAstNodeType::Identifier_Enum: return "Enumeration";
		case VerseLegacy::EAstNodeType::Identifier_Union: return "Union";
		case VerseLegacy::EAstNodeType::Identifier_Module: return "Module";
		case VerseLegacy::EAstNodeType::Identifier_ModuleAlias: return "ModuleAlias";
		case VerseLegacy::EAstNodeType::Identifier_Class: return "Class";
		case VerseLegacy::EAstNodeType::Identifier_TypeAlias: return "TypeAlias";
		case VerseLegacy::EAstNodeType::Identifier_Data: return "DataDefinition";
		case VerseLegacy::EAstNodeType::Identifier_TypeVariable: return "TypeVariable";
		case VerseLegacy::EAstNodeType::Literal_Enum: return "Enumerator";
		case VerseLegacy::EAstNodeType::Literal_UnionVariant: return "Variant";
		case VerseLegacy::EAstNodeType::Definition_Data: return "DataMember";
		default: return "Definition";
		}
	}

	uLang::CUTF8String GetResolution(const VerseLegacy::CExpressionBase& Node) const
	{
		uLang::CUTF8StringBuilder Text;
		if (const VerseLegacy::CDefinition* Definition = GetDefinition(Node))
		{
			AppendDefinition(Text, *Definition);
		}
		else if (Node.GetNodeType() == VerseLegacy::EAstNodeType::Identifier_OverloadedFunction)
		{
			Text.Append("overloads ");
			const char* Separator = "";
			for (const VerseLegacy::CFunction* Function : static_cast<const VerseLegacy::CExprIdentifierOverloadedFunction&>(Node)._FunctionOverloads)
			{
				Text.Append(Separator);
				AppendDefinition(Text, *Function);
				Separator = ", ";
			}
		}
		else if (Node.GetNodeType() == VerseLegacy::EAstNodeType::Error_)
		{
			Text.Append("error");
		}
		else
		{
			// Still as the desugarer made it, or a node that means no definition
			Text.Append(GUnresolved);
		}
		return Text.MoveToString();
	}

	void AddLine(const Vst::Node& VstIdentifier, uLang::CUTF8String Resolution)
	{
		FIdentifierLine& Line = Lines->AddDefaulted_GetRef();
		Line.Row = VstIdentifier.Whence().BeginRow() + 1;
		Line.Column = VstIdentifier.Whence().BeginColumn() + 1;
		// The identifier's symbol, which the desugarer cuts to what a symbol can be (VerifyAddSymbol, 3655)
		const uLang::CUTF8String& SourceText = VstIdentifier.As<Vst::Identifier>().GetSourceText();
		Line.Text = SourceText.ByteLen() > static_cast<int32>(uLang::CSymbolTable::MaxSymbolLength)
			? uLang::CUTF8String(SourceText.ToStringView().SubViewBegin(uLang::CSymbolTable::MaxSymbolLength - 1))
			: SourceText;
		Line.Resolution = MoveTemp(Resolution);
	}

	// A line for Node if it is what a Vst identifier became: an identifier node, or the error of one that means nothing.
	// Not an identifier the desugarer made, which has no Vst identifier of its own. Returns whether Node has a line.
	bool AddIdentifier(const VerseLegacy::CExpressionBase& Node)
	{
		if (Node.AsIdentifierBase() == nullptr && Node.GetNodeType() != VerseLegacy::EAstNodeType::Error_)
		{
			return false;
		}
		const Vst::Node* VstNode = Node.GetMappedVstNode();
		if (VstNode != nullptr && VstNode->IsA<Vst::Identifier>())
		{
			AddLine(*VstNode, GetResolution(Node));
			return true;
		}
		return false;
	}

	// The index of the line of the place VstNode among those from FirstLine on, added if it has none yet
	int32 FindOrAddPlace(const Vst::Node& VstNode, int32 FirstLine)
	{
		FIdentifierLine Place = MakeExpressionLine(VstNode);
		for (int32 Index = FirstLine; Index < Lines->Num(); ++Index)
		{
			const FIdentifierLine& Line = (*Lines)[Index];
			if (Line.Kind == Place.Kind && Line.Row == Place.Row && Line.Column == Place.Column && Line.Text == Place.Text)
			{
				return Index;
			}
		}
		return Lines->Add(MoveTemp(Place));
	}

	// "CExprNumber type Int(5..5) IntValue 5": the class of an analyzed node, its result type, its effects, and what its
	// class adds, by the names of VisitImmediates. bWithDefinition: also the definition it means, for one with no `ident` line.
	// Last "CanFail" of a node that can fail. True if a type of it is an instantiated type, dumped as the type it stands for.
	bool AppendAnalyzedNode(uLang::CUTF8StringBuilder& Text, const VerseLegacy::CExpressionBase& Node, bool bWithDefinition) const
	{
		Text.Append(VerseLegacy::GetAstNodeTypeInfo(Node.GetNodeType())._CppClassName);
		Text.Append(" type ");
		FTypeDump Dump;
		Dump.bFlowTypesAsChild = true;
		Dump.bInstantiatedTypesAsNormal = true;
		AppendTypeDump(Text, Node.GetResultType(*Program), Dump);
		bool bHasInstantiatedType = Dump.bHasInstantiatedType;

		const char* Separator = " effects ";
#define VISIT_EFFECT(Name) \
		if (Node.Effects[VerseLegacy::EEffect::Name]) \
		{ \
			Text.Append(Separator); \
			Text.Append(#Name); \
			Separator = ","; \
		}
		VERSE_ENUM_EFFECTS(VISIT_EFFECT)
#undef VISIT_EFFECT

		switch (Node.GetNodeType())
		{
		case VerseLegacy::EAstNodeType::Literal_Number:
		{
			const VerseLegacy::CExprNumber& Number = static_cast<const VerseLegacy::CExprNumber&>(Node);
			if (Number.IsFloat())
			{
				Text.AppendFormat(" FloatValue %.17g", Number.GetFloatValue());
			}
			else
			{
				Text.AppendFormat(" IntValue %lld", static_cast<long long>(Number.GetIntValue()));
			}
			break;
		}
		case VerseLegacy::EAstNodeType::Literal_Logic:
			Text.AppendFormat(" Value %s", static_cast<const VerseLegacy::CExprLogic&>(Node)._Value ? "true" : "false");
			break;
		case VerseLegacy::EAstNodeType::Invoke_ArchetypeInstantiation:
			if (static_cast<const VerseLegacy::CExprArchetypeInstantiation&>(Node)._bIsDynamicConcreteType)
			{
				Text.Append(" bIsDynamicConcreteType");
			}
			break;
		case VerseLegacy::EAstNodeType::Literal_Char:
			Text.AppendFormat(" CodePoint %u", static_cast<const VerseLegacy::CExprChar&>(Node)._CodePoint);
			break;
		case VerseLegacy::EAstNodeType::Literal_String:
			Text.AppendFormat(" String \"%s\"", uLang::VerseStringEscaping::EscapeString(static_cast<const VerseLegacy::CExprString&>(Node)._String).AsCString());
			break;
		case VerseLegacy::EAstNodeType::Literal_Path:
			Text.AppendFormat(" Path %s", static_cast<const VerseLegacy::CExprPath&>(Node)._Path.AsCString());
			break;
		case VerseLegacy::EAstNodeType::Invoke_Type:
		{
			const VerseLegacy::CExprInvokeType& InvokeType = static_cast<const VerseLegacy::CExprInvokeType&>(Node);
			Text.Append(" NegativeType ");
			FTypeDump NegativeDump;
			NegativeDump.bFlowTypesAsChild = true;
			NegativeDump.bInstantiatedTypesAsNormal = true;
			AppendTypeDump(Text, InvokeType._NegativeType, NegativeDump);
			bHasInstantiatedType |= NegativeDump.bHasInstantiatedType;
			Text.Append(InvokeType._bIsFallible ? " bIsFallible true" : " bIsFallible false");
			break;
		}
		case VerseLegacy::EAstNodeType::Invoke_TupleElement:
			Text.AppendFormat(" ElemIdx %lld", static_cast<long long>(static_cast<const VerseLegacy::CExprTupleElement&>(Node)._ElemIdx));
			break;
		case VerseLegacy::EAstNodeType::Invoke_Invocation:
		case VerseLegacy::EAstNodeType::Invoke_UnaryArithmetic:
		case VerseLegacy::EAstNodeType::Invoke_QueryValue:
		{
			// The classes that print what CExprInvocation has. Its other subclasses print their operator alone.
			const VerseLegacy::CExprInvocation& Invocation = static_cast<const VerseLegacy::CExprInvocation&>(Node);
			using EBracketingStyle = VerseLegacy::CExprInvocation::EBracketingStyle;
			Text.AppendFormat(" CallsiteBracketStyle %s", Invocation._CallsiteBracketStyle == EBracketingStyle::Parentheses ? "Parentheses"
				: Invocation._CallsiteBracketStyle == EBracketingStyle::SquareBrackets ? "SquareBrackets" : "Undefined");
			if (const VerseLegacy::CFunctionType* ResolvedCalleeType = Invocation.GetResolvedCalleeType())
			{
				Text.Append(" ResolvedCalleeType ");
				FTypeDump CalleeDump;
				CalleeDump.bFlowTypesAsChild = true;
				CalleeDump.bInstantiatedTypesAsNormal = true;
				AppendTypeDump(Text, ResolvedCalleeType, CalleeDump);
				bHasInstantiatedType |= CalleeDump.bHasInstantiatedType;
			}
			break;
		}
		case VerseLegacy::EAstNodeType::Invoke_BinaryArithmetic:
		{
			using EOp = VerseLegacy::CExprBinaryArithmetic::EOp;
			const EOp Op = static_cast<const VerseLegacy::CExprBinaryArithmetic&>(Node).Op();
			Text.AppendFormat(" Op %s", Op == EOp::Add ? "Add" : Op == EOp::Sub ? "Sub" : Op == EOp::Mul ? "Mul" : "Div");
			break;
		}
		case VerseLegacy::EAstNodeType::Invoke_Comparison:
			Text.AppendFormat(" Op %s", VerseLegacy::Verse::Vst::BinaryCompareOpAsCString(static_cast<const VerseLegacy::CExprComparison&>(Node).Op()));
			break;
		case VerseLegacy::EAstNodeType::Identifier_Function:
		{
			const VerseLegacy::CExprIdentifierFunction& Function = static_cast<const VerseLegacy::CExprIdentifierFunction&>(Node);
			Text.Append(Function._bSuperQualified ? " bSuperQualified true" : " bSuperQualified false");
			const char* TypeVariableSeparator = " InstantiatedTypeVariables (";
			for (const VerseLegacy::SInstantiatedTypeVariable& TypeVariable : Function._InstantiatedTypeVariables)
			{
				FTypeDump TypeVariableDump;
				TypeVariableDump.bFlowTypesAsChild = true;
				TypeVariableDump.bInstantiatedTypesAsNormal = true;
				Text.Append(TypeVariableSeparator);
				AppendTypeDump(Text, TypeVariable._NegativeType, TypeVariableDump);
				Text.Append(", ");
				AppendTypeDump(Text, TypeVariable._PositiveType, TypeVariableDump);
				Text.Append(")");
				bHasInstantiatedType |= TypeVariableDump.bHasInstantiatedType;
				TypeVariableSeparator = " (";
			}
			break;
		}
		case VerseLegacy::EAstNodeType::Assignment:
			Text.AppendFormat(" Op %s", VerseLegacy::Verse::Vst::AssignmentOpAsCString(static_cast<const VerseLegacy::CExprAssignment&>(Node).Op()));
			break;
		// Not CExprPointerToReference::_bWritable, which nothing reads but its result type: a reference whose negative type is
		// `false` where it is not writable
		default:
			break;
		}

		if (const VerseLegacy::CDefinition* Definition = bWithDefinition ? GetDefinition(Node) : nullptr)
		{
			Text.AppendFormat(" %s ", GetDefinitionField(Node));
			AppendDefinition(Text, *Definition);
		}

		if (Node.CanFail(AstPackage))
		{
			Text.Append(" CanFail");
		}
		return bHasInstantiatedType;
	}

	// The value of a data definition as the desugarer made it: a line per identifier, and one per place, a Vst node that a
	// node of the value is mapped to. FirstLine: where the lines of the value start; a place has one line however many nodes
	// are mapped to it. bGenerator: Node is a filter that says what an iteration goes over (ListIterationGenerators).
	void VisitValuePlaces(const VerseLegacy::CAstNode& Node, int32 FirstLine, bool bGenerator = false)
	{
		if (const Vst::Node* VstNode = Node.GetMappedVstNode())
		{
			if (Node.GetNodeType() == VerseLegacy::EAstNodeType::Identifier_Unresolved && VstNode->IsA<Vst::Identifier>())
			{
				AddLine(*VstNode, uLang::CUTF8String(GUnresolved));
			}
			(*Lines)[FindOrAddPlace(*VstNode, FirstLine)].Resolution = GUnresolved;

			// The right side of a definition under the value: the analyzer maps the node it applies the return type of a
			// function with to it (ValidateFunctionBody)
			if (Node.GetNodeType() == VerseLegacy::EAstNodeType::Definition && VstNode->IsA<Vst::Definition>())
			{
				(*Lines)[FindOrAddPlace(*VstNode->As<Vst::Definition>().GetOperandRight(), FirstLine)].Resolution = GUnresolved;
			}
		}

		// The value domain of a definition under the value is in type position: its identifiers, and no place. What an
		// iteration goes over is a value.
		const VerseLegacy::CExpressionBase* ValueDomain = !bGenerator && Node.GetNodeType() == VerseLegacy::EAstNodeType::Definition
			? static_cast<const VerseLegacy::CExprDefinition&>(Node).ValueDomain().Get()
			: nullptr;
		TArray<const VerseLegacy::CAstNode*, TInlineAllocator<4>> Generators;
		if (Node.GetNodeType() == VerseLegacy::EAstNodeType::MacroCall)
		{
			ListIterationGenerators(static_cast<const VerseLegacy::CExprMacroCall&>(Node), Generators);
		}
		Node.VisitChildrenLambda([this, FirstLine, ValueDomain, &Generators](const VerseLegacy::SAstVisitor&, const VerseLegacy::CAstNode& Child)
		{
			if (&Child == ValueDomain)
			{
				VisitType(Child);
			}
			else
			{
				VisitValuePlaces(Child, FirstLine, Generators.Contains(&Child));
			}
		});
	}

	// The filters of MacroCall, as the desugarer made it, that say what an iteration goes over, `X : Domain` and
	// `Key -> Value : Domain`, where it is a `for` or a `first` as AnalyzeMacroCall_For and AnalyzeMacroCall_First come to
	// their filters (LSA:18690-18735): those of the first of two clauses, and of one clause those
	// DesugarBraceIterationForm leaves as they are (LSA:18595-18688). The dump of the queries has the same.
	void ListIterationGenerators(const VerseLegacy::CExprMacroCall& MacroCall, TArray<const VerseLegacy::CAstNode*, TInlineAllocator<4>>& OutGenerators) const
	{
		const int32 NumClauses = MacroCall.Clauses().Num();
		if (!MacroCall.Name().IsValid() || !IsMacroWord(*MacroCall.Name()) || NumClauses < 1 || NumClauses > 2
			|| !(IsUnresolvedIdentifier(*MacroCall.Name(), VerseLegacy::EReservedSymbol::For) || IsUnresolvedIdentifier(*MacroCall.Name(), VerseLegacy::EReservedSymbol::First)))
		{
			return;
		}

		const VerseLegacy::CExprMacroCall::CClause& Clause = MacroCall.Clauses()[0];
		const bool bMakeTuple = Clause.Exprs().Num() > 1 && Clause.Form() == Vst::Clause::EForm::NoSemicolonOrNewline;
		for (int32 Index = 0; Index < Clause.Exprs().Num(); ++Index)
		{
			const VerseLegacy::CExpressionBase* Filter = Clause.Exprs()[Index].Get();
			if (Filter == nullptr || Filter->GetNodeType() != VerseLegacy::EAstNodeType::Definition)
			{
				continue;
			}

			// As IsRangeIterator (LSA:18742-18746)
			const VerseLegacy::CExprDefinition& Definition = static_cast<const VerseLegacy::CExprDefinition&>(*Filter);
			const VerseLegacy::CExpressionBase* Element = Definition.Element().Get();
			const bool bArrow = Element != nullptr && Element->GetNodeType() == VerseLegacy::EAstNodeType::Invoke_Arrow;
			if (Definition.Value() || !Definition.ValueDomain() || Element == nullptr || !(bArrow || Element->GetNodeType() == VerseLegacy::EAstNodeType::Identifier_Unresolved))
			{
				continue;
			}

			// Of one clause the last, or each between commas, is the value of a name where it is no definition of an
			// identifier or of an arrow to one
			const bool bBody = NumClauses == 1 && (bMakeTuple || Index == Clause.Exprs().Num() - 1);
			if (!bBody || !bArrow || static_cast<const VerseLegacy::CExprArrow&>(*Element).Range()->GetNodeType() == VerseLegacy::EAstNodeType::Identifier_Unresolved)
			{
				OutGenerators.Add(Filter);
			}
		}
	}

	// The code block of the filters of Node where it is an iteration, as AnalyzeAnyIterated made it. Else null.
	static const VerseLegacy::CAstNode* GetIterationFilters(const VerseLegacy::CAstNode& Node)
	{
		switch (Node.GetNodeType())
		{
		case VerseLegacy::EAstNodeType::Flow_Iteration:
		case VerseLegacy::EAstNodeType::Flow_First:
		case VerseLegacy::EAstNodeType::Concurrent_SyncIterated:
		case VerseLegacy::EAstNodeType::Concurrent_RushIterated:
		case VerseLegacy::EAstNodeType::Concurrent_RaceIterated:
			return static_cast<const VerseLegacy::CExprIteration&>(Node)._Filters.Get();
		default:
			return nullptr;
		}
	}

	// Whether Node, a filter of an iteration, is what the analyzer left of one that says what the iteration goes over
	// (LSA:18834-18976): the definition of its variable, with the identifier of it on its left, that of its key and value, or
	// the definition as it was, with an arrow on its left
	static bool IsAnalyzedIterationGenerator(const VerseLegacy::CAstNode& Node)
	{
		if (!IsDefinitionNode(Node.GetNodeType()))
		{
			return false;
		}
		const VerseLegacy::CExprDefinition& Definition = static_cast<const VerseLegacy::CExprDefinition&>(Node);
		if (Definition.Value() || !Definition.ValueDomain() || !Definition.Element())
		{
			return false;
		}
		const VerseLegacy::EAstNodeType ElementType = Definition.Element()->GetNodeType();
		return (Node.GetNodeType() == VerseLegacy::EAstNodeType::Definition_Data && ElementType == VerseLegacy::EAstNodeType::Identifier_Data)
			|| Node.GetNodeType() == VerseLegacy::EAstNodeType::Definition_IterationPair
			|| (Node.GetNodeType() == VerseLegacy::EAstNodeType::Definition && ElementType == VerseLegacy::EAstNodeType::Invoke_Arrow);
	}

	// The Vst node of the value domain of the definition that Node, an error that kept what the definition had under it, was
	// made of (LSA:20934-20938, 21299-21306). Null of any other node.
	static const Vst::Node* GetErrorValueDomainVst(const VerseLegacy::CAstNode& Node)
	{
		if (Node.GetNodeType() != VerseLegacy::EAstNodeType::Error_)
		{
			return nullptr;
		}
		const Vst::Node* VstNode = Node.GetMappedVstNode();
		if (VstNode != nullptr && VstNode->IsA<Vst::Definition>())
		{
			VstNode = VstNode->As<Vst::Definition>().GetOperandLeft().Get();
		}
		return VstNode != nullptr && VstNode->IsA<Vst::TypeSpec>() && VstNode->GetChildCount() > 0 ? VstNode->As<Vst::TypeSpec>().GetRhs().Get() : nullptr;
	}

	// The nodes under Node, an analyzed node, in their order: what VisitChildren visits, and of a CExprUpon or a CExprWhen,
	// of which it visits nothing, the expressions of the first clause and then those of the second
	template <typename FunctionType>
	static void VisitAnalyzedChildren(const VerseLegacy::CAstNode& Node, FunctionType&& Function)
	{
		Node.VisitChildrenLambda([&Function](const VerseLegacy::SAstVisitor&, const VerseLegacy::CAstNode& Child)
		{
			Function(Child);
		});
		if (Node.GetNodeType() == VerseLegacy::EAstNodeType::Concurrent_Upon || Node.GetNodeType() == VerseLegacy::EAstNodeType::Concurrent_When)
		{
			const VerseLegacy::CExprBinaryAwaitOp& BinaryAwait = static_cast<const VerseLegacy::CExprBinaryAwaitOp&>(Node);
			for (const uLang::TSRef<VerseLegacy::CExpressionBase>& DomainExpr : BinaryAwait.GetDomainExprs())
			{
				Function(*DomainExpr);
			}
			for (const uLang::TSRef<VerseLegacy::CExpressionBase>& RangeExpr : BinaryAwait.GetRangeExprs())
			{
				Function(*RangeExpr);
			}
		}
	}

	// The Vst node Node is mapped to, or that of the first node under it that is mapped to one. Null if none is.
	static const Vst::Node* GetFirstMappedVstNode(const VerseLegacy::CAstNode& Node)
	{
		const Vst::Node* VstNode = Node.GetMappedVstNode();
		VisitAnalyzedChildren(Node, [&VstNode](const VerseLegacy::CAstNode& Child)
		{
			VstNode = VstNode != nullptr ? VstNode : GetFirstMappedVstNode(Child);
		});
		return VstNode;
	}

	// Whether VstNode is Ancestor or under it
	static bool IsAtOrUnder(const Vst::Node* VstNode, const Vst::Node* Ancestor)
	{
		for (; VstNode != nullptr; VstNode = VstNode->GetParent())
		{
			if (VstNode == Ancestor)
			{
				return true;
			}
		}
		return false;
	}

	// A node of an analyzed value
	struct FValueNode
	{
		const VerseLegacy::CAstNode* Node;

		// How far under the value
		int32 Depth;

		// The Vst node of the line the node is in
		const Vst::Node* Place;

		// At or under the value domain of a data definition
		bool bValueDomain = false;
	};

	// Whether ValueDomain, the analyzed value domain of a data definition, evaluates to a type: its type is a type of types.
	// One that does not, as a function, a number or an error, is listed as a value.
	bool IsTypeValueDomain(const VerseLegacy::CAstNode& ValueDomain) const
	{
		const VerseLegacy::CExpressionBase* Expression = ValueDomain.AsExpression();
		const VerseLegacy::CTypeBase* Type = Expression != nullptr ? Expression->GetResultType(*Program) : nullptr;
		return Type != nullptr && Type->GetNormalType().IsA<VerseLegacy::CTypeType>();
	}

	// Whether Node is a macro call the analyzer took the name or an expression of a clause of, for the node it made of it,
	// and that a node of the tree still has: its children are not visited
	static bool IsTakenMacroCall(const VerseLegacy::CAstNode& Node)
	{
		if (Node.GetNodeType() != VerseLegacy::EAstNodeType::MacroCall)
		{
			return false;
		}
		const VerseLegacy::CExprMacroCall& MacroCall = static_cast<const VerseLegacy::CExprMacroCall&>(Node);
		if (!MacroCall.Name().IsValid())
		{
			return true;
		}
		for (const VerseLegacy::CExprMacroCall::CClause& Clause : MacroCall.Clauses())
		{
			for (const uLang::TSRef<VerseLegacy::CExpressionBase>& Expr : Clause.Exprs())
			{
				if (!Expr.IsValid())
				{
					return true;
				}
			}
		}
		return false;
	}

	// Node and the nodes under it in pre-order, each with its own Vst node as its place, or that of the first node under it
	// that has one. Returns Node's place. Not the value domain of a definition, which is in type position: OutTypes has it,
	// unless the definition is an error, which leaves the value domain as the desugarer made it, or it is that of a data
	// definition and evaluates to no type (IsTypeValueDomain), which is listed. What an iteration goes over is a value.
	// Filters: the code block of the filters of an iteration, where Node is it or a filter of it.
	const Vst::Node* ListValueNodes(const VerseLegacy::CAstNode& Node, int32 Depth, TArray<FValueNode>& OutNodes, TArray<const VerseLegacy::CAstNode*>& OutTypes,
		const VerseLegacy::CAstNode* Filters = nullptr, bool bValueDomain = false) const
	{
		const int32 Index = OutNodes.Add(FValueNode{&Node, Depth, Node.GetMappedVstNode(), bValueDomain});
		const Vst::Node* Place = OutNodes[Index].Place;
		if (IsTakenMacroCall(Node))
		{
			return Place;
		}
		const bool bGenerator = Filters != nullptr && &Node != Filters && IsAnalyzedIterationGenerator(Node);
		const VerseLegacy::CExpressionBase* ValueDomain = !bGenerator && IsDefinitionNode(Node.GetNodeType()) ? static_cast<const VerseLegacy::CExprDefinition&>(Node).ValueDomain().Get() : nullptr;
		const Vst::Node* ErrorValueDomainVst = GetErrorValueDomainVst(Node);
		const VerseLegacy::CAstNode* NodeFilters = GetIterationFilters(Node);
		VisitAnalyzedChildren(Node, [this, Depth, ValueDomain, ErrorValueDomainVst, &Node, Filters, NodeFilters, bValueDomain, &OutNodes, &OutTypes, &Place](const VerseLegacy::CAstNode& Child)
		{
			if (&Child == ValueDomain)
			{
				if (Node.GetNodeType() != VerseLegacy::EAstNodeType::Definition_Data || IsTypeValueDomain(Child))
				{
					OutTypes.Add(&Child);
					return;
				}
				const Vst::Node* ChildPlace = ListValueNodes(Child, Depth + 1, OutNodes, OutTypes, nullptr, true);
				Place = Place != nullptr ? Place : ChildPlace;
				return;
			}
			if (ErrorValueDomainVst != nullptr && IsAtOrUnder(GetFirstMappedVstNode(Child), ErrorValueDomainVst))
			{
				// The value domain, a name or a type former or call, whose nodes are mapped to what is under the right side
				return;
			}
			const VerseLegacy::CAstNode* ChildFilters = &Child == NodeFilters ? NodeFilters : &Node == Filters ? Filters : nullptr;
			const Vst::Node* ChildPlace = ListValueNodes(Child, Depth + 1, OutNodes, OutTypes, ChildFilters, bValueDomain);
			Place = Place != nullptr ? Place : ChildPlace;
		});
		OutNodes[Index].Place = Place;
		return Place;
	}

	// The value of a data definition. As the desugarer made it, its places. Analyzed: at each place the nodes that are there,
	// in pre-order, and at each identifier what it means. A node is at its own Vst node, one with none where the first node
	// under it that has one is, and one with none under it either where the nearest node above it is. DefinitionVst: where
	// the definition is, the node above the value.
	// Between two nodes of a line is how the second is under the first in the tree: " > " a level down, " >> " two, " , " at
	// the same depth, " ^ " a level up.
	// RootPlace: a place the analyzer maps a node it makes around the value to that no node of the desugarer has, or null.
	void VisitDataValue(const VerseLegacy::CExpressionBase& Value, const Vst::Node* DefinitionVst, const Vst::Node* RootPlace = nullptr)
	{
		const int32 FirstLine = Lines->Num();
		if (Program == nullptr)
		{
			VisitValuePlaces(Value, FirstLine);
			if (RootPlace != nullptr)
			{
				(*Lines)[FindOrAddPlace(*RootPlace, FirstLine)].Resolution = GUnresolved;
			}
			return;
		}

		TArray<FValueNode> Nodes;
		TArray<const VerseLegacy::CAstNode*> Types;
		ListValueNodes(Value, 0, Nodes, Types);
		for (const VerseLegacy::CAstNode* Type : Types)
		{
			VisitType(*Type);
		}

		TArray<const Vst::Node*> PlaceAtDepth;
		TMap<int32, int32> LastDepthOfLine;
		TSet<int32> AnalyzedLines;
		for (FValueNode& ValueNode : Nodes)
		{
			// The queries have a place of a value domain where their analysis kept its nodes
			const bool bMayBeNoPlace = ValueNode.bValueDomain && ValueNode.Place != nullptr;
			if (ValueNode.Place == nullptr)
			{
				ValueNode.Place = ValueNode.Depth > 0 ? PlaceAtDepth[ValueNode.Depth - 1] : DefinitionVst;
			}
			PlaceAtDepth.SetNum(ValueNode.Depth + 1, EAllowShrinking::No);
			PlaceAtDepth[ValueNode.Depth] = ValueNode.Place;

			const VerseLegacy::CExpressionBase* Expression = ValueNode.Node->AsExpression();
			if (Expression == nullptr || ValueNode.Place == nullptr)
			{
				continue;
			}

			const bool bHasIdentifierLine = AddIdentifier(*Expression);
			const int32 LineIndex = FindOrAddPlace(*ValueNode.Place, FirstLine);
			(*Lines)[LineIndex].bMayBeNoUse |= bMayBeNoPlace;
			uLang::CUTF8StringBuilder Chain;
			Chain.Append((*Lines)[LineIndex].Resolution.ToStringView());
			if (const int32* LastDepth = LastDepthOfLine.Find(LineIndex))
			{
				const int32 Down = ValueNode.Depth - *LastDepth;
				Chain.Append(' ');
				for (int32 Level = 0; Level < FMath::Max(FMath::Abs(Down), 1); ++Level)
				{
					Chain.Append(Down > 0 ? '>' : Down < 0 ? '^' : ',');
				}
				Chain.Append(' ');
			}
			(*Lines)[LineIndex].bInstantiatedType |= AppendAnalyzedNode(Chain, *Expression, !bHasIdentifierLine);
			(*Lines)[LineIndex].Resolution = Chain.MoveToString();
			LastDepthOfLine.Add(LineIndex, ValueNode.Depth);

			// A node's type is null because the analyzer did not analyze it: it set no result type on it, and the node has none
			if (Expression->IsAnalyzed() || Expression->GetResultType(*Program) != nullptr)
			{
				AnalyzedLines.Add(LineIndex);
			}
		}

		// A place the analyzer analyzed no node of is unresolved, as the query side has a place with no analyzed node
		for (const TPair<int32, int32>& Line : LastDepthOfLine)
		{
			if (!AnalyzedLines.Contains(Line.Key))
			{
				(*Lines)[Line.Key].Resolution = GUnresolved;
			}
		}
	}

	// The body of a function, as the value of a data definition. The right side of the definition is a place: the analyzer
	// maps the node it applies the return type with to it (ValidateFunctionBody).
	void VisitFunctionBody(const VerseLegacy::CExpressionBase& Body, const Vst::Node* DefinitionVst)
	{
		const Vst::Node* RightVst = DefinitionVst != nullptr && DefinitionVst->IsA<Vst::Definition>() ? DefinitionVst->As<Vst::Definition>().GetOperandRight().Get() : nullptr;
		VisitDataValue(Body, DefinitionVst, RightVst);
	}

	// Whether the value of a function with no return type is its body: none of the forms VisitValue has a case for
	static bool IsBodyValue(const VerseLegacy::CExpressionBase& Value)
	{
		switch (Value.GetNodeType())
		{
		case VerseLegacy::EAstNodeType::Definition_Class:
		case VerseLegacy::EAstNodeType::Definition_Module:
		case VerseLegacy::EAstNodeType::Definition_Enum:
		case VerseLegacy::EAstNodeType::Definition_Union:
		case VerseLegacy::EAstNodeType::Definition_ScopedAccessLevel:
			return false;
		case VerseLegacy::EAstNodeType::MacroCall:
			return !IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Struct) && !IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Class)
				&& !IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Interface) && !IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Module)
				&& !IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Enum) && !IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Scoped)
				&& !IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Union);
		case VerseLegacy::EAstNodeType::Invoke_Invocation:
		{
			const VerseLegacy::CExpressionBase* Callee = static_cast<const VerseLegacy::CExprInvocation&>(Value).GetCallee().Get();
			return Callee == nullptr || !IsUnresolvedIdentifier(*Callee, VerseLegacy::EReservedSymbol::Import);
		}
		case VerseLegacy::EAstNodeType::Error_:
		{
			// What the analyzer made of a macro of one of those names that is an error: the name as written
			const Vst::Node* VstNode = Value.GetMappedVstNode();
			if (VstNode == nullptr || !VstNode->IsA<Vst::Macro>() || !VstNode->As<Vst::Macro>().GetName()->IsA<Vst::Identifier>())
			{
				return true;
			}
			const uLang::CUTF8String& MacroName = VstNode->As<Vst::Macro>().GetName()->As<Vst::Identifier>().GetSourceText();
			for (const VerseLegacy::EReservedSymbol Symbol : {VerseLegacy::EReservedSymbol::Struct, VerseLegacy::EReservedSymbol::Class, VerseLegacy::EReservedSymbol::Interface,
					VerseLegacy::EReservedSymbol::Module, VerseLegacy::EReservedSymbol::Enum, VerseLegacy::EReservedSymbol::Scoped, VerseLegacy::EReservedSymbol::Union})
			{
				if (MacroName.ToStringView() == VerseLegacy::GetReservedSymbol(Symbol))
				{
					return false;
				}
			}
			return true;
		}
		default:
			return true;
		}
	}

	// Whether Element, the invocation a function definition defines, is one of the source: the name of a function the analyzer
	// adds to a class (the hook of a `var`, LSA:6073-6112) has no Vst node, and its body is not in the dump
	static bool IsSourceFunction(const VerseLegacy::CExpressionBase& Element)
	{
		const uLang::TSPtr<VerseLegacy::CExpressionBase>& Callee = static_cast<const VerseLegacy::CExprInvocation&>(Element).GetCallee();
		return !Callee || Callee->GetMappedVstNode() != nullptr;
	}

	// A parameter, the function of a `type{..}`, or the definition on either side of a `where`: its name is no use of a name,
	// and its value is not in the dump
	void VisitInnerDefinition(const VerseLegacy::CExprDefinition& Definition)
	{
		const VerseLegacy::CExpressionBase* Element = Definition.Element().Get();
		while (Element != nullptr && (Element->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Var || Element->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Live))
		{
			Element = static_cast<const VerseLegacy::CExprUnaryOp&>(*Element).Operand().Get();
		}
		if (Element != nullptr && Element->GetNodeType() == VerseLegacy::EAstNodeType::Invoke_Invocation)
		{
			VisitParams(*static_cast<const VerseLegacy::CExprInvocation&>(*Element).GetArgument());
		}
		if (Definition.ValueDomain())
		{
			VisitType(*Definition.ValueDomain());
		}
	}

	// The left side, and of the `where` of a parameter the value domain of each definition on the right.
	// What is on the right of any other is a condition, a value.
	void VisitWhere(const VerseLegacy::CExprWhere& Where, bool bParameter)
	{
		if (Where.Lhs())
		{
			VisitParams(*Where.Lhs());
		}
		if (!bParameter)
		{
			return;
		}
		for (const VerseLegacy::CExpressionBase* Rhs : Where.Rhs())
		{
			if (Rhs != nullptr && IsDefinitionNode(Rhs->GetNodeType()))
			{
				VisitInnerDefinition(static_cast<const VerseLegacy::CExprDefinition&>(*Rhs));
			}
		}
	}

	// The parameters of a function
	void VisitParams(const VerseLegacy::CExpressionBase& Params)
	{
		if (Params.GetNodeType() == VerseLegacy::EAstNodeType::Invoke_MakeTuple)
		{
			for (const uLang::TSRef<VerseLegacy::CExpressionBase>& SubExpr : static_cast<const VerseLegacy::CExprMakeTuple&>(Params).GetSubExprs())
			{
				VisitParams(*SubExpr);
			}
		}
		else if (IsDefinitionNode(Params.GetNodeType()))
		{
			VisitInnerDefinition(static_cast<const VerseLegacy::CExprDefinition&>(Params));
		}
		else if (Params.GetNodeType() == VerseLegacy::EAstNodeType::Definition_Where)
		{
			VisitWhere(static_cast<const VerseLegacy::CExprWhere&>(Params), true);
		}
	}

	// Every identifier of an expression in type position, with those on the left of its dots
	void VisitType(const VerseLegacy::CAstNode& Node)
	{
		const VerseLegacy::EAstNodeType NodeType = Node.GetNodeType();
		if (IsDefinitionNode(NodeType))
		{
			VisitInnerDefinition(static_cast<const VerseLegacy::CExprDefinition&>(Node));
			return;
		}
		if (NodeType == VerseLegacy::EAstNodeType::Definition_Where)
		{
			VisitWhere(static_cast<const VerseLegacy::CExprWhere&>(Node), false);
			return;
		}
		if (NodeType == VerseLegacy::EAstNodeType::MacroCall)
		{
			// The name is looked up unless it is a built-in macro
			const VerseLegacy::CExprMacroCall& MacroCall = static_cast<const VerseLegacy::CExprMacroCall&>(Node);
			if (!IsMacroWord(*MacroCall.Name()))
			{
				VisitType(*MacroCall.Name());
			}
			for (const VerseLegacy::CExprMacroCall::CClause& Clause : MacroCall.Clauses())
			{
				for (const uLang::TSRef<VerseLegacy::CExpressionBase>& Expr : Clause.Exprs())
				{
					VisitType(*Expr);
				}
			}
			return;
		}

		if (NodeType == VerseLegacy::EAstNodeType::Invoke_Invocation && Program == nullptr)
		{
			// The word of a type former is no use of a name: the analyzer keeps no node of it. Of those that are no reserved word
			// it keeps an identifier where a definition has the name.
			const VerseLegacy::CExprInvocation& Invocation = static_cast<const VerseLegacy::CExprInvocation&>(Node);
			const VerseLegacy::CExpressionBase* Callee = Invocation.GetCallee().Get();
			const bool bWord = Callee != nullptr
				&& (IsUnresolvedIdentifier(*Callee, VerseLegacy::EReservedSymbol::Tuple)
					|| IsUnresolvedIdentifier(*Callee, VerseLegacy::EReservedSymbol::Subtype)
					|| IsUnresolvedIdentifier(*Callee, VerseLegacy::EReservedSymbol::Generator));
			const bool bMaybeName = Callee != nullptr
				&& (IsUnresolvedIdentifier(*Callee, VerseLegacy::EReservedSymbol::CastableSubtype)
					|| IsUnresolvedIdentifier(*Callee, VerseLegacy::EReservedSymbol::ConcreteSubtype)
					|| IsUnresolvedIdentifier(*Callee, VerseLegacy::EReservedSymbol::CastableConcreteSubtype));
			if (bWord || bMaybeName)
			{
				const Vst::Node* CalleeVst = Callee->GetMappedVstNode();
				if (bMaybeName && CalleeVst != nullptr && CalleeVst->IsA<Vst::Identifier>())
				{
					AddLine(*CalleeVst, uLang::CUTF8String());
				}
				if (Invocation.GetArgument())
				{
					VisitType(*Invocation.GetArgument());
				}
				return;
			}
		}

		if (const VerseLegacy::CExpressionBase* Expression = Node.AsExpression())
		{
			AddIdentifier(*Expression);
		}
		Node.VisitChildrenLambda([this](const VerseLegacy::SAstVisitor&, const VerseLegacy::CAstNode& Child)
		{
			VisitType(Child);
		});
	}

	// As AnalyzeIdentifier takes the name of a macro call as a built-in macro, or has taken it
	bool IsMacroWord(const VerseLegacy::CExpressionBase& Name) const
	{
		if (Name.GetNodeType() == VerseLegacy::EAstNodeType::Identifier_BuiltInMacro)
		{
			return true;
		}
		if (Name.GetNodeType() != VerseLegacy::EAstNodeType::Identifier_Unresolved)
		{
			return false;
		}
		const VerseLegacy::CExprIdentifierUnresolved& Identifier = static_cast<const VerseLegacy::CExprIdentifierUnresolved&>(Name);
		return !Identifier.Context() && ::IsMacroWord(MacroWords, Identifier._Symbol.AsStringView(), UploadedAtFNVersion, bEnableUnions);
	}

	// The specifiers on Attributed that are identifiers, each with the node the analyzer left of it in Analyzed, the attributes of
	// the definition. A specifier the analyzer kept no node of is unresolved.
	// And the attributes on it that have arguments (IsAttributeWithArguments), as an archetype, `@c{..}` and `<c{..}>`, and a
	// call, `@f(..)`, each as the value of a data definition (VisitDataValue). Node: the node of Attributed, which has the
	// attributes the analyzer never analyzed; null where it has none of those. bDropped: the analyzer analyzed the attributes
	// and kept none, so one with arguments has no lines and is added to Dropped.
	void VisitSpecifiers(const Vst::Node* Attributed, TConstArrayView<const VerseLegacy::CAttributable*> Analyzed, const VerseLegacy::CAttributable* Node = nullptr, bool bDropped = false)
	{
		if (Attributed == nullptr || !Attributed->GetAux())
		{
			return;
		}
		for (const Vst::TNodeRef<Vst::Node>& Holder : Attributed->GetAux()->GetChildren())
		{
			if (!Holder->IsA<Vst::Clause>() || Holder->GetChildCount() != 1)
			{
				continue;
			}
			const Vst::Clause::EForm Form = Holder->As<Vst::Clause>().GetForm();
			const Vst::Node& Specifier = *Holder->GetChildren()[0];
			if (Form != Vst::Clause::EForm::IsAppendAttributeHolder && Form != Vst::Clause::EForm::IsPrependAttributeHolder)
			{
				continue;
			}
			const bool bArguments = IsAttributeWithArguments(Specifier);
			if (!bArguments && (!Specifier.IsA<Vst::Identifier>() || Form != Vst::Clause::EForm::IsAppendAttributeHolder))
			{
				continue;
			}

			const VerseLegacy::CExpressionBase* AnalyzedNode = nullptr;
			const auto FindIn = [&AnalyzedNode, &Specifier, bArguments](const VerseLegacy::CAttributable& Attributable)
			{
				for (const VerseLegacy::SAttribute& Attribute : Attributable._Attributes)
				{
					// One that is no name may be mapped to a node under the attribute
					const Vst::Node* AttributeVst = Attribute._Expression->GetMappedVstNode();
					if (AttributeVst == &Specifier || (bArguments && GetAttributeVst(AttributeVst) == &Specifier))
					{
						AnalyzedNode = Attribute._Expression.Get();
					}
				}
			};
			for (const VerseLegacy::CAttributable* Attributable : Analyzed)
			{
				FindIn(*Attributable);
			}
			if (bArguments)
			{
				if (bDropped)
				{
					const auto& Whence = Specifier.Whence();
					Dropped->Add(FLegacyDroppedAttribute{int32(Whence.BeginRow()) + 1, int32(Whence.BeginColumn()) + 1, int32(Whence.EndRow()) + 1, int32(Whence.EndColumn()) + 1});
					continue;
				}
				if (AnalyzedNode == nullptr && Node != nullptr)
				{
					FindIn(*Node);
				}
				// Not a built-in macro, as `scoped{..}`, whose modules are not in the dump
				const Vst::Node* Name = Specifier.IsA<Vst::Macro>() ? Specifier.As<Vst::Macro>().GetName().Get() : nullptr;
				const bool bMacroWord = Name != nullptr && Name->IsA<Vst::Identifier>()
					&& ::IsMacroWord(MacroWords, Name->As<Vst::Identifier>().GetSourceText().ToStringView(), UploadedAtFNVersion, bEnableUnions);
				if (AnalyzedNode != nullptr && !bMacroWord)
				{
					VisitDataValue(*AnalyzedNode, &Specifier);
				}
				continue;
			}
			AddLine(Specifier, AnalyzedNode != nullptr ? GetResolution(*AnalyzedNode) : uLang::CUTF8String(GUnresolved));
		}
	}

	// The specifiers of a definition: on its name, on its `var`, on the definition, and on the macro that is its value
	void VisitDefinitionSpecifiers(const VerseLegacy::CExpressionBase& Definition, const VerseLegacy::CExpressionBase* Element, const VerseLegacy::CExpressionBase* Value)
	{
		// Where the analyzer keeps the attributes it analyzed, per kind of definition
		TArray<const VerseLegacy::CAttributable*, TInlineAllocator<2>> Analyzed;
		switch (Definition.GetNodeType())
		{
		case VerseLegacy::EAstNodeType::Definition_Data:
			Analyzed.Add(&static_cast<const VerseLegacy::CExprDataDefinition&>(Definition)._DataMember->GetAttributes());
			break;
		case VerseLegacy::EAstNodeType::Definition_Function:
			Analyzed.Add(&static_cast<const VerseLegacy::CExprFunctionDefinition&>(Definition)._Function->GetAttributes());
			break;
		case VerseLegacy::EAstNodeType::Definition_TypeAlias:
			Analyzed.Add(&static_cast<const VerseLegacy::CExprTypeAliasDefinition&>(Definition)._TypeAlias->GetAttributes());
			break;
		case VerseLegacy::EAstNodeType::Definition_Import:
			Analyzed.Add(&static_cast<const VerseLegacy::CExprImport&>(Definition)._ModuleAlias->GetAttributes());
			break;
		default:
			break;
		}
		if (Value != nullptr)
		{
			switch (Value->GetNodeType())
			{
			case VerseLegacy::EAstNodeType::Definition_Class:
			{
				const VerseLegacy::CClass& Class = static_cast<const VerseLegacy::CExprClassDefinition&>(*Value)._Class;
				Analyzed.Add(&Class.GetAttributes());
				Analyzed.Add(&Class._EffectAttributable);
				break;
			}
			case VerseLegacy::EAstNodeType::Definition_Enum:
			{
				const VerseLegacy::CEnumeration& Enumeration = static_cast<const VerseLegacy::CExprEnumDefinition&>(*Value)._Enum;
				Analyzed.Add(&Enumeration.GetAttributes());
				Analyzed.Add(&Enumeration._EffectAttributable);
				break;
			}
			case VerseLegacy::EAstNodeType::Definition_Union:
			{
				const VerseLegacy::CUnion& Union = static_cast<const VerseLegacy::CExprUnionDefinition&>(*Value)._Union;
				Analyzed.Add(&Union.GetAttributes());
				Analyzed.Add(&Union._EffectAttributable);
				break;
			}
			case VerseLegacy::EAstNodeType::Definition_Module:
				if (const VerseLegacy::CModulePart* ModulePart = static_cast<const VerseLegacy::CExprModuleDefinition&>(*Value)._SemanticModule)
				{
					Analyzed.Add(&ModulePart->GetModule()->GetAttributes());
				}
				break;
			case VerseLegacy::EAstNodeType::Definition_ScopedAccessLevel:
				Analyzed.Add(&static_cast<const VerseLegacy::CExprScopedAccessLevelDefinition&>(*Value)._AccessLevelDefinition->GetAttributes());
				break;
			default:
				break;
			}
		}

		// The attributes of a `module{..}` definition after the first explicit one of its module are analyzed and dropped
		// (LSA:5275-5311): the module has none of them, and what the node has is no longer as it was written
		bool bDropped = false;
		if (Value != nullptr && Value->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Module)
		{
			const VerseLegacy::CModulePart* ModulePart = static_cast<const VerseLegacy::CExprModuleDefinition&>(*Value)._SemanticModule;
			bDropped = ModulePart != nullptr && ModulePart->GetModule()->GetAstNode() != Value;
		}

		const Vst::Node* DefinitionVst = Definition.GetMappedVstNode();
		VisitSpecifiers(DefinitionVst, Analyzed, &Definition, bDropped);

		// The name and the `var` around it
		const Vst::Node* NameVst = nullptr;
		const VerseLegacy::CAttributable* NameNode = nullptr;
		for (; Element != nullptr; Element = static_cast<const VerseLegacy::CExprUnaryOp&>(*Element).Operand().Get())
		{
			if (Element->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Var)
			{
				// The analyzer leaves those of a `var` on its node (AnalyzeDataDefinition, LSA:21889)
				Analyzed.Add(Element);
				VisitSpecifiers(Element->GetMappedVstNode(), Analyzed);
				Analyzed.Pop();
			}
			else if (Element->GetNodeType() != VerseLegacy::EAstNodeType::Definition_Live)
			{
				break;
			}
		}
		if (const VerseLegacy::CExpressionBase* Name = GetDefinedName(Element))
		{
			// What a definition of another form has there is no name
			if (Name->AsIdentifierBase() != nullptr)
			{
				NameVst = Name->GetMappedVstNode();
				NameNode = Name;
			}
		}
		else if (DefinitionVst != nullptr && DefinitionVst->IsA<Vst::Definition>())
		{
			// A module alias has no node of its name
			NameVst = DefinitionVst->As<Vst::Definition>().GetOperandLeft().Get();
		}
		VisitSpecifiers(NameVst, Analyzed, NameNode, bDropped);

		// The macro's name
		const Vst::Node* ValueVst = Value != nullptr ? Value->GetMappedVstNode() : nullptr;
		if (ValueVst != nullptr && ValueVst->IsA<Vst::Macro>() && IsSpecifiedMacro(*Value))
		{
			const VerseLegacy::CAttributable* MacroName = Value->GetNodeType() == VerseLegacy::EAstNodeType::MacroCall ? static_cast<const VerseLegacy::CExprMacroCall&>(*Value).Name().Get() : nullptr;
			VisitSpecifiers(ValueVst->As<Vst::Macro>().GetName().Get(), Analyzed, MacroName);
		}
	}

	// A class, struct, interface, enum, union or module macro, analyzed or not
	static bool IsSpecifiedMacro(const VerseLegacy::CExpressionBase& Value)
	{
		switch (Value.GetNodeType())
		{
		case VerseLegacy::EAstNodeType::Definition_Class:
		case VerseLegacy::EAstNodeType::Definition_Enum:
		case VerseLegacy::EAstNodeType::Definition_Union:
		case VerseLegacy::EAstNodeType::Definition_Module:
			return true;
		case VerseLegacy::EAstNodeType::MacroCall:
			return IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Class)
				|| IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Struct)
				|| IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Interface)
				|| IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Enum)
				|| IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Union)
				|| IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Module);
		default:
			return false;
		}
	}

	// As IsIdentifierSymbol of the analyzer, of the name of a macro call it left as it was
	static bool IsMacroNamed(const VerseLegacy::CExpressionBase& MacroCall, VerseLegacy::EReservedSymbol Symbol)
	{
		return IsUnresolvedIdentifier(*static_cast<const VerseLegacy::CExprMacroCall&>(MacroCall).Name(), Symbol);
	}

	static bool IsUnresolvedIdentifier(const VerseLegacy::CExpressionBase& Expression, VerseLegacy::EReservedSymbol Symbol)
	{
		if (Expression.GetNodeType() != VerseLegacy::EAstNodeType::Identifier_Unresolved)
		{
			return false;
		}
		const VerseLegacy::CExprIdentifierUnresolved& Identifier = static_cast<const VerseLegacy::CExprIdentifierUnresolved&>(Expression);
		return !Identifier.Context() && !Identifier.Qualifier() && Identifier._Symbol.AsStringView() == VerseLegacy::GetReservedSymbol(Symbol);
	}

	// A member of the body of a class, struct or interface: its specifiers, the signature of a function, the value domain of
	// any other
	void VisitClassMember(const VerseLegacy::CExpressionBase& Member)
	{
		if (!IsDefinitionNode(Member.GetNodeType()))
		{
			return;
		}
		const VerseLegacy::CExprDefinition& Definition = static_cast<const VerseLegacy::CExprDefinition&>(Member);
		VisitDefinitionSpecifiers(Definition, Definition.Element().Get(), nullptr);

		const VerseLegacy::CExpressionBase* Element = Definition.Element().Get();
		while (Element != nullptr && (Element->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Var || Element->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Live))
		{
			Element = static_cast<const VerseLegacy::CExprUnaryOp&>(*Element).Operand().Get();
		}
		const bool bFunction = Element != nullptr && Element->GetNodeType() == VerseLegacy::EAstNodeType::Invoke_Invocation;
		if (bFunction)
		{
			const VerseLegacy::CExprInvocation& Invocation = static_cast<const VerseLegacy::CExprInvocation&>(*Element);
			const VerseLegacy::CExprIdentifierBase* Callee = Invocation.GetCallee() ? Invocation.GetCallee()->AsIdentifierBase() : nullptr;
			if (Callee != nullptr && Callee->Context())
			{
				VisitParams(*Callee->Context());
			}
			VisitParams(*Invocation.GetArgument());
		}
		if (Definition.ValueDomain())
		{
			VisitType(*Definition.ValueDomain());
		}

		// The default of a data member, the body of a method
		if (!bFunction && Definition.Value())
		{
			VisitDataValue(*Definition.Value(), Definition.GetMappedVstNode());
		}
		else if (bFunction && Definition.Value() && IsSourceFunction(*Element) && (Definition.ValueDomain() || IsBodyValue(*Definition.Value())))
		{
			VisitFunctionBody(*Definition.Value(), Definition.GetMappedVstNode());
		}
	}

	// What the value of a definition with no value domain has in the dump. bFunction: the definition is a function, whose value
	// is its body unless it is a class. DefinitionVst: where the definition is.
	void VisitValue(const VerseLegacy::CExpressionBase& Value, bool bFunction, const Vst::Node* DefinitionVst)
	{
		switch (Value.GetNodeType())
		{
		case VerseLegacy::EAstNodeType::Definition_Class:
		{
			// The super types of a struct are never analyzed
			const VerseLegacy::CExprClassDefinition& ClassDefinition = static_cast<const VerseLegacy::CExprClassDefinition&>(Value);
			if (ClassDefinition._Class.GetClassKind() != VerseLegacy::EClassKind::Struct)
			{
				for (const uLang::TSRef<VerseLegacy::CExpressionBase>& SuperType : ClassDefinition.SuperTypes())
				{
					VisitType(*SuperType);
				}
			}
			for (const uLang::TSRef<VerseLegacy::CExpressionBase>& Member : ClassDefinition.Members())
			{
				VisitClassMember(*Member);
			}
			return;
		}
		case VerseLegacy::EAstNodeType::Definition_Module:
			for (const uLang::TSRef<VerseLegacy::CExpressionBase>& Member : static_cast<const VerseLegacy::CExprModuleDefinition&>(Value).Members())
			{
				VisitMember(*Member);
			}
			return;
		case VerseLegacy::EAstNodeType::Definition_Enum:
			// The specifiers of each enumerator, which keeps the attributes the analyzer analyzed (AnalyzeMacroCall_Enum)
			for (const uLang::TSRef<VerseLegacy::CExpressionBase>& Enumerator : static_cast<const VerseLegacy::CExprEnumDefinition&>(Value)._Members)
			{
				if (Enumerator->GetNodeType() == VerseLegacy::EAstNodeType::Literal_Enum)
				{
					const VerseLegacy::CAttributable* Analyzed = &static_cast<const VerseLegacy::CExprEnumLiteral&>(*Enumerator)._Enumerator->GetAttributes();
					VisitSpecifiers(Enumerator->GetMappedVstNode(), MakeArrayView(&Analyzed, 1), Enumerator.Get());
				}
			}
			return;
		case VerseLegacy::EAstNodeType::Definition_Union:
		case VerseLegacy::EAstNodeType::Definition_ScopedAccessLevel:
			return;
		case VerseLegacy::EAstNodeType::MacroCall:
		{
			// A macro the analyzer made no definition of
			const VerseLegacy::CExprMacroCall& MacroCall = static_cast<const VerseLegacy::CExprMacroCall&>(Value);
			const bool bStruct = IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Struct);
			if (bStruct || IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Class) || IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Interface))
			{
				if (!bStruct && MacroCall.Clauses().Num() == 2)
				{
					for (const uLang::TSRef<VerseLegacy::CExpressionBase>& SuperType : MacroCall.Clauses()[0].Exprs())
					{
						VisitType(*SuperType);
					}
				}
				if (MacroCall.Clauses().Num() > 0)
				{
					for (const uLang::TSRef<VerseLegacy::CExpressionBase>& Member : MacroCall.Clauses()[MacroCall.Clauses().Num() - 1].Exprs())
					{
						VisitClassMember(*Member);
					}
				}
				return;
			}
			if (IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Module))
			{
				if (MacroCall.Clauses().Num() == 1)
				{
					for (const uLang::TSRef<VerseLegacy::CExpressionBase>& Member : MacroCall.Clauses()[0].Exprs())
					{
						VisitMember(*Member);
					}
				}
				return;
			}
			if (IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Enum))
			{
				// An `enum` the analyzer made no enumeration of
				for (const VerseLegacy::CExprMacroCall::CClause& Clause : MacroCall.Clauses())
				{
					for (const uLang::TSRef<VerseLegacy::CExpressionBase>& Enumerator : Clause.Exprs())
					{
						if (Enumerator->GetNodeType() == VerseLegacy::EAstNodeType::Identifier_Unresolved)
						{
							VisitSpecifiers(Enumerator->GetMappedVstNode(), {}, Enumerator.Get());
						}
					}
				}
				return;
			}
			if (IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Scoped))
			{
				return;
			}
			break;
		}
		case VerseLegacy::EAstNodeType::Invoke_Invocation:
			if (const VerseLegacy::CExpressionBase* Callee = static_cast<const VerseLegacy::CExprInvocation&>(Value).GetCallee().Get())
			{
				// `import(..)` the analyzer made no module alias of
				if (IsUnresolvedIdentifier(*Callee, VerseLegacy::EReservedSymbol::Import))
				{
					return;
				}
			}
			break;
		default:
			break;
		}

		// A type alias, a `union` the analyzer made no union of, or the body of a function with no return type
		if (!bFunction || (Value.GetNodeType() == VerseLegacy::EAstNodeType::MacroCall && IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Union)))
		{
			VisitType(Value);
		}
		else if (IsBodyValue(Value))
		{
			VisitFunctionBody(Value, DefinitionVst);
		}
	}

	void VisitDefinition(const VerseLegacy::CExprDefinition& Definition)
	{
		VisitDefinitionSpecifiers(Definition, Definition.Element().Get(), Definition.Value().Get());

		const VerseLegacy::CExpressionBase* Element = Definition.Element().Get();
		while (Element != nullptr && (Element->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Var || Element->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Live))
		{
			Element = static_cast<const VerseLegacy::CExprUnaryOp&>(*Element).Operand().Get();
		}

		const bool bFunction = Element != nullptr && Element->GetNodeType() == VerseLegacy::EAstNodeType::Invoke_Invocation;
		if (bFunction)
		{
			// The context of an extension method is the first of the parameters once it is analyzed (TryAnalyzeDefinitionLhs)
			const VerseLegacy::CExprInvocation& Invocation = static_cast<const VerseLegacy::CExprInvocation&>(*Element);
			const VerseLegacy::CExprIdentifierBase* Callee = Invocation.GetCallee() ? Invocation.GetCallee()->AsIdentifierBase() : nullptr;
			if (Callee != nullptr && Callee->Context())
			{
				VisitParams(*Callee->Context());
			}
			VisitParams(*Invocation.GetArgument());
		}

		if (Definition.ValueDomain())
		{
			VisitType(*Definition.ValueDomain());
		}
		else if (Definition.Value())
		{
			VisitValue(*Definition.Value(), bFunction, Definition.GetMappedVstNode());
		}

		// The value of a data definition, the body of a function
		if (!bFunction && Definition.ValueDomain() && Definition.Value())
		{
			VisitDataValue(*Definition.Value(), Definition.GetMappedVstNode());
		}
		else if (Definition.ValueDomain() && Definition.Value())
		{
			VisitFunctionBody(*Definition.Value(), Definition.GetMappedVstNode());
		}
	}

	// The definitions written in the types of Definition, a member of a module, that are members of the module too: a type
	// alias and a type definition, each as a member. Its name is no use of a name where it is written (VisitInnerDefinition).
	void VisitDefinitionsInTypes(const VerseLegacy::CExprDefinition& Definition)
	{
		const VerseLegacy::CExpressionBase* Element = Definition.Element().Get();
		if (Element == nullptr || Element->GetNodeType() == VerseLegacy::EAstNodeType::Invoke_Invocation || Element->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Var
			|| Element->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Live)
		{
			return;
		}
		if (Definition.ValueDomain())
		{
			VisitDefinitionsInType(*Definition.ValueDomain());
		}
		else if (Definition.Value())
		{
			const VerseLegacy::CExpressionBase& Value = *Definition.Value();
			if (IsDefinitionNode(Value.GetNodeType()) && VerseLegacy::VerseFN::UploadedAtFNVersion::DisallowDefinitionAsTypeAliasValue(UploadedAtFNVersion))
			{
				// An error, and the definition is not analyzed
				return;
			}
			if (Value.GetNodeType() == VerseLegacy::EAstNodeType::Definition_Class)
			{
				const VerseLegacy::CExprClassDefinition& ClassDefinition = static_cast<const VerseLegacy::CExprClassDefinition&>(Value);
				if (ClassDefinition._Class.GetClassKind() != VerseLegacy::EClassKind::Struct)
				{
					for (const uLang::TSRef<VerseLegacy::CExpressionBase>& SuperType : ClassDefinition.SuperTypes())
					{
						VisitDefinitionsInType(*SuperType);
					}
				}
				return;
			}
			if (Value.GetNodeType() == VerseLegacy::EAstNodeType::MacroCall && (IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Class) || IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Interface)))
			{
				// As the desugarer made it
				const VerseLegacy::CExprMacroCall& MacroCall = static_cast<const VerseLegacy::CExprMacroCall&>(Value);
				if (MacroCall.Clauses().Num() == 2)
				{
					for (const uLang::TSRef<VerseLegacy::CExpressionBase>& SuperType : MacroCall.Clauses()[0].Exprs())
					{
						VisitDefinitionsInType(*SuperType);
					}
				}
				return;
			}
			VisitDefinitionsInType(Value);
		}
	}

	void VisitDefinitionsInType(const VerseLegacy::CAstNode& Node)
	{
		const VerseLegacy::EAstNodeType NodeType = Node.GetNodeType();
		if (NodeType == VerseLegacy::EAstNodeType::MacroCall || NodeType == VerseLegacy::EAstNodeType::Literal_Type || NodeType == VerseLegacy::EAstNodeType::Definition_Class
			|| NodeType == VerseLegacy::EAstNodeType::Definition_Enum || NodeType == VerseLegacy::EAstNodeType::Definition_Union || NodeType == VerseLegacy::EAstNodeType::Definition_Module
			|| NodeType == VerseLegacy::EAstNodeType::Definition_ScopedAccessLevel || NodeType == VerseLegacy::EAstNodeType::Flow_CodeBlock)
		{
			// A scope of its own, or a value. Data that is the name of a macro is a member too: its value, as the value
			// of a member; what is in its type is with the macro (VisitType).
			const VerseLegacy::EAstNodeType NameType = NodeType == VerseLegacy::EAstNodeType::MacroCall ? static_cast<const VerseLegacy::CExprMacroCall&>(Node).Name()->GetNodeType() : NodeType;
			if (NameType == VerseLegacy::EAstNodeType::Definition_Data || NameType == VerseLegacy::EAstNodeType::Definition)
			{
				// Before the analysis: a definition with a plain name and a value domain
				const VerseLegacy::CExprDefinition& MacroName = static_cast<const VerseLegacy::CExprDefinition&>(*static_cast<const VerseLegacy::CExprMacroCall&>(Node).Name());
				const VerseLegacy::CExpressionBase* Element = MacroName.Element().Get();
				const bool bPlainName = Element != nullptr && Element->GetNodeType() == VerseLegacy::EAstNodeType::Identifier_Unresolved
					&& !static_cast<const VerseLegacy::CExprIdentifierUnresolved&>(*Element).Context() && !static_cast<const VerseLegacy::CExprIdentifierUnresolved&>(*Element).Qualifier();
				if (MacroName.ValueDomain() && (NameType == VerseLegacy::EAstNodeType::Definition_Data || bPlainName))
				{
					VisitDefinitionSpecifiers(MacroName, MacroName.Element().Get(), MacroName.Value().Get());
					if (MacroName.Value())
					{
						VisitDataValue(*MacroName.Value(), MacroName.GetMappedVstNode());
					}
					VisitDefinitionsInType(*MacroName.ValueDomain());
				}
			}
			return;
		}
		if (IsDefinitionNode(NodeType))
		{
			const VerseLegacy::CExprDefinition& Definition = static_cast<const VerseLegacy::CExprDefinition&>(Node);
			if (!Definition.ValueDomain() && Definition.Value())
			{
				// As the desugarer made it, a type is a macro call
				const VerseLegacy::CExpressionBase& Value = *Definition.Value();
				const VerseLegacy::EAstNodeType ValueType = Value.GetNodeType();
				const bool bTypeMacro = ValueType == VerseLegacy::EAstNodeType::MacroCall
					&& (IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Class) || IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Interface) || IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Struct)
						|| IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Enum) || IsMacroNamed(Value, VerseLegacy::EReservedSymbol::Union));
				if (NodeType == VerseLegacy::EAstNodeType::Definition_TypeAlias
					|| (NodeType == VerseLegacy::EAstNodeType::Definition && (bTypeMacro || (ValueType != VerseLegacy::EAstNodeType::MacroCall && ValueType != VerseLegacy::EAstNodeType::Definition_Module))))
				{
					VisitDefinition(Definition);
				}
			}
			VisitDefinitionsInTypes(Definition);
			return;
		}
		Node.VisitChildrenLambda([this](const VerseLegacy::SAstVisitor&, const VerseLegacy::CAstNode& Child)
		{
			VisitDefinitionsInType(Child);
		});
	}

	// A top-level member of a snippet, or a member of a `module{}`
	void VisitMember(const VerseLegacy::CExpressionBase& Member)
	{
		const VerseLegacy::EAstNodeType NodeType = Member.GetNodeType();
		if (NodeType == VerseLegacy::EAstNodeType::Definition_Using)
		{
			VisitType(*static_cast<const VerseLegacy::CExprUsing&>(Member)._Context);
		}
		else if (NodeType == VerseLegacy::EAstNodeType::MacroCall)
		{
			// A `using` the analyzer left as it was
			const VerseLegacy::CExprMacroCall& MacroCall = static_cast<const VerseLegacy::CExprMacroCall&>(Member);
			if (IsMacroNamed(Member, VerseLegacy::EReservedSymbol::Using))
			{
				for (const VerseLegacy::CExprMacroCall::CClause& Clause : MacroCall.Clauses())
				{
					for (const uLang::TSRef<VerseLegacy::CExpressionBase>& Expr : Clause.Exprs())
					{
						VisitType(*Expr);
					}
				}
			}
		}
		else if (NodeType == VerseLegacy::EAstNodeType::Definition_Import)
		{
			VisitDefinitionSpecifiers(Member, nullptr, nullptr);
		}
		else if (IsDefinitionNode(NodeType))
		{
			VisitDefinition(static_cast<const VerseLegacy::CExprDefinition&>(Member));
			VisitDefinitionsInTypes(static_cast<const VerseLegacy::CExprDefinition&>(Member));
		}
	}

	void VisitPackage(const VerseLegacy::CAstPackage& Package, TArray<FLegacySnippetIdentifiers>& OutSnippets)
	{
		AstPackage = &Package;
		UploadedAtFNVersion = Package._UploadedAtFNVersion;
		VisitSnippets(Package, OutSnippets);
	}

	// The snippets under Members: of a package, or of a directory module of one
	void VisitSnippets(const VerseLegacy::CMemberDefinitions& Members, TArray<FLegacySnippetIdentifiers>& OutSnippets)
	{
		for (const uLang::TSRef<VerseLegacy::CExpressionBase>& Member : Members.Members())
		{
			if (Member->GetNodeType() == VerseLegacy::EAstNodeType::Definition_Module)
			{
				VisitSnippets(static_cast<const VerseLegacy::CExprModuleDefinition&>(*Member), OutSnippets);
			}
			else if (Member->GetNodeType() == VerseLegacy::EAstNodeType::Context_Snippet)
			{
				const VerseLegacy::CExprSnippet& Snippet = static_cast<const VerseLegacy::CExprSnippet&>(*Member);
				FLegacySnippetIdentifiers& SnippetIdentifiers = OutSnippets.AddDefaulted_GetRef();
				SnippetIdentifiers.Path = Snippet._Path;
				if (Program != nullptr && Snippet._SemanticSnippet == nullptr)
				{
					// A snippet of a directory that AnalyzeFileModule made an error of
					SnippetIdentifiers.bAnalyzed = false;
					continue;
				}
				Lines = &SnippetIdentifiers.Lines;
				Dropped = &SnippetIdentifiers.Dropped;
				for (const uLang::TSRef<VerseLegacy::CExpressionBase>& SnippetMember : Snippet.Members())
				{
					VisitMember(*SnippetMember);
				}
			}
		}
	}
};
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
} // namespace

uLang::CUTF8String GetLegacyDefinitionText(const VerseLegacy::CDefinition& Definition)
{
	uLang::CUTF8StringBuilder Text;
	AppendDefinition(Text, Definition);
	return Text.MoveToString();
}

void ListLegacyIdentifierPlaces(const VerseLegacy::Verse::Vst::Project& VstProject, const uLang::CUTF8String& PackageName, VerseLegacy::EVerseDialect BuildDialect, TArray<FLegacySnippetIdentifiers>& OutSnippets)
{
	// The first of the name, as CAstProject::FindPackageByName
	for (const Vst::TNodeRef<Vst::Node>& Child : VstProject.GetChildren())
	{
		if (Child->IsA<Vst::Package>() && Child->As<Vst::Package>()._Name == PackageName)
		{
			ListLegacyIdentifierPlaces(Child->As<Vst::Package>(), BuildDialect, OutSnippets);
			return;
		}
	}
}

void ListLegacyIdentifierPlaces(const VerseLegacy::Verse::Vst::Package& VstPackage, VerseLegacy::EVerseDialect BuildDialect, TArray<FLegacySnippetIdentifiers>& OutSnippets)
{
	// A copy: desugaring maps the Vst to the Ast it makes, and VstPackage is mapped to the Ast of the build
	const Vst::TNodeRef<Vst::Project> Copy = Vst::TNodeRef<Vst::Project>::New(VstPackage.GetParentOfType<Vst::Project>()->_Name);
	Copy->AppendChild(VstPackage.CloneNode());

	uLang::CSymbolTable Symbols;
	const uLang::TSRef<VerseLegacy::CDiagnostics> Diagnostics = uLang::TSRef<VerseLegacy::CDiagnostics>::New();
	const uLang::TSRef<VerseLegacy::CAstProject> AstProject = VerseLegacy::DesugarVstToAst(*Copy, Symbols, *Diagnostics, BuildDialect);
	if (const VerseLegacy::CAstPackage* Package = AstProject->FindPackageByName(VstPackage._Name))
	{
		FLegacyIdentifierWalk Walk{nullptr};
		Walk.VisitPackage(*Package, OutSnippets);
	}
}

void ListLegacyIdentifiers(const VerseLegacy::CSemanticProgram& Program, const VerseLegacy::CAstPackage& Package, TConstArrayView<FLegacySnippetIdentifiers> Places, TArray<FLegacySnippetIdentifiers>& OutSnippets)
{
	// What the analyzer left of each identifier. It leaves none of what is under some errors, and those it leaves of a value that
	// is no place are not in the dump. The nodes of an expression at a Vst node that is no place are: a line only Legacy has.
	TArray<FLegacySnippetIdentifiers> Analyzed;
	FLegacyIdentifierWalk Walk{&Program};
	Walk.VisitPackage(Package, Analyzed);

	// Both lists are in the order of the package, and each has every snippet of it: two snippets can have one path
	check(Analyzed.Num() == Places.Num());
	for (int32 SnippetIndex = 0; SnippetIndex < Places.Num(); ++SnippetIndex)
	{
		const FLegacySnippetIdentifiers& PlaceSnippet = Places[SnippetIndex];
		const FLegacySnippetIdentifiers* AnalyzedSnippet = &Analyzed[SnippetIndex];
		check(AnalyzedSnippet->Path == PlaceSnippet.Path);
		if (!AnalyzedSnippet->bAnalyzed)
		{
			// A snippet the analyzer did not come to has no places
			continue;
		}

		FLegacySnippetIdentifiers& Snippet = OutSnippets.AddDefaulted_GetRef();
		Snippet.Path = PlaceSnippet.Path;
		for (const FIdentifierLine& Place : PlaceSnippet.Lines)
		{
			const auto HasPlace = [&Place](const FLegacyDroppedAttribute& Dropped)
			{
				return (Place.Row > Dropped.BeginRow || (Place.Row == Dropped.BeginRow && Place.Column >= Dropped.BeginColumn))
					&& (Place.Row < Dropped.EndRow || (Place.Row == Dropped.EndRow && Place.Column < Dropped.EndColumn));
			};
			if (AnalyzedSnippet->Dropped.ContainsByPredicate(HasPlace))
			{
				continue;
			}

			const FIdentifierLine* Line = AnalyzedSnippet->Lines.FindByPredicate([&Place](const FIdentifierLine& AnalyzedLine)
			{
				return AnalyzedLine.Row == Place.Row && AnalyzedLine.Column == Place.Column && AnalyzedLine.Kind == Place.Kind && AnalyzedLine.Text == Place.Text;
			});
			const bool bResolved = Line != nullptr && Line->Resolution != GUnresolved;
			if (Place.Resolution.IsEmpty() && !bResolved)
			{
				continue;
			}

			FIdentifierLine& OutLine = Snippet.Lines.Add_GetRef(Place);
			OutLine.Resolution = Line != nullptr ? Line->Resolution : FOffsetString(GUnresolved);
			OutLine.bInstantiatedType = Line != nullptr && Line->bInstantiatedType;
		}

		for (const FIdentifierLine& AnalyzedLine : AnalyzedSnippet->Lines)
		{
			const bool bHasPlace = AnalyzedLine.Kind != EIdentifierLineKind::Expression || PlaceSnippet.Lines.ContainsByPredicate([&AnalyzedLine](const FIdentifierLine& Place)
			{
				return AnalyzedLine.Row == Place.Row && AnalyzedLine.Column == Place.Column && AnalyzedLine.Kind == Place.Kind && AnalyzedLine.Text == Place.Text;
			});
			if (!bHasPlace)
			{
				Snippet.Lines.Add(AnalyzedLine);
			}
		}
	}
}
