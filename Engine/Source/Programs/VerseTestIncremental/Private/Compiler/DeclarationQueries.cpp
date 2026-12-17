// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/DeclarationQueries.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryRegistry.h"

#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/Symbol.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"
#include "uLang/Common/Text/UTF8StringView.h"
#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"

#include <cstring>

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - takes the module the member is in, and outputs it
// 3 - reads the words that decide a kind from its data
// 4 - takes the scope the member is written in, and outputs it in place of the module
// 5 - a definition whose value is a `module` macro is of the kind Module
// 6 - outputs a definition, which a built-in definition and a module are too
// 7 - takes where the definition is written: a parameter and a type variable of a function are definitions
// 8 - a macro call is a `using`, a `block` or an `assert keep` only by its plain name, with no qualifier or context
// 9 - a member of a class, where a definition with no value domain is data, and an enumerator
// 10 - a definition in an expression, where one with no value domain is data
// 11 - a definition says where it is written
// 12 - reports a member of a snippet or of the body of a `module{..}` that is no definition
// 13 - a type, a `module{..}` and an `import` whose left side cannot be defined are no definitions; reports the form of the
//      left side of a member of a snippet, of the body of a `module{..}` and of a class
// 14 - an identifier in an expression is data of its name: the key or the value of `Key -> Value : Domain` in an iteration
// 15 - a macro call in an expression is data with no name: the value of a `case`
// 16 - a variant of a union
// 17 - a class, an enumeration, a union and a `module{..}` of a snippet or of the body of a `module{..}` whose macro has
//      clauses it does not take are no definitions, and the macro is reported
// 18 - an extension method whose extension field name is too long for a symbol is an error
static constexpr uint32 GDefinitionQueryVersion = 18;

// 1 - initial version
// 2 - keyed by the root the module is under
static constexpr uint32 GModuleDefinitionQueryVersion = 2;

// 1 - initial version
static constexpr uint32 GGeneratedLocalQueryVersion = 1;

// 1 - initial version
// 2 - takes the module the snippet is in
// 3 - a declaration's node is in the handle of its top-level member
// 4 - takes the scope of the snippet
// 5 - outputs handles of DefinitionQuery, each an FDefinition
// 6 - has the type aliases and types written in the types of a member, after the member
// 7 - none of those under an `if` or an `X^`
// 8 - has the type alias that is the name of a macro that a `using` has as its operand
// 9 - has the function that a `using` has as its operand
// 10 - has the data that is the name of a macro written in a type of a member
static constexpr uint32 GSnippetDeclarationsQueryVersion = 10;

// 1 - initial version
// 2 - takes and outputs handles of DefinitionQuery, each an FDefinition
// 3 - has the type aliases and types written in the types of a member, after the member
// 4 - none of those under an `if` or an `X^`
// 5 - has the type alias that is the name of a macro that a `using` has as its operand
// 6 - has the function that a `using` has as its operand
// 7 - has the data that is the name of a macro written in a type of a member
static constexpr uint32 GModuleBodyDeclarationsQueryVersion = 7;

// 1 - initial version
// 2 - lists the built-in definitions
// 3 - reads the module of the built-in definitions from its data
// 4 - lists the built-in definitions of /Verse.org/Native too, each asked for by its module and name
// 5 - takes the handle of each built-in definition from the table
// 6 - makes each declaration with the scope of its snippet; the modules a Verse path implies are members
// 7 - lists the members of the bodies of the `module{..}` definitions that give the module a part, and says which names have
//     a `module{..}` definition
// 8 - a name has handles of DefinitionQuery, each an FDefinition
// 9 - a built-in name has the FDefinition handles the table has of it
// 10 - comes to the parts package by package, which is not the order of the module's parts
// 11 - a `generator(..)` call that is a type and whose left side cannot be defined is no member; says of which names a
//      declaration is one that may be no definition
// 12 - a type alias whose value is a definition is no member where the package's upload version makes an error of it
static constexpr uint32 GModuleMembersQueryVersion = 12;

// 1 - initial version
// 2 - says whether the name has a `module{..}` definition
// 3 - a name has handles of DefinitionQuery, each an FDefinition
// 4 - a built-in name has the FDefinition handles the table has of it
// 5 - says whether a declaration of the name is one that may be no definition
static constexpr uint32 GModuleMemberQueryVersion = 5;

// 1 - initial version
// 2 - each path with the root its module is under; the modules of the compat constraint roots
static constexpr uint32 GProjectModulePathsQueryVersion = 2;

// 1 - initial version
// 2 - a context that is no definition, as a tuple, makes no definitions
// 3 - the parameters of `var F()`
static constexpr uint32 GFunctionMembersQueryVersion = 3;

// 1 - initial version
static constexpr uint32 GFunctionMemberQueryVersion = 1;

// 1 - initial version
// 2 - a definition written in a type of a member is after the members
// 3 - a definition under an `if` or an `X^` in a type of a member is not written in a type
static constexpr uint32 GDefinitionOrdinalQueryVersion = 3;

// The words of the language that decide what a member declares
struct FDeclarationWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// A call of one of these is a type: `subtype`, `tuple`
	TOffsetArray<FOffsetString> TypeCalls;

	// A call of one of these is a type unless a definition of that name is in scope: the `castable_subtype` family
	TOffsetArray<FOffsetString> TypeUnlessDefinedCalls;

	// `generator`
	FOffsetString GeneratorCall;

	// `import`
	FOffsetString ImportCall;

	// A macro of one of these is a type: `class`, `struct` and the like
	TOffsetArray<FOffsetString> TypeMacros;

	// `module`
	FOffsetString ModuleMacro;

	// The macros of TypeMacros that take `Macro{}` or `Macro(){}`, and those that take `Macro{}` alone as `module` does
	TOffsetArray<FOffsetString> TwoClauseTypeMacros;
	TOffsetArray<FOffsetString> OneClauseTypeMacros;

	// `using`
	FOffsetString UsingMacro;

	// `block`
	FOffsetString BlockMacro;

	// `assert keep`
	FOffsetString AssertKeepMacro;
};
NESS_REFLECT_STRUCT(, FDeclarationWords, void, TypeCalls, TypeUnlessDefinedCalls, GeneratorCall, ImportCall, TypeMacros, ModuleMacro, TwoClauseTypeMacros, OneClauseTypeMacros,
	UsingMacro, BlockMacro, AssertKeepMacro);

// From the reserved symbols of the legacy compiler
static FDeclarationWords MakeDeclarationWords()
{
	using namespace VerseInc;

	FDeclarationWords Words;
	for (const EReservedSymbol Symbol : {EReservedSymbol::Subtype, EReservedSymbol::Tuple})
	{
		Words.TypeCalls.Add(GetReservedSymbol(Symbol));
	}
	for (const EReservedSymbol Symbol : {EReservedSymbol::CastableSubtype, EReservedSymbol::ConcreteSubtype, EReservedSymbol::CastableConcreteSubtype})
	{
		Words.TypeUnlessDefinedCalls.Add(GetReservedSymbol(Symbol));
	}
	Words.GeneratorCall = GetReservedSymbol(EReservedSymbol::Generator);
	Words.ImportCall = GetReservedSymbol(EReservedSymbol::Import);
	for (const EReservedSymbol Symbol : {EReservedSymbol::Enum, EReservedSymbol::Interface, EReservedSymbol::Class,
			 EReservedSymbol::Struct, EReservedSymbol::Type, EReservedSymbol::Union, EReservedSymbol::Scoped})
	{
		Words.TypeMacros.Add(GetReservedSymbol(Symbol));
	}
	Words.ModuleMacro = GetReservedSymbol(EReservedSymbol::Module);
	for (const EReservedSymbol Symbol : {EReservedSymbol::Class, EReservedSymbol::Struct, EReservedSymbol::Interface})
	{
		Words.TwoClauseTypeMacros.Add(GetReservedSymbol(Symbol));
	}
	for (const EReservedSymbol Symbol : {EReservedSymbol::Enum, EReservedSymbol::Union})
	{
		Words.OneClauseTypeMacros.Add(GetReservedSymbol(Symbol));
	}
	Words.UsingMacro = GetReservedSymbol(EReservedSymbol::Using);
	Words.BlockMacro = GetReservedSymbol(EReservedSymbol::Block);
	Words.AssertKeepMacro = "assert keep";
	return Words;
}

void AddDeclarationWords(FQueryRegistration& Registration)
{
	Registration.AddData(MakeDeclarationWords());
}

static void RegisterDeclarationQueries(IQuerySession& Session)
{
	AddDeclarationWords(Session.RegisterQuery(&DefinitionQuery, "DefinitionQuery")
			.AddVersion(GDefinitionQueryVersion));

	Session.RegisterQuery(&ModuleDefinitionQuery, "ModuleDefinitionQuery")
		.AddVersion(GModuleDefinitionQueryVersion);

	Session.RegisterQuery(&GeneratedLocalQuery, "GeneratedLocalQuery")
		.AddVersion(GGeneratedLocalQueryVersion);

	Session.RegisterQuery(&SnippetDeclarationsQuery, "SnippetDeclarationsQuery")
		.AddVersion(GSnippetDeclarationsQueryVersion);

	Session.RegisterQuery(&ModuleBodyDeclarationsQuery, "ModuleBodyDeclarationsQuery")
		.AddVersion(GModuleBodyDeclarationsQueryVersion);

	Session.RegisterQuery(&ModuleMembersQuery, "ModuleMembersQuery")
		.AddVersion(GModuleMembersQueryVersion)
		.AddData(MakeBuiltInModule());

	Session.RegisterQuery(&ModuleMemberQuery, "ModuleMemberQuery")
		.AddVersion(GModuleMemberQueryVersion);

	Session.RegisterQuery(&ProjectModulePathsQuery, "ProjectModulePathsQuery")
		.AddVersion(GProjectModulePathsQueryVersion);

	Session.RegisterQuery(&FunctionMembersQuery, "FunctionMembersQuery")
		.AddVersion(GFunctionMembersQueryVersion);

	Session.RegisterQuery(&FunctionMemberQuery, "FunctionMemberQuery")
		.AddVersion(GFunctionMemberQueryVersion);

	Session.RegisterQuery(&DefinitionOrdinalQuery, "DefinitionOrdinalQuery")
		.AddVersion(GDefinitionOrdinalQueryVersion);
}
static const FQueryRegistrar GDeclarationQueriesRegistrar(&RegisterDeclarationQueries);

const char* ToString(EDeclarationKind Kind)
{
	switch (Kind)
	{
	case EDeclarationKind::NotADefinition: return "not a definition";
	case EDeclarationKind::NotDefinable: return "not definable";
	case EDeclarationKind::Using: return "using";
	case EDeclarationKind::Block: return "block";
	case EDeclarationKind::AssertKeep: return "assert keep";
	case EDeclarationKind::Function: return "function";
	case EDeclarationKind::TypeDefinition: return "type definition";
	case EDeclarationKind::Module: return "module";
	case EDeclarationKind::TypeUnlessDefined: return "type unless defined";
	case EDeclarationKind::TypeIfGenerators: return "type if generators";
	case EDeclarationKind::Import: return "import";
	case EDeclarationKind::TypeAlias: return "type alias";
	case EDeclarationKind::Data: return "data";
	case EDeclarationKind::Parameter: return "parameter";
	case EDeclarationKind::TypeVariable: return "type variable";
	case EDeclarationKind::Enumerator: return "enumerator";
	case EDeclarationKind::UnionVariant: return "union variant";
	}
	return "";
}

FOperatorNames MakeOperatorNames()
{
	FOperatorNames Names;
	Names.OperatorOpNamePrefix = "operator'";
	Names.PrefixOpNamePrefix = "prefix'";
	Names.PostfixOpNamePrefix = "postfix'";
	Names.OpNameSuffix = "'";
	Names.Negate = "prefix'-'";
	Names.Arithmetic = {"operator'+'", "operator'-'", "operator'*'", "operator'/'"};
	Names.Comparison = {"operator'<'", "operator'<='", "operator'>'", "operator'>='", "operator'='", "operator'<>'"};

	// Those IsReservedOperatorSymbol of the legacy analyzer leaves (LegacySemanticAnalyzer.cpp:24344-24365): the arithmetic
	// operators, `?` and the negation
	Names.Query = "operator'?'";
	Names.Call = "operator'()'";
	Names.OperatorOpNames = Names.Arithmetic;
	Names.OperatorOpNames.Add(Names.Query);
	Names.PrefixOpNames = {Names.Negate};
	return Names;
}

// As IsReservedOperatorSymbol (LegacySemanticAnalyzer.cpp:24344-24365)
bool IsReservedOperatorSymbol(const FOperatorNames& Names, const uLang::CUTF8StringView& Name)
{
	const auto IsOpName = [&Names, &Name](const FOffsetString& Prefix)
	{
		return Name.StartsWith(Prefix.ToStringView()) && Name.EndsWith(Names.OpNameSuffix.ToStringView());
	};
	const auto IsOneOf = [&Name](TConstArrayView<FOffsetString> Listed)
	{
		return Listed.ContainsByPredicate([&Name](const FOffsetString& Word) { return Word.ToStringView() == Name; });
	};

	if (IsOpName(Names.OperatorOpNamePrefix))
	{
		return !IsOneOf(Names.OperatorOpNames);
	}
	if (IsOpName(Names.PrefixOpNamePrefix))
	{
		return !IsOneOf(Names.PrefixOpNames);
	}
	return IsOpName(Names.PostfixOpNamePrefix);
}

uLang::CUTF8String MakeExtensionFieldOpName(const uLang::CUTF8StringView& Name)
{
	uLang::CUTF8StringBuilder OpName;
	OpName.Append("operator'.");
	OpName.Append(Name);
	OpName.Append("'");
	return OpName.MoveToString();
}

bool IsTooLongSymbol(const uLang::CUTF8StringView& Text)
{
	return Text.ByteLen() > static_cast<int32>(uLang::CSymbolTable::MaxSymbolLength);
}

namespace VerseInc
{
static const CExprIdentifierUnresolved* AsUnresolvedIdentifier(const CExpressionBase& Expression)
{
	return Expression.GetNodeType() == EAstNodeType::Identifier_Unresolved ? static_cast<const CExprIdentifierUnresolved*>(&Expression) : nullptr;
}

// As IsIdentifierSymbol of the legacy analyzer
bool IsPlainIdentifier(const CExpressionBase& Expression, const uLang::CUTF8String& Word)
{
	const CExprIdentifierUnresolved* Identifier = AsUnresolvedIdentifier(Expression);
	return Identifier != nullptr
		&& !Identifier->Context()
		&& !Identifier->Qualifier()
		&& Identifier->_Symbol.GetText() == Word.ToStringView();
}

static bool IsFormAllowed(ESimpleMacroForm A, ESimpleMacroForm B)
{
	return (static_cast<uint8>(A) & static_cast<uint8>(B)) != 0;
}

bool ValidateMacroForm(const CExprMacroCall& MacroCall, ESimpleMacroForm AllowedForms)
{
	return ValidateMacroForm(MacroCall, AllowedForms, EMacroClauseTag::None);
}

// TODO: the glitch, where a query that reports glitches calls it
bool ValidateMacroForm(const CExprMacroCall& MacroCall, ESimpleMacroForm AllowedForms, EMacroClauseTag AllowedTags)
{
	VerseLegacy::EDiagnostic Glitch{};
	return ValidateMacroForm(MacroCall, AllowedForms, AllowedTags, Glitch);
}

bool ValidateMacroForm(const CExprMacroCall& MacroCall, ESimpleMacroForm AllowedForms, EMacroClauseTag AllowedTags, VerseLegacy::EDiagnostic& OutGlitch)
{
	const int32 ClauseNum = MacroCall.Clauses().Num();

	// Check that the right number of clauses is present
	if (AllowedForms == ESimpleMacroForm::m0)
	{
		// The parser produces a single empty clause for these
		if (ClauseNum != 1)
		{
			OutGlitch = VerseLegacy::EDiagnostic::ErrSemantic_TooManyMacroClauses;
			return false;
		}
		if (MacroCall.Clauses()[0].Tag() != EMacroClauseTag::None)
		{
			OutGlitch = VerseLegacy::EDiagnostic::ErrSyntax_UnexpectedClauseTag;
			return false;
		}
		if (MacroCall.Clauses()[0].Exprs().Num())
		{
			OutGlitch = VerseLegacy::EDiagnostic::ErrSemantic_TooManyMacroClauses;
			return false;
		}
	}
	else if (ClauseNum > 2)
	{
		OutGlitch = VerseLegacy::EDiagnostic::ErrSemantic_TooManyMacroClauses;
		return false;
	}
	else if (ClauseNum == 2 && !IsFormAllowed(AllowedForms, ESimpleMacroForm::m2))
	{
		OutGlitch = VerseLegacy::EDiagnostic::ErrSemantic_TooManyMacroClauses;
		return false;
	}
	else if (ClauseNum == 1 && !IsFormAllowed(AllowedForms, ESimpleMacroForm::m1))
	{
		OutGlitch = IsFormAllowed(AllowedForms, ESimpleMacroForm::m0) ? VerseLegacy::EDiagnostic::ErrSemantic_TooManyMacroClauses : VerseLegacy::EDiagnostic::ErrSemantic_NotEnoughMacroClauses;
		return false;
	}

	// Check that clause tags are valid for simple forms (of, none)
	if (ClauseNum == 0)
	{
		return true;
	}

	const EMacroClauseTag Tag0 = MacroCall.Clauses()[0].Tag();
	if (ClauseNum == 1 && HasAnyTags(Tag0, AllowedTags))
	{
		return true;
	}
	if (ClauseNum == 2
		&& (Tag0 == EMacroClauseTag::None || Tag0 == EMacroClauseTag::Of)
		&& HasAnyTags(MacroCall.Clauses()[1].Tag(), AllowedTags))
	{
		return true;
	}

	OutGlitch = VerseLegacy::EDiagnostic::ErrSyntax_UnexpectedClauseTag;
	return false;
}

} // namespace VerseInc

const VerseInc::CExprInvocation* GetFunctionInvocation(const VerseInc::CExprDefinition& Definition)
{
	const VerseInc::CExpressionBase* Element = Definition.Element().Get();
	if (Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Var)
	{
		Element = static_cast<const VerseInc::CExprVar&>(*Element).Operand().Get();
	}
	return Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation ? static_cast<const VerseInc::CExprInvocation*>(Element) : nullptr;
}

const VerseInc::CExprIdentifierUnresolved* GetDefinedName(const VerseInc::CExprDefinition& Definition)
{
	const VerseInc::CExpressionBase* Element = Definition.Element().Get();
	while (Element != nullptr && (Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Var || Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Live))
	{
		Element = static_cast<const VerseInc::CExprUnaryOp&>(*Element).Operand().Get();
	}
	if (Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
	{
		Element = static_cast<const VerseInc::CExprInvocation&>(*Element).GetCallee().Get();
	}
	return Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved ? static_cast<const VerseInc::CExprIdentifierUnresolved*>(Element) : nullptr;
}

bool IsTypeDefinitionLhsDefineable(const FDefinition& Declaration, const VerseInc::CExprDefinition& Definition)
{
	const VerseInc::CExprIdentifierUnresolved* Name = GetDefinedName(Definition);
	return !Declaration.bVar && Name != nullptr && !Name->Context() && !Definition.ValueDomain();
}

bool IsDefinitionAsTypeAliasValue(const FDefinition& Declaration, uint32 UploadedAtFNVersion)
{
	if (Declaration.Kind != EDeclarationKind::TypeAlias || !VerseLegacy::VerseFN::UploadedAtFNVersion::DisallowDefinitionAsTypeAliasValue(UploadedAtFNVersion))
	{
		return false;
	}
	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	if (Node == nullptr || Node->GetNodeType() != VerseInc::EAstNodeType::Definition)
	{
		return false;
	}
	const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(*Node);
	return Definition.Value() && Definition.Value()->GetNodeType() == VerseInc::EAstNodeType::Definition;
}

const VerseInc::CExprIdentifierUnresolved* GetDataMemberName(const FDefinition& Declaration)
{
	if (Declaration.Kind != EDeclarationKind::Data)
	{
		return nullptr;
	}

	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	if (Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		// The key or the value of an iteration, which is its identifier
		return static_cast<const VerseInc::CExprIdentifierUnresolved*>(Node);
	}
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);

	// The identifier the definition names, as DefinitionQuery finds it
	const VerseInc::CExpressionBase* Element = static_cast<const VerseInc::CExprDefinition&>(*Node).Element().Get();
	if (Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Var)
	{
		Element = static_cast<const VerseInc::CExprVar&>(*Element).Operand().Get();
	}
	else if (Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Live)
	{
		Element = static_cast<const VerseInc::CExprLive&>(*Element).Operand().Get();
	}
	check(Element->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved);

	// An extension field is an error and no data member (AnalyzeDataDefinition, LSA:21296-21304)
	const VerseInc::CExprIdentifierUnresolved& Name = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Element);
	return Name.Context().IsValid() ? nullptr : &Name;
}

const VerseInc::CExprMacroCall* GetTypeMacroCall(const FDefinition& Declaration)
{
	if (Declaration.Kind != EDeclarationKind::TypeDefinition && Declaration.Kind != EDeclarationKind::Module)
	{
		return nullptr;
	}

	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);
	const VerseInc::CExpressionBase& Value = *static_cast<const VerseInc::CExprDefinition&>(*Node).Value();
	return Value.GetNodeType() == VerseInc::EAstNodeType::MacroCall ? static_cast<const VerseInc::CExprMacroCall*>(&Value) : nullptr;
}

namespace VerseInc
{
static bool IsPlainIdentifier(const CExpressionBase& Expression, TConstArrayView<FOffsetString> Words)
{
	for (const uLang::CUTF8String& Word : Words)
	{
		if (IsPlainIdentifier(Expression, Word))
		{
			return true;
		}
	}
	return false;
}

namespace
{

// The kind the value of a definition gives it, or Data if it gives none
EDeclarationKind GetValueKind(const CExpressionBase& Value, const FDeclarationWords& Words)
{
	const EAstNodeType NodeType = Value.GetNodeType();
	if (NodeType == EAstNodeType::Invoke_ArrayFormer
		|| NodeType == EAstNodeType::Invoke_GeneratorFormer
		|| NodeType == EAstNodeType::Invoke_MapFormer
		|| NodeType == EAstNodeType::Invoke_OptionFormer
		|| NodeType == EAstNodeType::Invoke_Subtype
		|| NodeType == EAstNodeType::Invoke_TupleType
		|| NodeType == EAstNodeType::Invoke_Arrow)
	{
		return EDeclarationKind::TypeDefinition;
	}

	if (NodeType == EAstNodeType::Invoke_Invocation)
	{
		const CExpressionBase& Callee = *static_cast<const CExprInvocation&>(Value).GetCallee();
		if (IsPlainIdentifier(Callee, Words.TypeCalls))
		{
			return EDeclarationKind::TypeDefinition;
		}
		if (IsPlainIdentifier(Callee, Words.TypeUnlessDefinedCalls))
		{
			return EDeclarationKind::TypeUnlessDefined;
		}
		if (IsPlainIdentifier(Callee, Words.GeneratorCall))
		{
			return EDeclarationKind::TypeIfGenerators;
		}
		if (IsPlainIdentifier(Callee, Words.ImportCall))
		{
			return EDeclarationKind::Import;
		}
		return EDeclarationKind::Data;
	}

	if (NodeType == EAstNodeType::MacroCall)
	{
		const CExpressionBase& MacroName = *static_cast<const CExprMacroCall&>(Value).Name();
		if (IsPlainIdentifier(MacroName, Words.TypeMacros))
		{
			return EDeclarationKind::TypeDefinition;
		}
		if (IsPlainIdentifier(MacroName, Words.ModuleMacro))
		{
			return EDeclarationKind::Module;
		}
	}

	return EDeclarationKind::Data;
}

// As TryAnalyzeDefinitionLhs and the choice AnalyzeDefinition makes in the legacy analyzer (LSA:22888-23014, 21278-21385), for a
// definition at module scope, or with bModuleOrSnippet false in a class. With Glitches, what they report of the form of the
// left side, and AnalyzeTypeDefinition and AnalyzeImport of theirs.
void DeclareDefinition(const CExprDefinition& Definition, const FDeclarationWords& Words, bool bModuleOrSnippet, FDefinition& Declaration, FGlitchList* Glitches)
{
	if (!Definition.Element())
	{
		Declaration.Kind = EDeclarationKind::NotADefinition;
		return;
	}

	const auto Report = [Glitches](const CExpressionBase& Node, VerseLegacy::EDiagnostic Id, const char* Message = "")
	{
		if (Glitches != nullptr)
		{
			ReportGlitch(*Glitches, Node, Id, Message);
		}
	};

	// id, var id, live id, id(..), var id(..), live id(..), (..).id(..)
	const CExpressionBase* Element = Definition.Element().Get();
	if (Element->GetNodeType() == EAstNodeType::Definition_Var)
	{
		const CExprVar& Var = static_cast<const CExprVar&>(*Element);
		Declaration.bVar = true;
		Declaration.bLive = Var._bIsLive;
		Element = Var.Operand().Get();
	}
	else if (Element->GetNodeType() == EAstNodeType::Definition_Live)
	{
		Declaration.bLive = true;
		Element = static_cast<const CExprLive&>(*Element).Operand().Get();
	}

	const CExprInvocation* Invocation = nullptr;
	if (Element->GetNodeType() == EAstNodeType::Invoke_Invocation)
	{
		Invocation = static_cast<const CExprInvocation*>(Element);
		Element = Invocation->GetCallee().Get();
	}

	const CExprIdentifierUnresolved* Identifier = AsUnresolvedIdentifier(*Element);
	if (Identifier == nullptr)
	{
		// As AnalyzeDefinition (LSA:21299-21307): an error takes the place of the definition
		Report(Definition, VerseLegacy::EDiagnostic::ErrSemantic_LhsNotDefineable);
		Declaration.Kind = EDeclarationKind::NotDefinable;
		return;
	}

	// A qualifier on the name is kept on the definition, and no lookup reads it (CDefinition::_Qualifier). Its checks are
	// CheckDefinitionQualifier's.
	if (Invocation != nullptr)
	{
		Declaration.Kind = EDeclarationKind::Function;
		Declaration.Name = Identifier->_Symbol.GetText();

		if (Identifier->Context())
		{
			const CExpressionBase* Context = Identifier->Context().Get();
			while (Context->GetNodeType() == EAstNodeType::Definition_Where)
			{
				Context = static_cast<const CExprWhere*>(Context)->Lhs().Get();
			}
			if (Context->GetNodeType() == EAstNodeType::Definition)
			{
				// An extension method, which the legacy analyzer rewrites to operator'.Name'(Lhs, Rhs)
				Declaration.Name = MakeExtensionFieldOpName(Identifier->_Symbol.GetText());
				if (IsTooLongSymbol(Declaration.Name.ToStringView()))
				{
					// As VerifyAddSymbol (LSA:22951-22952). The name is not cut to what a symbol holds.
					Report(*Identifier, VerseLegacy::EDiagnostic::ErrSemantic_TooLongIdentifier);
				}
			}
			else if (Context == Identifier->Context().Get() && Context->GetNodeType() == EAstNodeType::Invoke_MakeTuple)
			{
				// The function is defined all the same, with no parameter of the context
				Report(Definition, VerseLegacy::EDiagnostic::ErrSyntax_Unimplemented, static_cast<const CExprMakeTuple*>(Context)->IsEmpty()
					? "For now write context as (:tuple()) instead of ()."
					: "For now write context with explicit tuple type (Arg:tuple(Type1, Type2, ..)) instead of (Arg1:Type1, Arg2:Type2, ..).");
			}
			// TODO: ErrSyntax_Unimplemented of a tuple under a `where`, which the legacy analyzer reads as a tuple without
			// taking the `where` off (TryAnalyzeDefinitionLhs, LSA:22972)
		}

		// The function is defined all the same
		if (Invocation->_CallsiteBracketStyle == CExprInvocation::EBracketingStyle::SquareBrackets)
		{
			Report(Definition, VerseLegacy::EDiagnostic::ErrSemantic_SquareBracketFuncDefsDisallowed);
		}
		return;
	}

	Declaration.Kind = Definition.Value() ? GetValueKind(*Definition.Value(), Words) : EDeclarationKind::Data;
	if (Declaration.Kind == EDeclarationKind::TypeDefinition || Declaration.Kind == EDeclarationKind::Module)
	{
		// As AnalyzeTypeDefinition (LSA:22616-22623): the definition is of the form `id := ..`, and one that is not is an
		// error with nothing under it
		// TODO: a `castable_subtype` family call and `generator(..)`, which go there by what is in scope and by the package's
		// upload version, neither of which is read here
		if (!IsTypeDefinitionLhsDefineable(Declaration, Definition))
		{
			Report(*Definition.Element(), VerseLegacy::EDiagnostic::ErrSemantic_LhsNotDefineable);
			Declaration.Kind = EDeclarationKind::NotDefinable;
			return;
		}

		// As AnalyzeMacroCall_Class, AnalyzeMacroCall_Enum, AnalyzeMacroCall_Union and AnalyzeMacroCall_Module, which
		// AnalyzeTypeDefinition comes to in a module or snippet (LSA:5435, 6886, 7084, 5134): a macro with clauses it does
		// not take is an error, and no definition is made
		if (bModuleOrSnippet && Definition.Value()->GetNodeType() == EAstNodeType::MacroCall)
		{
			const CExprMacroCall& MacroCall = static_cast<const CExprMacroCall&>(*Definition.Value());
			const bool bTwoClauses = IsPlainIdentifier(*MacroCall.Name(), Words.TwoClauseTypeMacros);
			const bool bOneClause = IsPlainIdentifier(*MacroCall.Name(), Words.OneClauseTypeMacros) || IsPlainIdentifier(*MacroCall.Name(), Words.ModuleMacro);
			VerseLegacy::EDiagnostic FormGlitch{};
			if ((bTwoClauses || bOneClause) && !ValidateMacroForm(MacroCall, bTwoClauses ? ESimpleMacroForm::m1m2 : ESimpleMacroForm::m1, EMacroClauseTag::None, FormGlitch))
			{
				Report(MacroCall, FormGlitch, FormGlitch == VerseLegacy::EDiagnostic::ErrSyntax_UnexpectedClauseTag ? "Unexpected clause tag for macro." : "");
				Declaration.Kind = EDeclarationKind::NotDefinable;
				return;
			}
		}
	}
	else if (Declaration.Kind == EDeclarationKind::Import)
	{
		// As AnalyzeImport (LSA:22776-22793): the left side is a simple identifier. No element is an error node here.
		if (Definition.Element()->GetNodeType() != EAstNodeType::Identifier_Unresolved || Definition.ValueDomain())
		{
			Report(*Definition.Element(), VerseLegacy::EDiagnostic::ErrSemantic_LhsNotDefineable);
			Declaration.Kind = EDeclarationKind::NotDefinable;
			return;
		}
		if (Identifier->Context())
		{
			Report(*Identifier, VerseLegacy::EDiagnostic::ErrSemantic_LhsNotDefineable);
			Declaration.Kind = EDeclarationKind::NotDefinable;
			return;
		}
	}

	// With no value domain it is a type alias in a module or snippet alone (_Context._Scope->IsModuleOrSnippet(), LSA:21378)
	Declaration.Name = Identifier->_Symbol.GetText();
	if (Declaration.Kind == EDeclarationKind::Data && !Definition.ValueDomain() && bModuleOrSnippet)
	{
		Declaration.Kind = EDeclarationKind::TypeAlias;
	}
}

// As AnalyzeDefinitionExpression of the legacy analyzer. A macro is the built-in one only by its plain name (AnalyzeMacroCall,
// LSA:20259): a qualified name is an error (LSA:14370-14373) and a dotted one a member of what is on its left (LSA:14385).
EDeclarationKind GetMacroKind(const CExprMacroCall& MacroCall, const FDeclarationWords& Words)
{
	if (IsPlainIdentifier(*MacroCall.Name(), Words.UsingMacro))
	{
		return EDeclarationKind::Using;
	}
	if (IsPlainIdentifier(*MacroCall.Name(), Words.BlockMacro))
	{
		return EDeclarationKind::Block;
	}
	if (IsPlainIdentifier(*MacroCall.Name(), Words.AssertKeepMacro))
	{
		return EDeclarationKind::AssertKeep;
	}
	return EDeclarationKind::NotADefinition;
}
} // namespace

// As CreateExplicitParamDataDefinition and CreateImplicitParamTypeVariable of the legacy analyzer, which make the data definition
// of a parameter and the type variable of a `where` by the name TryAnalyzeDefinitionLhs finds, before any type is analyzed
static void DeclareFunctionMember(const CExpressionBase& Member, EDeclarationKind Kind, FDefinition& Declaration)
{
	check(Member.GetNodeType() == EAstNodeType::Definition);
	const CExprIdentifierUnresolved* Name = GetDefinedName(static_cast<const CExprDefinition&>(Member));
	check(Name != nullptr);
	Declaration.Kind = Kind;
	Declaration.Name = Name->_Symbol.GetText();
}

// As CreateEnumerator of AnalyzeMacroCall_Enum (LSA:6925): by the identifier's name, whatever qualifier or context it has
static void DeclareEnumerator(const CExpressionBase& Member, FDefinition& Declaration)
{
	const CExprIdentifierUnresolved* Name = AsUnresolvedIdentifier(Member);
	check(Name != nullptr);
	Declaration.Kind = EDeclarationKind::Enumerator;
	Declaration.Name = Name->_Symbol.GetText();
}

// As CreateVariant of AnalyzeMacroCall_Union (LSA:7175-7176): by the name of the identifier that is the definition's element
static void DeclareUnionVariant(const CExpressionBase& Member, FDefinition& Declaration)
{
	check(Member.GetNodeType() == EAstNodeType::Definition);
	const CExprIdentifierUnresolved* Name = AsUnresolvedIdentifier(*static_cast<const CExprDefinition&>(Member).Element());
	check(Name != nullptr);
	Declaration.Kind = EDeclarationKind::UnionVariant;
	Declaration.Name = Name->_Symbol.GetText();
}

// What a member of a snippet's Ast, or of the body of a `module{..}` or of a class in it, declares
static void DeclareMember(const CExpressionBase& Member, const FDeclarationWords& Words, bool bModuleOrSnippet, FDefinition& Declaration, FGlitchList* Glitches = nullptr)
{
	if (Member.GetNodeType() == EAstNodeType::Definition)
	{
		DeclareDefinition(static_cast<const CExprDefinition&>(Member), Words, bModuleOrSnippet, Declaration, Glitches);
	}
	else if (Member.GetNodeType() == EAstNodeType::MacroCall)
	{
		Declaration.Kind = GetMacroKind(static_cast<const CExprMacroCall&>(Member), Words);
	}
}

// As AppendExpectedDefinitionError of the legacy analyzer
static void AppendExpectedDefinitionError(const CExpressionBase& Expression, FGlitchList& Glitches)
{
	if (Expression.GetNodeType() == EAstNodeType::Invoke_Comparison
		&& static_cast<const CExprComparison&>(Expression).Op() == VerseLegacy::Verse::Vst::BinaryOpCompare::op::eq)
	{
		// `a = b`, where `:=` may have been meant
		ReportGlitch(Glitches, Expression, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedDefinition,
			uLang::CUTF8String("Expected definition but found %s. Did you mean to use ':=' instead of '='?", Expression.GetErrorDesc().AsCString()));
	}
	else if (Expression.GetNodeType() == EAstNodeType::Invoke_Invocation)
	{
		// A call is taken for a function declaration with no return type
		ReportGlitch(Glitches, Expression, VerseLegacy::EDiagnostic::ErrSemantic_FunctionSignatureMustDeclareReturn);
	}
	else if (Expression.GetNodeType() == EAstNodeType::Definition)
	{
		ReportGlitch(Glitches, Expression, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedDefinition, "Expected definition but found ':' operator.");
	}
	else
	{
		// A number is not analyzed where this is reported, and until it is the legacy compiler's number says it is an integer
		const uLang::CUTF8String Description = Expression.GetNodeType() == EAstNodeType::Literal_Number ? uLang::CUTF8String("integer literal") : Expression.GetErrorDesc();
		ReportGlitch(Glitches, Expression, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedDefinition,
			uLang::CUTF8String("Expected definition but found %s.", Description.AsCString()));
	}
}

// As AnalyzeDefinitionExpression of the legacy analyzer, of a member it makes no definition of
static void ReportMemberThatIsNoDefinition(const CExpressionBase& Member, const FDeclarationWords& Words, FGlitchList& Glitches)
{
	if (Member.GetNodeType() == EAstNodeType::Definition)
	{
		// As TryAnalyzeDefinitionLhs: a definition with no left side, of which AnalyzeDefinition then reports nothing more
		if (!static_cast<const CExprDefinition&>(Member).Element())
		{
			AppendExpectedDefinitionError(Member, Glitches);
		}
		return;
	}

	if (Member.GetNodeType() == EAstNodeType::MacroCall)
	{
		// `using`, `block` and `assert keep` are analyzed as expressions, by the name's symbol alone. A `using` in the body of a
		// class, struct or interface is ReportUsingInClass's.
		// TODO: what AnalyzeExpressionAst then reports of one: `block` in the body of a module, a struct or an
		// interface (ErrSemantic_InvalidContextForBlock, LSA:20615), and a qualifier or a context of the macro's name
		// that names nothing (AnalyzeIdentifier). With a qualifier or a context the macro is not analyzed as `using` or
		// `block`, and the legacy compiler's IR generator rejects it (ErrSemantic_Internal, LegacyIRGenerator.cpp:565-582).
		if (const CExprIdentifierUnresolved* Name = AsUnresolvedIdentifier(*static_cast<const CExprMacroCall&>(Member).Name()))
		{
			const uLang::CUTF8StringView Text = Name->_Symbol.GetText();
			if (Text == Words.UsingMacro.ToStringView() || Text == Words.BlockMacro.ToStringView() || Text == Words.AssertKeepMacro.ToStringView())
			{
				return;
			}
		}
	}

	AppendExpectedDefinitionError(Member, Glitches);
}
} // namespace VerseInc

void ReportMemberThatIsNoDefinition(IQueryContext& Context, const VerseInc::CExpressionBase& Member, FGlitchList& Glitches)
{
	VerseInc::ReportMemberThatIsNoDefinition(Member, *Context.GetQueryData<FDeclarationWords>(), Glitches);
}

void ReportUsingInClass(IQueryContext& Context, const VerseInc::CExpressionBase& Member, FGlitchList& Glitches)
{
	if (Member.GetNodeType() != VerseInc::EAstNodeType::MacroCall)
	{
		return;
	}
	const VerseInc::CExprMacroCall& MacroCall = static_cast<const VerseInc::CExprMacroCall&>(Member);
	if (!VerseInc::IsPlainIdentifier(*MacroCall.Name(), Context.GetQueryData<FDeclarationWords>()->UsingMacro))
	{
		return;
	}
	if (MacroCall.Name()->HasAttributes())
	{
		// TODO: attributes on the macro's name are an error before the `using` is (AnalyzeMacroCall, LSA:20455-20458)
		return;
	}

	// As AnalyzeMacroCall_Using (LSA:7722-7742) where the scope is no module, no snippet and no body of code
	VerseLegacy::EDiagnostic FormGlitch{};
	if (!VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1, VerseInc::EMacroClauseTag::None, FormGlitch))
	{
		ReportGlitch(Glitches, MacroCall, FormGlitch, FormGlitch == VerseLegacy::EDiagnostic::ErrSyntax_UnexpectedClauseTag ? "Unexpected clause tag for macro." : "");
	}
	else if (MacroCall.Clauses()[0].Exprs().Num() != 1)
	{
		ReportGlitch(Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_MalformedMacro, "`using` clause must contain a single path.");
	}
	else
	{
		ReportGlitch(Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_InvalidContextForUsing);
	}
}

void ReportExpectedDefinitionError(const VerseInc::CExpressionBase& Expression, FGlitchList& Glitches)
{
	VerseInc::AppendExpectedDefinitionError(Expression, Glitches);
}

void DefinitionQuery(IQueryContext& Context, TOutputHandle<FDefinition> OutHandle, SAstNodeRef Member, TLazyQueryHandle<FScope> Scope, EDefinitionSite Site)
{
	const VerseInc::CExpressionBase* Node = Member.Get();
	check(Node != nullptr);

	FDefinition Declaration;
	FGlitchList Glitches;
	Declaration.Node = Member;
	Declaration.Scope = Scope;
	Declaration.Site = Site;
	switch (Site)
	{
	case EDefinitionSite::Member:
		// As AnalyzeMemberDefinitions of a snippet and of the body of a `module{..}`
		VerseInc::DeclareMember(*Node, *Context.GetQueryData<FDeclarationWords>(), true, Declaration, &Glitches);
		VerseInc::ReportMemberThatIsNoDefinition(*Node, *Context.GetQueryData<FDeclarationWords>(), Glitches);
		break;
	case EDefinitionSite::ClassMember:
		// TypeMembersQuery asks it of a definition alone, and reports a member that is none
		VerseInc::DeclareMember(*Node, *Context.GetQueryData<FDeclarationWords>(), false, Declaration, &Glitches);
		break;
	case EDefinitionSite::Local:
		if (Node->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			// As CreateDataDefinition of the key or of the value of `Key -> Value : Domain` among the filters of an iteration
			// (AnalyzeFilterExpressionAst, LSA:18920, 18936): by the identifier's name
			Declaration.Kind = EDeclarationKind::Data;
			Declaration.Name = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Node)._Symbol.GetText();
		}
		else if (Node->GetNodeType() == VerseInc::EAstNodeType::MacroCall)
		{
			// As CreateDataDefinition(CSymbol()) of the value of a `case` (AnalyzeMacroCall_Case, LSA:18043)
			Declaration.Kind = EDeclarationKind::Data;
		}
		else
		{
			VerseInc::DeclareMember(*Node, *Context.GetQueryData<FDeclarationWords>(), false, Declaration);
		}
		break;
	case EDefinitionSite::Enumerator:
		VerseInc::DeclareEnumerator(*Node, Declaration);
		break;
	case EDefinitionSite::Parameter:
		VerseInc::DeclareFunctionMember(*Node, EDeclarationKind::Parameter, Declaration);
		break;
	case EDefinitionSite::TypeVariable:
		VerseInc::DeclareFunctionMember(*Node, EDeclarationKind::TypeVariable, Declaration);
		break;
	case EDefinitionSite::UnionVariant:
		VerseInc::DeclareUnionVariant(*Node, Declaration);
		break;
	case EDefinitionSite::GeneratedLocal:
		// GeneratedLocalQuery makes it
		checkNoEntry();
		break;
	}
	FinalizeWithGlitches(OutHandle, MoveTemp(Declaration), MoveTemp(Glitches));
}

void GeneratedLocalQuery(IQueryContext& Context, TOutputHandle<FDefinition> OutHandle, SAstNodeRef Value, TLazyQueryHandle<FScope> Scope, uLang::CUTF8String Name)
{
	FDefinition Definition;
	Definition.Node = Value;
	Definition.Scope = Scope;
	Definition.Site = EDefinitionSite::GeneratedLocal;
	Definition.Kind = EDeclarationKind::Data;
	Definition.Name = MoveTemp(Name);
	OutHandle.Finalize(MoveTemp(Definition));
}

void ModuleDefinitionQuery(IQueryContext& Context, TOutputHandle<FDefinition> OutHandle, TQueryHandle<FDesugaredProject> Project, VerseLegacy::EPackageRole Root, uLang::CUTF8String Path)
{
	FDefinition Definition;
	Definition.Module = Context.Execute(ModulePartsQuery, Project, Root, Path);
	OutHandle.Finalize(MoveTemp(Definition));
}

bool IsBuiltIn(const FDefinition& Definition)
{
	return !Definition.BuiltIn.Identity.IsZero();
}

bool IsModule(const FDefinition& Definition)
{
	return !Definition.Module.Identity.IsZero();
}

bool IsSourceMember(const FDefinition& Definition)
{
	return !IsBuiltIn(Definition) && !IsModule(Definition);
}

bool IsFunctionMember(const FDefinition& Definition)
{
	return Definition.Kind == EDeclarationKind::Parameter || Definition.Kind == EDeclarationKind::TypeVariable;
}

bool IsLocal(const FDefinition& Definition)
{
	return Definition.Site == EDefinitionSite::Local || Definition.Site == EDefinitionSite::GeneratedLocal;
}

bool IsGeneratedLocal(const FDefinition& Definition)
{
	return Definition.Site == EDefinitionSite::GeneratedLocal;
}

// As CScope::GetScopePath of the legacy compiler: the names of the logical scopes from the program to Scope
uLang::CUTF8String GetScopePath(const TQueryHandle<FScope>& Scope)
{
	const FScope& LogicalScope = *GetLogicalScope(Scope).Get();
	if (LogicalScope.Kind == EScopeKind::Function)
	{
		return uLang::CUTF8String("%s/%s", GetScopePath(LogicalScope.Parent).AsCString(), LogicalScope.Function.Get()->Name.AsCString());
	}
	if (LogicalScope.Kind == EScopeKind::Class || LogicalScope.Kind == EScopeKind::Enumeration || LogicalScope.Kind == EScopeKind::Union)
	{
		// The class of a parametric type has the function's name, and the function is no part of the path (GetParametricTypeScope)
		const FDefinition& Type = *LogicalScope.Type.Get();
		if (LogicalScope.Kind == EScopeKind::Union && Type.Kind == EDeclarationKind::Function)
		{
			// The union of a parametric type is in the function, with its own name: "/p/u/u(t)" (GetFunctionBodyMacroName, of
			// parameters that are all type parameters with a name)
			const VerseInc::CExpressionBase* Element = static_cast<const VerseInc::CExprDefinition&>(*Type.Node.Get()).Element().Get();
			check(Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation);
			TArray<uLang::CUTF8String> ParamNames;
			AddParamNames(*static_cast<const VerseInc::CExprInvocation&>(*Element).GetArgument(), ParamNames);
			uLang::CUTF8StringBuilder Path;
			Path.AppendFormat("%s/%s(", GetScopePath(LogicalScope.Parent).AsCString(), Type.Name.AsCString());
			const char* Separator = "";
			for (const uLang::CUTF8String& ParamName : ParamNames)
			{
				Path.Append(Separator);
				Path.Append(ParamName);
				Separator = ",";
			}
			Path.Append(')');
			return Path.MoveToString();
		}
		return uLang::CUTF8String("%s/%s", GetScopePath(Type.Scope).AsCString(), Type.Name.AsCString());
	}
	return LogicalScope.Module.Get()->Path;
}

void DefinitionOrdinalQuery(IQueryContext& Context, TOutputHandle<FDefinitionOrdinal> OutHandle, TQueryHandle<FDefinition> Definition)
{
	const FDefinition& Declaration = *Definition.Get();
	check(IsSourceMember(Declaration));

	TQueryHandle<FScope> Snippet = Declaration.Scope;
	while (Snippet.Get()->Kind != EScopeKind::Snippet)
	{
		Snippet = Snippet.Get()->Parent;
	}

	FDefinitionOrdinal Ordinal;
	const TConstArrayView<TQueryHandle<FDesugaredMember>> Members = Snippet.Get()->Snippet.Get()->Members;
	Ordinal.Member = Members.IndexOfByKey(Declaration.Node.Member);
	Ordinal.Node = Declaration.Node.Member.Get()->Ast.FindNodeIndex(Declaration.Node.Id);
	check(Ordinal.Member != INDEX_NONE && Ordinal.Node != INDEX_NONE);
	if (IsModuleOrSnippet(*Declaration.Scope.Get()) && IsDeclarationInType(Context, Declaration.Scope, Declaration.Node))
	{
		// The legacy analyzer makes it where it analyzes the type, after the members of every scope
		Ordinal.Member += Members.Num();
	}
	OutHandle.Finalize(MoveTemp(Ordinal));
}

TQueryHandle<FModuleParts> GetModule(const FDefinition& Declaration)
{
	// As CScope::GetLogicalScope of _EnclosingScope
	return GetLogicalScope(Declaration.Scope).Get()->Module;
}

uLang::CUTF8String GetQualifiedName(const FDefinition& Definition)
{
	if (IsBuiltIn(Definition))
	{
		return GetQualifiedName(*Definition.BuiltIn.Get());
	}
	if (IsModule(Definition))
	{
		// Its name in the module it is in
		const uLang::CUTF8String& Path = Definition.Module.Get()->Path;
		const char* LastSlash = std::strrchr(Path.AsCString(), '/');
		check(LastSlash != nullptr);
		return uLang::CUTF8String("(%.*s:)%s", static_cast<int>(LastSlash - Path.AsCString()), Path.AsCString(), LastSlash + 1);
	}
	return uLang::CUTF8String("(%s:)%s", GetScopePath(Definition.Scope).AsCString(), Definition.Name.AsCString());
}

// The name of the macro call that Operand is, where it is a definition with a plain name and no attributes
static const VerseInc::CExprDefinition* GetDefinitionMacroName(const VerseInc::CExpressionBase& Operand)
{
	if (Operand.GetNodeType() != VerseInc::EAstNodeType::MacroCall || Operand.HasAttributes())
	{
		return nullptr;
	}
	const VerseInc::CExpressionBase& MacroName = *static_cast<const VerseInc::CExprMacroCall&>(Operand).Name();
	if (MacroName.GetNodeType() != VerseInc::EAstNodeType::Definition || MacroName.HasAttributes())
	{
		return nullptr;
	}
	const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(MacroName);
	const VerseInc::CExpressionBase* Element = Definition.Element().Get();
	if (Element == nullptr || Element->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved || Element->HasAttributes())
	{
		return nullptr;
	}
	const VerseInc::CExprIdentifierUnresolved& Name = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Element);
	return Name.Context() || Name.Qualifier() ? nullptr : &Definition;
}

// The name of MacroCall, where it is a definition with a plain name and a value domain
static const VerseInc::CExprDefinition* GetDataMacroName(const VerseInc::CExprMacroCall& MacroCall)
{
	const VerseInc::CExpressionBase& MacroName = *MacroCall.Name();
	if (MacroName.GetNodeType() != VerseInc::EAstNodeType::Definition)
	{
		return nullptr;
	}
	const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(MacroName);
	const VerseInc::CExpressionBase* Element = Definition.Element().Get();
	if (Element == nullptr || Element->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved || !Definition.ValueDomain())
	{
		return nullptr;
	}
	const VerseInc::CExprIdentifierUnresolved& Name = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Element);
	return Name.Context() || Name.Qualifier() ? nullptr : &Definition;
}

const VerseInc::CExprDefinition* GetTypeAliasMacroNameOfUsing(IQueryContext& Context, const VerseInc::CExpressionBase& Operand)
{
	const VerseInc::CExprDefinition* Definition = GetDefinitionMacroName(Operand);
	if (Definition == nullptr)
	{
		return nullptr;
	}
	FDefinition Declaration;
	VerseInc::DeclareDefinition(*Definition, *Context.GetQueryData<FDeclarationWords>(), true, Declaration, nullptr);
	return Declaration.Kind == EDeclarationKind::TypeAlias ? Definition : nullptr;
}

// Operand where it is the definition of a function with a plain name and a return type
static const VerseInc::CExprDefinition* GetFunctionDefinitionOperand(const VerseInc::CExpressionBase& Operand)
{
	if (Operand.GetNodeType() != VerseInc::EAstNodeType::Definition)
	{
		return nullptr;
	}
	const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(Operand);
	const VerseInc::CExpressionBase* Element = Definition.Element().Get();
	if (!Definition.ValueDomain() || Element == nullptr || Element->GetNodeType() != VerseInc::EAstNodeType::Invoke_Invocation)
	{
		// TODO: a function with no return type, and data, which the legacy analyzer reports nothing of
		return nullptr;
	}
	const VerseInc::CExpressionBase* Callee = static_cast<const VerseInc::CExprInvocation&>(*Element).GetCallee().Get();
	if (Callee == nullptr || Callee->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		return nullptr;
	}
	const VerseInc::CExprIdentifierUnresolved& Name = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Callee);
	return Name.Context() || Name.Qualifier() ? nullptr : &Definition;
}

const VerseInc::CExprDefinition* GetFunctionOfUsing(IQueryContext& Context, const VerseInc::CExpressionBase& Operand)
{
	const VerseInc::CExprDefinition* Definition = GetFunctionDefinitionOperand(Operand);
	if (Definition == nullptr)
	{
		return nullptr;
	}
	FDefinition Declaration;
	VerseInc::DeclareDefinition(*Definition, *Context.GetQueryData<FDeclarationWords>(), true, Declaration, nullptr);
	return Declaration.Kind == EDeclarationKind::Function ? Definition : nullptr;
}

namespace
{
// The definitions that are written where a definition of a module or snippet expects a type. Each is a definition of the scope
// the type is analyzed in, as any the legacy analyzer comes to (AnalyzeDefinition): a member of the module.
struct FTypePositionDefinitions
{
	IQueryContext& Context;
	const SAstNodeRef& Member;
	const TLazyQueryHandle<FScope>& Scope;
	TOffsetArray<TQueryHandle<FDefinition>>& Declarations;

	// Of Definition, a member or one that is written in a type of one, whose declaration is of Kind
	void AddOfDefinition(const VerseInc::CExprDefinition& Definition, EDeclarationKind Kind)
	{
		const VerseInc::CExpressionBase* Element = Definition.Element().Get();
		if (Element == nullptr || Element->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			// TODO: `var` and `live`, and the signature of a function, whose definitions are of the function's scope
			return;
		}
		if (Definition.ValueDomain())
		{
			// The value domain of data. Its value is no type position: a definition there is a local.
			AddOfTypePosition(*Definition.ValueDomain());
		}
		else if (Definition.Value())
		{
			// The value of a type alias, and the operands of a type former
			if (Definition.Value()->GetNodeType() == VerseInc::EAstNodeType::Definition
				&& VerseLegacy::VerseFN::UploadedAtFNVersion::DisallowDefinitionAsTypeAliasValue(GetUploadedAtFNVersion(*Scope.Get())))
			{
				// An error, and the definition is not analyzed (LSA:22690-22700)
				return;
			}
			if (Kind == EDeclarationKind::TypeDefinition && Definition.Value()->GetNodeType() == VerseInc::EAstNodeType::MacroCall)
			{
				// The super types of a class, which are analyzed in the scope the class is written in
				const VerseInc::CExprMacroCall& MacroCall = static_cast<const VerseInc::CExprMacroCall&>(*Definition.Value());
				if (MacroCall.Clauses().Num() == 2)
				{
					for (const uLang::TSRef<VerseInc::CExpressionBase>& SuperType : MacroCall.Clauses()[0].Exprs())
					{
						AddOfTypePosition(*SuperType);
					}
				}
				return;
			}
			AddOfTypePosition(*Definition.Value());
		}
	}

	// Of Node, the member, whose declaration is of Kind
	void AddOfMember(const VerseInc::CExpressionBase& Node, EDeclarationKind Kind)
	{
		if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			AddOfDefinition(static_cast<const VerseInc::CExprDefinition&>(Node), Kind);
		}
		else if (Kind == EDeclarationKind::Using)
		{
			// The operand is analyzed as an expression of the scope (LSA:7927-7931): a type alias that is the name of a
			// macro, and a function
			const VerseInc::CExprMacroCall& Using = static_cast<const VerseInc::CExprMacroCall&>(Node);
			if (VerseInc::ValidateMacroForm(Using, VerseInc::ESimpleMacroForm::m1) && Using.Clauses().Num() == 1 && Using.Clauses()[0].Exprs().Num() == 1)
			{
				const VerseInc::CExpressionBase& Operand = *Using.Clauses()[0].Exprs()[0];
				const VerseInc::CExprDefinition* MacroName = GetDefinitionMacroName(Operand);
				if (MacroName != nullptr && Context.Execute(DefinitionQuery, MakeAstNodeRef(Member, *MacroName), Scope, EDefinitionSite::Member).Get()->Kind == EDeclarationKind::TypeAlias)
				{
					AddOfTypePosition(*MacroName);
				}
				if (const VerseInc::CExprDefinition* Function = GetFunctionDefinitionOperand(Operand))
				{
					const TQueryHandle<FDefinition> Declaration = Context.Execute(DefinitionQuery, MakeAstNodeRef(Member, *Function), Scope, EDefinitionSite::Member);
					if (Declaration.Get()->Kind == EDeclarationKind::Function)
					{
						Declarations.Add(Declaration);
					}
				}
			}
		}
	}

	void AddOfTypePosition(const VerseInc::CAstNode& Node)
	{
		if (Node.GetNodeType() == VerseInc::EAstNodeType::MacroCall)
		{
			// A scope of its own, or a value. A name that is the definition of data is analyzed first, as a definition of the
			// scope (AnalyzeMacroCall, LSA:20396-20403).
			const VerseInc::CExprDefinition* MacroName = GetDataMacroName(static_cast<const VerseInc::CExprMacroCall&>(Node));
			if (MacroName != nullptr)
			{
				const TQueryHandle<FDefinition> Declaration = Context.Execute(DefinitionQuery, MakeAstNodeRef(Member, *MacroName), Scope, EDefinitionSite::Member);
				if (Declaration.Get()->Kind == EDeclarationKind::Data)
				{
					Declarations.Add(Declaration);
					AddOfTypePosition(*MacroName->ValueDomain());
				}
			}
			return;
		}
		if (Node.GetNodeType() == VerseInc::EAstNodeType::Flow_If || Node.GetNodeType() == VerseInc::EAstNodeType::Invoke_PointerToReference)
		{
			// An error where a type is written, which is not analyzed
			return;
		}
		if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(Node);
			EDeclarationKind Kind = EDeclarationKind::NotADefinition;
			if (!Definition.ValueDomain() && Definition.Value())
			{
				// TODO: data and functions, of which the legacy analyzer's answer to a use follows the order of its tasks
				const TQueryHandle<FDefinition> Declaration = Context.Execute(DefinitionQuery, MakeAstNodeRef(Member, Definition), Scope, EDefinitionSite::Member);
				Kind = Declaration.Get()->Kind;
				if (Kind == EDeclarationKind::TypeAlias || Kind == EDeclarationKind::TypeDefinition || Kind == EDeclarationKind::TypeUnlessDefined || Kind == EDeclarationKind::TypeIfGenerators)
				{
					Declarations.Add(Declaration);
				}
			}
			AddOfDefinition(Definition, Kind);
			return;
		}
		Node.VisitChildrenLambda([this](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
		{
			AddOfTypePosition(Child);
		});
	}
};

// Adds the declaration of Member, a member of a snippet or of the body of a `module{..}`, and then those written in its types
void AddMemberDeclarations(IQueryContext& Context, const SAstNodeRef& Member, const TLazyQueryHandle<FScope>& Scope, TOffsetArray<TQueryHandle<FDefinition>>& Declarations)
{
	const TQueryHandle<FDefinition> Declaration = Context.Execute(DefinitionQuery, Member, Scope, EDefinitionSite::Member);
	Declarations.Add(Declaration);
	const VerseInc::CExpressionBase* Node = Member.Get();
	if (Node != nullptr)
	{
		FTypePositionDefinitions{Context, Member, Scope, Declarations}.AddOfMember(*Node, Declaration.Get()->Kind);
	}
}

bool IsAtOrUnder(const VerseInc::CAstNode& Ancestor, const VerseInc::CAstNode& Node)
{
	if (&Ancestor == &Node)
	{
		return true;
	}
	bool bUnder = false;
	Ancestor.VisitChildrenLambda([&Node, &bUnder](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bUnder = bUnder || IsAtOrUnder(Child, Node);
	});
	return bUnder;
}
} // namespace

void SnippetDeclarationsQuery(IQueryContext& Context, TOutputHandle<FSnippetDeclarations> OutHandle, TQueryHandle<FDesugaredSnippet> Snippet, TLazyQueryHandle<FScope> Scope)
{
	FSnippetDeclarations Result;

	// None if the snippet has errors
	for (const TQueryHandle<FDesugaredMember>& Member : Snippet.Get()->Members)
	{
		AddMemberDeclarations(Context, SAstNodeRef{Member, VerseInc::SAstNodeId{}}, Scope, Result.Declarations);
	}

	OutHandle.Finalize(MoveTemp(Result));
}

// Index of the first member whose name is not less than Name. Algo::LowerBound is ambiguous on uLang types.
static int32 FindMemberIndex(TConstArrayView<FModuleMember> Members, const uLang::CUTF8String& Name)
{
	int32 Index = 0;
	for (int32 End = Members.Num(); Index < End;)
	{
		const int32 Middle = (Index + End) / 2;
		if (Members[Middle].Name < Name)
		{
			Index = Middle + 1;
		}
		else
		{
			End = Middle;
		}
	}
	return Index;
}

static FModuleMember& FindOrAddMember(TOffsetArray<FModuleMember>& Members, const uLang::CUTF8String& Name)
{
	const int32 Index = FindMemberIndex(Members, Name);
	if (!Members.IsValidIndex(Index) || Members[Index].Name != Name)
	{
		Members.InsertDefaulted(Index);
		Members[Index].Name = Name;
	}
	return Members[Index];
}

TQueryHandle<FModuleParts> GetDefinedModule(IQueryContext& Context, const TQueryHandle<FDefinition>& Definition)
{
	const FDefinition& Declaration = *Definition.Get();
	if (Declaration.Kind != EDeclarationKind::Module)
	{
		return TQueryHandle<FModuleParts>();
	}

	// As FindFirstDefinitionOfKind<CModule> of AnalyzeMacroCall_Module: the module of the name in the logical scope it is written in
	const FModuleParts& EnclosingModule = *GetModule(Declaration).Get();
	const TQueryHandle<FModuleParts> Module = Context.Execute(ModulePartsQuery, EnclosingModule.Project, EnclosingModule.Root, GetSubmodulePath(EnclosingModule.Path, Declaration.Name));
	for (const FModulePart& Part : Module.Get()->Parts)
	{
		if (Part.Definition == Definition)
		{
			return Module;
		}
	}
	return TQueryHandle<FModuleParts>();
}

void ModuleBodyDeclarationsQuery(IQueryContext& Context, TOutputHandle<FSnippetDeclarations> OutHandle, TQueryHandle<FDefinition> Definition)
{
	FSnippetDeclarations Result;

	if (!GetDefinedModule(Context, Definition).Identity.IsZero())
	{
		const FDefinition& Declaration = *Definition.Get();
		const TLazyQueryHandle<FScope> Scope(Context.Execute(ScopeQuery, MakeModuleDefinitionScopeKey(Declaration.Node, Declaration.Scope)));

		// As AnalyzeMemberDefinitions with the part as the scope (LSA:5179-5183, 5302)
		const VerseInc::CExprMacroCall* MacroCall = GetTypeMacroCall(Declaration);
		check(MacroCall != nullptr && MacroCall->Clauses().Num() > 0);
		for (const uLang::TSRef<VerseInc::CExpressionBase>& Member : MacroCall->Clauses()[MacroCall->Clauses().Num() - 1].Exprs())
		{
			AddMemberDeclarations(Context, MakeAstNodeRef(Declaration.Node, *Member), Scope, Result.Declarations);
		}
	}

	OutHandle.Finalize(MoveTemp(Result));
}

TArray<TQueryHandle<FDefinition>> GetDeclarationsWithBodies(IQueryContext& Context, const TQueryHandle<FSnippetDeclarations>& Declarations)
{
	const TConstArrayView<TQueryHandle<FDefinition>> Members = Declarations.Get()->Declarations;

	// The body of each module, null for a declaration that is none
	TArray<TQueryHandle<FSnippetDeclarations>> Bodies;
	Bodies.Reserve(Members.Num());
	for (const TQueryHandle<FDefinition>& Declaration : Members)
	{
		Bodies.Add(Declaration.Get()->Kind == EDeclarationKind::Module ? Context.ExecuteAndDemand(ModuleBodyDeclarationsQuery, Declaration) : TQueryHandle<FSnippetDeclarations>());
	}

	TArray<TQueryHandle<FDefinition>> Result;
	for (int32 Index = 0; Index < Members.Num(); ++Index)
	{
		Result.Add(Members[Index]);
		if (!Bodies[Index].Identity.IsZero())
		{
			Result.Append(GetDeclarationsWithBodies(Context, Bodies[Index]));
		}
	}
	return Result;
}

SAstNodeRef GetScopeMember(const FScope& Scope, const SAstNodeRef& Node)
{
	if (Scope.Definition.Member.Identity.IsZero())
	{
		return SAstNodeRef{Node.Member, VerseInc::SAstNodeId{}};
	}

	// What is under a node follows it in the tree's nodes: the last member of the body that is not after Node
	check(Scope.Definition.Member == Node.Member);
	const VerseInc::SAstTree& Ast = Node.Member.Get()->Ast;
	const int32 NodeIndex = Ast.FindNodeIndex(Node.Id);
	const int32 DefinitionIndex = Ast.FindNodeIndex(Scope.Definition.Id);
	check(NodeIndex != INDEX_NONE && DefinitionIndex != INDEX_NONE && Ast.Nodes[DefinitionIndex]->GetNodeType() == VerseInc::EAstNodeType::Definition);
	const VerseInc::CExpressionBase& Value = *static_cast<const VerseInc::CExprDefinition&>(*Ast.Nodes[DefinitionIndex]).Value();
	const VerseInc::CExprMacroCall& MacroCall = static_cast<const VerseInc::CExprMacroCall&>(Value);

	int32 MemberIndex = INDEX_NONE;
	int32 SearchIndex = DefinitionIndex;
	for (const uLang::TSRef<VerseInc::CExpressionBase>& Member : MacroCall.Clauses()[MacroCall.Clauses().Num() - 1].Exprs())
	{
		while (Ast.Nodes[SearchIndex] != Member.Get())
		{
			++SearchIndex;
		}
		if (SearchIndex > NodeIndex)
		{
			break;
		}
		MemberIndex = SearchIndex;
	}
	check(MemberIndex != INDEX_NONE);
	return SAstNodeRef{Node.Member, Ast.Ids[MemberIndex]};
}

// bItself: a declaration is one that Node is of where Node is its definition
static SAstNodeRef FindScopeDeclaration(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const SAstNodeRef& Node, bool bItself)
{
	const SAstNodeRef Member = GetScopeMember(*Scope.Get(), Node);
	const VerseInc::CExpressionBase* MemberNode = Member.Get();
	const VerseInc::CExpressionBase* NodePtr = Node.Get();
	if (MemberNode == nullptr || NodePtr == nullptr || MemberNode == NodePtr)
	{
		return Member;
	}

	// The innermost: one written in another follows it
	const TLazyQueryHandle<FScope> LazyScope(Scope);
	TOffsetArray<TQueryHandle<FDefinition>> Declarations;
	FTypePositionDefinitions{Context, Member, LazyScope, Declarations}.AddOfMember(*MemberNode, Context.Execute(DefinitionQuery, Member, LazyScope, EDefinitionSite::Member).Get()->Kind);
	SAstNodeRef Result = Member;
	for (const TQueryHandle<FDefinition>& Declaration : Declarations)
	{
		const VerseInc::CExpressionBase* DeclarationNode = Declaration.Get()->Node.Get();
		if ((bItself || DeclarationNode != NodePtr) && IsAtOrUnder(*DeclarationNode, *NodePtr))
		{
			Result = Declaration.Get()->Node;
		}
	}
	return Result;
}

SAstNodeRef GetScopeDeclaration(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const SAstNodeRef& Node)
{
	return FindScopeDeclaration(Context, Scope, Node, true);
}

SAstNodeRef GetScopeDeclarationAround(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const SAstNodeRef& Definition)
{
	return FindScopeDeclaration(Context, Scope, Definition, false);
}

bool IsDeclarationInType(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const SAstNodeRef& Definition)
{
	const SAstNodeRef Member = GetScopeMember(*Scope.Get(), Definition);
	const VerseInc::CExpressionBase* MemberNode = Member.Get();
	const VerseInc::CExpressionBase* DefinitionNode = Definition.Get();
	if (MemberNode == nullptr || MemberNode == DefinitionNode)
	{
		return false;
	}
	const TLazyQueryHandle<FScope> LazyScope(Scope);
	TOffsetArray<TQueryHandle<FDefinition>> Declarations;
	FTypePositionDefinitions{Context, Member, LazyScope, Declarations}.AddOfMember(*MemberNode, Context.Execute(DefinitionQuery, Member, LazyScope, EDefinitionSite::Member).Get()->Kind);
	return Declarations.ContainsByPredicate([DefinitionNode](const TQueryHandle<FDefinition>& Declaration) { return Declaration.Get()->Node.Get() == DefinitionNode; });
}

TQueryHandle<FDefinition> GetDataAroundScope(IQueryContext& Context, TQueryHandle<FScope> Scope)
{
	while (!Scope.Identity.IsZero() && !IsModuleOrSnippet(*Scope.Get()))
	{
		if (Scope.Get()->Kind == EScopeKind::Class && !Scope.Get()->Type.Identity.IsZero())
		{
			const FDefinition& Class = *Scope.Get()->Type.Get();
			if (!Class.Scope.Identity.IsZero() && IsModuleOrSnippet(*Class.Scope.Get()) && IsDeclarationInType(Context, Class.Scope, Class.Node))
			{
				const TQueryHandle<FDefinition> Member = Context.Execute(DefinitionQuery, GetScopeMember(*Class.Scope.Get(), Class.Node), TLazyQueryHandle<FScope>(Class.Scope), EDefinitionSite::Member);
				return Member.Get()->Kind == EDeclarationKind::Data ? Member : TQueryHandle<FDefinition>();
			}
		}
		Scope = Scope.Get()->Parent;
	}
	return TQueryHandle<FDefinition>();
}

TQueryHandle<FScope> GetFunctionScope(IQueryContext& Context, const SAstNodeRef& Definition, const TQueryHandle<FScope>& Scope)
{
	// A method is the definition TypeMembersQuery lists
	const EDefinitionSite Site = Scope.Get()->Kind == EScopeKind::Class ? EDefinitionSite::ClassMember : EDefinitionSite::Member;
	return Context.Execute(ScopeQuery, MakeFunctionScopeKey(Context.Execute(DefinitionQuery, Definition, TLazyQueryHandle<FScope>(Scope), Site)));
}

namespace
{
struct FFunctionMemberWalk
{
	IQueryContext& Context;

	// The function's definition
	const SAstNodeRef& FunctionNode;

	// The function's scope, which is not read
	TLazyQueryHandle<FScope> Scope;

	FFunctionMembers& Result;

	void AddMember(const VerseInc::CExprDefinition& Definition, EDefinitionSite Site)
	{
		// TODO: a parameter or type variable with no name, or with a left side that TryAnalyzeDefinitionLhs makes no definition of,
		// is a definition with a generated name (GenerateUnnamedParamName, LSA:8814, 8829, 8993, 9012), which no source names
		const VerseInc::CExprIdentifierUnresolved* Name = GetDefinedName(Definition);
		if (Name != nullptr && !Name->Context())
		{
			const SAstNodeRef Node = MakeAstNodeRef(FunctionNode, Definition);
			Result.Members.Add(FFunctionMember{uLang::CUTF8String(Name->_Symbol.GetText()), Node.Id, Context.Execute(DefinitionQuery, Node, Scope, Site)});
		}
	}

	// As AddParamDefinitionsFromExpression with a function (LSA:8927-8958, 9389-9410). A parameter that is a function makes
	// no definition of its own parameters (SParamsInfo with no function, LSA:9076).
	void AddParams(const VerseInc::CExpressionBase& Params)
	{
		if (Params.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple)
		{
			for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : static_cast<const VerseInc::CExprMakeTuple&>(Params).GetSubExprs())
			{
				AddParams(*SubExpr);
			}
		}
		else if (Params.GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			AddMember(static_cast<const VerseInc::CExprDefinition&>(Params), EDefinitionSite::Parameter);
		}
		else if (Params.GetNodeType() == VerseInc::EAstNodeType::Definition_Where)
		{
			const VerseInc::CExprWhere& Where = static_cast<const VerseInc::CExprWhere&>(Params);
			if (Where.Lhs())
			{
				AddParams(*Where.Lhs());
			}
			for (const uLang::TSPtr<VerseInc::CExpressionBase>& Rhs : Where.Rhs())
			{
				if (Rhs && Rhs->GetNodeType() == VerseInc::EAstNodeType::Definition)
				{
					AddMember(static_cast<const VerseInc::CExprDefinition&>(*Rhs), EDefinitionSite::TypeVariable);
				}
			}
		}
	}
};
} // namespace

void FunctionMembersQuery(IQueryContext& Context, TOutputHandle<FFunctionMembers> OutHandle, TQueryHandle<FDefinition> Function)
{
	const FDefinition& Declaration = *Function.Get();
	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);

	FFunctionMembers Result;

	// TODO: a live function: none
	if (const VerseInc::CExprInvocation* Element = GetFunctionInvocation(static_cast<const VerseInc::CExprDefinition&>(*Node)))
	{
		const VerseInc::CExprInvocation& Invocation = *Element;
		FFunctionMemberWalk Walk{Context, Declaration.Node, TLazyQueryHandle<FScope>(Context.Execute(ScopeQuery, MakeFunctionScopeKey(Function))), Result};

		// As TryAnalyzeDefinitionLhs (LSA:22701-22737): `(Lhs).Name(Rhs)` is `operator'.Name'(Lhs, (Rhs))`, the context the first
		// of the parameters, if the context without its `where` is a definition. A tuple is an error and never a parameter.
		const VerseInc::CExpressionBase* Callee = Invocation.GetCallee().Get();
		const VerseInc::CExpressionBase* ExtensionContext = Callee != nullptr && Callee->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved
			? static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Callee).Context().Get()
			: nullptr;
		const VerseInc::CExpressionBase* ContextCore = ExtensionContext;
		while (ContextCore != nullptr && ContextCore->GetNodeType() == VerseInc::EAstNodeType::Definition_Where)
		{
			ContextCore = static_cast<const VerseInc::CExprWhere&>(*ContextCore).Lhs().Get();
		}
		if (ContextCore != nullptr && ContextCore->GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			Walk.AddParams(*ExtensionContext);
		}
		if (Invocation.GetArgument())
		{
			Walk.AddParams(*Invocation.GetArgument());
		}
	}

	OutHandle.Finalize(MoveTemp(Result));
}

void FunctionMemberQuery(IQueryContext& Context, TOutputHandle<FFunctionMembers> OutHandle, TQueryHandle<FDefinition> Function, uLang::CUTF8String Name)
{
	FFunctionMembers Result;
	for (const FFunctionMember& Member : Context.Execute(FunctionMembersQuery, Function).Get()->Members)
	{
		if (Member.Name == Name)
		{
			Result.Members.Add(Member);
		}
	}
	OutHandle.Finalize(MoveTemp(Result));
}

// Adds each named declaration of a package with the upload version to its name
static void AddDeclarations(const TQueryHandle<FSnippetDeclarations>& Declarations, uint32 UploadedAtFNVersion, TOffsetArray<FModuleMember>& Members)
{
	for (const TQueryHandle<FDefinition>& Declaration : Declarations.Get()->Declarations)
	{
		const FDefinition& Declared = *Declaration.Get();
		if (!Declared.Name.IsFilled())
		{
			continue;
		}

		// As AnalyzeTypeDefinition (LSA:22616-22623): a type whose left side cannot be defined is an error and no definition.
		// DefinitionQuery names one that is a type by what is in scope or by the package's upload version.
		if (IsDefinitionAsTypeAliasValue(Declared, UploadedAtFNVersion))
		{
			// An error and no type alias (LSA:22690-22700)
			continue;
		}

		bool bNotHandled = false;
		if ((Declared.Kind == EDeclarationKind::TypeIfGenerators || Declared.Kind == EDeclarationKind::TypeUnlessDefined)
			&& !IsTypeDefinitionLhsDefineable(Declared, static_cast<const VerseInc::CExprDefinition&>(*Declared.Node.Get())))
		{
			if (Declared.Kind == EDeclarationKind::TypeIfGenerators && VerseLegacy::VerseFN::UploadedAtFNVersion::EnableGenerators(UploadedAtFNVersion))
			{
				// A `generator` call is a type where the package's upload version has generators (LSA:21329-21334)
				continue;
			}
			// TODO: a `generator` call before that version, and a `castable_subtype` family call, which is a type unless a
			// definition of that name is in scope (the IsBuiltIn test of AnalyzeDefinition, LSA:21318-21327): what is no type
			// is data, and a definition
			bNotHandled = true;
		}

		FModuleMember& Member = FindOrAddMember(Members, Declared.Name);
		Member.Declarations.Add(Declaration);
		Member.bModuleDefinition |= Declared.Kind == EDeclarationKind::Module;
		Member.bNotHandled |= bNotHandled;
	}
}

void ModuleMembersQuery(IQueryContext& Context, TOutputHandle<FModuleMembers> OutHandle, TQueryHandle<FModuleParts> Module)
{
	const FModuleParts* Parts = Module.Get();

	// The parts in the order the legacy compiler comes to their members, the order of its name map, which is not that of the
	// parts: it analyzes the snippets package by package, and of one package those of a module before those of the directories
	// in it (the Deferred_Module tasks, LSA:4390-4399, 4451-4485), so the body of a `module{..}` definition of a package before
	// the snippets of the module's directory in that package
	TArray<const FModulePart*> OrderedParts;
	if (Parts->Parts.ContainsByPredicate([](const FModulePart& Part) { return !Part.Definition.Identity.IsZero(); }))
	{
		for (const TQueryHandle<FDesugaredPackage>& Package : Context.Execute(ProjectModulesQuery, Parts->Project).Get()->Packages)
		{
			for (const bool bOfDefinition : {true, false})
			{
				for (const FModulePart& Part : Parts->Parts)
				{
					if (Part.Package == Package && !Part.Definition.Identity.IsZero() == bOfDefinition)
					{
						OrderedParts.Add(&Part);
					}
				}
			}
		}
	}
	else
	{
		// With no `module{..}` definition the parts are in the order of the packages
		for (const FModulePart& Part : Parts->Parts)
		{
			OrderedParts.Add(&Part);
		}
	}

	// The declarations of each part, in the order they are added
	struct FPartDeclarations
	{
		const FModulePart* Part = nullptr;
		TQueryHandle<FSnippetDeclarations> Declarations;
	};
	TArray<FPartDeclarations> PartDeclarations;
	for (const FModulePart* PartPointer : OrderedParts)
	{
		const FModulePart& Part = *PartPointer;
		if (!Part.Definition.Identity.IsZero())
		{
			// As AnalyzeMacroCall_Module of the legacy compiler: the members of the body are in the part of the definition
			PartDeclarations.Add(FPartDeclarations{&Part, Context.ExecuteAndDemand(ModuleBodyDeclarationsQuery, Part.Definition)});
			continue;
		}
		if (Part.Module.IsNullOrEmpty())
		{
			continue;
		}

		// As AnalyzeSnippet of the legacy compiler: a snippet's scope is in the part of its directory
		for (const TQueryHandle<FDesugaredSnippet>& Snippet : Part.Module.Get()->Snippets)
		{
			const TQueryHandle<FScope> SnippetScope = Context.Execute(ScopeQuery, MakeSnippetScopeKey(Parts->Project, Part.Package, Parts->Path, Snippet));
			PartDeclarations.Add(FPartDeclarations{&Part, Context.ExecuteAndDemand(SnippetDeclarationsQuery, Snippet, TLazyQueryHandle<FScope>(SnippetScope))});
		}
	}

	FModuleMembers Result;
	for (const FPartDeclarations& Entry : PartDeclarations)
	{
		AddDeclarations(Entry.Declarations, Entry.Part->Package.Get()->UploadedAtFNVersion, Result.Members);
	}

	for (const uLang::CUTF8String& Submodule : Parts->Submodules)
	{
		FindOrAddMember(Result.Members, Submodule).bSubmodule = true;
	}

	const FBuiltInModule& BuiltInModule = *Context.GetQueryData<FBuiltInModule>();
	if (Parts->Path == BuiltInModule.Path || Parts->Path == BuiltInModule.NativePath)
	{
		for (const FBuiltInEntry& Entry : Context.Execute(BuiltInTableQuery).Get()->Entries)
		{
			if (Entry.ModulePath == Parts->Path)
			{
				FModuleMember& Member = FindOrAddMember(Result.Members, Entry.Name);
				Member.BuiltIn = Entry.Definition;
				Member.BuiltInDefinitions = Entry.LookupDefinitions;
			}
		}
	}

	OutHandle.Finalize(MoveTemp(Result));
}

const FModuleMember* FindMember(const FModuleMembers& Members, const uLang::CUTF8String& Name)
{
	const int32 Index = FindMemberIndex(Members.Members, Name);
	return Members.Members.IsValidIndex(Index) && Members.Members[Index].Name == Name ? &Members.Members[Index] : nullptr;
}

void ProjectModulePathsQuery(IQueryContext& Context, TOutputHandle<FProjectModulePaths> OutHandle, TQueryHandle<FDesugaredProject> Project)
{
	TArray<FProjectModulePath> Paths;
	for (const FModuleParts& Module : Context.Execute(ProjectModulesQuery, Project).Get()->Modules)
	{
		Paths.Add(FProjectModulePath{Module.Root, Module.Path});
	}

	// A `module{..}` definition is a member of the module it names a module in, which is before it here
	FProjectModulePaths Result;
	for (int32 PathIndex = 0; PathIndex < Paths.Num(); ++PathIndex)
	{
		const VerseLegacy::EPackageRole Root = Paths[PathIndex].Root;
		const TQueryHandle<FModuleParts> Module = Context.Execute(ModulePartsQuery, Project, Root, Paths[PathIndex].Path);
		if (Module.Get()->Parts.Num() == 0)
		{
			continue;
		}

		Result.Modules.Add(Paths[PathIndex]);
		for (const FModuleMember& Member : Context.Execute(ModuleMembersQuery, Module).Get()->Members)
		{
			if (Member.bModuleDefinition)
			{
				const uLang::CUTF8String SubmodulePath = GetSubmodulePath(Paths[PathIndex].Path, Member.Name);
				if (!Paths.ContainsByPredicate([Root, &SubmodulePath](const FProjectModulePath& Other) { return Other.Root == Root && Other.Path == SubmodulePath; }))
				{
					Paths.Add(FProjectModulePath{Root, SubmodulePath});
				}
			}
		}
	}
	OutHandle.Finalize(MoveTemp(Result));
}

TArray<TQueryHandle<FModuleMembers>> GetProjectModuleMembers(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project)
{
	TArray<TQueryHandle<FModuleMembers>> Modules;
	for (const FProjectModulePath& Module : Context.Execute(ProjectModulePathsQuery, Project).Get()->Modules)
	{
		Modules.Add(Context.Execute(ModuleMembersQuery, Context.Execute(ModulePartsQuery, Project, Module.Root, Module.Path)));
	}
	return Modules;
}

TArray<TQueryHandle<FModuleMembers>> GetProgramModuleMembers(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project)
{
	TArray<TQueryHandle<FModuleMembers>> Modules;
	for (const FProjectModulePath& Module : Context.Execute(ProjectModulePathsQuery, Project).Get()->Modules)
	{
		if (Module.Root == VerseLegacy::EPackageRole::Source)
		{
			Modules.Add(Context.Execute(ModuleMembersQuery, Context.Execute(ModulePartsQuery, Project, Module.Root, Module.Path)));
		}
	}
	return Modules;
}

void ModuleMemberQuery(IQueryContext& Context, TOutputHandle<FModuleMember> OutHandle, TQueryHandle<FModuleParts> Module, uLang::CUTF8String Name)
{
	FModuleMember Result;
	if (const FModuleMember* Member = FindMember(*Context.Execute(ModuleMembersQuery, Module).Get(), Name))
	{
		Result = *Member;
	}
	else
	{
		Result.Name = Name;
	}
	OutHandle.Finalize(MoveTemp(Result));
}
