// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/TypePositionValueQueries.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/BuildQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionFormAnalysis.h"
#include "Compiler/DefinitionNameQueries.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/IdentifierQueries.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeFormerAnalysis.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - not of a value with `if`, `for`, `case` or `^` in it
// 3 - has the uses the analysis of each value tracked; not of a value with `first` in it
// 4 - not of a value that has the unknown type from what it names
// 5 - not of a definition where a type is written
// 6 - of `loop`, `sync`, `race`, `rush`, `branch` and `defer`, of a class, enumeration or union that is called, and of the
//     construction of a variant of a union
// 7 - not of a value that names what has the unknown type, whatever the value is
// 8 - of the expression of a `type{..}` that is no function and no `where`
// 9 - of `logic{..}`, of `c{..}` of a class and of a range
// 10 - of a call of a built-in type, and of the values in the value domain of a variant of a union
// 11 - a value that names data with no type yet is not handled, of a `type{..}` and of data of a class too
// 12 - a type alias or a type defined in a type of a module's definition is no value
// 13 - of a call of a function of a module with a return type
// 14 - of a value with a `class`, `struct`, `interface`, `enum`, `union` or `module` macro under it that has a definition in it
// 15 - reports of the key of a map type that is, or is made of, a struct, a class with a super type list or an attribute, or
//      a union with such a payload; a variant of an instance of a parametric union that is called, `q(int).V(..)`, is a value
// 16 - a call of a function that returns a type of types denotes the types of that type
// 17 - reports data with a value domain and no value that is the expression of a `type{..}`
// 18 - a type alias named in the arguments of a call that closes a ring of types is reported, any other name in a ring
//      there is not handled; a call the analysis of the type does not answer, and one in a super type of a class that is
//      not handled, is not handled; a value under another value is analyzed with that one alone
// 19 - a function with no body written in a type of a module or of a signature is reported as one outside a class; a
//      call of a function with type variables that returns `type` denotes the types of `type`
// 20 - the expression of a `type{..}` with data in it that has a value domain and a name no scope around has; a `type{..}`
//      the analysis of the type does not answer is not handled
// 21 - `d{..}` where `d` names data of a module is a value
// 22 - a value with `if`, `for`, `case` or `^` in it, outside a definition and a macro of the value, is analyzed
// 23 - a call of the macro of a nominal type is a value
// 24 - a `block{..}` of a signature with statements before its last expression is analyzed as a value, and denotes what
//      its last expression denotes where no statement changes what a name of it means; a value with `if`, `for`, `case`
//      or `^` in a definition or a macro of it is analyzed
// 25 - a definition with no left side in the expression of a `type{..}` is the error the analysis makes of it; a value
//      that names a function whose signature needs it is analyzed
// 26 - an attribute class that is an operand of a type former is reported
// 27 - arithmetic is a value where the functions of the source with the operator's name return what is no type
// 28 - a value in the return type of a function that names a parameter or type variable of it is analyzed
// 29 - a `return` is a value; an `import` where a type is written is reported, and is no definition of the scope
static constexpr uint32 GTypePositionValuesQueryVersion = 29;

struct FTypePositionValueWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// The built-in macros that make a value of no type: `array`, `map`, `option`, `logic`
	TOffsetArray<FOffsetString> ValueMacros;

	// The built-in macros that make no type or are an error where a type is written, as `loop` and `sync`
	TOffsetArray<FOffsetString> ControlMacros;

	// `block`
	FOffsetString BlockMacro;

	// The built-in macros whose result is a `task`: `spawn`, `batch`
	TOffsetArray<FOffsetString> TaskMacros;

	FOperatorNames Operators;

	// `for`, `case`, `first`
	FOffsetString ForMacro;
	FOffsetString CaseMacro;
	FOffsetString FirstMacro;

	// The words of the built-in macros, and `type`, which is one only where it is called
	FMacroWords MacroWords;
	FOffsetString TypeMacro;

	// `using`
	FOffsetString UsingMacro;

	// `import`
	FOffsetString ImportCall;
};
NESS_REFLECT_STRUCT(, FTypePositionValueWords, void, ValueMacros, ControlMacros, BlockMacro, TaskMacros, Operators, ForMacro, CaseMacro, FirstMacro, MacroWords, TypeMacro, UsingMacro,
	ImportCall);

// From the reserved symbols of the legacy compiler
static FTypePositionValueWords MakeTypePositionValueWords()
{
	using VerseLegacy::EReservedSymbol;
	using VerseLegacy::GetReservedSymbol;

	FTypePositionValueWords Words;
	Words.ValueMacros.Add(uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Array)));
	Words.ValueMacros.Add(uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Map)));
	Words.ValueMacros.Add(uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Option)));
	Words.ValueMacros.Add(uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Logic)));
	for (const EReservedSymbol Symbol : {EReservedSymbol::Loop, EReservedSymbol::Sync, EReservedSymbol::Race, EReservedSymbol::Rush, EReservedSymbol::Branch, EReservedSymbol::Defer})
	{
		Words.ControlMacros.Add(uLang::CUTF8String(GetReservedSymbol(Symbol)));
	}
	Words.BlockMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Block));
	Words.TaskMacros.Add(uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Spawn)));
	Words.TaskMacros.Add(uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Batch)));
	Words.Operators = MakeOperatorNames();
	Words.ForMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::For));
	Words.CaseMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Case));
	Words.FirstMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::First));
	Words.MacroWords = MakeMacroWords();
	Words.TypeMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Type));
	Words.UsingMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Using));
	Words.ImportCall = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Import));
	return Words;
}

void AddTypePositionValues(FQueryRegistration& Registration)
{
	Registration.AddData(MakeTypePositionValueWords());
}

static void RegisterTypePositionValueQueries(IQuerySession& Session)
{
	AddExpressionAnalysis(Session.RegisterQuery(&TypePositionValuesQuery, "TypePositionValuesQuery")
			.AddVersion(GTypePositionValuesQueryVersion));
}
static const FQueryRegistrar GTypePositionValueQueriesRegistrar(&RegisterTypePositionValueQueries);

namespace
{
// Whether Definition is `Name := import(..)`, with or without a value domain: what AnalyzeImport is called with
bool IsImportDefinition(IQueryContext& Context, const VerseInc::CExprDefinition& Definition)
{
	const VerseInc::CExpressionBase* Element = Definition.Element().Get();
	const VerseInc::CExpressionBase* Value = Definition.Value().Get();
	return Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && Value != nullptr
		&& Value->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation
		&& VerseInc::IsPlainIdentifier(*static_cast<const VerseInc::CExprInvocation&>(*Value).GetCallee(), Context.GetQueryData<FTypePositionValueWords>()->ImportCall);
}

// Whether Node is or has a definition that its analysis makes. A `class`, `struct`, `interface`, `enum`, `union` or `module`
// macro under a value is an error before its clauses are analyzed (AnalyzeDefinitionMacroCall): what it defines is not made.
// Nor is an `import` where a type is written, which is an error with nothing under it analyzed.
bool HasDefinition(IQueryContext& Context, const VerseInc::CAstNode& Node)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition)
	{
		return !IsImportDefinition(Context, static_cast<const VerseInc::CExprDefinition&>(Node));
	}
	if (Node.GetNodeType() == VerseInc::EAstNodeType::MacroCall && GetDefinitionMacro(Context, static_cast<const VerseInc::CExprMacroCall&>(Node)) != EDefinitionMacro::None)
	{
		return false;
	}
	bool bDefinition = false;
	Node.VisitChildrenLambda([&Context, &bDefinition](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bDefinition = bDefinition || HasDefinition(Context, Child);
	});
	return bDefinition;
}

// Whether a macro call at or under Node has the plain name Name
bool HasMacroNamed(const VerseInc::CAstNode& Node, const uLang::CUTF8String& Name)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::MacroCall && VerseInc::IsPlainIdentifier(*static_cast<const VerseInc::CExprMacroCall&>(Node).Name(), Name))
	{
		return true;
	}
	bool bMacro = false;
	Node.VisitChildrenLambda([&bMacro, &Name](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bMacro = bMacro || HasMacroNamed(Child, Name);
	});
	return bMacro;
}

// Whether Target is at or under Node. bOutInMacro: a macro call under Node is around it.
bool FindUnder(const VerseInc::CAstNode& Node, const VerseInc::CAstNode& Target, bool bInMacro, bool& bOutInMacro)
{
	if (&Node == &Target)
	{
		bOutInMacro = bInMacro;
		return true;
	}
	const bool bChildInMacro = bInMacro || Node.GetNodeType() == VerseInc::EAstNodeType::MacroCall;
	bool bFound = false;
	Node.VisitChildrenLambda([&bFound, &Target, bChildInMacro, &bOutInMacro](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bFound = bFound || FindUnder(Child, Target, bChildInMacro, bOutInMacro);
	});
	return bFound;
}

// What the legacy analyzer reports of Node where it analyzes the types of declarations, which is before the expressions
// outside functions, and makes an error of: `if` (AnalyzeIf, LSA:17477-17483), `X^` (AnalyzePointerToReference,
// LSA:15594-15602), `for` (AnalyzeMacroCall_For and AnalyzeAnyIterated, LSA:18715-18734, 17532-17543) and `case`
// (AnalyzeMacroCall_Case, LSA:17983-17989). False if Node is none of them. bOutNotHandled: it is one, and what is reported
// of it is not known.
bool GetUnsupportedTypeForm(const FTypePositionValueWords& Words, const VerseInc::CExpressionBase& Node, VerseLegacy::EDiagnostic& OutId, uLang::CUTF8String& OutMessage,
	bool& bOutNotHandled)
{
	bOutNotHandled = false;
	OutId = VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented;
	const VerseInc::EAstNodeType NodeType = Node.GetNodeType();
	if (NodeType == VerseInc::EAstNodeType::Flow_If)
	{
		OutMessage = "Support for 'if' in this context is not yet implemented.";
	}
	else if (NodeType == VerseInc::EAstNodeType::Invoke_PointerToReference)
	{
		OutMessage = "Support for the '^' postfix operator in this context is not yet implemented.";
	}
	else if (NodeType == VerseInc::EAstNodeType::MacroCall)
	{
		// The name is a built-in macro by its plain name (AnalyzeMacroCall, LSA:20446-20471)
		const VerseInc::CExprMacroCall& MacroCall = static_cast<const VerseInc::CExprMacroCall&>(Node);
		if (VerseInc::IsPlainIdentifier(*MacroCall.Name(), Words.CaseMacro))
		{
			OutMessage = "Support for 'case' in this context is not yet implemented.";
		}
		else if (VerseInc::IsPlainIdentifier(*MacroCall.Name(), Words.ForMacro))
		{
			// The form 'for{}', 'for(){}' or 'for() do {}', and of the first at least one expression (DesugarBraceIterationForm,
			// LSA:18641-18650)
			if (!VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1m2, VerseInc::EMacroClauseTag::Do | VerseInc::EMacroClauseTag::None, OutId))
			{
				OutMessage = OutId == VerseLegacy::EDiagnostic::ErrSyntax_UnexpectedClauseTag ? "Unexpected clause tag for macro." : "";
			}
			else if (MacroCall.Clauses().Num() == 1 && MacroCall.Clauses()[0].Exprs().Num() == 0)
			{
				OutId = VerseLegacy::EDiagnostic::ErrSyntax_UnexpectedClauseTag;
				OutMessage = "Empty clause, must be at least one expression in for{...}.";
			}
			else
			{
				OutMessage = "Support for macro 'for' in this context is not yet implemented.";
			}
		}
		else if (VerseInc::IsPlainIdentifier(*MacroCall.Name(), Words.FirstMacro))
		{
			// TODO: `first`, which is a macro by the upload version of the package, and of which the form and `decides` are
			// checked before it is said not to be implemented (AnalyzeMacroCall_First, LSA:18691-18712)
			bOutNotHandled = true;
		}
		else
		{
			return false;
		}
		if (MacroCall.Name()->HasAttributes())
		{
			// TODO: attributes on the name of a macro (MaybeAppendAttributesNotAllowedError, LSA:20456)
			bOutNotHandled = true;
		}
	}
	else
	{
		return false;
	}
	if (Node.HasAttributes())
	{
		// TODO: attributes on an expression that takes none (MaybeAppendAttributesNotAllowedError, LSA:11568-11571)
		bOutNotHandled = true;
	}
	return true;
}

// Whether such a form is at or under Node that the analysis of expressions does not report as the legacy analyzer does: a
// form of which what is reported is not known
bool HasUnsupportedTypeFormNotReported(const FTypePositionValueWords& Words, const VerseInc::CAstNode& Node)
{
	VerseLegacy::EDiagnostic Id{};
	uLang::CUTF8String Message;
	bool bNotHandled = false;
	const VerseInc::CExpressionBase* Expression = Node.AsExpression();
	if (Expression != nullptr && GetUnsupportedTypeForm(Words, *Expression, Id, Message, bNotHandled) && bNotHandled)
	{
		return true;
	}
	bool bHas = false;
	Node.VisitChildrenLambda([&bHas, &Words](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bHas = bHas || HasUnsupportedTypeFormNotReported(Words, Child);
	});
	return bHas;
}

// Whether an identifier at or under Node that is under no such form has one of Names
bool NamesAnyOutsideUnsupportedTypeForms(const FTypePositionValueWords& Words, const VerseInc::CAstNode& Node, const TArray<uLang::CUTF8String>& Names)
{
	VerseLegacy::EDiagnostic Id{};
	uLang::CUTF8String Message;
	bool bNotHandled = false;
	const VerseInc::CExpressionBase* Expression = Node.AsExpression();
	if (Expression != nullptr && GetUnsupportedTypeForm(Words, *Expression, Id, Message, bNotHandled))
	{
		return false;
	}
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		const uLang::CUTF8StringView Symbol = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node)._Symbol.GetText();
		if (Names.ContainsByPredicate([&Symbol](const uLang::CUTF8String& Name) { return Name.ToStringView() == Symbol; }))
		{
			return true;
		}
	}
	bool bNames = false;
	Node.VisitChildrenLambda([&bNames, &Words, &Names](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bNames = bNames || NamesAnyOutsideUnsupportedTypeForms(Words, Child, Names);
	});
	return bNames;
}

// Whether a call of Function, a function with the name of an operator, is no type whatever its arguments are: a built-in
// function, or a function of a module with a return type none of whose values is a type, in no ring with the definition
// the running query is of
static bool IsOperatorOfNoType(IQueryContext& Context, const FTypeExpressionScope& Scope, const TQueryHandle<FDefinition>& Function)
{
	const FDefinition& Declaration = *Function.Get();
	if (IsBuiltIn(Declaration))
	{
		return true;
	}
	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	if (!IsSourceMember(Declaration) || Declaration.Kind != EDeclarationKind::Function || !IsModuleOrSnippet(*Declaration.Scope.Get()) || Node == nullptr
		|| Node->GetNodeType() != VerseInc::EAstNodeType::Definition || !static_cast<const VerseInc::CExprDefinition&>(*Node).ValueDomain())
	{
		// TODO: a method, a function with no return type, and what is no function
		return false;
	}
	const TQueryHandle<FDesugaredProject> Project = GetProject(Scope.Scope);
	if (GetRingUse(Context, Project, Scope, Function) != ERingUse::None)
	{
		// TODO: a function whose signature needs the type the arithmetic is written in
		return false;
	}
	const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Function).Get();
	return Signature.Kind == EFunctionSignatureKind::HasSignature && IsNoSubtypeOfTypeKind(GetNormalType(Signature.PositiveType.Get()->ReturnType).Get()->Kind);
}

// Whether Name, the name of an operator, is looked up from Scope and a call of each function that has it there is no type
bool IsOperatorOfValues(IQueryContext& Context, const FTypeExpressionScope& Scope, const uLang::CUTF8String& Name)
{
	if (GetOverriddenMembers(Context, Scope.Scope, Name).Kind != EOverriddenMembers::None)
	{
		return false;
	}
	const FIdentifierLookup Lookup = LookupName(Context, Scope.Scope, Name);
	if (Lookup.Kind != EIdentifierLookupKind::Scope)
	{
		return false;
	}
	switch (Lookup.Resolved.Kind)
	{
	case EResolvedKind::Definition:
		return IsOperatorOfNoType(Context, Scope, Lookup.Resolved.Definition);
	case EResolvedKind::MoreThanOne:
		return !Lookup.Resolved.Definitions.ContainsByPredicate([&Context, &Scope](const TQueryHandle<FDefinition>& Definition) { return !IsOperatorOfNoType(Context, Scope, Definition); });
	case EResolvedKind::Nothing:
	case EResolvedKind::NotAccessible:
	case EResolvedKind::AccessNotHandled:
	default:
		return false;
	}
}

// Whether Node, where a type is written, is or has a call or a `type{..}`, whose expression may be a value. Of a
// definition under it, a parameter: in its type and in its own parameters.
bool HasCall(const FTypePositionValueWords& Words, const VerseInc::CAstNode& Node)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
	{
		return true;
	}
	if (Node.GetNodeType() == VerseInc::EAstNodeType::MacroCall && VerseInc::IsPlainIdentifier(*static_cast<const VerseInc::CExprMacroCall&>(Node).Name(), Words.TypeMacro))
	{
		return true;
	}
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition)
	{
		const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(Node);
		const VerseInc::CExpressionBase* Element = Definition.Element().Get();
		const VerseInc::CExpressionBase* Parameters =
			Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation ? static_cast<const VerseInc::CExprInvocation&>(*Element).GetArgument().Get() : nullptr;
		return (Definition.ValueDomain() && HasCall(Words, *Definition.ValueDomain())) || (Parameters != nullptr && HasCall(Words, *Parameters));
	}
	bool bCall = false;
	Node.VisitChildrenLambda([&bCall, &Words](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bCall = bCall || HasCall(Words, Child);
	});
	return bCall;
}

// The names under Node, in the arguments of a call in a type, that close a ring of types: the type aliases among the operands
// of the call, which are an error where they are named as in a type. False if a name is in a ring in another way.
// bOperand: Node is an argument, or an element of the tuple that is one
bool FindArgumentRingUses(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CAstNode& Node, bool bOperand,
	TArray<const VerseInc::CExprIdentifierUnresolved*>& OutClosing)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && !static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node).Context())
	{
		const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node);
		const FIdentifierLookup Lookup = LookupIdentifier(Context, Scope.Scope, Identifier);
		TArray<TQueryHandle<FDefinition>, TInlineAllocator<1>> Targets;
		if (Lookup.Resolved.Kind == EResolvedKind::Definition)
		{
			Targets.Add(Lookup.Resolved.Definition);
		}
		else if (Lookup.Resolved.Kind == EResolvedKind::MoreThanOne)
		{
			Targets.Append(Lookup.Resolved.Definitions);
		}
		for (const TQueryHandle<FDefinition>& Target : Targets)
		{
			if (!IsSourceMember(*Target.Get()) || Target.Get()->Kind == EDeclarationKind::Data)
			{
				// Of data the analysis of the name says whether it has its type
				continue;
			}
			const ERingUse RingUse = GetRingUse(Context, Project, Scope, Target);
			if (RingUse == ERingUse::None)
			{
				continue;
			}
			if (RingUse != ERingUse::Closes || Target.Get()->Kind != EDeclarationKind::TypeAlias || !bOperand || Targets.Num() != 1 || Identifier.GetMappedVstNode().Member.IsNullOrEmpty())
			{
				// TODO: a function, whose signature depends on itself, a ring with data or through a body, and a name
				// under another expression
				return false;
			}
			OutClosing.Add(&Identifier);
		}
	}

	bool bHandled = true;
	const bool bChildOperand = bOperand && Node.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple;
	Node.VisitChildrenLambda([&](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bHandled = bHandled && FindArgumentRingUses(Context, Project, Scope, Child, bChildOperand, OutClosing);
	});
	return bHandled;
}

struct FTypePositionValues
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;
	const TQueryHandle<FDefinition>& Definition;
	const FDefinition& Declaration;

	FGlitchList Glitches;
	bool bNotHandled = false;

	TArray<FTypePositionValue> Values;

	// The definition is a member of the class of a parametric type
	bool bParametricClass = false;

	// As TypeExpressionQuery answers Expression of the definition
	void CollectMemberTypeExpression(const VerseInc::CExpressionBase& Expression)
	{
		FFunctionState ClassFunction;
		FTypeExpressionScope Scope;
		if (!GetMemberScope(Context, Project, Declaration.Scope, MakeAstNodeRef(Declaration.Node, Expression), ClassFunction, Scope))
		{
			return;
		}
		bParametricClass = Scope.Function != nullptr;
		Scope.Values = &Values;
		TArray<FMapKeyUse> MapKeys;
		Scope.MapKeys = &MapKeys;
		TArray<FTypeOperandUse> Operands;
		Scope.Operands = &Operands;

		FTypeExpression Type;
		AnalyzeTypeExpression(Context, Project, Scope, Expression, Type);
		if (Type.Kind == ETypeExpressionKind::NotHandled)
		{
			AnalyzeValueInTypePosition(Context, Scope, Expression, Type);
		}
		if (Type.Kind == ETypeExpressionKind::NotHandled && HasCall(*Context.GetQueryData<FTypePositionValueWords>(), Expression))
		{
			// A call or a `type{..}` that the analysis of the type does not answer, which may be a value that nothing analyzes
			bNotHandled = true;
		}
		ValidateMapKeys(Scope, MapKeys);
		ValidateOperands(Operands);
	}

	// As FunctionSignatureQuery
	void CollectSignature()
	{
		FFunctionState ClassFunction;
		FTypeExpressionScope Scope;
		if (!GetMemberScope(Context, Project, Declaration.Scope, Declaration.Node, ClassFunction, Scope))
		{
			return;
		}
		bParametricClass = Scope.Function != nullptr;
		Scope.Values = &Values;
		TArray<FMapKeyUse> MapKeys;
		Scope.MapKeys = &MapKeys;
		TArray<FTypeOperandUse> Operands;
		Scope.Operands = &Operands;

		FFunctionSignature Signature;
		AnalyzeFunctionSignature(Context, Project, Scope, static_cast<const VerseInc::CExprDefinition&>(*Declaration.Node.Get()), Definition, Signature);
		if (Signature.Kind != EFunctionSignatureKind::HasSignature)
		{
			// Where the analysis of the signature stopped is not known, but that it came to the first call it does not answer
			bNotHandled = bNotHandled || Values.Num() > 0 || MapKeys.Num() > 0 || HasCall(*Context.GetQueryData<FTypePositionValueWords>(), *Declaration.Node.Get());
			const int32 Call = Values.IndexOfByPredicate([](const FTypePositionValue& Value) { return Value.bTypeNotHandled; });
			Values.SetNum(Call + 1);
			MapKeys.Reset();
			Operands.Reset();
		}
		ValidateMapKeys(Scope, MapKeys);
		ValidateOperands(Operands);
	}

	// As the tasks ValidateNonAttributeType queues (LSA:24382-24403) of the operands of the type formers of a type
	void ValidateOperands(const TArray<FTypeOperandUse>& Operands)
	{
		for (const FTypeOperandUse& Operand : Operands)
		{
			FGlitchList OperandGlitches;
			if (ValidateTypeOperandUse(Context, Project, Operand, OperandGlitches))
			{
				Append(Glitches, OperandGlitches);
			}
			else
			{
				// TODO: a super class list that is not handled (SuperTypesQuery)
				bNotHandled = true;
			}
		}
	}

	// As the tasks ValidateMapKeyType queues (LSA:15243-15280) of the keys the analysis of a type in Scope did not check
	void ValidateMapKeys(const FTypeExpressionScope& Scope, const TArray<FMapKeyUse>& MapKeys)
	{
		for (const FMapKeyUse& MapKey : MapKeys)
		{
			FGlitchList KeyGlitches;
			if (ValidateMapKeyUse(Context, Project, Scope, MapKey, KeyGlitches))
			{
				Append(Glitches, KeyGlitches);
			}
			else
			{
				bNotHandled = true;
			}
		}
	}

	// What the legacy analyzer reports of data that is the expression of a `type{..}`. False if not handled.
	bool ReportDataInTypeMacro(const FTypePositionValue& Value)
	{
		const VerseInc::CExprDefinition& Data = static_cast<const VerseInc::CExprDefinition&>(*Value.Node);
		const VerseInc::CExprIdentifierUnresolved& Name = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Data.Element());
		FGlitchList NameGlitches;
		RequireNonReservedSymbol(Context, Name, Value.Scope.Get()->Package.Get()->EffectiveVerseVersion, GetUploadedAtFNVersion(*Value.Scope.Get()), NameGlitches);
		const FIdentifierLookup Lookup = LookupIdentifier(Context, Value.Scope, Name);
		if (!NameGlitches.Glitches.IsEmpty() || Lookup.Kind != EIdentifierLookupKind::Scope || Lookup.Resolved.Kind != EResolvedKind::Nothing)
		{
			// TODO: a reserved name, and a name that a scope around the `type` has, which the data shadows
			return false;
		}
		ReportGlitch(Glitches, Data, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, "type does not yet support subexpressions other than function declarations and 'where' clauses.");
		return true;
	}

	// Whether each definition at or under Node, in the expression of a `type{..}`, is one the analysis of expressions
	// analyzes as the legacy analyzer does a definition of the scope of the `type`: data with a value domain, and no value
	// or a literal, whose name no scope around has and no other of the expression. OutNames: the names.
	bool AreTypeScopeDefinitionsHandled(const FTypePositionValue& Value, const VerseInc::CAstNode& Node, TArray<uLang::CUTF8String>& OutNames)
	{
		if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			const VerseInc::CExprDefinition& Data = static_cast<const VerseInc::CExprDefinition&>(Node);
			if (!Data.Element())
			{
				// An error that defines nothing, and nothing under it is analyzed (AnalyzeDefinition, LSA:21294-21297)
				return true;
			}
			const VerseInc::CExpressionBase* Element = Data.Element().Get();
			const VerseInc::CExpressionBase* DataValue = Data.Value().Get();
			const bool bLiteral = DataValue == nullptr || DataValue->GetNodeType() == VerseInc::EAstNodeType::Literal_Number || DataValue->GetNodeType() == VerseInc::EAstNodeType::Literal_Char
				|| DataValue->GetNodeType() == VerseInc::EAstNodeType::Literal_String;
			if (Element == nullptr || Element->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved || Element->HasAttributes() || Data.HasAttributes() || Data.IsNamed()
				|| !Data.ValueDomain() || !bLiteral)
			{
				// TODO: a function, which is one outside a class (ErrSemantic_UnexpectedAbstractFunction); a type definition
				// (ErrSemantic_Unimplemented); `var`, whose pointer allocates; data with no value domain; a value, which is the
				// default of data of a scope that is no control scope; attributes
				return false;
			}
			const VerseInc::CExprIdentifierUnresolved& Name = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Element);
			const uLang::CUTF8String NameText(Name._Symbol.GetText());
			if (Name.Context() || Name.Qualifier() || OutNames.Contains(NameText))
			{
				// TODO: a qualified name, and two definitions of one name
				return false;
			}
			const FIdentifierLookup Lookup = LookupIdentifier(Context, Value.Scope, Name);
			if (Lookup.Kind != EIdentifierLookupKind::Scope || Lookup.Resolved.Kind != EResolvedKind::Nothing)
			{
				// TODO: a name that a scope around the `type` has: ErrSemantic_AmbiguousDefinition (RequireUnambiguousDefinition,
				// LSA:21774)
				return false;
			}
			OutNames.Add(NameText);
		}
		bool bHandled = true;
		Node.VisitChildrenLambda([&](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
		{
			bHandled = bHandled && AreTypeScopeDefinitionsHandled(Value, Child, OutNames);
		});
		return bHandled;
	}

	// Value as the legacy analyzer analyzes it, with what it reports into OutGlitches. False if not handled.
	bool AnalyzeValue(const FTypePositionValue& Value, FGlitchList& OutGlitches)
	{
		const VerseInc::CExprDefinition& DefinitionNode = static_cast<const VerseInc::CExprDefinition&>(*Declaration.Node.Get());
		const bool bFunction = Declaration.Kind == EDeclarationKind::Function;
		const bool bData = Declaration.Kind == EDeclarationKind::Data;

		bool bInMacro = false;
		if (!FindUnder(DefinitionNode, *Value.Node, false, bInMacro) || bInMacro)
		{
			// TODO: a value in a `type{..}`, which is analyzed in the scope of the function or with the definition the macro
			// makes (AnalyzeMacroCall_Type): with `type{..}` as a value
			return false;
		}

		// Of a `type{..}` the expression of the macro is analyzed (AnalyzeMacroCall_Type, LSA:8177-8182)
		const VerseInc::CExpressionBase* TypeMacroValue =
			Value.Node->GetNodeType() == VerseInc::EAstNodeType::MacroCall ? GetTypeMacroValue(Context, static_cast<const VerseInc::CExprMacroCall&>(*Value.Node)) : nullptr;
		const VerseInc::CExpressionBase& ValueNode = TypeMacroValue != nullptr ? *TypeMacroValue : *Value.Node;

		const FTypePositionValueWords& Words = *Context.GetQueryData<FTypePositionValueWords>();
		if (HasUnsupportedTypeFormNotReported(Words, ValueNode))
		{
			// TODO: a value with `first` in it, and a form with attributes
			return false;
		}
		if (TypeMacroValue != nullptr)
		{
			if (!IsModuleOrSnippet(*Value.Scope.Get()) && HasMacroNamed(ValueNode, Words.BlockMacro))
			{
				// TODO: `block{..}`, which is reported in the scope of the `type` (AnalyzeMacroCall_Block, LSA:20615-20619) and
				// is a code block in the scope of a function or a class, which the analysis of the expression is in
				return false;
			}
			if (Words.TaskMacros.ContainsByPredicate([&ValueNode](const uLang::CUTF8String& Word) { return HasMacroNamed(ValueNode, Word); }))
			{
				// TODO: a `task`, which is the unknown type and an error where the signature of `task` is not known yet
				// (InstantiateTaskType, LSA:23777-23801)
				return false;
			}
			TArray<uLang::CUTF8String> DataNames;
			if (!AreTypeScopeDefinitionsHandled(Value, ValueNode, DataNames))
			{
				return false;
			}
		}
		if (bParametricClass)
		{
			// TODO: a value in a member of the class of a parametric type, where a name may mean a type variable of the
			// function: with the body of a parametric type
			return false;
		}
		if (ValueNode.GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
		{
			// A type alias named in the arguments of a call that closes a ring of types is an error there, as in a type: as
			// !TypeAlias->IsInitialized() in the TypeAlias case of AnalyzeIdentifier (LSA:14099-14108)
			FTypeExpressionScope RingScope;
			RingScope.Scope = Value.Scope;
			RingScope.Root = Value.Root;
			TArray<const VerseInc::CExprIdentifierUnresolved*> Closing;
			const VerseInc::CExpressionBase* Argument = static_cast<const VerseInc::CExprInvocation&>(ValueNode).GetArgument().Get();
			if (Argument != nullptr && !FindArgumentRingUses(Context, Project, RingScope, *Argument, true, Closing))
			{
				return false;
			}
			for (const VerseInc::CExprIdentifierUnresolved* Identifier : Closing)
			{
				const uLang::CUTF8String Name(Identifier->_Symbol.GetText());
				ReportGlitch(OutGlitches, *Identifier, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
					uLang::CUTF8String("The type of type alias `%s` depends on itself.", Name.AsCString()));
			}
		}
		bool bNamesMember = false;
		if (bFunction)
		{
			TArray<uLang::CUTF8String> MemberNames;
			for (const FFunctionMember& Member : Context.Execute(FunctionMembersQuery, Definition).Get()->Members)
			{
				MemberNames.Add(Member.Name);
			}
			bNamesMember = NamesAnyOutsideUnsupportedTypeForms(Words, ValueNode, MemberNames);
			bool bInReturnTypeMacro = false;
			if (bNamesMember && (TypeMacroValue != nullptr || !DefinitionNode.ValueDomain() || !FindUnder(*DefinitionNode.ValueDomain(), *Value.Node, false, bInReturnTypeMacro)))
			{
				// TODO: a value in the type of a parameter that names a parameter or type variable of the function: what the
				// name means there is of how far the analysis of the signature has come (FFunctionState), which the analysis
				// of a body reads of a signature that is done
				return false;
			}
		}

		FAnalyzedExpression Tree;
		Tree.Member = Declaration.Node.Member;
		FExpressionAnalysis Analysis{Context, Project, Declaration.Node, Value.Scope, GetUploadedAtFNVersion(*Value.Scope.Get()), {}, Tree, OutGlitches};
		Analysis.bFormsNotImplemented = true;

		// The return type is analyzed once every parameter and type variable has its type (LSA:10028-10036): a name of
		// one means there what it means in the body
		FFunctionState ClassFunction;
		FFunctionState FunctionState;
		if (bNamesMember)
		{
			FTypeExpressionScope SignatureScope;
			if (!GetMemberScope(Context, Project, Declaration.Scope, Declaration.Node, ClassFunction, SignatureScope) || !MakeBodyFunctionState(Context, Project, Definition, FunctionState))
			{
				return false;
			}
			FunctionState.Enclosing = SignatureScope.Function;
			Analysis.FunctionState = &FunctionState;
		}
		FTypeExpressionScope TypeRoot;
		TypeRoot.Scope = Value.Scope;
		TypeRoot.Root = Value.Root;
		Analysis.TypeRoot = &TypeRoot;

		// The context the definition is analyzed in, as a member of its scope. The types of a signature are analyzed with
		// the default context, in the function (LSA:9423, 9990, 10036).
		FExprCtx ExprCtx;
		if (Declaration.Kind == EDeclarationKind::UnionVariant)
		{
			// The value domain of a variant is analyzed with the default context, in the union (LSA:7233)
			ExprCtx = MakeDefaultExprCtx(Context);
		}
		else if (!GetMemberContext(Context, Project, Declaration.Scope, ExprCtx, Analysis.Self))
		{
			return false;
		}
		if (bFunction)
		{
			ExprCtx = MakeDefaultExprCtx(Context);
			Analysis.Function = Definition;
		}
		if (TypeMacroValue != nullptr)
		{
			// A context of its own, with the effects of compile time (LSA:8179)
			ExprCtx = MakeDefaultExprCtx(Context);
			ExprCtx.bAllowReservedUnderscoreFunctionIdentifier = true;
			Analysis.bTypeScopeRoot = true;
		}
		else
		{
			ExprCtx = ExprCtx.WithResultIsUsedAsType(Context.Execute(BuiltInTableQuery).Get()->EffectSets, Analysis.UploadedAtFNVersion);
		}

		CollectRootLocals(Analysis, ValueNode);
		if (bData)
		{
			// The data is the data member its value domain is analyzed in (LSA:21781)
			Analysis.DataMembers.Push(Definition);
		}

		// The value domain of data is read by GetFunctionTypes (LSA:21789), any other by GetTypeTypes
		int32 Node = -1;
		FTypeTypes Types;
		if (!AnalyzeExpression(Analysis, ValueNode, ExprCtx, Node))
		{
			return false;
		}
		if (HasDataWithNoTypeYet(Analysis, Value))
		{
			// TODO: data that is written after the definition, or that the position does not tell of: the legacy analyzer
			// reports the name and the data has no type (LSA:14075-14083)
			return false;
		}
		if (TypeMacroValue != nullptr)
		{
			// An expression that is no error is reported, and the macro call is an error (LSA:8217-8229)
			if (HasUnknownTypeOfDefinition(Analysis))
			{
				return false;
			}
			const TQueryHandle<FType>& ResultType = Analysis.Tree.Nodes[Node].ResultType;
			if (!ResultType.IsNullOrEmpty() && !IsUnknownType(Analysis, ResultType))
			{
				// On the node the expression became
				const VerseInc::CExpressionBase* GlitchNode = FindMappedNode(Analysis, Node);
				if (GlitchNode == nullptr)
				{
					return false;
				}
				ReportGlitch(OutGlitches, *GlitchNode, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported,
					"type does not yet support subexpressions other than function declarations and 'where' clauses.");
			}
			return CheckLocals(Analysis) && ReplaceFlowTypes(Analysis);
		}
		const bool bValueDomain = bData && DefinitionNode.ValueDomain().Get() == Value.Node;
		if (!(bValueDomain ? GetFunctionTypes(Analysis, Node, Types) : GetTypeTypes(Analysis, Node, Types)))
		{
			return false;
		}
		if (Types.Tag != ETypeTypesTag::NotFunction && Types.Tag != ETypeTypesTag::Error)
		{
			// No value of IsValueInTypePosition is a type or a function.
			// TODO: the types the result of a call denotes, which the analysis of the type does not answer: what the call
			// itself reports is reported
			if (Value.bTypeNotHandled)
			{
				bNotHandled = true;
			}
			else if (Types.Tag != ETypeTypesTag::Type || Value.NegativeType.IsNullOrEmpty() || Types.NegativeType != Value.NegativeType || Types.PositiveType != Value.PositiveType)
			{
				return false;
			}
		}
		else if (!Value.NegativeType.IsNullOrEmpty())
		{
			// The analysis of the type said the types of the return type, and the call is an error
			return false;
		}
		if (HasUnknownTypeOfDefinition(Analysis))
		{
			// TODO: a value with a name in it whose type has the unknown type. The type may be the one the value is
			// written in, or one that needs it: the legacy analyzer then comes to a definition whose analysis is in progress
			// and reports that it depends on itself (LSA:14099-14108, 23815-23825), which the analysis of the type knows
			// and the analysis of the value after it does not
			return false;
		}
		return CheckLocals(Analysis) && ReplaceFlowTypes(Analysis);
	}

	// Whether a name of the tree means data that may have no type where Value is analyzed: data of a module by GetDataUse,
	// and data of a class that is a `var`, of another class than the declaration, or not written before the declaration
	bool HasDataWithNoTypeYet(const FExpressionAnalysis& Analysis, const FTypePositionValue& Value) const
	{
		FTypeExpressionScope Scope;
		Scope.Scope = Value.Scope;
		Scope.Root = Value.Root;

		// The value domain of data of a module: the use of data written after it is reported by the analysis of the name
		const bool bModuleData = Declaration.Kind == EDeclarationKind::Data && IsModuleOrSnippet(*Declaration.Scope.Get());
		const FAnalyzedExpression& Tree = Analysis.Tree;
		for (const FAnalyzedNode& Node : Tree.Nodes)
		{
			if (Node.GetNodeType() != VerseInc::EAstNodeType::Identifier_Data || Node.Data < 0)
			{
				continue;
			}
			const TQueryHandle<FDefinition>& DataHandle = Tree.Identifiers[Node.Data].Definition;
			if (DataHandle.Identity.IsZero() || !IsSourceMember(*DataHandle.Get()) || DataHandle.Get()->Kind != EDeclarationKind::Data)
			{
				continue;
			}
			const FDefinition& Data = *DataHandle.Get();
			if (IsModuleOrSnippet(*Data.Scope.Get()))
			{
				if (!bModuleData && GetDataUse(Context, Project, Scope, DataHandle) != EDataUse::HasType)
				{
					return true;
				}
			}
			else if (Data.Scope.Get()->Kind == EScopeKind::Class)
			{
				if (Data.bVar || Data.Scope != Declaration.Scope
					|| !Context.Execute(DefinitionOrdinalQuery, DataHandle).Get()->IsAtOrBefore(*Context.Execute(DefinitionOrdinalQuery, Definition).Get()))
				{
					return true;
				}
			}
		}
		return false;
	}

	// Whether a name or a call of the tree has the unknown type in its type and no child of it does: the type is that of a
	// definition
	static bool HasUnknownTypeOfDefinition(FExpressionAnalysis& Analysis)
	{
		const FAnalyzedExpression& Tree = Analysis.Tree;
		for (const FAnalyzedNode& Node : Tree.Nodes)
		{
			if ((!IsIdentifierNode(Node.GetNodeType()) && Node.GetNodeType() != VerseInc::EAstNodeType::Invoke_Invocation) || !IsUnknownType(Analysis, Node.ResultType))
			{
				continue;
			}
			bool bFromChild = false;
			for (int32 Child = Node.FirstChild; Child < Node.FirstChild + Node.NumChildren; ++Child)
			{
				bFromChild = bFromChild || IsUnknownType(Analysis, Tree.Nodes[Tree.Children[Child]].ResultType);
			}
			const bool bLocal = Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Data && Node.Data >= 0 && Tree.FindLocal(Tree.Identifiers[Node.Data].Definition) != -1;
			if (!bFromChild && !bLocal)
			{
				// A local of the value is no definition whose analysis is in progress
				return true;
			}
		}
		return false;
	}

	void Analyze()
	{
		const VerseInc::CExprDefinition& DefinitionNode = static_cast<const VerseInc::CExprDefinition&>(*Declaration.Node.Get());
		if (Declaration.Kind == EDeclarationKind::Data)
		{
			// As DataDefinitionTypeQuery, which makes no definition of an extension field
			const VerseInc::CExpressionBase* ValueDomain = DefinitionNode.ValueDomain().Get();
			if (GetDataMemberName(Declaration) != nullptr && ValueDomain != nullptr)
			{
				CollectMemberTypeExpression(*ValueDomain);
			}
		}
		else if (Declaration.Kind == EDeclarationKind::Function)
		{
			CollectSignature();
		}
		else if (Declaration.Kind == EDeclarationKind::UnionVariant)
		{
			// As UnionVariantTypeQuery
			if (const VerseInc::CExpressionBase* ValueDomain = DefinitionNode.ValueDomain().Get())
			{
				CollectMemberTypeExpression(*ValueDomain);
			}
		}
		else if (const VerseInc::CExpressionBase* Aliased = GetAliasedExpression(Context, Declaration))
		{
			// As DeclaredTypeQuery
			CollectMemberTypeExpression(*Aliased);
		}
		else
		{
			// TODO: a value that is a super type, which SuperTypesQuery does not analyze: a call there is not handled
			EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
			const VerseInc::CExprMacroCall* ClassMacro = GetClassMacroCall(Context, Declaration, ClassKind);
			if (ClassMacro != nullptr && ClassMacro->Clauses().Num() == 2 && Context.Execute(SuperTypesQuery, Project, Definition).Get()->Kind == ESuperTypesKind::NotHandled)
			{
				for (const uLang::TSRef<VerseInc::CExpressionBase>& SuperType : ClassMacro->Clauses()[0].Exprs())
				{
					bNotHandled = bNotHandled || HasCall(*Context.GetQueryData<FTypePositionValueWords>(), *SuperType);
				}
			}
		}

		for (const FTypePositionValue& Value : Values)
		{
			if (Values.ContainsByPredicate([&Value](const FTypePositionValue& Other) { bool bInMacro = false; return Other.Node != Value.Node && FindUnder(*Other.Node, *Value.Node, false, bInMacro); }))
			{
				// Under another value, whose analysis is of this one too
				continue;
			}
			if (Value.Node->GetNodeType() == VerseInc::EAstNodeType::Definition)
			{
				// TODO: a definition where a type is written is one of the scope the type is analyzed in (AnalyzeDefinition),
				// which no query lists: what its own analysis and that of its value report, and what the scope reports of it
				bNotHandled = bNotHandled || !Value.bTypeMacroData || !ReportDataInTypeMacro(Value);
				continue;
			}

			VerseLegacy::EDiagnostic FormId{};
			uLang::CUTF8String FormMessage;
			bool bFormNotHandled = false;
			if (GetUnsupportedTypeForm(*Context.GetQueryData<FTypePositionValueWords>(), *Value.Node, FormId, FormMessage, bFormNotHandled))
			{
				// Reported by the analysis of the type
				continue;
			}

			FGlitchList ValueGlitches;
			if (AnalyzeValue(Value, ValueGlitches))
			{
				Append(Glitches, ValueGlitches);
			}
			else
			{
				bNotHandled = true;
			}
		}
	}
};
} // namespace

// The kind of what Name means from Scope, if it is a plain name of one type definition of the source that is no parametric
// type. False if it is none.
static bool GetNamedSourceTypeKind(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExprIdentifierUnresolved& Name, EDefinitionKind& OutKind)
{
	if (Name.Context() || Name.Qualifier() || Name.HasAttributes() || GetOverriddenMembers(Context, Scope.Scope, Name) != EOverriddenMembers::None)
	{
		return false;
	}
	const FIdentifierLookup Lookup = LookupIdentifier(Context, Scope.Scope, Name);
	return Lookup.Kind == EIdentifierLookupKind::Scope && Lookup.Resolved.Kind == EResolvedKind::Definition && IsSourceMember(*Lookup.Resolved.Definition.Get())
		&& Lookup.Resolved.Definition.Get()->Kind == EDeclarationKind::TypeDefinition && GetDefinitionKind(Context, *Lookup.Resolved.Definition.Get(), OutKind);
}

// Whether Name is a plain name that means, from Scope, data of a module of the source
static bool IsModuleDataNamed(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExprIdentifierUnresolved& Name)
{
	if (Name.Context() || Name.Qualifier() || Name.HasAttributes() || GetOverriddenMembers(Context, Scope.Scope, Name) != EOverriddenMembers::None)
	{
		return false;
	}
	const FIdentifierLookup Lookup = LookupIdentifier(Context, Scope.Scope, Name);
	return Lookup.Kind == EIdentifierLookupKind::Scope && Lookup.Resolved.Kind == EResolvedKind::Definition && IsSourceMember(*Lookup.Resolved.Definition.Get())
		&& Lookup.Resolved.Definition.Get()->Kind == EDeclarationKind::Data && IsModuleOrSnippet(*Lookup.Resolved.Definition.Get()->Scope.Get());
}

// Whether Name is a plain name that means, from Scope, one function of the source that is a parametric union
static bool IsParametricUnionNamed(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExprIdentifierUnresolved& Name)
{
	if (Name.Context() || Name.Qualifier() || Name.HasAttributes() || GetOverriddenMembers(Context, Scope.Scope, Name) != EOverriddenMembers::None)
	{
		return false;
	}
	const FIdentifierLookup Lookup = LookupIdentifier(Context, Scope.Scope, Name);
	return Lookup.Kind == EIdentifierLookupKind::Scope && Lookup.Resolved.Kind == EResolvedKind::Definition && IsSourceMember(*Lookup.Resolved.Definition.Get())
		&& Lookup.Resolved.Definition.Get()->Kind == EDeclarationKind::Function && GetUnionMacroCall(Context, *Lookup.Resolved.Definition.Get()) != nullptr;
}

// Whether Name is a plain name that means, from Scope, a built-in type whose values are no types: not `type`
static bool IsBuiltInValueTypeNamed(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExprIdentifierUnresolved& Name)
{
	if (Name.Context() || Name.Qualifier() || Name.HasAttributes() || GetOverriddenMembers(Context, Scope.Scope, Name) != EOverriddenMembers::None)
	{
		return false;
	}
	const FIdentifierLookup Lookup = LookupIdentifier(Context, Scope.Scope, Name);
	if (Lookup.Kind != EIdentifierLookupKind::Scope || Lookup.Resolved.Kind != EResolvedKind::Definition || !IsBuiltIn(*Lookup.Resolved.Definition.Get()))
	{
		return false;
	}
	const FBuiltInDefinition& BuiltIn = *Lookup.Resolved.Definition.Get()->BuiltIn.Get();
	if (BuiltIn.Kind != EDefinitionKind::TypeAlias)
	{
		return false;
	}
	const ETypeKind Kind = GetNormalType(BuiltIn.AliasType).Get()->Kind;
	return IsNoSubtypeOfTypeKind(Kind) || Kind == ETypeKind::Void || Kind == ETypeKind::Any || Kind == ETypeKind::Comparable;
}

bool IsValueInTypePosition(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& Node)
{
	if (Scope.bAttribute || Scope.bSuperType)
	{
		// TODO: a value where an attribute or a super type is written (LSA:6250): with attributes as expression roots, and
		// with the super types
		return false;
	}

	const FTypePositionValueWords& Words = *Context.GetQueryData<FTypePositionValueWords>();
	const VerseInc::EAstNodeType NodeType = Node.GetNodeType();
	bool bValue = false;
	if (NodeType == VerseInc::EAstNodeType::Invoke_MakeTuple)
	{
		bValue = true;
	}
	else if (NodeType == VerseInc::EAstNodeType::MacroCall)
	{
		// As AnalyzeIdentifier takes the word of a built-in macro, with no qualifier and no context, before any lookup (LSA:14698-14741)
		const VerseInc::CExprMacroCall& MacroCall = static_cast<const VerseInc::CExprMacroCall&>(Node);
		const VerseInc::CExpressionBase& Name = *MacroCall.Name();
		bValue = Words.ValueMacros.ContainsByPredicate([&Name](const uLang::CUTF8String& Word) { return VerseInc::IsPlainIdentifier(Name, Word); })
			|| Words.ControlMacros.ContainsByPredicate([&Name](const uLang::CUTF8String& Word) { return VerseInc::IsPlainIdentifier(Name, Word); });
		if (VerseInc::IsPlainIdentifier(Name, Words.BlockMacro) && Scope.Scope.Get()->Kind == EScopeKind::Function && MacroCall.Clauses().Num() == 1)
		{
			// In a function the clause is analyzed as a code block there (AnalyzeMacroCall_Block, LSA:20609-20646): the tuple
			// of what its commas separate, or else what its last expression is
			const VerseInc::CExprMacroCall::CClause& Clause = MacroCall.Clauses()[0];
			if (Clause.Exprs().Num() > 1 && Clause.Form() == VerseLegacy::Verse::Vst::Clause::EForm::NoSemicolonOrNewline)
			{
				bValue = true;
			}
			else if (Clause.Exprs().Num() > 0)
			{
				const VerseInc::CExpressionBase& Last = *Clause.Exprs().Last();
				const VerseInc::EAstNodeType LastType = Last.GetNodeType();
				bValue = LastType == VerseInc::EAstNodeType::Literal_Number || LastType == VerseInc::EAstNodeType::Literal_Char || LastType == VerseInc::EAstNodeType::Literal_String
					|| IsValueInTypePosition(Context, Scope, Last);
			}
		}

		// `c{..}` where `c` names a class, struct or interface of the source that is no parametric type: an instance of it, or
		// an error
		EDefinitionKind Kind = EDefinitionKind::Data;
		if (!bValue && MacroCall.Clauses().Num() == 1 && !MacroCall.HasAttributes() && Name.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved
			&& GetNamedSourceTypeKind(Context, Scope, static_cast<const VerseInc::CExprIdentifierUnresolved&>(Name), Kind))
		{
			bValue = Kind == EDefinitionKind::Class;
		}

		// `d{..}` where `d` names data of a module: what the name reports, or an instance of what is no class
		if (!bValue && MacroCall.Clauses().Num() == 1 && !MacroCall.HasAttributes() && Name.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved
			&& IsModuleDataNamed(Context, Scope, static_cast<const VerseInc::CExprIdentifierUnresolved&>(Name)))
		{
			bValue = true;
		}
	}
	else if (NodeType == VerseInc::EAstNodeType::Invoke_UnaryArithmetic)
	{
		// The negation of a number folds into the literal (AnalyzeUnaryArithmetic, LSA:17134-17166)
		const VerseInc::CExpressionBase& Operand = *static_cast<const VerseInc::CExprUnaryArithmetic&>(Node).Operand();
		bValue = Operand.GetNodeType() == VerseInc::EAstNodeType::Literal_Number
			|| (Operand.GetNodeType() != VerseInc::EAstNodeType::Invoke_UnaryArithmetic && IsOperatorOfValues(Context, Scope, Words.Operators.Negate));
	}
	else if (NodeType == VerseInc::EAstNodeType::Invoke_BinaryArithmetic)
	{
		// A function of the source with the operator's name may return a type: each is asked
		bValue = IsOperatorOfValues(Context, Scope, Words.Operators.Arithmetic[static_cast<int32>(static_cast<const VerseInc::CExprBinaryArithmetic&>(Node).Op())]);
	}
	else if (NodeType == VerseInc::EAstNodeType::Invoke_Invocation)
	{
		// `c(..)` and `c[..]` where `c` names a class, struct, interface, enumeration or union of the source that is no
		// parametric type: a value of it, or an error. And `u.V(..)` where `u` names such a union: a value of the union.
		const VerseInc::CExpressionBase* Callee = static_cast<const VerseInc::CExprInvocation&>(Node).GetCallee().Get();

		// `class{..}(..)`, and a call of such a call: the macro of a nominal type that is no value of a definition is an
		// error, and so is each call of it, whose argument is not analyzed and makes no definition
		const VerseInc::CExpressionBase* Innermost = Callee;
		while (Innermost != nullptr && Innermost->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
		{
			Innermost = static_cast<const VerseInc::CExprInvocation&>(*Innermost).GetCallee().Get();
		}
		if (Innermost != nullptr && Innermost->GetNodeType() == VerseInc::EAstNodeType::MacroCall
			&& GetDefinitionMacro(Context, static_cast<const VerseInc::CExprMacroCall&>(*Innermost)) != EDefinitionMacro::None)
		{
			return true;
		}

		const VerseInc::CExprIdentifierUnresolved* Called = Callee != nullptr && Callee->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved
			? static_cast<const VerseInc::CExprIdentifierUnresolved*>(Callee) : nullptr;
		const VerseInc::CExprIdentifierUnresolved* TypeName = Called;
		if (Called != nullptr && Called->Context())
		{
			TypeName = Called->Context()->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved
				? static_cast<const VerseInc::CExprIdentifierUnresolved*>(Called->Context().Get()) : nullptr;
		}
		EDefinitionKind Kind = EDefinitionKind::Data;
		if (TypeName != nullptr && !Called->Qualifier() && GetNamedSourceTypeKind(Context, Scope, *TypeName, Kind))
		{
			bValue = TypeName == Called ? Kind == EDefinitionKind::Class || Kind == EDefinitionKind::Enumeration || Kind == EDefinitionKind::Union : Kind == EDefinitionKind::Union;
		}
		else if (TypeName != nullptr && TypeName == Called)
		{
			// `int(..)` and `void()`: a value of a built-in type that is no type of types, or an error
			bValue = IsBuiltInValueTypeNamed(Context, Scope, *TypeName);
		}
		else if (Called != nullptr && !Called->Qualifier() && Called->Context() && Called->Context()->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
		{
			// `q(..).V(..)` where `q` names a parametric union of the source: a value of an instance of it, or an error
			const VerseInc::CExpressionBase* Instantiated = static_cast<const VerseInc::CExprInvocation&>(*Called->Context()).GetCallee().Get();
			bValue = Instantiated != nullptr && Instantiated->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved
				&& IsParametricUnionNamed(Context, Scope, static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Instantiated));
		}
	}
	else if (NodeType == VerseInc::EAstNodeType::Invoke_MakeRange)
	{
		// A range is no type, and is reported where it is no clause of a `for`
		bValue = true;
	}
	else if (NodeType == VerseInc::EAstNodeType::Flow_Return)
	{
		// A `return` is no type, and is reported where it is in no body of a function
		bValue = true;
	}
	// TODO: every other value, which may denote a type: a call, a definition, a block, `if`, a macro. With the ring finder
	// following what a value in a type position names.

	// TODO: a definition in the value is a definition of the scope the type is analyzed in (AnalyzeDefinition), which no
	// query lists: with definitions in a type position
	return bValue && !HasDefinition(Context, Node);
}

void AnalyzeValueInTypePosition(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& Node, FTypeExpression& Result)
{
	check(Result.Kind == ETypeExpressionKind::NotHandled);
	if (!IsValueInTypePosition(Context, Scope, Node))
	{
		return;
	}

	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	Result.PositiveType = Result.NegativeType;
	Result.Definition = TQueryHandle<FDefinition>();
	if (Scope.Values != nullptr)
	{
		Scope.Values->Add(FTypePositionValue{&Node, Scope.Scope, Scope.Root});
	}
}

// Whether TypeType is `type`, the type of every type
static bool IsAnyTypeType(const FTypeType& TypeType)
{
	return GetNormalType(TypeType.NegativeType).Get()->Kind == ETypeKind::False && GetNormalType(TypeType.PositiveType).Get()->Kind == ETypeKind::Any;
}

void AnalyzeFunctionCallInTypePosition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprInvocation& Invocation,
	const TQueryHandle<FDefinition>& Function, FTypeExpression& Result)
{
	check(Result.Kind == ETypeExpressionKind::NotHandled);
	if (Scope.bAttribute || Scope.bSuperType || HasDefinition(Context, Invocation))
	{
		// TODO: where an attribute or a super type is written, which TypePositionValuesQuery does not come to, and a
		// definition in an argument
		return;
	}

	const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Function).Get();
	check(Signature.Kind == EFunctionSignatureKind::HasSignature);
	FTypePositionValue Value{&Invocation, Scope.Scope, Scope.Root};
	const FType& ReturnType = *GetNormalType(Signature.PositiveType.Get()->ReturnType).Get();
	const FTypeType* TypeType = ReturnType.As<FTypeType>();
	if (IsNoSubtypeOfTypeKind(ReturnType.Kind))
	{
		// What is no type is the unknown type
		Result.Kind = ETypeExpressionKind::IsType;
		Result.NegativeType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
		Result.PositiveType = Result.NegativeType;
		Result.Definition = TQueryHandle<FDefinition>();
	}
	else if (TypeType != nullptr && (Signature.PositiveType.Get()->TypeVariables.IsEmpty() || IsAnyTypeType(*TypeType)))
	{
		// The result of the call is of the return type, whatever the call reports: the types that type of types has. `type`
		// has no type variable of the function in it, so the call instantiates it to itself.
		Result.Kind = ETypeExpressionKind::IsType;
		Result.NegativeType = TypeType->NegativeType;
		Result.PositiveType = TypeType->PositiveType;
		Result.Definition = TQueryHandle<FDefinition>();
		Value.NegativeType = Result.NegativeType;
		Value.PositiveType = Result.PositiveType;
	}
	else
	{
		// TODO: the return type of a function with type variables, which the call instantiates; a closed function; a
		// result below `type` by the relation, whose types are flow types
		Value.bTypeNotHandled = true;
	}
	if (Scope.Values != nullptr && !Scope.Values->ContainsByPredicate([&Invocation](const FTypePositionValue& Other) { return Other.Node == &Invocation; }))
	{
		Scope.Values->Add(MoveTemp(Value));
	}
}

void AnalyzeDataCallInTypePosition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprInvocation& Invocation,
	const TQueryHandle<FDefinition>& Data, FTypeExpression& Result)
{
	check(Result.Kind == ETypeExpressionKind::NotHandled);
	if (Scope.bAttribute || Scope.bSuperType || HasDefinition(Context, Invocation) || GetDataUse(Context, Project, Scope, Data) != EDataUse::HasType)
	{
		// TODO: where an attribute or a super type is written, a definition in an argument, and data that has no type
		// where the call is analyzed, which the callee reports
		return;
	}
	const FDataDefinitionType& DataType = *Context.Execute(DataDefinitionTypeQuery, Project, Data).Get();
	const FFunctionType* FunctionType = DataType.Kind == EDataDefinitionTypeKind::HasType ? GetNormalType(DataType.PositiveType).Get()->As<FFunctionType>() : nullptr;
	if (FunctionType == nullptr || !FunctionType->TypeVariables.IsEmpty() || !IsNoSubtypeOfTypeKind(GetNormalType(FunctionType->ReturnType).Get()->Kind))
	{
		// TODO: data that is no function, which the call reports, and a function whose result may be a type
		return;
	}

	// What is no type is the unknown type
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	Result.PositiveType = Result.NegativeType;
	Result.Definition = TQueryHandle<FDefinition>();
	if (Scope.Values != nullptr && !Scope.Values->ContainsByPredicate([&Invocation](const FTypePositionValue& Other) { return Other.Node == &Invocation; }))
	{
		Scope.Values->Add(FTypePositionValue{&Invocation, Scope.Scope, Scope.Root});
	}
}

void AnalyzeValueInTypeMacro(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExprMacroCall& MacroCall, const VerseInc::CExpressionBase& Value, FTypeExpression& Result)
{
	check(Result.Kind == ETypeExpressionKind::NotHandled);
	if (Scope.bAttribute || Scope.bSuperType)
	{
		// TODO: where an attribute or a super type is written, which TypePositionValuesQuery does not come to
		return;
	}

	// The macro call is an error whatever the expression is (LSA:8217-8229)
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	Result.PositiveType = Result.NegativeType;
	Result.Definition = TQueryHandle<FDefinition>();
	if (Scope.Values != nullptr)
	{
		Scope.Values->Add(FTypePositionValue{&MacroCall, Scope.Scope, Scope.Root});
	}
}

void AnalyzeDataInTypeMacro(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExprDefinition& Definition, FTypeExpression& Result)
{
	check(Result.Kind == ETypeExpressionKind::NotHandled);
	const VerseInc::CExpressionBase* Element = Definition.Element().Get();
	const VerseInc::CExpressionBase* ValueDomain = Definition.ValueDomain().Get();
	if (Element == nullptr || Element->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved || Element->HasAttributes() || Definition.HasAttributes() || ValueDomain == nullptr
		|| Definition.Value())
	{
		// TODO: data with a value, which is analyzed in the scope of the `type`; data with no value domain, `var`, a type
		// definition, attributes
		return;
	}
	const VerseInc::CExprIdentifierUnresolved& Name = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Element);
	const FScope& TypeScope = *Scope.Scope.Get();
	const bool bMember = IsModuleOrSnippet(TypeScope) || (TypeScope.Kind == EScopeKind::Class && IsModuleOrSnippet(*TypeScope.Parent.Get()));
	if (Name.Context() || Name.Qualifier() || Scope.bAttribute || Scope.bSuperType || Scope.Function != nullptr || !bMember)
	{
		// TODO: a signature, where the data may shadow a parameter; a body, an attribute and a super type, which
		// TypePositionValuesQuery does not come to
		return;
	}
	if (ValueDomain->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved
		|| !IsBuiltInValueTypeNamed(Context, Scope, static_cast<const VerseInc::CExprIdentifierUnresolved&>(*ValueDomain)))
	{
		// TODO: every other type, with what the legacy analyzer reports of the type of data (ValidateNonAttributeType) and
		// of a value domain that names the data, which is in the scope it is analyzed in; an error, of which the macro is
		// not reported
		return;
	}

	// The macro call is an error
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	Result.PositiveType = Result.NegativeType;
	Result.Definition = TQueryHandle<FDefinition>();
	if (Scope.Values != nullptr)
	{
		FTypePositionValue Value{&Definition, Scope.Scope, Scope.Root};
		Value.bTypeMacroData = true;
		Scope.Values->Add(MoveTemp(Value));
	}
}

void AnalyzeUnsupportedInTypePosition(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& Node, FTypeExpression& Result)
{
	check(Result.Kind == ETypeExpressionKind::NotHandled);
	if (Scope.bAttribute)
	{
		// TODO: where an attribute is written: with attributes as expression roots
		return;
	}

	VerseLegacy::EDiagnostic Id{};
	uLang::CUTF8String Message;
	bool bNotHandled = false;
	if (!GetUnsupportedTypeForm(*Context.GetQueryData<FTypePositionValueWords>(), Node, Id, Message, bNotHandled) || bNotHandled)
	{
		return;
	}

	// The form is an error, of which what reads the type makes the unknown type and reports nothing (MaybeFunctionTypes,
	// LSA:23540-23546)
	ReportGlitch(Scope, Node, Id, Message);
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	Result.PositiveType = Result.NegativeType;
	Result.Definition = TQueryHandle<FDefinition>();
	if (Scope.Values != nullptr)
	{
		Scope.Values->Add(FTypePositionValue{&Node, Scope.Scope, Scope.Root});
	}
}

namespace
{
// Whether MacroCall is `block{..}` with no attributes, where no attribute is written
bool IsBlockMacro(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExprMacroCall& MacroCall)
{
	// TODO: attributes on the macro or its name (MaybeAppendAttributesNotAllowedError), and what ValidateMacroForm reports
	return !Scope.bAttribute && VerseInc::IsPlainIdentifier(*MacroCall.Name(), Context.GetQueryData<FTypePositionValueWords>()->BlockMacro) && !MacroCall.HasAttributes()
		&& !MacroCall.Name()->HasAttributes() && VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1);
}
} // namespace

// The name the legacy analyzer analyzes first of Node: a plain name itself, else the first of what is left of the dot of a
// name, of what a call calls, or the plain name that is the qualifier of a name with no dot (AnalyzeIdentifier,
// LSA:14452-14482; AnalyzeInvocation, LSA:16552-16564). Null if there is none, or if a node on the way has attributes.
static const VerseInc::CExprIdentifierUnresolved* FindFirstName(const VerseInc::CExpressionBase& Node)
{
	const VerseInc::CExpressionBase* First = &Node;
	while (First != nullptr && !First->HasAttributes())
	{
		if (First->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
		{
			First = static_cast<const VerseInc::CExprInvocation&>(*First).GetCallee().Get();
			continue;
		}
		if (First->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			return nullptr;
		}
		const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*First);
		if (Identifier.Context())
		{
			if (Identifier.Qualifier())
			{
				return nullptr;
			}
			First = Identifier.Context().Get();
			continue;
		}
		if (!Identifier.Qualifier())
		{
			return &Identifier;
		}
		const VerseInc::CExpressionBase& Qualifier = *Identifier.Qualifier();
		if (Qualifier.GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved || Qualifier.HasAttributes())
		{
			return nullptr;
		}
		const VerseInc::CExprIdentifierUnresolved& QualifierName = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Qualifier);
		return QualifierName.Context() || QualifierName.Qualifier() ? nullptr : &QualifierName;
	}
	return nullptr;
}

bool IsMacroWordNotCalled(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier)
{
	const FTypePositionValueWords& Words = *Context.GetQueryData<FTypePositionValueWords>();
	const uLang::CUTF8StringView Name = Identifier._Symbol.GetText();
	return !Identifier.Context() && !Identifier.Qualifier() && !(Words.TypeMacro.ToStringView() == Name)
		&& IsMacroWord(Words.MacroWords, Name, GetUploadedAtFNVersion(*Scope.Get()), Context.Execute(BuildSettingsQuery).Get()->bEnableUnions);
}

// As AnalyzeDefinition of Definition, which has no left side: TryAnalyzeDefinitionLhs reports that a definition is expected
// (AppendExpectedDefinitionError, LSA:24207-24214), and the definition is an error as one whose left side cannot be
// defined (LSA:20914-20938). Nothing under it is analyzed.
static void ReportDefinitionWithNoLhs(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExprDefinition& Definition, FTypeExpression& Result)
{
	ReportGlitch(Scope, Definition, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedDefinition, "Expected definition but found ':' operator.");
	ReportGlitch(Scope, Definition, VerseLegacy::EDiagnostic::ErrSemantic_LhsNotDefineable);
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	Result.PositiveType = Result.NegativeType;
	Result.Definition = TQueryHandle<FDefinition>();
}

void AnalyzeLhsNotDefineableInTypeMacro(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExprDefinition& Definition, FTypeExpression& Result)
{
	check(Result.Kind == ETypeExpressionKind::NotHandled);
	const VerseInc::CExpressionBase* Element = Definition.Element().Get();
	if (Scope.bAttribute || Scope.bSuperType || Definition.HasAttributes() || (Element != nullptr && Element->HasAttributes()))
	{
		// TODO: where an attribute or a super type is written, and a definition with attributes
		return;
	}
	if (Element == nullptr)
	{
		ReportDefinitionWithNoLhs(Context, Scope, Definition, Result);
		return;
	}
	if (Element->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved || Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation
		|| IsDefinitionLhsDefineable(Definition))
	{
		// TODO: what TryAnalyzeDefinitionLhs reports of a call (LSA:22946-23004)
		return;
	}

	// Nothing under the definition is analyzed, and it is no value to analyze
	ReportGlitch(Scope, Definition, VerseLegacy::EDiagnostic::ErrSemantic_LhsNotDefineable);
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	Result.PositiveType = Result.NegativeType;
	Result.Definition = TQueryHandle<FDefinition>();
}

void AnalyzeMacroWordInTypePosition(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier, FTypeExpression& Result)
{
	check(Result.Kind == ETypeExpressionKind::NotHandled);
	const FTypePositionValueWords& Words = *Context.GetQueryData<FTypePositionValueWords>();
	const VerseInc::CExprIdentifierUnresolved* Word = FindFirstName(Identifier);
	if (Word == nullptr || Word->GetMappedVstNode().Member.IsNullOrEmpty())
	{
		// TODO: a word with a qualifier, which is analyzed before the word is taken (LSA:14452-14482), and one with
		// attributes (MaybeAppendAttributesNotAllowedError)
		return;
	}
	const uLang::CUTF8StringView Name = Word->_Symbol.GetText();
	if (Words.TypeMacro.ToStringView() == Name
		|| !IsMacroWord(Words.MacroWords, Name, GetUploadedAtFNVersion(*Scope.Scope.Get()), Context.Execute(BuildSettingsQuery).Get()->bEnableUnions))
	{
		return;
	}

	// The word is an error, and so is what is made of an error
	ReportGlitch(Scope, *Word, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Can't use built-in macros other than to invoke them.");
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	Result.PositiveType = Result.NegativeType;
}

void AnalyzeMacroWordCallInTypePosition(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExprInvocation& Invocation, FTypeExpression& Result)
{
	check(Result.Kind == ETypeExpressionKind::NotHandled);
	const VerseInc::CExprIdentifierUnresolved* Word = FindFirstName(Invocation);
	if (Word != nullptr)
	{
		AnalyzeMacroWordInTypePosition(Context, Scope, *Word, Result);
	}
}

void AnalyzeDefinitionInTypePosition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprDefinition& Definition,
	FTypeExpression& Result)
{
	check(Result.Kind == ETypeExpressionKind::NotHandled);
	const VerseInc::CExpressionBase* Element = Definition.Element().Get();
	if (!Scope.bAttribute && Scope.Function == nullptr && IsModuleOrSnippet(*Scope.Scope.Get()))
	{
		// A definition of the module, as any the legacy analyzer comes to (AnalyzeDefinition): a type alias and a type
		// denote the type they define, as their name does
		const SAstNodeRef MemberNode = MakeAstNodeRef(Scope.Root, Definition);
		const TQueryHandle<FDefinition> Member = Context.Execute(DefinitionQuery, MemberNode, TLazyQueryHandle<FScope>(Scope.Scope), EDefinitionSite::Member);
		EDefinitionKind Kind = EDefinitionKind::Data;
		if (IsDeclarationInType(Context, Scope.Scope, MemberNode) && GetDefinitionKind(Context, *Member.Get(), Kind)
			&& (Kind == EDefinitionKind::TypeAlias || Kind == EDefinitionKind::Class || Kind == EDefinitionKind::Enumeration || Kind == EDefinitionKind::Union))
		{
			// The use is of the declaration the definition is written in, also where the definition is the whole expression
			FTypeExpressionScope AroundScope = Scope;
			AroundScope.Root = GetScopeDeclarationAround(Context, Scope.Scope, MemberNode);
			if (GetRingUse(Context, Project, AroundScope, Member) != ERingUse::None)
			{
				// TODO: a definition that names what it is written in: the legacy analyzer comes to it in the task of that
				// definition's type
				return;
			}
			const FDeclaredType& Declared = *Context.Execute(DeclaredTypeQuery, Project, Member).Get();
			if (Declared.Kind != ETypeExpressionKind::IsType)
			{
				return;
			}
			Result.Kind = ETypeExpressionKind::IsType;
			Result.NegativeType = Declared.NegativeType;
			Result.PositiveType = Declared.PositiveType;
			return;
		}
	}

	if (Scope.bAttribute || Definition.HasAttributes() || (Element != nullptr && Element->HasAttributes()))
	{
		// TODO: where an attribute is written, and a definition with attributes
		return;
	}
	if (Element != nullptr && IsImportDefinition(Context, Definition))
	{
		// As AnalyzeImport: the left side is a simple name, and an `import` is a direct member of a module or snippet. One
		// where a type is written is in another definition, or in the scope of one: an error, whose types are the unknown type.
		if (Definition.ValueDomain() || static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Element).Context())
		{
			ReportGlitch(Scope, *Element, VerseLegacy::EDiagnostic::ErrSemantic_LhsNotDefineable);
		}
		else
		{
			ReportGlitch(Scope, Definition, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "`import` may currently only occur in module scope.");
		}
		Result.Kind = ETypeExpressionKind::IsType;
		Result.NegativeType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
		Result.PositiveType = Result.NegativeType;
		Result.Definition = TQueryHandle<FDefinition>();
		return;
	}
	if (Scope.bSuperType)
	{
		// TODO: where a super type is written
		return;
	}
	if (Element == nullptr)
	{
		ReportDefinitionWithNoLhs(Context, Scope, Definition, Result);
		return;
	}

	FTypeExpression Defined;
	FGlitchList Glitches;
	if (Element->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		const VerseInc::CExprIdentifierUnresolved& Name = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Element);
		if (Name.Context() || Name.Qualifier() || !Definition.ValueDomain())
		{
			// TODO: an extension field and a qualified name, and data with no value domain, whose type is that of its value
			// once that is analyzed
			return;
		}

		// The data's type is what its value domain denotes, and the definition is read as a value of that type
		FTypeExpressionScope DomainScope = Scope;
		DomainScope.Glitches = &Glitches;
		DomainScope.Values = nullptr;
		FTypeExpression Domain;
		AnalyzeTypeTypes(Context, Project, DomainScope, *Definition.ValueDomain(), Domain);
		if (Domain.Kind != ETypeExpressionKind::IsType)
		{
			return;
		}
		AnalyzeValueTypeTypes(Context, Scope, Domain.PositiveType, "data definition", Defined);
		if (Defined.Kind == ETypeExpressionKind::NotHandled || (Defined.Kind == ETypeExpressionKind::IsType && !IsUnknownType(Domain.PositiveType)))
		{
			// TODO: data whose type is a type of types, which denotes a type: with the definition as one of its scope
			return;
		}
	}
	else if (Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
	{
		const VerseInc::CExprInvocation& Invocation = static_cast<const VerseInc::CExprInvocation&>(*Element);
		const VerseInc::CExpressionBase* Callee = Invocation.GetCallee().Get();
		if (Callee == nullptr || Callee->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved || Callee->HasAttributes()
			|| static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Callee).Context() || static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Callee).Qualifier()
			|| Invocation._CallsiteBracketStyle == VerseInc::CExprInvocation::EBracketingStyle::SquareBrackets)
		{
			// TODO: an extension method, a qualified name, and a function with specifiers, which may be closed and then is a
			// type where data is typed (ETypeTypesTag::Function)
			return;
		}
		const VerseInc::CExpressionBase* Argument = Invocation.GetArgument().Get();
		if (Argument == nullptr || Argument->GetNodeType() != VerseInc::EAstNodeType::Invoke_MakeTuple || !static_cast<const VerseInc::CExprMakeTuple&>(*Argument).IsEmpty()
			|| Argument->HasAttributes() || !Definition.ValueDomain())
		{
			// TODO: a function with parameters or with no return type: the analysis of its signature, which reports and may
			// make a type with the unknown type in it, an error that is not reported again
			return;
		}

		// With no parameter the return type means in the function what it means around it
		FTypeExpressionScope ReturnScope = Scope;
		ReturnScope.Glitches = &Glitches;
		ReturnScope.Values = nullptr;
		FTypeExpression ReturnType;
		AnalyzeTypeTypes(Context, Project, ReturnScope, *Definition.ValueDomain(), ReturnType);
		if (ReturnType.Kind != ETypeExpressionKind::IsType || IsUnknownType(ReturnType.PositiveType) || !Glitches.Glitches.IsEmpty())
		{
			// TODO: as above, and a return type that names the function
			return;
		}

		if (!Definition.Value())
		{
			// A function with no body that is of no class is an error (the attributes task of AnalyzeFunctionDefinition,
			// LSA:10232-10237). A signature's types are of the function's scope.
			const FScope& DefinitionScope = *Scope.Scope.Get();
			if (DefinitionScope.Kind == EScopeKind::Function || IsModuleOrSnippet(DefinitionScope))
			{
				ReportGlitch(Glitches, Definition, VerseLegacy::EDiagnostic::ErrSemantic_UnexpectedAbstractFunction);
			}
			else if (DefinitionScope.Kind != EScopeKind::Class)
			{
				// TODO: in a union
				return;
			}
			// TODO: in a class that is not abstract it is an abstract function of that class
			// (ErrSemantic_AbstractFunctionInNonAbstractClass)
		}

		// A function that is not closed is no type (MaybeFunctionTypes, LSA:23551-23558)
		Defined.Kind = ETypeExpressionKind::NotType;
		Defined.ErrorDesc = "function definition";
	}
	else if (!IsDefinitionLhsDefineable(Definition))
	{
		// As AnalyzeDefinition of a left side that cannot be defined (LSA:20914-20938): an error, whose types are the unknown
		// type. Nothing under the definition is analyzed, and it is no value to analyze.
		ReportGlitch(Scope, Definition, VerseLegacy::EDiagnostic::ErrSemantic_LhsNotDefineable);
		Result.Kind = ETypeExpressionKind::IsType;
		Result.NegativeType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
		Result.PositiveType = Result.NegativeType;
		Result.Definition = TQueryHandle<FDefinition>();
		return;
	}
	else
	{
		// TODO: `var` and `live`
		return;
	}

	if (Scope.Glitches != nullptr)
	{
		Append(*Scope.Glitches, Glitches);
	}
	Result = MoveTemp(Defined);
	Result.Definition = TQueryHandle<FDefinition>();
	if (Scope.Values != nullptr)
	{
		Scope.Values->Add(FTypePositionValue{&Definition, Scope.Scope, Scope.Root});
	}
}

bool ReportMacroFormInTypePosition(const FTypeExpressionScope& Scope, const VerseInc::CExprMacroCall& MacroCall, VerseInc::ESimpleMacroForm AllowedForms)
{
	VerseLegacy::EDiagnostic Glitch{};
	if (VerseInc::ValidateMacroForm(MacroCall, AllowedForms, VerseInc::EMacroClauseTag::None, Glitch))
	{
		return false;
	}
	ReportGlitch(Scope, MacroCall, Glitch, Glitch == VerseLegacy::EDiagnostic::ErrSyntax_UnexpectedClauseTag ? "Unexpected clause tag for macro." : "");
	return true;
}

bool IsCodeBlockInTypePosition(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& Node)
{
	return Node.GetNodeType() == VerseInc::EAstNodeType::MacroCall && Scope.Scope.Get()->Kind == EScopeKind::Function
		&& IsBlockMacro(Context, Scope, static_cast<const VerseInc::CExprMacroCall&>(Node));
}

// The names of the identifiers at and under Node
static void CollectIdentifierNames(const VerseInc::CAstNode& Node, TArray<uLang::CUTF8StringView>& OutNames)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		OutNames.Add(static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node)._Symbol.GetText());
	}
	Node.VisitChildrenLambda([&OutNames](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		CollectIdentifierNames(Child, OutNames);
	});
}

// The names the definitions at and under Node may define: every identifier of the left side of each
static void CollectDefinedNames(const VerseInc::CAstNode& Node, TArray<uLang::CUTF8StringView>& OutNames)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition && static_cast<const VerseInc::CExprDefinition&>(Node).Element())
	{
		CollectIdentifierNames(*static_cast<const VerseInc::CExprDefinition&>(Node).Element(), OutNames);
	}
	Node.VisitChildrenLambda([&OutNames](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		CollectDefinedNames(Child, OutNames);
	});
}

// Whether each `using{..}` at and under Node is of one plain name that is among NoTypeLocals
static bool UsesOnly(const FTypePositionValueWords& Words, const VerseInc::CAstNode& Node, const TArray<uLang::CUTF8StringView>& NoTypeLocals)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::MacroCall && VerseInc::IsPlainIdentifier(*static_cast<const VerseInc::CExprMacroCall&>(Node).Name(), Words.UsingMacro))
	{
		const VerseInc::CExprMacroCall& Using = static_cast<const VerseInc::CExprMacroCall&>(Node);
		if (Using.Clauses().Num() != 1 || Using.Clauses()[0].Exprs().Num() != 1)
		{
			// An error, which adds nothing to the scope
			return true;
		}
		const VerseInc::CExpressionBase& Operand = *Using.Clauses()[0].Exprs()[0];
		if (Operand.GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			return false;
		}
		const VerseInc::CExprIdentifierUnresolved& Name = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Operand);
		return !Name.Context() && !Name.Qualifier() && NoTypeLocals.Contains(Name._Symbol.GetText());
	}
	bool bOnly = true;
	Node.VisitChildrenLambda([&bOnly, &Words, &NoTypeLocals](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bOnly = bOnly && UsesOnly(Words, Child, NoTypeLocals);
	});
	return bOnly;
}

const VerseInc::CExpressionBase* GetSignatureBlockValue(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExprMacroCall& MacroCall)
{
	if (!IsCodeBlockInTypePosition(Context, Scope, MacroCall))
	{
		return nullptr;
	}
	const VerseInc::CExprMacroCall::CClause& Clause = MacroCall.Clauses()[0];
	if (Clause.Exprs().Num() == 1)
	{
		return Clause.Exprs()[0].Get();
	}
	if (Clause.Exprs().Num() == 0 || Clause.Form() == VerseLegacy::Verse::Vst::Clause::EForm::NoSemicolonOrNewline)
	{
		// TODO: the tuple the commas of a clause make
		return nullptr;
	}

	// The statements before the last expression are analyzed as those of a code block, whose locals the last expression
	// may name and whose `using`s it is looked up through. A `using` of a local with no type stated adds nothing to the
	// scope: the local has no type where the block is analyzed (AnalyzeMacroCall_Using, LSA:7776-7781).
	const FTypePositionValueWords& Words = *Context.GetQueryData<FTypePositionValueWords>();
	const VerseInc::CExpressionBase& Last = *Clause.Exprs().Last();
	TArray<uLang::CUTF8StringView> DefinedNames;
	TArray<uLang::CUTF8StringView> NoTypeLocals;
	for (int32 Index = 0; Index + 1 < Clause.Exprs().Num(); ++Index)
	{
		const VerseInc::CExpressionBase& Statement = *Clause.Exprs()[Index];
		if (!UsesOnly(Words, Statement, NoTypeLocals))
		{
			// TODO: a `using` of the block, through which the last expression is looked up
			return nullptr;
		}
		CollectDefinedNames(Statement, DefinedNames);
		if (Statement.GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(Statement);
			if (!Definition.ValueDomain() && Definition.Element() && Definition.Element()->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
			{
				NoTypeLocals.Add(static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Definition.Element())._Symbol.GetText());
			}
		}
	}
	if (!UsesOnly(Words, Last, NoTypeLocals))
	{
		// TODO: as above
		return nullptr;
	}
	if (Last.GetNodeType() == VerseInc::EAstNodeType::MacroCall && VerseInc::IsPlainIdentifier(*static_cast<const VerseInc::CExprMacroCall&>(Last).Name(), Words.UsingMacro))
	{
		return &Last;
	}
	TArray<uLang::CUTF8StringView> LastNames;
	CollectIdentifierNames(Last, LastNames);
	if (LastNames.ContainsByPredicate([&DefinedNames](const uLang::CUTF8StringView& Name) { return DefinedNames.Contains(Name); }))
	{
		// TODO: a last expression that names what a statement of the block defines
		return nullptr;
	}
	return &Last;
}

void AnalyzeBlockInTypePosition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprMacroCall& MacroCall,
	FTypeExpression& Result)
{
	check(Result.Kind == ETypeExpressionKind::NotHandled);
	if (!IsBlockMacro(Context, Scope, MacroCall))
	{
		return;
	}
	const FScope& ScopeData = *Scope.Scope.Get();
	if (IsModuleOrSnippet(ScopeData))
	{
		// Neither a control scope nor a class: the macro is an error (LSA:20615-20619)
		ReportGlitch(Scope, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_InvalidContextForBlock);
		Result.Kind = ETypeExpressionKind::IsType;
		Result.NegativeType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
		Result.PositiveType = Result.NegativeType;
		return;
	}
	if (ScopeData.Kind != EScopeKind::Function)
	{
		// TODO: in a class, where the block is analyzed after the types, and in any other scope
		return;
	}
	if (MacroCall.Clauses()[0].Exprs().Num() == 0)
	{
		// The type of an empty code block is `void`, which is no type of types
		Result.Kind = ETypeExpressionKind::NotType;
		Result.ErrorDesc = "code block";
		return;
	}
	const VerseInc::CExpressionBase* Value = GetSignatureBlockValue(Context, Scope, MacroCall);
	if (Value == nullptr)
	{
		return;
	}
	const FTypePositionValueWords& Words = *Context.GetQueryData<FTypePositionValueWords>();
	if (Value->GetNodeType() == VerseInc::EAstNodeType::MacroCall && VerseInc::IsPlainIdentifier(*static_cast<const VerseInc::CExprMacroCall&>(*Value).Name(), Words.UsingMacro))
	{
		const VerseInc::CExprMacroCall& Using = static_cast<const VerseInc::CExprMacroCall&>(*Value);
		if (MacroCall.Clauses()[0].Exprs().Num() == 1 || Using.HasAttributes() || Using.Clauses().Num() != 1 || Using.Clauses()[0].Exprs().Num() != 1)
		{
			// TODO: a `using` that is the one expression of the block, and one that is an error
			return;
		}

		// A `using` is of the type `void`, which is no type of types: reported by the analysis of the block as a value
		Result.Kind = ETypeExpressionKind::IsType;
		Result.NegativeType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
		Result.PositiveType = Result.NegativeType;
		if (Scope.Values != nullptr)
		{
			Scope.Values->Add(FTypePositionValue{&MacroCall, Scope.Scope, Scope.Root});
		}
		return;
	}

	// The type of a code block is that of its last expression, and the block is what is read as a type. A block with
	// statements before it is analyzed as a value, which reports what its last expression reports too.
	const bool bStatements = MacroCall.Clauses()[0].Exprs().Num() > 1;
	FTypeExpressionScope ValueScope = Scope;
	if (bStatements)
	{
		ValueScope.Glitches = nullptr;
		ValueScope.UseChecks = nullptr;
		ValueScope.Values = nullptr;
		ValueScope.MapKeys = nullptr;
		ValueScope.Operands = nullptr;
	}
	FTypeExpression ValueType;
	AnalyzeTypeExpression(Context, Project, ValueScope, *Value, ValueType);
	FTypePositionValue BlockValue{&MacroCall, Scope.Scope, Scope.Root};
	if (ValueType.Kind == ETypeExpressionKind::IsType)
	{
		Result.Kind = ETypeExpressionKind::IsType;
		Result.NegativeType = ValueType.NegativeType;
		Result.PositiveType = ValueType.PositiveType;
		// The types may be ones the query of the signature is making, which are not read here
		const TQueryHandle<FType> UnknownType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
		if (ValueType.NegativeType != UnknownType && ValueType.PositiveType != UnknownType)
		{
			BlockValue.NegativeType = ValueType.NegativeType;
			BlockValue.PositiveType = ValueType.PositiveType;
		}
	}
	else if (ValueType.Kind == ETypeExpressionKind::NotType && bStatements)
	{
		// Reported by the analysis of the block as a value
		Result.Kind = ETypeExpressionKind::IsType;
		Result.NegativeType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
		Result.PositiveType = Result.NegativeType;
	}
	else if (ValueType.Kind == ETypeExpressionKind::NotType)
	{
		Result.Kind = ETypeExpressionKind::NotType;
		Result.ErrorDesc = "code block";
	}
	if (bStatements && Result.Kind != ETypeExpressionKind::NotHandled && Scope.Values != nullptr)
	{
		Scope.Values->Add(MoveTemp(BlockValue));
	}
}

void TypePositionValuesQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	const FDefinition& Declaration = *Definition.Get();
	check(IsSourceMember(Declaration));

	FTypePositionValues Values{Context, Project, Definition, Declaration};
	Values.Analyze();

	FDefinitionValidation Result;
	Result.bNotHandled = Values.bNotHandled;
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Values.Glitches));
}
