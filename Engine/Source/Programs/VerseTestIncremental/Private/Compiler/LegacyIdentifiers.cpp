// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/LegacyIdentifiers.h"

#include "Compiler/BuildQueries.h"
#include "Compiler/IdentifierQueries.h"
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
#include "Compiler/Legacy/Semantics/SemanticFunction.h"
#include "Compiler/Legacy/Semantics/SemanticProgram.h"
#include "Compiler/Legacy/Semantics/SemanticScope.h"
#include "Compiler/Legacy/Semantics/SemanticUnion.h"
#include "Compiler/Legacy/Semantics/TypeAlias.h"
#include "Compiler/Legacy/Semantics/TypeVariable.h"
#include "Compiler/Legacy/Syntax/VstNode.h"

#include "HAL/IConsoleManager.h"
#include "uLang/Common/Text/Symbol.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"

#include <cstring>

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
// and the definition of a module alias. Null of a module, which has parts and no one place, and of what the compiler defines.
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
	if (IsDefinitionNode(AstNode->GetNodeType()))
	{
		const VerseLegacy::CExpressionBase* Name = GetDefinedName(static_cast<const VerseLegacy::CExprDefinition&>(*AstNode).Element().Get());
		return Name != nullptr ? Name->GetMappedVstNode() : nullptr;
	}
	if (AstNode->GetNodeType() == VerseLegacy::EAstNodeType::Literal_Enum)
	{
		return AstNode->GetMappedVstNode();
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

// As DUMP-SPEC.md says a definition: "class (/p:)c@File.verse:3:1"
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

	// Of the package being walked
	uint32 UploadedAtFNVersion = 0;

	// As AreVerseUnionsGloballyEnabled of the legacy analyzer
	bool bEnableUnions = GetEnableUnionsVariable().GetBool();

	FMacroWords MacroWords = MakeMacroWords();

	// The definition an identifier's final node means, as QualifierOf reads it, and `_Enumerator` of an enumerator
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
		default: return nullptr;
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
	// Not an identifier the desugarer made, which has no Vst identifier of its own.
	void AddIdentifier(const VerseLegacy::CExpressionBase& Node)
	{
		if (Node.AsIdentifierBase() == nullptr && Node.GetNodeType() != VerseLegacy::EAstNodeType::Error_)
		{
			return;
		}
		const Vst::Node* VstNode = Node.GetMappedVstNode();
		if (VstNode != nullptr && VstNode->IsA<Vst::Identifier>())
		{
			AddLine(*VstNode, GetResolution(Node));
		}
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
	void VisitSpecifiers(const Vst::Node* Attributed, TConstArrayView<const VerseLegacy::CAttributable*> Analyzed)
	{
		if (Attributed == nullptr || !Attributed->GetAux())
		{
			return;
		}
		for (const Vst::TNodeRef<Vst::Node>& Holder : Attributed->GetAux()->GetChildren())
		{
			if (!Holder->IsA<Vst::Clause>() || Holder->As<Vst::Clause>().GetForm() != Vst::Clause::EForm::IsAppendAttributeHolder || Holder->GetChildCount() != 1)
			{
				continue;
			}
			const Vst::Node& Specifier = *Holder->GetChildren()[0];
			if (!Specifier.IsA<Vst::Identifier>())
			{
				continue;
			}

			const VerseLegacy::CExpressionBase* AnalyzedNode = nullptr;
			for (const VerseLegacy::CAttributable* Attributable : Analyzed)
			{
				for (const VerseLegacy::SAttribute& Attribute : Attributable->_Attributes)
				{
					if (Attribute._Expression->GetMappedVstNode() == &Specifier)
					{
						AnalyzedNode = Attribute._Expression.Get();
					}
				}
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

		const Vst::Node* DefinitionVst = Definition.GetMappedVstNode();
		VisitSpecifiers(DefinitionVst, Analyzed);

		// The name and the `var` around it
		const Vst::Node* NameVst = nullptr;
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
			}
		}
		else if (DefinitionVst != nullptr && DefinitionVst->IsA<Vst::Definition>())
		{
			// A module alias has no node of its name
			NameVst = DefinitionVst->As<Vst::Definition>().GetOperandLeft().Get();
		}
		VisitSpecifiers(NameVst, Analyzed);

		// The macro's name
		const Vst::Node* ValueVst = Value != nullptr ? Value->GetMappedVstNode() : nullptr;
		if (ValueVst != nullptr && ValueVst->IsA<Vst::Macro>() && IsSpecifiedMacro(*Value))
		{
			VisitSpecifiers(ValueVst->As<Vst::Macro>().GetName().Get(), Analyzed);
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
		if (Element != nullptr && Element->GetNodeType() == VerseLegacy::EAstNodeType::Invoke_Invocation)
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
	}

	// What the value of a definition with no value domain has in the dump. bFunction: the definition is a function, whose value
	// is its body unless it is a class.
	void VisitValue(const VerseLegacy::CExpressionBase& Value, bool bFunction)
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
					VisitSpecifiers(Enumerator->GetMappedVstNode(), MakeArrayView(&Analyzed, 1));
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
							VisitSpecifiers(Enumerator->GetMappedVstNode(), {});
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

		// A type alias
		if (!bFunction)
		{
			VisitType(Value);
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
			VisitValue(*Definition.Value(), bFunction);
		}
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
		}
	}

	void VisitPackage(const VerseLegacy::CAstPackage& Package, TArray<FLegacySnippetIdentifiers>& OutSnippets)
	{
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
				if (Program != nullptr && Snippet._SemanticSnippet == nullptr)
				{
					// Not analyzed: a snippet of a directory that AnalyzeFileModule made an error of
					continue;
				}
				FLegacySnippetIdentifiers& SnippetIdentifiers = OutSnippets.AddDefaulted_GetRef();
				SnippetIdentifiers.Path = Snippet._Path;
				Lines = &SnippetIdentifiers.Lines;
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

void ListLegacyIdentifierPlaces(const VerseLegacy::Verse::Vst::Project& VstProject, const uLang::CUTF8String& PackageName, VerseLegacy::EVerseDialect BuildDialect, TArray<FLegacySnippetIdentifiers>& OutSnippets)
{
	// A copy: desugaring maps the Vst to the Ast it makes, and VstProject is mapped to the Ast of the build
	const Vst::TNodeRef<Vst::Project> Copy = Vst::TNodeRef<Vst::Project>::New(VstProject._Name);
	for (const Vst::TNodeRef<Vst::Node>& Child : VstProject.GetChildren())
	{
		if (Child->IsA<Vst::Package>() && Child->As<Vst::Package>()._Name == PackageName)
		{
			Copy->AppendChild(Child->CloneNode());
		}
	}
	if (Copy->GetChildCount() == 0)
	{
		return;
	}

	uLang::CSymbolTable Symbols;
	const uLang::TSRef<VerseLegacy::CDiagnostics> Diagnostics = uLang::TSRef<VerseLegacy::CDiagnostics>::New();
	const uLang::TSRef<VerseLegacy::CAstProject> AstProject = VerseLegacy::DesugarVstToAst(*Copy, Symbols, *Diagnostics, BuildDialect);
	if (const VerseLegacy::CAstPackage* Package = AstProject->FindPackageByName(PackageName))
	{
		FLegacyIdentifierWalk Walk{nullptr};
		Walk.VisitPackage(*Package, OutSnippets);
	}
}

void ListLegacyIdentifiers(const VerseLegacy::CSemanticProgram& Program, const VerseLegacy::CAstPackage& Package, TConstArrayView<FLegacySnippetIdentifiers> Places, TArray<FLegacySnippetIdentifiers>& OutSnippets)
{
	// What the analyzer left of each identifier. It leaves none of what is under some errors, and those it leaves of a value that
	// is no place are not in the dump.
	TArray<FLegacySnippetIdentifiers> Analyzed;
	FLegacyIdentifierWalk Walk{&Program};
	Walk.VisitPackage(Package, Analyzed);

	for (const FLegacySnippetIdentifiers& PlaceSnippet : Places)
	{
		const FLegacySnippetIdentifiers* AnalyzedSnippet = Analyzed.FindByPredicate([&PlaceSnippet](const FLegacySnippetIdentifiers& Snippet)
		{
			return Snippet.Path == PlaceSnippet.Path;
		});
		if (AnalyzedSnippet == nullptr)
		{
			// A snippet the analyzer did not come to has no places
			continue;
		}

		FLegacySnippetIdentifiers& Snippet = OutSnippets.AddDefaulted_GetRef();
		Snippet.Path = PlaceSnippet.Path;
		for (const FIdentifierLine& Place : PlaceSnippet.Lines)
		{
			const FIdentifierLine* Line = AnalyzedSnippet->Lines.FindByPredicate([&Place](const FIdentifierLine& AnalyzedLine)
			{
				return AnalyzedLine.Row == Place.Row && AnalyzedLine.Column == Place.Column;
			});
			const bool bResolved = Line != nullptr && Line->Resolution != GUnresolved;
			if (Place.Resolution.IsEmpty() && !bResolved)
			{
				continue;
			}

			FIdentifierLine& OutLine = Snippet.Lines.Add_GetRef(Place);
			OutLine.Resolution = Line != nullptr ? Line->Resolution : uLang::CUTF8String(GUnresolved);
		}
	}
}
