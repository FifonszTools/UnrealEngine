// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/IdentifierQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuildQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/Legacy/Syntax/VstNode.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "Compiler/UsingQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Algo/StableSort.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"

#include <cstring>

// 1 - initial version
// 2 - names are looked up from the scope the member is written in, and the version is of that scope's package
// 3 - a name used in a package with a compat constraint root has that as its reason
// 4 - a member of the body of a `module{..}` is dumped as a member of its own; the body of a `module{..}` definition that gives
//     no part is a definition form
// 5 - the body of a `module{..}` in a package with a compat constraint root has that as its reason
// 6 - the kind of a definition is what GetDefinitionKind says: a `castable_subtype` family or `generator` alias has one
// 7 - no case for a built-in name of several functions: the lookup answers more than one
// 8 - a name in a function's signature is looked up from the function's scope: a parameter or type variable has a line
// 9 - a name of the operand of a `using` has what AnalyzeUsingOperandName says of it; a name used in a scope that a `using`
//     that is not handled adds to has that as its reason
// 10 - an operand of a `using` that is a name the legacy compiler takes before any lookup is a `using` operand
// 11 - a `using` is the member DefinitionQuery says is one
// 12 - the operand of a `using` with attributes is looked up
// 13 - a data definition as the operand of a `using` is the definition, and no error
// 14 - a word of the castable family where no name is looked up has a line that says the legacy side may have none
// 15 - an identifier with a qualifier or a context has what LookupIdentifier says of it, and so has what is on the left of
//      its dot, unless the legacy compiler keeps no node of it
// 16 - a specifier is looked up where it is an access attribute DefinitionAccessLevelQuery reads, of every kind of definition
// 17 - a name of a super type of a class or interface is looked up from the scope SuperTypesQuery analyzes it in; an
//      enumerator has its place; a line has the reason `class scope`
// 18 - a name of which no definition is accessible, or of which that is not handled, has that as its reason; a specifier is
//      looked up as DefinitionAccessLevelQuery looks it up, with a qualifier too
// 19 - a name of which no definition is accessible has that as its resolution, which is compared, and is no reason
// 20 - the value domains of the data members and the signatures of the methods of a class, struct or interface have lines,
//      looked up from the class's scope; the reasons `super type scope`, `class member`, `override` and `extension method`
//      replace `class scope`
// 21 - a method as the callee of a call in a type position is `signature`
// 22 - the members of the class of a parametric type are looked up with what the analysis of the function's parameters says;
//      where its signature is not handled, a type alias and a called function other than itself are `signature`
// 23 - `super` is the super class of the class around a function, and `super` where that is an instance of a parametric type
// 24 - the specifiers of a member of a class, struct or interface have lines, looked up from where DefinitionAccessLevelQuery
//      looks them up: the scope the class is in; those of an enumerator have lines, which are not handled
// 25 - `union` is a built-in macro where the build's settings have unions enabled
static constexpr uint32 GIdentifierDumpQueryVersion = 25;

struct FIdentifierDumpWords
{
	// `using`
	uLang::CUTF8String UsingMacro;

	// `class`, `interface`: the macros whose super types are analyzed
	TArray<uLang::CUTF8String> SuperTypeMacros;

	// `struct`, `enum`, `union`, `module`, `scoped`
	uLang::CUTF8String StructMacro;
	uLang::CUTF8String EnumMacro;
	uLang::CUTF8String UnionMacro;
	uLang::CUTF8String ModuleMacro;
	uLang::CUTF8String ScopedMacro;

	// `import`
	uLang::CUTF8String ImportCall;

	FMacroWords MacroWords;
};
NESS_REFLECT_STRUCT(, FIdentifierDumpWords, void, UsingMacro, SuperTypeMacros, StructMacro, EnumMacro, UnionMacro, ModuleMacro, ScopedMacro, ImportCall, MacroWords);

// As the test of the built-in macros in AnalyzeIdentifier (LSA:14556-14598)
FMacroWords MakeMacroWords()
{
	using VerseLegacy::EReservedSymbol;
	using VerseLegacy::GetReservedSymbol;

	FMacroWords Words;
	Words.Words.Add("assert keep");
	for (const EReservedSymbol Symbol : {EReservedSymbol::Array, EReservedSymbol::Block, EReservedSymbol::Let, EReservedSymbol::Branch, EReservedSymbol::Break,
			 EReservedSymbol::Case, EReservedSymbol::Class, EReservedSymbol::Defer, EReservedSymbol::Dictate, EReservedSymbol::Enum, EReservedSymbol::External,
			 EReservedSymbol::For, EReservedSymbol::Interface, EReservedSymbol::Loop, EReservedSymbol::Map, EReservedSymbol::Module, EReservedSymbol::Option,
			 EReservedSymbol::Race, EReservedSymbol::Rush, EReservedSymbol::Scoped, EReservedSymbol::Spawn, EReservedSymbol::Sync, EReservedSymbol::Struct,
			 EReservedSymbol::Using,
			 // `type` only where the identifier is called as a macro, which the name of a macro call is
			 EReservedSymbol::Type})
	{
		Words.Words.Add(uLang::CUTF8String(GetReservedSymbol(Symbol)));
	}
	for (const EReservedSymbol Symbol : {EReservedSymbol::Await, EReservedSymbol::Upon, EReservedSymbol::When})
	{
		Words.AwaitWords.Add(uLang::CUTF8String(GetReservedSymbol(Symbol)));
	}
	Words.BatchWord = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Batch));
	Words.FirstWord = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::First));
	Words.ProfileWord = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Profile));
	Words.UnionWord = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Union));
	return Words;
}

bool IsMacroWord(const FMacroWords& Words, const uLang::CUTF8StringView& Name, uint32 UploadedAtFNVersion, bool bEnableUnions)
{
	using namespace VerseLegacy::VerseFN::UploadedAtFNVersion;

	const auto IsName = [&Name](const uLang::CUTF8String& Word)
	{
		return Word.ToStringView() == Name;
	};
	return Words.Words.ContainsByPredicate(IsName)
		|| (Words.AwaitWords.ContainsByPredicate(IsName) && EnableAwaitMacro(UploadedAtFNVersion))
		|| (IsName(Words.BatchWord) && EnableBatchMacro(UploadedAtFNVersion))
		|| (IsName(Words.FirstWord) && EnableFirstMacro(UploadedAtFNVersion))
		|| (IsName(Words.ProfileWord) && EnableProfileMacro(UploadedAtFNVersion))
		// The target is the Verse VM
		|| (IsName(Words.UnionWord) && bEnableUnions);
}

// From the reserved symbols of the legacy compiler
static FIdentifierDumpWords MakeIdentifierDumpWords()
{
	using VerseLegacy::EReservedSymbol;
	using VerseLegacy::GetReservedSymbol;

	FIdentifierDumpWords Words;
	Words.UsingMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Using));
	Words.SuperTypeMacros.Add(uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Class)));
	Words.SuperTypeMacros.Add(uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Interface)));
	Words.StructMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Struct));
	Words.EnumMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Enum));
	Words.UnionMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Union));
	Words.ModuleMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Module));
	Words.ScopedMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Scoped));
	Words.ImportCall = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Import));
	Words.MacroWords = MakeMacroWords();
	return Words;
}

static void RegisterIdentifierQueries(IQuerySession& Session)
{
	FQueryRegistration& Registration = Session.RegisterQuery(&IdentifierDumpQuery, "IdentifierDumpQuery");
	Registration.AddVersion(GIdentifierDumpQueryVersion)
		.AddData(MakeIdentifierDumpWords());
	AddTypeExpressionAnalysis(Registration);
	AddUsingAnalysis(Registration);
	AddAccessLevelAnalysis(Registration);
}
static const FQueryRegistrar GIdentifierQueriesRegistrar(&RegisterIdentifierQueries);

const char* ToString(EIdentifierNotHandled Reason)
{
	switch (Reason)
	{
	case EIdentifierNotHandled::None: return "";
	case EIdentifierNotHandled::Qualifier: return "qualifier";
	case EIdentifierNotHandled::DottedName: return "dotted name";
	case EIdentifierNotHandled::CompatConstraint: return "compat constraint";
	case EIdentifierNotHandled::FunctionScope: return "function scope";
	case EIdentifierNotHandled::UsingOperand: return "using operand";
	case EIdentifierNotHandled::UsingScope: return "using scope";
	case EIdentifierNotHandled::SuperTypeScope: return "super type scope";
	case EIdentifierNotHandled::ClassMember: return "class member";
	case EIdentifierNotHandled::Override: return "override";
	case EIdentifierNotHandled::ExtensionMethod: return "extension method";
	case EIdentifierNotHandled::Super: return "super";
	case EIdentifierNotHandled::SuperType: return "super type";
	case EIdentifierNotHandled::Attribute: return "attribute of";
	case EIdentifierNotHandled::MoreThanOne: return "more than one";
	case EIdentifierNotHandled::Access: return "access";
	case EIdentifierNotHandled::NothingFound: return "nothing found";
	case EIdentifierNotHandled::Signature: return "signature";
	case EIdentifierNotHandled::DefinitionForm: return "definition form";
	case EIdentifierNotHandled::Expression: return "expression";
	}
	checkNoEntry();
	return "";
}

// "(/p:)u@File.verse:3:1" of "union (/p:)u@File.verse:3:1"
static const char* SkipKind(const uLang::CUTF8String& Definition)
{
	const char* Name = std::strstr(Definition.AsCString(), " (");
	return Name != nullptr ? Name + 1 : Definition.AsCString();
}

static bool IsSameDefinition(const FIdentifierLine& Line, const uLang::CUTF8String& LegacyResolution)
{
	if (Line.bKindNotStated)
	{
		return std::strcmp(SkipKind(Line.Resolution), SkipKind(LegacyResolution)) == 0;
	}
	return Line.Resolution == LegacyResolution;
}

bool IsSameResolution(const FIdentifierLine& Line, const uLang::CUTF8String& LegacyResolution, bool bLegacyHasErrors)
{
	if (Line.bNotAccessible)
	{
		// The legacy compiler has no definition of the name there
		return LegacyResolution == "error" || LegacyResolution == "unresolved";
	}
	if (!Line.bRejected)
	{
		return IsSameDefinition(Line, LegacyResolution);
	}
	if (LegacyResolution == "error")
	{
		return true;
	}

	// Which use of a rejected definition Legacy makes an error of depends on its order of work
	return bLegacyHasErrors && IsSameDefinition(Line, LegacyResolution);
}

EIdentifierNotHandled GetNotHandled(EIdentifierLookupKind Kind)
{
	switch (Kind)
	{
	case EIdentifierLookupKind::Qualifier: return EIdentifierNotHandled::Qualifier;
	case EIdentifierLookupKind::DottedName: return EIdentifierNotHandled::DottedName;
	case EIdentifierLookupKind::CompatConstraint: return EIdentifierNotHandled::CompatConstraint;
	case EIdentifierLookupKind::Using: return EIdentifierNotHandled::UsingScope;
	case EIdentifierLookupKind::SuperTypeScope: return EIdentifierNotHandled::SuperTypeScope;
	case EIdentifierLookupKind::ClassMember: return EIdentifierNotHandled::ClassMember;
	case EIdentifierLookupKind::Override: return EIdentifierNotHandled::Override;
	case EIdentifierLookupKind::ExtensionMethod: return EIdentifierNotHandled::ExtensionMethod;
	case EIdentifierLookupKind::Super: return EIdentifierNotHandled::Super;
	case EIdentifierLookupKind::Access: return EIdentifierNotHandled::Access;
	case EIdentifierLookupKind::Scope: break;
	}
	return EIdentifierNotHandled::None;
}

uLang::CUTF8String GetNotHandledReason(const FIdentifierLine& Line)
{
	if (Line.NotHandled == EIdentifierNotHandled::Attribute)
	{
		return uLang::CUTF8String("%s %s", ToString(Line.NotHandled), Line.Resolution.AsCString());
	}
	return uLang::CUTF8String(ToString(Line.NotHandled));
}

uLang::CUTF8String GetResolutionText(const FIdentifierLine& Line)
{
	if (Line.NotHandled != EIdentifierNotHandled::None)
	{
		return uLang::CUTF8String("not handled: %s", GetNotHandledReason(Line).AsCString());
	}
	if (Line.bRejected)
	{
		return uLang::CUTF8String("error (%s)", Line.Resolution.AsCString());
	}
	return Line.Resolution;
}

namespace
{
namespace Vst = VerseLegacy::Verse::Vst;

struct FIdentifierWalk
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;
	const TQueryHandle<FScope>& Scope;
	const FIdentifierDumpWords& Words;

	// The member that is walked: a top-level member of a snippet, or a member of the body of a `module{..}`
	SAstNodeRef Root;
	const TQueryHandle<FDefinition>& RootDefinition;

	// The member is a `module{..}` definition that gives its module a part: each member of its body is walked as a member of its own
	bool bModulePart = false;

	TArray<FIdentifierLine>& Lines;

	// The reason nothing under what is walked now is resolved by a query, None where one may be
	EIdentifierNotHandled Forced = EIdentifierNotHandled::None;

	// What is walked now is a super type of the member
	bool bSuperType = false;

	// Of a member of the class of a parametric type: what the analysis of the function's parameters says of them and of its
	// type variables, which a member may name. Else null.
	FFunctionState* ClassFunction = nullptr;

	// Of a member of the class of a parametric type whose signature is not handled: the function. Else null.
	TQueryHandle<FDefinition> UnknownClassFunction;

	// Of a member that is a function: what the analysis of its parameters knows of it (VisitSignature)
	FFunctionState MemberFunction;

	// Reason for what bAnalyzed says no query analyzes, unless a reason is forced already
	EIdentifierNotHandled GetForced(bool bAnalyzed, EIdentifierNotHandled Reason) const
	{
		return bAnalyzed || Forced != EIdentifierNotHandled::None ? Forced : Reason;
	}

	// Where a type expression in the signature of Function is analyzed, or with none one of the member
	FTypeExpressionScope GetScope(FFunctionState* Function) const
	{
		FTypeExpressionScope MemberScope{Scope, Root, ClassFunction};
		MemberScope.bSuperType = bSuperType;
		return Function != nullptr && Function != ClassFunction ? MemberScope.MakeFunctionScope(*Function) : MemberScope;
	}

	// Null of an identifier the desugarer made, which has no Vst identifier of its own
	FIdentifierLine* AddLine(const VerseInc::CExprIdentifierUnresolved& Identifier, uLang::CUTF8String Resolution)
	{
		const Vst::Node* VstNode = Identifier.GetMappedVstNode().Get();
		if (VstNode == nullptr || !VstNode->IsA<Vst::Identifier>())
		{
			return nullptr;
		}

		FIdentifierLine& Line = Lines.AddDefaulted_GetRef();
		Line.Row = VstNode->Whence().BeginRow() + 1;
		Line.Column = VstNode->Whence().BeginColumn() + 1;
		Line.Text = uLang::CUTF8String(Identifier._Symbol.GetText());
		Line.Resolution = MoveTemp(Resolution);
		return &Line;
	}

	// AttributeOf: of the reason Attribute, the kind of what the identifier is a specifier of
	void AddNotHandled(const VerseInc::CExprIdentifierUnresolved& Identifier, EIdentifierNotHandled Reason, const char* AttributeOf = "")
	{
		if (FIdentifierLine* Line = AddLine(Identifier, uLang::CUTF8String(AttributeOf)))
		{
			Line->NotHandled = Reason;
		}
	}

	// A definition, as DUMP-SPEC.md says it: "class (/p:)c@File.verse:3:1". Opens the Vst of the name of a member of the source.
	// bRejected: the caller makes the identifier an error.
	// MemberKind: of a parameter or type variable of a function, the kind GetFunctionMemberState says.
	void AddDefinition(const VerseInc::CExprIdentifierUnresolved& Identifier, const FDefinition& Definition, bool bRejected, const EDefinitionKind* MemberKind = nullptr)
	{
		// `definition` where GetDefinitionKind does not say the kind, as of a `union`
		EDefinitionKind Kind = EDefinitionKind::Data;
		const bool bHasKind = MemberKind != nullptr || GetDefinitionKind(Context, Definition, Kind);
		if (MemberKind != nullptr)
		{
			Kind = *MemberKind;
		}

		uLang::CUTF8StringBuilder Text;
		Text.Append(bHasKind ? ToString(Kind) : "definition");
		Text.Append(' ');
		Text.Append(GetQualifiedName(Definition));

		// Where a member of the source is named. A built-in definition has no place, and a module has parts and no one place.
		// An enumerator is its name.
		const VerseInc::CExpressionBase* Node = IsSourceMember(Definition) ? Definition.Node.Get() : nullptr;
		const bool bEnumerator = Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved;
		if (!(bHasKind && Kind == EDefinitionKind::Module) && Node != nullptr && (bEnumerator || Node->GetNodeType() == VerseInc::EAstNodeType::Definition))
		{
			const VerseInc::CExprIdentifierUnresolved* Name = bEnumerator
				? static_cast<const VerseInc::CExprIdentifierUnresolved*>(Node)
				: GetDefinedName(static_cast<const VerseInc::CExprDefinition&>(*Node));
			if (const Vst::Node* NameVst = Name != nullptr ? Name->GetMappedVstNode().Get() : nullptr)
			{
				Text.AppendFormat("@%s:%d:%d", GetSnippetFileName(NameVst->GetSnippetPath()).AsCString(), NameVst->Whence().BeginRow() + 1, NameVst->Whence().BeginColumn() + 1);
			}
		}
		if (FIdentifierLine* Line = AddLine(Identifier, Text.MoveToString()))
		{
			Line->bRejected = bRejected;
			Line->bKindNotStated = !bHasKind;
		}
	}

	// What the lookup a query makes of the identifier answers. bRejected: the query then makes the identifier an error.
	void AddLookup(const VerseInc::CExprIdentifierUnresolved& Identifier, const FIdentifierLookup& Lookup, bool bRejected)
	{
		if (Lookup.Kind != EIdentifierLookupKind::Scope)
		{
			AddNotHandled(Identifier, GetNotHandled(Lookup.Kind));
			return;
		}

		const FResolvedIdentifier& Resolved = Lookup.Resolved;
		switch (Resolved.Kind)
		{
		case EResolvedKind::Nothing:
			AddNotHandled(Identifier, EIdentifierNotHandled::NothingFound);
			break;
		case EResolvedKind::MoreThanOne:
			AddNotHandled(Identifier, EIdentifierNotHandled::MoreThanOne);
			break;
		case EResolvedKind::Definition:
			AddDefinition(Identifier, *Resolved.Definition.Get(), bRejected);
			break;
		case EResolvedKind::NotAccessible:
			// The legacy compiler makes an error of the name (ErrSemantic_Inaccessible, LSA:14919-14927)
			if (FIdentifierLine* Line = AddLine(Identifier, uLang::CUTF8String("not accessible")))
			{
				Line->bNotAccessible = true;
			}
			break;
		case EResolvedKind::AccessNotHandled:
			// LookupName answers Access for it
			AddNotHandled(Identifier, EIdentifierNotHandled::Access);
			break;
		}
	}

	// An identifier of the operand of a `using`, and what is on the left of its dots: what AnalyzeUsingOperandName says of each,
	// in the scope as the operand sees it. An error where the legacy compiler makes one of the name (FUsingOperandName::bRejected).
	void VisitUsingOperandName(const VerseInc::CExprIdentifierUnresolved& Identifier, const TQueryHandle<FScope>& OperandScope)
	{
		const FUsingOperandName Name = AnalyzeUsingOperandName(Context, OperandScope, Identifier);
		if (Name.bReserved)
		{
			AddNotHandled(Identifier, EIdentifierNotHandled::UsingOperand);
		}
		else if (Name.Lookup != EIdentifierLookupKind::Scope)
		{
			AddNotHandled(Identifier, GetNotHandled(Name.Lookup));
		}
		else if (Name.Resolved == EResolvedKind::Nothing)
		{
			AddNotHandled(Identifier, EIdentifierNotHandled::NothingFound);
		}
		else if (Name.Resolved == EResolvedKind::MoreThanOne)
		{
			AddNotHandled(Identifier, EIdentifierNotHandled::MoreThanOne);
		}
		else
		{
			AddDefinition(Identifier, *Name.Definition.Get(), Name.bRejected);
		}

		const FDefinition* Rejected = Name.bRejected ? Name.Definition.Get() : nullptr;
		VisitContext(Identifier, GetContextNotHandled(Identifier, Name.Lookup, Name.Resolved, Rejected), nullptr, &OperandScope);
	}

	// The reason what is on the left of the dot of Identifier has, None where it has a line of its own. The legacy compiler
	// analyzes the context before it looks the name up (LSA:14388-14400), so the context has its own resolution, also of a name
	// that is not found. It has no node of the context where it makes an error of the name and does not keep it:
	// - a name whose qualifier is an error, before it comes to the context (LSA:14347-14350). The lookup does not say whether
	//   the qualifier of a name that is not found is one, so the context of each such name has the reason.
	// - a name of two or more definitions (LSA:12866-12874)
	// - a type alias it rejects, in a ring of types and in the operand of a `using` (LSA:13968-13982)
	// Lookup, Resolved: what the lookup says of the name. Rejected: the definition the caller makes an error of, or null.
	EIdentifierNotHandled GetContextNotHandled(const VerseInc::CExprIdentifierUnresolved& Identifier, EIdentifierLookupKind Lookup, EResolvedKind Resolved, const FDefinition* Rejected)
	{
		const bool bLookedUp = Lookup == EIdentifierLookupKind::Scope;
		if (Identifier.Qualifier() && (Lookup == EIdentifierLookupKind::Qualifier || (bLookedUp && Resolved == EResolvedKind::Nothing)))
		{
			return EIdentifierNotHandled::Qualifier;
		}

		if (bLookedUp && Resolved == EResolvedKind::MoreThanOne)
		{
			return EIdentifierNotHandled::MoreThanOne;
		}

		EDefinitionKind Kind = EDefinitionKind::Data;
		if (Rejected != nullptr && GetDefinitionKind(Context, *Rejected, Kind) && Kind == EDefinitionKind::TypeAlias)
		{
			return EIdentifierNotHandled::DottedName;
		}
		return EIdentifierNotHandled::None;
	}

	// What is on the left of the dot of Identifier. Reason: what GetContextNotHandled says of the name, or the reason the name
	// itself has where no query looks it up. With none, a context that is a name is a use as any other: of the operand of a
	// `using` what AnalyzeUsingOperandName says, in OperandScope, and of a type what LookupIdentifier says, in the scope of
	// Function.
	void VisitContext(const VerseInc::CExprIdentifierUnresolved& Identifier, EIdentifierNotHandled Reason, FFunctionState* Function, const TQueryHandle<FScope>* OperandScope)
	{
		if (!Identifier.Context())
		{
			return;
		}

		if (Reason == EIdentifierNotHandled::None && Identifier.Context()->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			const VerseInc::CExprIdentifierUnresolved& Left = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Identifier.Context());
			if (OperandScope != nullptr)
			{
				VisitUsingOperandName(Left, *OperandScope);
			}
			else
			{
				const FIdentifierLookup LeftLookup = LookupIdentifier(Context, GetScope(Function).Scope, Left);
				AddLookup(Left, LeftLookup, false);
				VisitContext(Left, GetContextNotHandled(Left, LeftLookup.Kind, LeftLookup.Resolved.Kind, nullptr), Function, nullptr);
			}
			return;
		}

		// TODO: a context that is no name (AnalyzeExpressionAst): the analysis of expressions
		TGuardValue<EIdentifierNotHandled> ForcedGuard(Forced, GetForced(false, Reason != EIdentifierNotHandled::None ? Reason : EIdentifierNotHandled::DottedName));
		VisitType(*Identifier.Context(), Function, false);
	}

	// A parameter or type variable of Function or of a function around it: what GetFunctionMemberState says of it, which is
	// what AnalyzeTypeIdentifier asks. bCallee: the identifier is the callee of a call.
	void AddFunctionMember(const VerseInc::CExprIdentifierUnresolved& Identifier, const TQueryHandle<FDefinition>& Target, FFunctionState* Function, bool bCallee)
	{
		const FFunctionMemberState Member = GetFunctionMemberState(Function, Target);
		if (bCallee)
		{
			// TODO: a call of a parameter or type variable in type position (AnalyzeInvocation)
			AddNotHandled(Identifier, EIdentifierNotHandled::FunctionScope);
		}
		else if (!Member.bAnalyzed)
		{
			// TODO: a parameter whose type the analysis of the signature did not come to. Either the use is in its own type or in
			// that of a parameter before it, which is an error (LSA:13954), and the legacy compiler's node is the parameter's data
			// definition, which has a generated name if it is an explicit type parameter (SetName, LSA:9410). Or the analysis
			// stopped before it at what it does not handle, and the use may mean the parameter's type variable.
			AddNotHandled(Identifier, EIdentifierNotHandled::FunctionScope);
		}
		else
		{
			// As AnalyzeTypeIdentifier: an error unless it is a type variable
			AddDefinition(Identifier, *Target.Get(), Member.TypeVariable == nullptr, &Member.Kind);
		}
	}

	// An identifier in type position. bAnalyzed: a query analyzes it there as a type, in the scope of Function.
	// Call: of the call the identifier is the callee of, null of any other.
	void VisitIdentifier(const VerseInc::CExprIdentifierUnresolved& Identifier, FFunctionState* Function, bool bAnalyzed, const FParametricTypeCall* Call = nullptr)
	{
		if (Forced != EIdentifierNotHandled::None)
		{
			AddNotHandled(Identifier, Forced);
			VisitContext(Identifier, Forced, Function, nullptr);
		}
		else if (!bAnalyzed)
		{
			AddNotHandled(Identifier, EIdentifierNotHandled::Expression);
			VisitContext(Identifier, EIdentifierNotHandled::Expression, Function, nullptr);
		}
		else
		{
			const FIdentifierLookup Lookup = LookupIdentifier(Context, GetScope(Function).Scope, Identifier);
			const bool bDefinition = Lookup.Kind == EIdentifierLookupKind::Scope && Lookup.Resolved.Kind == EResolvedKind::Definition;
			bool bRejected = false;
			if (bDefinition && IsFunctionMember(*Lookup.Resolved.Definition.Get()))
			{
				AddFunctionMember(Identifier, Lookup.Resolved.Definition, Function, Call != nullptr);
			}
			else if (bDefinition && MayBeRunning(Lookup.Resolved.Definition, Call != nullptr))
			{
				// TODO: a type alias and a called function in the class of a parametric type whose signature is not handled.
				// The legacy compiler analyzes the class in the function's task, and makes an error of a use of a definition whose
				// own task is then in progress (the TypeAlias case of AnalyzeIdentifier, LSA:13967-13983; Instantiate,
				// LSA:23535-23549). It waits for ProjectTypeDependenciesQuery to follow what the body of such a function names.
				AddNotHandled(Identifier, EIdentifierNotHandled::Signature);
				VisitContext(Identifier, EIdentifierNotHandled::Signature, Function, nullptr);
				return;
			}
			else
			{
				if (Call != nullptr)
				{
					// As AnalyzeParametricTypeInstance
					bRejected = Call->bDependsOnItself;
				}
				else if (bDefinition)
				{
					// As AnalyzeTypeIdentifier, of a member of the source
					const TQueryHandle<FDefinition>& Target = Lookup.Resolved.Definition;
					bRejected = IsSourceMember(*Target.Get()) && (DependsOnRunningDefinition(Context, Project, GetScope(Function), Target) || DefinesNoType(Target.Get()->Kind));
				}
				AddLookup(Identifier, Lookup, bRejected);
			}
			const FDefinition* Rejected = bRejected && bDefinition ? Lookup.Resolved.Definition.Get() : nullptr;
			VisitContext(Identifier, GetContextNotHandled(Identifier, Lookup.Kind, Lookup.Resolved.Kind, Rejected), Function, nullptr);
		}
	}

	// Whether the task of Target may be in progress where a member of the class of UnknownClassFunction names it: a type
	// alias or a called function, whose own type may lead back to the function. A use of the function itself is of the
	// function as its parameters left it (MayBeUsedInBody); a function that is not called is no type whatever its task does.
	bool MayBeRunning(const TQueryHandle<FDefinition>& Target, bool bCalled) const
	{
		EDefinitionKind Kind = EDefinitionKind::Data;
		return UnknownClassFunction.Get() != nullptr && Target != UnknownClassFunction && IsSourceMember(*Target.Get())
			&& GetDefinitionKind(Context, *Target.Get(), Kind) && (Kind == EDefinitionKind::TypeAlias || (Kind == EDefinitionKind::Function && bCalled));
	}

	// A parameter, the function of a `type{..}`, or the definition on either side of a `where`: its name is no use of a name,
	// and its value is not in the dump
	void VisitInnerDefinition(const VerseInc::CExprDefinition& Definition, FFunctionState* Function, bool bAnalyzed)
	{
		const VerseInc::CExpressionBase* Element = Definition.Element().Get();
		while (Element != nullptr && (Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Var || Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Live))
		{
			Element = static_cast<const VerseInc::CExprUnaryOp&>(*Element).Operand().Get();
		}
		if (Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
		{
			VisitParams(*static_cast<const VerseInc::CExprInvocation&>(*Element).GetArgument(), Function, bAnalyzed);
		}
		if (Definition.ValueDomain())
		{
			VisitType(*Definition.ValueDomain(), Function, bAnalyzed);
		}
	}

	// The left side, and of the `where` of a parameter the value domain of each definition on the right.
	// What is on the right of any other is a condition, a value: AnalyzeWhere analyzes the type of the left definition alone.
	void VisitWhere(const VerseInc::CExprWhere& Where, FFunctionState* Function, bool bAnalyzed, bool bParameter)
	{
		if (Where.Lhs())
		{
			VisitParams(*Where.Lhs(), Function, bAnalyzed);
		}
		if (!bParameter)
		{
			return;
		}
		for (const uLang::TSPtr<VerseInc::CExpressionBase>& Rhs : Where.Rhs())
		{
			if (Rhs && Rhs->GetNodeType() == VerseInc::EAstNodeType::Definition)
			{
				VisitInnerDefinition(static_cast<const VerseInc::CExprDefinition&>(*Rhs), Function, bAnalyzed);
			}
		}
	}

	// The parameters of a function
	void VisitParams(const VerseInc::CExpressionBase& Params, FFunctionState* Function, bool bAnalyzed)
	{
		if (Params.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple)
		{
			for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : static_cast<const VerseInc::CExprMakeTuple&>(Params).GetSubExprs())
			{
				VisitParams(*SubExpr, Function, bAnalyzed);
			}
		}
		else if (Params.GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			VisitInnerDefinition(static_cast<const VerseInc::CExprDefinition&>(Params), Function, bAnalyzed);
		}
		else if (Params.GetNodeType() == VerseInc::EAstNodeType::Definition_Where)
		{
			VisitWhere(static_cast<const VerseInc::CExprWhere&>(Params), Function, bAnalyzed, true);
		}
	}

	// The parameters and the return type of a function, in the scope AnalyzeFunctionSignature analyzes them in.
	// Enclosing: the function the definition is in the signature of, null of a function of the module.
	void VisitSignature(const VerseInc::CExprDefinition& Definition, const VerseInc::CExprInvocation& Invocation, FFunctionState* Enclosing, bool bAnalyzed)
	{
		// What the analysis of the signature knows of the function when it has analyzed the parameters: as the analysis of the
		// signature the function is in left it, or else of an analysis of this function alone. That of the member itself is
		// kept: the members of the class of a parametric type are looked up with it.
		FFunctionState InnerState;
		FFunctionState& OwnState = Root.Get() == &Definition ? MemberFunction : InnerState;
		FFunctionState* Function = Enclosing;
		EIdentifierNotHandled Reason = EIdentifierNotHandled::Signature;
		if (bAnalyzed && Forced == EIdentifierNotHandled::None)
		{
			const FTypeExpressionScope EnclosingScope = GetScope(Enclosing);
			if (GetScopeLookupKind(EnclosingScope.Scope) == EIdentifierLookupKind::Using)
			{
				// As MakeFunctionDefinitions
				Reason = EIdentifierNotHandled::UsingScope;
			}
			// The function's definition, as AnalyzeFunctionDefinition makes it: a method is a member of its class
			Function = FindInnerState(Enclosing, GetFunctionScope(Context, MakeAstNodeRef(Root, Definition), EnclosingScope.Scope).Get()->Function);
			if (Function == nullptr)
			{
				Function = &OwnState;
				MakeFunctionState(Context, Project, EnclosingScope, Definition, OwnState);
			}
			bAnalyzed = Function->bDefined;
		}
		else
		{
			bAnalyzed = false;
		}
		TGuardValue<EIdentifierNotHandled> ForcedGuard(Forced, GetForced(bAnalyzed, Reason));

		// The context of an extension method is the first of its parameters
		const VerseInc::CExpressionBase* Callee = Invocation.GetCallee().Get();
		if (Callee != nullptr && Callee->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Callee).Context())
		{
			VisitParams(*static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Callee).Context(), Function, bAnalyzed);
		}
		VisitParams(*Invocation.GetArgument(), Function, bAnalyzed);
		if (Definition.ValueDomain())
		{
			VisitType(*Definition.ValueDomain(), Function, bAnalyzed);
		}
	}

	// As AnalyzeIdentifier takes the name of a macro call as a built-in macro
	bool IsMacroWord(const VerseInc::CExpressionBase& Name) const
	{
		if (Name.GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			return false;
		}
		const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Name);
		if (Identifier.Context())
		{
			return false;
		}

		return ::IsMacroWord(Words.MacroWords, Identifier._Symbol.GetText(), GetUploadedAtFNVersion(*Scope.Get()), Context.Execute(BuildSettingsQuery).Get()->bEnableUnions);
	}

	// `type{..}` in type position, as AnalyzeTypeMacro, and any other macro
	void VisitTypeMacro(const VerseInc::CExprMacroCall& MacroCall, FFunctionState* Function, bool bAnalyzed)
	{
		// TODO: the name of a macro call that is no built-in macro, as the class of `c{..}` (AnalyzeMacroCall, AnalyzeTypeMacroCall)
		if (!IsMacroWord(*MacroCall.Name()))
		{
			VisitType(*MacroCall.Name(), Function, false);
		}

		const VerseInc::CExpressionBase* Value = bAnalyzed ? GetTypeMacroValue(Context, MacroCall) : nullptr;
		if (Value == nullptr)
		{
			for (const VerseInc::CExprMacroCall::CClause& Clause : MacroCall.Clauses())
			{
				for (const uLang::TSRef<VerseInc::CExpressionBase>& Expr : Clause.Exprs())
				{
					VisitType(*Expr, Function, false);
				}
			}
		}
		else if (Value->GetNodeType() == VerseInc::EAstNodeType::Definition && IsFunctionTypeDefinition(Context, static_cast<const VerseInc::CExprDefinition&>(*Value)))
		{
			// As AnalyzeFunctionType
			const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(*Value);
			VisitSignature(Definition, static_cast<const VerseInc::CExprInvocation&>(*Definition.Element()), Function, true);
		}
		else if (Value->GetNodeType() == VerseInc::EAstNodeType::Definition_Where)
		{
			// As AnalyzeWhere
			const VerseInc::CExprWhere& Where = static_cast<const VerseInc::CExprWhere&>(*Value);
			VisitWhere(Where, Function, GetWhereDefinition(Context, Project, GetScope(Function), Where) != nullptr, false);
		}
		else
		{
			VisitType(*Value, Function, false);
		}
	}

	// A call in type position, as AnalyzeTypeInvocation
	void VisitTypeInvocation(const VerseInc::CExprInvocation& Invocation, FFunctionState* Function, bool bAnalyzed)
	{
		const VerseInc::CExpressionBase* Callee = Invocation.GetCallee().Get();
		const ETypeFormerCall TypeFormer = Callee != nullptr ? GetTypeFormerCall(Context, Project, GetScope(Function), *Callee) : ETypeFormerCall::None;
		bool bArgumentsAnalyzed = bAnalyzed && TypeFormer != ETypeFormerCall::None;
		if (TypeFormer == ETypeFormerCall::NotHandled)
		{
			// The word is the built-in predicate or a use of a name, by a lookup that is not handled: a line with why, which the
			// legacy side has only if it is a use
			const VerseInc::CExprIdentifierUnresolved& Word = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Callee);
			const int32 NumLines = Lines.Num();
			VisitIdentifier(Word, Function, bAnalyzed);
			if (Lines.Num() > NumLines)
			{
				check(Lines.Last().NotHandled != EIdentifierNotHandled::None);
				Lines.Last().bMayBeNoUse = true;
			}
		}
		else if (Callee != nullptr && TypeFormer == ETypeFormerCall::None)
		{
			// As AnalyzeParametricTypeInstance, which analyzes the arguments of a parametric type alone.
			// The word of a type former is no use of a name.
			const FParametricTypeCall Call = bAnalyzed ? GetParametricTypeCall(Context, Project, GetScope(Function), Invocation) : FParametricTypeCall();
			bArgumentsAnalyzed = Call.bParametricType;
			if (Call.bMethod)
			{
				// Whether the call closes a ring of signatures, and is then an error, takes the method's signature
				TGuardValue<EIdentifierNotHandled> ForcedGuard(Forced, GetForced(false, EIdentifierNotHandled::Signature));
				VisitType(*Callee, Function, false);
			}
			else if (Call.bCalleeLookedUp)
			{
				VisitIdentifier(static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Callee), Function, true, &Call);
			}
			else
			{
				VisitType(*Callee, Function, false);
			}
		}

		// One argument, or a tuple of them where the callee takes several
		const VerseInc::CExpressionBase& Argument = *Invocation.GetArgument();
		if (Argument.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple && (TypeFormer == ETypeFormerCall::None || TypeFormer == ETypeFormerCall::Tuple))
		{
			for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : static_cast<const VerseInc::CExprMakeTuple&>(Argument).GetSubExprs())
			{
				VisitType(*SubExpr, Function, bArgumentsAnalyzed);
			}
		}
		else
		{
			VisitType(Argument, Function, bArgumentsAnalyzed);
		}
	}

	// Every identifier of an expression in type position, with those on the left of its dots.
	// bAnalyzed follows the cases of AnalyzeTypeExpression: what it does not analyze as a type has no lookup.
	PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
	void VisitType(const VerseInc::CAstNode& Node, FFunctionState* Function, bool bAnalyzed)
	{
		bAnalyzed = bAnalyzed && Forced == EIdentifierNotHandled::None;

		bool bChildrenAnalyzed = false;
		switch (Node.GetNodeType())
		{
		case VerseInc::EAstNodeType::Identifier_Unresolved:
			VisitIdentifier(static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node), Function, bAnalyzed);
			return;
		case VerseInc::EAstNodeType::Definition:
			VisitInnerDefinition(static_cast<const VerseInc::CExprDefinition&>(Node), Function, false);
			return;
		case VerseInc::EAstNodeType::Definition_Where:
			VisitWhere(static_cast<const VerseInc::CExprWhere&>(Node), Function, false, false);
			return;
		case VerseInc::EAstNodeType::MacroCall:
			VisitTypeMacro(static_cast<const VerseInc::CExprMacroCall&>(Node), Function, bAnalyzed);
			return;
		case VerseInc::EAstNodeType::Invoke_Invocation:
			VisitTypeInvocation(static_cast<const VerseInc::CExprInvocation&>(Node), Function, bAnalyzed);
			return;
		case VerseInc::EAstNodeType::Invoke_MapFormer:
			// As AnalyzeMapTypeFormer
			bChildrenAnalyzed = bAnalyzed && GetMapKeyType(static_cast<const VerseInc::CExprMapTypeFormer&>(Node)) != nullptr;
			break;
		case VerseInc::EAstNodeType::Invoke_ArrayFormer:
		case VerseInc::EAstNodeType::Invoke_OptionFormer:
		case VerseInc::EAstNodeType::Invoke_Arrow:
			bChildrenAnalyzed = bAnalyzed;
			break;
		default:
			break;
		}

		Node.VisitChildrenLambda([this, Function, bChildrenAnalyzed](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
		{
			VisitType(Child, Function, bChildrenAnalyzed);
		});
	}
	PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

	// The specifiers on Attributed that are identifiers. Access: the attributes DefinitionAccessLevelQuery reads of the
	// definition and where it looks their names up from, null where it reads none of Attributed.
	// Kind: what they are attributes of, "class"
	void VisitSpecifiers(const VerseInc::CExpressionBase& Attributed, const FAccessAttributes* Access, const char* Kind)
	{
		for (const VerseInc::SAttribute& Attribute : Attributed._Attributes)
		{
			if (Attribute._Type != VerseInc::SAttribute::EType::Specifier || Attribute._Expression->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
			{
				continue;
			}
			const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Attribute._Expression);
			if (Identifier.Context())
			{
				continue;
			}

			if (Forced != EIdentifierNotHandled::None)
			{
				AddNotHandled(Identifier, Forced);
			}
			else if (Access == nullptr || (!Access->Attributes.Contains(&Attribute) && !Access->OtherAttributes.Contains(&Attribute)))
			{
				// TODO: an attribute that says no access level (AnalyzeAttributes), but of data
				AddNotHandled(Identifier, EIdentifierNotHandled::Attribute, Kind);
			}
			else
			{
				// As GetNamedLevel
				AddLookup(Identifier, LookupIdentifier(Context, Access->Scope, Identifier, Access->LookupNameFunction), false);
			}
		}
	}

	// The value domains and signatures of the members of a `class`, `struct` or `interface` body, from the class's scope
	void VisitClassMembers(const VerseInc::CExprMacroCall& MacroCall, const FDefinition* Declaration)
	{
		// As TypeMembersQuery: the class the legacy compiler makes of the definition, and the members it makes in it
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		const bool bClass = Declaration != nullptr && GetClassMacroCall(Context, *Declaration, ClassKind) == &MacroCall;
		const TQueryHandle<FScope> ClassScope = bClass ? Context.Execute(ScopeQuery, MakeClassScopeKey(RootDefinition)) : Scope;
		const FTypeMembers NoMembers;
		const FTypeMembers& Members = bClass ? *Context.Execute(TypeMembersQuery, RootDefinition).Get() : NoMembers;

		for (const uLang::TSRef<VerseInc::CExpressionBase>& MemberAst : MacroCall.Clauses()[MacroCall.Clauses().Num() - 1].Exprs())
		{
			if (MemberAst->GetNodeType() != VerseInc::EAstNodeType::Definition)
			{
				continue;
			}
			const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(*MemberAst);
			const SAstNodeRef MemberNode = MakeAstNodeRef(Root, Definition);
			const FTypeMember* Member = Members.Members.FindByPredicate([&MemberNode](const FTypeMember& Candidate) { return Candidate.Definition.Get()->Node.Id.Hash == MemberNode.Id.Hash; });

			// A member the legacy compiler makes no definition of, or one of a form no query handles, is analyzed by none
			const bool bMember = Member != nullptr && !Member->bNotHandled;
			const TQueryHandle<FDefinition> NoDefinition;
			FIdentifierWalk MemberWalk{Context, Project, ClassScope, Words, MemberNode, bMember ? Member->Definition : NoDefinition, false, Lines};
			MemberWalk.Forced = GetForced(bMember, EIdentifierNotHandled::DefinitionForm);

			// The class of a parametric type is in the function's scope (AnalyzeMacroCall_Class in the body of the function):
			// a member may name the function's parameters and type variables, as the analysis of the parameters left them
			if (MemberWalk.Forced == EIdentifierNotHandled::None && bClass && Declaration->Kind == EDeclarationKind::Function)
			{
				if (MemberFunction.bDefined)
				{
					MemberWalk.ClassFunction = &MemberFunction;
					if (Context.Execute(FunctionSignatureQuery, Project, RootDefinition).Get()->Kind == EFunctionSignatureKind::NotHandled)
					{
						MemberWalk.UnknownClassFunction = RootDefinition;
					}
				}
				else
				{
					// TODO: the members of the class of a function whose parameters are not handled: parametric classes
					MemberWalk.Forced = EIdentifierNotHandled::Signature;
				}
			}
			MemberWalk.VisitClassMember(Definition, bMember ? Member->Definition.Get() : nullptr);
		}
	}

	// A member of a class: Declaration is what it declares, null of one that no query analyzes
	void VisitClassMember(const VerseInc::CExprDefinition& Definition, const FDefinition* Declaration)
	{
		VisitDefinitionSpecifiers(Definition, Declaration);

		const VerseInc::CExpressionBase* Element = Definition.Element().Get();
		while (Element != nullptr && (Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Var || Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Live))
		{
			Element = static_cast<const VerseInc::CExprUnaryOp&>(*Element).Operand().Get();
		}

		if (Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
		{
			// As FunctionSignatureQuery of a method: its parameters and return type, from the function's scope in the class's
			VisitSignature(Definition, static_cast<const VerseInc::CExprInvocation&>(*Element), ClassFunction, Declaration != nullptr && Declaration->Kind == EDeclarationKind::Function);
		}
		else if (Definition.ValueDomain())
		{
			// As DataDefinitionTypeQuery of a data member: its value domain, from the class's scope
			const bool bData = Declaration != nullptr && GetDataMemberName(*Declaration) != nullptr;
			TGuardValue<EIdentifierNotHandled> ForcedGuard(Forced, GetForced(bData, EIdentifierNotHandled::DefinitionForm));
			VisitType(*Definition.ValueDomain(), ClassFunction, bData);
		}
	}

	// What the value of a definition with no value domain has in the dump. bFunction: the definition is a function, whose value
	// is its body unless it is a class.
	void VisitValue(const VerseInc::CExpressionBase& Value, const FDefinition* Declaration, bool bFunction)
	{
		if (Value.GetNodeType() == VerseInc::EAstNodeType::MacroCall)
		{
			const VerseInc::CExprMacroCall& MacroCall = static_cast<const VerseInc::CExprMacroCall&>(Value);
			for (const uLang::CUTF8String& SuperTypeMacro : Words.SuperTypeMacros)
			{
				if (VerseInc::IsPlainIdentifier(*MacroCall.Name(), SuperTypeMacro))
				{
					if (MacroCall.Clauses().Num() == 2)
					{
						// As SuperTypesQuery: each is a type expression in the scope the class is in, for the class of a
						// parametric type the function's
						FFunctionState FunctionState;
						FTypeExpressionScope SuperTypeScope;
						const bool bAnalyzed = Declaration != nullptr && Forced == EIdentifierNotHandled::None && GetSuperTypeScope(Context, Project, RootDefinition, FunctionState, SuperTypeScope);
						TGuardValue<EIdentifierNotHandled> ForcedGuard(Forced, GetForced(bAnalyzed, EIdentifierNotHandled::SuperType));
						TGuardValue<bool> SuperTypeGuard(bSuperType, true);
						for (const uLang::TSRef<VerseInc::CExpressionBase>& SuperType : MacroCall.Clauses()[0].Exprs())
						{
							VisitType(*SuperType, SuperTypeScope.Function, bAnalyzed);
						}
					}
					if (MacroCall.Clauses().Num() > 0)
					{
						VisitClassMembers(MacroCall, Declaration);
					}
					return;
				}
			}
			if (VerseInc::IsPlainIdentifier(*MacroCall.Name(), Words.ModuleMacro))
			{
				// A `module{..}` that AnalyzeMacroCall_Module makes an error of: nothing in its body is analyzed. One in a package
				// with a compat constraint root is analyzed, and no query has its module: no lookup there.
				if (!(Declaration != nullptr && bModulePart) && MacroCall.Clauses().Num() == 1)
				{
					const EIdentifierNotHandled Reason = HasCompatConstraintRoot(*Scope.Get()) ? EIdentifierNotHandled::CompatConstraint : EIdentifierNotHandled::DefinitionForm;
					TGuardValue<EIdentifierNotHandled> ForcedGuard(Forced, GetForced(false, Reason));
					for (const uLang::TSRef<VerseInc::CExpressionBase>& Member : MacroCall.Clauses()[0].Exprs())
					{
						VisitMember(*Member, nullptr);
					}
				}
				return;
			}
			if (VerseInc::IsPlainIdentifier(*MacroCall.Name(), Words.StructMacro))
			{
				// The super types of a struct are never analyzed
				if (MacroCall.Clauses().Num() > 0)
				{
					VisitClassMembers(MacroCall, Declaration);
				}
				return;
			}
			if (VerseInc::IsPlainIdentifier(*MacroCall.Name(), Words.EnumMacro))
			{
				// An enum has no super types
				// TODO: the attributes of an enumerator, which are analyzed from the scope the enumeration is in
				// (AnalyzeMacroCall_Enum, LSA:6935-6947) and say no access level: attribute analysis
				for (const VerseInc::CExprMacroCall::CClause& Clause : MacroCall.Clauses())
				{
					for (const uLang::TSRef<VerseInc::CExpressionBase>& Enumerator : Clause.Exprs())
					{
						if (Enumerator->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
						{
							VisitSpecifiers(*Enumerator, nullptr, "enumerator");
						}
					}
				}
				return;
			}
			if (VerseInc::IsPlainIdentifier(*MacroCall.Name(), Words.ScopedMacro))
			{
				// The modules of `scoped{..}` are not in the dump
				return;
			}
		}
		else if (Value.GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
		{
			const VerseInc::CExpressionBase* Callee = static_cast<const VerseInc::CExprInvocation&>(Value).GetCallee().Get();
			if (Callee != nullptr && VerseInc::IsPlainIdentifier(*Callee, Words.ImportCall))
			{
				return;
			}
		}

		// A type alias, as DeclaredTypeQuery asks the type of what it names
		if (!bFunction)
		{
			const bool bAnalyzed = Declaration != nullptr && GetAliasedExpression(Context, *Declaration) == &Value;
			TGuardValue<EIdentifierNotHandled> ForcedGuard(Forced, GetForced(bAnalyzed, EIdentifierNotHandled::DefinitionForm));
			VisitType(Value, nullptr, bAnalyzed);
		}
	}

	// The specifiers on a definition, on its `var` and on its name. As DefinitionAccessLevelQuery, which reads the access
	// attributes of the name and of the definition. Declaration: what the definition declares, null of one no query analyzes.
	// Returns what its specifiers are attributes of, "class".
	const char* VisitDefinitionSpecifiers(const VerseInc::CExprDefinition& Definition, const FDefinition* Declaration)
	{
		EDefinitionKind Kind = EDefinitionKind::Data;
		const bool bHasKind = Declaration != nullptr && GetDefinitionKind(Context, *Declaration, Kind);
		const char* KindText = bHasKind ? ToString(Kind) : "definition";
		const FAccessAttributes Access = Declaration != nullptr ? GetAccessAttributes(Context, RootDefinition) : FAccessAttributes();
		VisitSpecifiers(Definition, &Access, KindText);
		for (const VerseInc::CExpressionBase* Element = Definition.Element().Get(); Element != nullptr; Element = static_cast<const VerseInc::CExprUnaryOp&>(*Element).Operand().Get())
		{
			if (Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Var)
			{
				// TODO: who can write a `var` (CDataDefinition::SetVarAccessLevel), which no query reads
				VisitSpecifiers(*Element, nullptr, "var");
			}
			else if (Element->GetNodeType() != VerseInc::EAstNodeType::Definition_Live)
			{
				break;
			}
		}
		if (const VerseInc::CExprIdentifierUnresolved* Name = GetDefinedName(Definition))
		{
			VisitSpecifiers(*Name, &Access, KindText);
		}
		return KindText;
	}

	// Declaration: what the member declares, null of a member of a `module{..}` that gives its module no part
	void VisitDefinition(const VerseInc::CExprDefinition& Definition, const FDefinition* Declaration)
	{
		// The specifiers: on the definition, on its `var`, on its name, and on the macro that is its value
		const char* KindText = VisitDefinitionSpecifiers(Definition, Declaration);
		const bool bDataSpecifiers = Declaration != nullptr && GetDataMemberName(*Declaration) != nullptr;

		const VerseInc::CExpressionBase* Element = Definition.Element().Get();
		while (Element != nullptr && (Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Var || Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Live))
		{
			Element = static_cast<const VerseInc::CExprUnaryOp&>(*Element).Operand().Get();
		}
		if (Definition.Value() && Definition.Value()->GetNodeType() == VerseInc::EAstNodeType::MacroCall)
		{
			const VerseInc::CExpressionBase& MacroName = *static_cast<const VerseInc::CExprMacroCall&>(*Definition.Value()).Name();
			bool bSpecified = VerseInc::IsPlainIdentifier(MacroName, Words.StructMacro) || VerseInc::IsPlainIdentifier(MacroName, Words.EnumMacro)
				|| VerseInc::IsPlainIdentifier(MacroName, Words.UnionMacro) || VerseInc::IsPlainIdentifier(MacroName, Words.ModuleMacro);
			for (const uLang::CUTF8String& ClassMacro : Words.SuperTypeMacros)
			{
				bSpecified |= VerseInc::IsPlainIdentifier(MacroName, ClassMacro);
			}
			if (bSpecified)
			{
				// TODO: who can construct a class (_ConstructorAccessLevel), and the other effect attributes
				VisitSpecifiers(MacroName, nullptr, KindText);
			}
		}

		const bool bFunction = Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation;
		if (bFunction)
		{
			// As FunctionSignatureQuery
			VisitSignature(Definition, static_cast<const VerseInc::CExprInvocation&>(*Element), nullptr, Declaration != nullptr && Declaration->Kind == EDeclarationKind::Function);
		}
		else if (Definition.ValueDomain())
		{
			// As DataDefinitionTypeQuery, which is of a data definition that is no extension field
			TGuardValue<EIdentifierNotHandled> ForcedGuard(Forced, GetForced(bDataSpecifiers, EIdentifierNotHandled::DefinitionForm));
			VisitType(*Definition.ValueDomain(), nullptr, bDataSpecifiers);
		}

		if (!Definition.ValueDomain() && Definition.Value())
		{
			VisitValue(*Definition.Value(), Declaration, bFunction);
		}
	}

	// A top-level member of a snippet, or a member of the body of a `module{..}`
	void VisitMember(const VerseInc::CExpressionBase& Member, const FDefinition* Declaration)
	{
		if (Member.GetNodeType() == VerseInc::EAstNodeType::MacroCall)
		{
			const VerseInc::CExprMacroCall& MacroCall = static_cast<const VerseInc::CExprMacroCall&>(Member);
			// A `using` is what DefinitionQuery says is one. A member of a body no query analyzes has no declaration, and no
			// line that is looked up: there, the test of the name that GetMacroKind makes.
			const bool bUsing = Declaration != nullptr ? Declaration->Kind == EDeclarationKind::Using : VerseInc::IsPlainIdentifier(*MacroCall.Name(), Words.UsingMacro);
			if (bUsing)
			{
				// As UsingQuery: an operand that is a name is looked up from the scope as the operand sees it
				EModuleReferenceKind Kind = EModuleReferenceKind::NotHandled;
				const VerseInc::CExpressionBase* Operand = Forced == EIdentifierNotHandled::None ? GetUsingOperand(MacroCall, Kind) : nullptr;
				if (Operand != nullptr && Operand->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
				{
					VisitUsingOperandName(static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Operand), Context.Execute(ScopeQuery, MakeScopeSeenFromKey(Scope, Root)));
				}
				else
				{
					// What UsingQuery looks up no name of
					TGuardValue<EIdentifierNotHandled> ForcedGuard(Forced, GetForced(false, EIdentifierNotHandled::UsingOperand));
					for (const VerseInc::CExprMacroCall::CClause& Clause : MacroCall.Clauses())
					{
						for (const uLang::TSRef<VerseInc::CExpressionBase>& Expr : Clause.Exprs())
						{
							VisitType(*Expr, nullptr, false);
						}
					}
				}
			}
		}
		else if (Member.GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			VisitDefinition(static_cast<const VerseInc::CExprDefinition&>(Member), Declaration);
		}
	}
};
} // namespace

void IdentifierDumpQuery(IQueryContext& Context, TOutputHandle<FIdentifierDump> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Member)
{
	const FIdentifierDumpWords& Words = *Context.GetQueryData<FIdentifierDumpWords>();
	const FDefinition& Declaration = *Member.Get();

	FIdentifierDump Result;
	FIdentifierWalk Walk{Context, Project, Declaration.Scope, Words, Declaration.Node, Member, !GetDefinedModule(Context, Member).Identity.IsZero(), Result.Lines};
	Walk.VisitMember(*Declaration.Node.Get(), &Declaration);

	Algo::StableSort(Result.Lines, [](const FIdentifierLine& A, const FIdentifierLine& B)
	{
		if (A.Row != B.Row)
		{
			return A.Row < B.Row;
		}
		return A.Column < B.Column;
	});

	OutHandle.Finalize(MoveTemp(Result));
}
