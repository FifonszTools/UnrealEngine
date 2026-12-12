// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/DeclarationQueries.h"

#include "Compiler/Ast/Expression.h"
#include "QueryEngine/QueryRegistry.h"

#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8StringBuilder.h"
#include "uLang/Common/Text/UTF8StringView.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"

#include <cstring>

// 1 - initial version
// 2 - takes the module the member is in, and outputs it
// 3 - reads the words that decide a kind from its data
// 4 - takes the scope the member is written in, and outputs it in place of the module
// 5 - a definition whose value is a `module` macro is of the kind Module
// 6 - outputs a definition, which a built-in definition and a module are too
// 7 - takes where the definition is written: a parameter and a type variable of a function are definitions
// 8 - a macro call is a `using`, a `block` or an `assert keep` only by its plain name, with no qualifier or context
// 9 - a member of a class, where a definition with no value domain is data, and an enumerator
static constexpr uint32 GDefinitionQueryVersion = 9;

// 1 - initial version
static constexpr uint32 GModuleDefinitionQueryVersion = 1;

// 1 - initial version
// 2 - takes the module the snippet is in
// 3 - a declaration's node is in the handle of its top-level member
// 4 - takes the scope of the snippet
// 5 - outputs handles of DefinitionQuery, each an FDefinition
static constexpr uint32 GSnippetDeclarationsQueryVersion = 5;

// 1 - initial version
// 2 - takes and outputs handles of DefinitionQuery, each an FDefinition
static constexpr uint32 GModuleBodyDeclarationsQueryVersion = 2;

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
static constexpr uint32 GModuleMembersQueryVersion = 10;

// 1 - initial version
// 2 - says whether the name has a `module{..}` definition
// 3 - a name has handles of DefinitionQuery, each an FDefinition
// 4 - a built-in name has the FDefinition handles the table has of it
static constexpr uint32 GModuleMemberQueryVersion = 4;

// 1 - initial version
// 2 - a context that is no definition, as a tuple, makes no definitions
static constexpr uint32 GFunctionMembersQueryVersion = 2;

// 1 - initial version
static constexpr uint32 GFunctionMemberQueryVersion = 1;

// The words of the language that decide what a member declares
struct FDeclarationWords
{
	// A call of one of these is a type: `subtype`, `tuple`
	TArray<uLang::CUTF8String> TypeCalls;

	// A call of one of these is a type unless a definition of that name is in scope: the `castable_subtype` family
	TArray<uLang::CUTF8String> TypeUnlessDefinedCalls;

	// `generator`
	uLang::CUTF8String GeneratorCall;

	// `import`
	uLang::CUTF8String ImportCall;

	// A macro of one of these is a type: `class`, `struct` and the like
	TArray<uLang::CUTF8String> TypeMacros;

	// `module`
	uLang::CUTF8String ModuleMacro;

	// `using`
	uLang::CUTF8String UsingMacro;

	// `block`
	uLang::CUTF8String BlockMacro;

	// `assert keep`
	uLang::CUTF8String AssertKeepMacro;
};
NESS_REFLECT_STRUCT(, FDeclarationWords, void, TypeCalls, TypeUnlessDefinedCalls, GeneratorCall, ImportCall, TypeMacros, ModuleMacro, UsingMacro, BlockMacro, AssertKeepMacro);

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
	Words.UsingMacro = GetReservedSymbol(EReservedSymbol::Using);
	Words.BlockMacro = GetReservedSymbol(EReservedSymbol::Block);
	Words.AssertKeepMacro = "assert keep";
	return Words;
}

static void RegisterDeclarationQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&DefinitionQuery, "DefinitionQuery")
		.AddVersion(GDefinitionQueryVersion)
		.AddData(MakeDeclarationWords());

	Session.RegisterQuery(&ModuleDefinitionQuery, "ModuleDefinitionQuery")
		.AddVersion(GModuleDefinitionQueryVersion);

	Session.RegisterQuery(&SnippetDeclarationsQuery, "SnippetDeclarationsQuery")
		.AddVersion(GSnippetDeclarationsQueryVersion);

	Session.RegisterQuery(&ModuleBodyDeclarationsQuery, "ModuleBodyDeclarationsQuery")
		.AddVersion(GModuleBodyDeclarationsQueryVersion);

	Session.RegisterQuery(&ModuleMembersQuery, "ModuleMembersQuery")
		.AddVersion(GModuleMembersQueryVersion)
		.AddData(MakeBuiltInModule());

	Session.RegisterQuery(&ModuleMemberQuery, "ModuleMemberQuery")
		.AddVersion(GModuleMemberQueryVersion);

	Session.RegisterQuery(&FunctionMembersQuery, "FunctionMembersQuery")
		.AddVersion(GFunctionMembersQueryVersion);

	Session.RegisterQuery(&FunctionMemberQuery, "FunctionMemberQuery")
		.AddVersion(GFunctionMemberQueryVersion);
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
	}
	return "";
}

uLang::CUTF8String MakeExtensionFieldOpName(const uLang::CUTF8StringView& Name)
{
	uLang::CUTF8StringBuilder OpName;
	OpName.Append("operator'.");
	OpName.Append(Name);
	OpName.Append("'");
	return OpName.MoveToString();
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

// TODO: the glitches: ErrSemantic_TooManyMacroClauses, ErrSemantic_NotEnoughMacroClauses and ErrSyntax_UnexpectedClauseTag
bool ValidateMacroForm(const CExprMacroCall& MacroCall, ESimpleMacroForm AllowedForms, EMacroClauseTag AllowedTags)
{
	const int32 ClauseNum = MacroCall.Clauses().Num();

	// Check that the right number of clauses is present
	if (AllowedForms == ESimpleMacroForm::m0)
	{
		// The parser produces a single empty clause for these
		if (ClauseNum != 1 || MacroCall.Clauses()[0].Tag() != EMacroClauseTag::None || MacroCall.Clauses()[0].Exprs().Num())
		{
			return false;
		}
	}
	else if (ClauseNum > 2)
	{
		return false;
	}
	else if (ClauseNum == 2 && !IsFormAllowed(AllowedForms, ESimpleMacroForm::m2))
	{
		return false;
	}
	else if (ClauseNum == 1 && !IsFormAllowed(AllowedForms, ESimpleMacroForm::m1))
	{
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
	return false;
}

} // namespace VerseInc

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

const VerseInc::CExprIdentifierUnresolved* GetDataMemberName(const FDefinition& Declaration)
{
	if (Declaration.Kind != EDeclarationKind::Data)
	{
		return nullptr;
	}

	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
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
static bool IsPlainIdentifier(const CExpressionBase& Expression, const ::TArray<uLang::CUTF8String>& Words)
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

// As TryAnalyzeDefinitionLhs and the choice AnalyzeDefinition makes in the legacy analyzer (LSA:21067-21174), for a definition
// at module scope, or with bModuleOrSnippet false in a class
void DeclareDefinition(const CExprDefinition& Definition, const FDeclarationWords& Words, bool bModuleOrSnippet, FDefinition& Declaration)
{
	if (!Definition.Element())
	{
		Declaration.Kind = EDeclarationKind::NotADefinition;
		return;
	}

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
		Declaration.Kind = EDeclarationKind::NotDefinable;
		return;
	}

	// TODO: a qualifier on the name, which the legacy compiler analyzes and keeps on the definition and which no lookup reads
	// (CDefinition::_Qualifier, AnalyzeDefinitionQualifier, LSA:20839-20849), and its checks: of a definition of a module it is
	// to be that module, and `(local:)` is of a function alone (VerifyQualificationIsOk, LSA:20924-20994). Of a member of a
	// class it is to be the class or one it inherits from that has the name, and it says which definition the member
	// overrides: override links.
	Declaration.Name = Identifier->_Symbol.GetText();

	if (Invocation != nullptr)
	{
		Declaration.Kind = EDeclarationKind::Function;

		// An extension method, which the legacy analyzer rewrites to operator'.Name'(Lhs, Rhs)
		if (Identifier->Context())
		{
			const CExpressionBase* Context = Identifier->Context().Get();
			while (Context->GetNodeType() == EAstNodeType::Definition_Where)
			{
				Context = static_cast<const CExprWhere*>(Context)->Lhs().Get();
			}
			if (Context->GetNodeType() == EAstNodeType::Definition)
			{
				Declaration.Name = MakeExtensionFieldOpName(Identifier->_Symbol.GetText());
			}
		}
		return;
	}

	// With no value domain it is a type alias in a module or snippet alone (_Context._Scope->IsModuleOrSnippet(), LSA:21167)
	Declaration.Kind = Definition.Value() ? GetValueKind(*Definition.Value(), Words) : EDeclarationKind::Data;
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

// What a member of a snippet's Ast, or of the body of a `module{..}` or of a class in it, declares
static void DeclareMember(const CExpressionBase& Member, const FDeclarationWords& Words, bool bModuleOrSnippet, FDefinition& Declaration)
{
	if (Member.GetNodeType() == EAstNodeType::Definition)
	{
		DeclareDefinition(static_cast<const CExprDefinition&>(Member), Words, bModuleOrSnippet, Declaration);
	}
	else if (Member.GetNodeType() == EAstNodeType::MacroCall)
	{
		Declaration.Kind = GetMacroKind(static_cast<const CExprMacroCall&>(Member), Words);
	}
}
} // namespace VerseInc

void DefinitionQuery(IQueryContext& Context, TOutputHandle<FDefinition> OutHandle, SAstNodeRef Member, TLazyQueryHandle<FScope> Scope, EDefinitionSite Site)
{
	const VerseInc::CExpressionBase* Node = Member.Get();
	check(Node != nullptr);

	FDefinition Declaration;
	Declaration.Node = Member;
	Declaration.Scope = Scope;
	switch (Site)
	{
	case EDefinitionSite::Member:
		VerseInc::DeclareMember(*Node, *Context.GetQueryData<FDeclarationWords>(), true, Declaration);
		break;
	case EDefinitionSite::ClassMember:
		VerseInc::DeclareMember(*Node, *Context.GetQueryData<FDeclarationWords>(), false, Declaration);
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
	}
	OutHandle.Finalize(MoveTemp(Declaration));
}

void ModuleDefinitionQuery(IQueryContext& Context, TOutputHandle<FDefinition> OutHandle, TQueryHandle<FDesugaredProject> Project, uLang::CUTF8String Path)
{
	FDefinition Definition;
	Definition.Module = Context.Execute(ModulePartsQuery, Project, Path);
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

// As CScope::GetScopePath of the legacy compiler: the names of the logical scopes from the program to Scope
static uLang::CUTF8String GetScopePath(const TQueryHandle<FScope>& Scope)
{
	const FScope& LogicalScope = *GetLogicalScope(Scope).Get();
	if (LogicalScope.Kind == EScopeKind::Function)
	{
		return uLang::CUTF8String("%s/%s", GetScopePath(LogicalScope.Parent).AsCString(), LogicalScope.Function.Get()->Name.AsCString());
	}
	if (LogicalScope.Kind == EScopeKind::Class || LogicalScope.Kind == EScopeKind::Enumeration)
	{
		// The class of a parametric type has the function's name, and the function is no part of the path (GetParametricTypeScope)
		const FDefinition& Type = *LogicalScope.Type.Get();
		return uLang::CUTF8String("%s/%s", GetScopePath(Type.Scope).AsCString(), Type.Name.AsCString());
	}
	return LogicalScope.Module.Get()->Path;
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

void SnippetDeclarationsQuery(IQueryContext& Context, TOutputHandle<FSnippetDeclarations> OutHandle, TQueryHandle<FDesugaredSnippet> Snippet, TLazyQueryHandle<FScope> Scope)
{
	FSnippetDeclarations Result;

	// None if the snippet has errors. A member is not opened here, so this does not run again when one changes.
	for (const TQueryHandle<FDesugaredMember>& Member : Snippet.Get()->Members)
	{
		Result.Declarations.Add(Context.Execute(DefinitionQuery, SAstNodeRef{Member, VerseInc::SAstNodeId{}}, Scope, EDefinitionSite::Member));
	}

	OutHandle.Finalize(MoveTemp(Result));
}

// Index of the first member whose name is not less than Name. Algo::LowerBound is ambiguous on uLang types.
static int32 FindMemberIndex(const TArray<FModuleMember>& Members, const uLang::CUTF8String& Name)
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

static FModuleMember& FindOrAddMember(TArray<FModuleMember>& Members, const uLang::CUTF8String& Name)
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
	const TQueryHandle<FModuleParts> Module = Context.Execute(ModulePartsQuery, EnclosingModule.Project, GetSubmodulePath(EnclosingModule.Path, Declaration.Name));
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
			Result.Declarations.Add(Context.Execute(DefinitionQuery, MakeAstNodeRef(Declaration.Node, *Member), Scope, EDefinitionSite::Member));
		}
	}

	OutHandle.Finalize(MoveTemp(Result));
}

TArray<TQueryHandle<FDefinition>> GetDeclarationsWithBodies(IQueryContext& Context, const TQueryHandle<FSnippetDeclarations>& Declarations)
{
	TArray<TQueryHandle<FDefinition>> Result;
	for (const TQueryHandle<FDefinition>& Declaration : Declarations.Get()->Declarations)
	{
		Result.Add(Declaration);
		if (Declaration.Get()->Kind == EDeclarationKind::Module)
		{
			Result.Append(GetDeclarationsWithBodies(Context, Context.Execute(ModuleBodyDeclarationsQuery, Declaration)));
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

	// TODO: `var F()` and a live function make no function (AnalyzeFunctionDefinition): none
	const VerseInc::CExpressionBase* Element = static_cast<const VerseInc::CExprDefinition&>(*Node).Element().Get();
	if (Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
	{
		const VerseInc::CExprInvocation& Invocation = static_cast<const VerseInc::CExprInvocation&>(*Element);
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

// Adds each named declaration to its name
static void AddDeclarations(const TQueryHandle<FSnippetDeclarations>& Declarations, TArray<FModuleMember>& Members)
{
	for (const TQueryHandle<FDefinition>& Declaration : Declarations.Get()->Declarations)
	{
		const FDefinition& Declared = *Declaration.Get();
		if (Declared.Name.IsFilled())
		{
			FModuleMember& Member = FindOrAddMember(Members, Declared.Name);
			Member.Declarations.Add(Declaration);
			Member.bModuleDefinition |= Declared.Kind == EDeclarationKind::Module;
		}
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

	FModuleMembers Result;
	for (const FModulePart* PartPointer : OrderedParts)
	{
		const FModulePart& Part = *PartPointer;
		if (!Part.Definition.Identity.IsZero())
		{
			// As AnalyzeMacroCall_Module of the legacy compiler: the members of the body are in the part of the definition
			AddDeclarations(Context.Execute(ModuleBodyDeclarationsQuery, Part.Definition), Result.Members);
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
			AddDeclarations(Context.Execute(SnippetDeclarationsQuery, Snippet, TLazyQueryHandle<FScope>(SnippetScope)), Result.Members);
		}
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

TArray<TQueryHandle<FModuleMembers>> GetProjectModuleMembers(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project)
{
	TArray<uLang::CUTF8String> Paths;
	for (const FModuleParts& Module : Context.Execute(ProjectModulesQuery, Project).Get()->Modules)
	{
		Paths.Add(Module.Path);
	}

	// A `module{..}` definition is a member of the module it names a module in, which is before it here
	TArray<TQueryHandle<FModuleMembers>> Modules;
	for (int32 PathIndex = 0; PathIndex < Paths.Num(); ++PathIndex)
	{
		const TQueryHandle<FModuleParts> Module = Context.Execute(ModulePartsQuery, Project, Paths[PathIndex]);
		if (Module.Get()->Parts.Num() == 0)
		{
			continue;
		}

		Modules.Add(Context.Execute(ModuleMembersQuery, Module));
		for (const FModuleMember& Member : Modules.Last().Get()->Members)
		{
			if (Member.bModuleDefinition)
			{
				Paths.AddUnique(GetSubmodulePath(Paths[PathIndex], Member.Name));
			}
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
