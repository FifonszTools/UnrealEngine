// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/UsingQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include <cstring>

// 1 - initial version
static constexpr uint32 GModuleAliasQueryVersion = 1;

// 1 - initial version
// 2 - a name the legacy compiler takes before any lookup, as `true` or `class`, is not looked up
// 3 - a `using` with attributes uses its module
// 4 - a `using` of a data definition uses nothing
// 5 - a name with a qualifier is looked up, as every name of the operand is, by LookupIdentifier
// 6 - a name of the operand is looked up for the scope's package, and no definition of it is dropped for its access level
// 7 - of two or more definitions of a name of the operand, those that are not accessible are dropped; not handled where the
//     level of one takes a lookup
static constexpr uint32 GUsingQueryVersion = 7;

// A module whose definitions were put behind a gate at an upload version
struct FModuleGatedAfterUpload
{
	// Verse path
	uLang::CUTF8String Path;

	// The first upload version the gate holds at
	uint32 EnforcedAtFNVersion = 0;
};
NESS_REFLECT_STRUCT(, FModuleGatedAfterUpload, void, Path, EnforcedAtFNVersion);

// As GModulesGatedAfterUpload of the legacy analyzer (LSA:218-222)
struct FModulesGatedAfterUpload
{
	TArray<FModuleGatedAfterUpload> Modules;
};
NESS_REFLECT_STRUCT(, FModulesGatedAfterUpload, void, Modules);

// The macros whose definition a path can go through
struct FPathSegmentWords
{
	// As MacroSymbols of FindPathSegmentScopes: `interface`, `class`, `struct`, `module`, `enum`
	TArray<uLang::CUTF8String> Macros;
};
NESS_REFLECT_STRUCT(, FPathSegmentWords, void, Macros);

// The names AnalyzeIdentifier of the legacy compiler takes before any lookup (LSA:14556-14775)
struct FUsingOperandWords
{
	// An operand of the name is an error or a logic literal: the `using` uses nothing
	TArray<uLang::CUTF8String> Nothing;

	// Taken or looked up by the upload version or the Verse version of the package
	TArray<uLang::CUTF8String> NotHandled;
};
NESS_REFLECT_STRUCT(, FUsingOperandWords, void, Nothing, NotHandled);

// From the reserved symbols of the legacy compiler
static FUsingOperandWords MakeUsingOperandWords()
{
	using VerseLegacy::EReservedSymbol;

	FUsingOperandWords Words;

	// The macros that are an error unless called (ErrSemantic_Unimplemented), `true` and `false`, and `Self` and `super`,
	// which are an error outside of a class and a function
	Words.Nothing.Add(uLang::CUTF8String("assert keep"));
	for (const EReservedSymbol Symbol : {EReservedSymbol::Array, EReservedSymbol::Block, EReservedSymbol::Let, EReservedSymbol::Branch,
			 EReservedSymbol::Break, EReservedSymbol::Case, EReservedSymbol::Class, EReservedSymbol::Defer, EReservedSymbol::Dictate,
			 EReservedSymbol::Enum, EReservedSymbol::External, EReservedSymbol::For, EReservedSymbol::Interface, EReservedSymbol::Loop,
			 EReservedSymbol::Map, EReservedSymbol::Module, EReservedSymbol::Option, EReservedSymbol::Race, EReservedSymbol::Rush,
			 EReservedSymbol::Scoped, EReservedSymbol::Spawn, EReservedSymbol::Sync, EReservedSymbol::Struct, EReservedSymbol::Using,
			 EReservedSymbol::True, EReservedSymbol::False, EReservedSymbol::Self, EReservedSymbol::Super})
	{
		Words.Nothing.Add(uLang::CUTF8String(VerseLegacy::GetReservedSymbol(Symbol)));
	}

	// TODO: the macros of an upload version (EnableAwaitMacro, EnableBatchMacro, EnableFirstMacro, EnableProfileMacro), `union`,
	// and `local` from the Verse version LocalQualifiers: an error from there, a name that is looked up before
	// (LSA:14558-14587, 14753-14754). Waits for the versions of the scope's package as data of these words, as IsMacroWord has.
	for (const EReservedSymbol Symbol : {EReservedSymbol::Await, EReservedSymbol::Batch, EReservedSymbol::First, EReservedSymbol::Profile,
			 EReservedSymbol::Union, EReservedSymbol::Upon, EReservedSymbol::When, EReservedSymbol::Local})
	{
		Words.NotHandled.Add(uLang::CUTF8String(VerseLegacy::GetReservedSymbol(Symbol)));
	}
	return Words;
}

static FModulesGatedAfterUpload MakeModulesGatedAfterUpload()
{
	using namespace VerseLegacy::VerseFN::UploadedAtFNVersion;

	// The version each gate function of the legacy compiler turns at
	check(EnforceSceneGraphUIModuleGate(4400) && !EnforceSceneGraphUIModuleGate(4399));
	check(EnforceVerseInputModuleGate(4000) && !EnforceVerseInputModuleGate(3999));

	FModulesGatedAfterUpload Gated;
	Gated.Modules.Add(FModuleGatedAfterUpload{uLang::CUTF8String("/Verse.org/SceneGraph/UI"), 4400});
	Gated.Modules.Add(FModuleGatedAfterUpload{uLang::CUTF8String("/Verse.org/Input"), 4000});
	return Gated;
}

// From the reserved symbols of the legacy compiler
static FPathSegmentWords MakePathSegmentWords()
{
	using VerseLegacy::EReservedSymbol;

	FPathSegmentWords Words;
	for (const EReservedSymbol Symbol : {EReservedSymbol::Interface, EReservedSymbol::Class, EReservedSymbol::Struct, EReservedSymbol::Module, EReservedSymbol::Enum})
	{
		Words.Macros.Add(uLang::CUTF8String(VerseLegacy::GetReservedSymbol(Symbol)));
	}
	return Words;
}

void AddModulePathResolution(FQueryRegistration& Registration)
{
	Registration.AddData(MakePathSegmentWords());
}

void AddUsingAnalysis(FQueryRegistration& Registration)
{
	Registration.AddVersion(GUsingQueryVersion);
	Registration.AddData(MakeUsingOperandWords());
}

static void RegisterUsingQueries(IQuerySession& Session)
{
	FQueryRegistration& AliasRegistration = Session.RegisterQuery(&ModuleAliasQuery, "ModuleAliasQuery");
	AliasRegistration.AddVersion(GModuleAliasQueryVersion);
	AddModulePathResolution(AliasRegistration);
	AddTypeDeclarationWords(AliasRegistration);

	FQueryRegistration& UsingRegistration = Session.RegisterQuery(&UsingQuery, "UsingQuery");
	AddUsingAnalysis(UsingRegistration);
	UsingRegistration.AddData(MakeModulesGatedAfterUpload());
	AddIdentifierLookup(UsingRegistration);
	AddAccessLevelAnalysis(UsingRegistration);
}
static const FQueryRegistrar GUsingQueriesRegistrar(&RegisterUsingQueries);

// As WasModuleGatedAfterUpload of the legacy analyzer (LSA:226-236)
static bool WasModuleGatedAfterUpload(const FModulesGatedAfterUpload& Gated, const uLang::CUTF8String& VersePath, uint32 UploadedAtFNVersion)
{
	for (const FModuleGatedAfterUpload& GatedModule : Gated.Modules)
	{
		if (UploadedAtFNVersion < GatedModule.EnforcedAtFNVersion && VersePath == GatedModule.Path)
		{
			return true;
		}
	}
	return false;
}

namespace
{
// What one segment of a path names in the scope before it
enum class EPathSegment : uint8
{
	// No logical scope, or more than one
	Nothing,

	NotHandled,

	// One logical scope
	Scope,
};
} // namespace

// As FindPathSegmentScopes of the legacy analyzer (LSA:7371-7394), of the definitions the scope before has of the segment's
// name, and what ResolvePathToLogicalScope makes of their number (LSA:7415-7457)
static EPathSegment FindPathSegmentScope(IQueryContext& Context, const TArray<TQueryHandle<FDefinition>>& Definitions, FPathReference& OutScope)
{
	const FPathSegmentWords& Words = *Context.GetQueryData<FPathSegmentWords>();

	int32 NumScopes = 0;
	for (const TQueryHandle<FDefinition>& DefinitionHandle : Definitions)
	{
		const FDefinition& Definition = *DefinitionHandle.Get();
		if (IsFunctionMember(Definition))
		{
			// A parameter or a type variable is no logical scope (DefinitionAsLogicalScopeNullable)
			continue;
		}

		EDefinitionKind Kind = EDefinitionKind::Data;
		if (!GetDefinitionKind(Context, Definition, Kind))
		{
			// The kind is not stated, as of a `union`
			return EPathSegment::NotHandled;
		}

		if (Kind != EDefinitionKind::Class && Kind != EDefinitionKind::Module && Kind != EDefinitionKind::Enumeration)
		{
			// As CanBePathSegment of the definition's node: its value is a macro of one of the words. Of these a function alone
			// is a logical scope (DefinitionAsLogicalScopeNullable): a parametric type.
			const VerseInc::CExpressionBase* Node = Kind == EDefinitionKind::Function && IsSourceMember(Definition) ? Definition.Node.Get() : nullptr;
			if (Node == nullptr || Node->GetNodeType() != VerseInc::EAstNodeType::Definition)
			{
				continue;
			}
			const VerseInc::CExpressionBase* Value = static_cast<const VerseInc::CExprDefinition&>(*Node).Value().Get();
			if (Value == nullptr || Value->GetNodeType() != VerseInc::EAstNodeType::MacroCall)
			{
				continue;
			}
			const VerseInc::CExpressionBase& MacroName = *static_cast<const VerseInc::CExprMacroCall&>(*Value).Name();
			if (!Words.Macros.ContainsByPredicate([&MacroName](const uLang::CUTF8String& Word) { return VerseInc::IsPlainIdentifier(MacroName, Word); }))
			{
				continue;
			}
		}

		++NumScopes;
		OutScope.Definition = DefinitionHandle;
		OutScope.DefinitionKind = Kind;
	}

	if (NumScopes != 1)
	{
		// TODO: ErrSemantic_InvalidScopePath, "The identifier '..' in .. does not refer to a logical scope.", for none,
		// and ErrSemantic_InvalidQualifier, "The path '..' is ambiguous", for more than one
		return EPathSegment::Nothing;
	}
	return EPathSegment::Scope;
}

FPathReference ResolvePathToLogicalScope(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Path)
{
	FPathReference Result;

	// As GetRootScope
	if (HasCompatConstraintRoot(*Scope.Get()))
	{
		// TODO: from a package with a compat constraint root the path is under that root (GetRootScope, LSA:7336-7358):
		// compat constraints
		Result.bNotHandled = true;
		return Result;
	}

	// As AnalyzePath
	const char* Segment = Path.AsCString();
	if (*Segment != '/')
	{
		// TODO: ErrSemantic_InvalidScopePath, "Verse path does not start with a '/'"
		return Result;
	}

	// Each segment in the scope the one before it names, from the program
	const TQueryHandle<FDesugaredProject> Project = GetProject(Scope);
	while (*Segment != 0)
	{
		++Segment;
		const char* SegmentEnd = std::strchr(Segment, '/');
		const int32 SegmentLength = SegmentEnd != nullptr ? static_cast<int32>(SegmentEnd - Segment) : static_cast<int32>(std::strlen(Segment));
		if (SegmentLength == 0)
		{
			// TODO: ErrSemantic_InvalidScopePath, "Verse path contains empty segment"
			return FPathReference();
		}
		const uLang::CUTF8String Name("%.*s", SegmentLength, Segment);
		Segment += SegmentLength;

		// As FindDefinitions with no qualifier and no context package: no definition is dropped for the package the path is
		// written in
		TArray<TQueryHandle<FDefinition>> Definitions;
		if (Result.Definition.Identity.IsZero())
		{
			Definitions = FindProgramDefinitions(Context, Project, Name);
		}
		else if (Result.DefinitionKind == EDefinitionKind::Module)
		{
			Definitions = FindModuleDefinitions(Context, Result.Definition.Get()->Module, Name);
		}
		else if (Result.DefinitionKind == EDefinitionKind::Function)
		{
			// What the function of a parametric type has of the name: its parameters and type variables. Its class is no
			// definition of it.
			for (const FFunctionMember& Member : Context.Execute(FunctionMemberQuery, Result.Definition, Name).Get()->Members)
			{
				Definitions.Add(Member.Definition);
			}
		}
		else
		{
			// A class or an enumeration has no logical scope in it: the segment names none
			// TODO: the definitions of the class or enumeration (TypeMemberQuery), for the glitch
		}

		Result = FPathReference();
		switch (FindPathSegmentScope(Context, Definitions, Result))
		{
		case EPathSegment::Scope:
			break;
		case EPathSegment::NotHandled:
			Result = FPathReference();
			Result.bNotHandled = true;
			return Result;
		case EPathSegment::Nothing:
			return FPathReference();
		}
	}

	// TODO: the warnings of a use of the definition (ValidateDefinitionUseOrOverride, LSA:7471)
	return Result;
}

FModuleReference ResolvePathToModule(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Path)
{
	FModuleReference Result;
	const FPathReference PathScope = ResolvePathToLogicalScope(Context, Scope, Path);
	if (PathScope.bNotHandled)
	{
		return Result;
	}

	if (PathScope.Definition.Identity.IsZero() || PathScope.DefinitionKind != EDefinitionKind::Module)
	{
		// TODO: ErrSemantic_InvalidScopePath, "The path '..' refers to a .., but a module was expected."
		Result.Kind = EModuleReferenceKind::Nothing;
		return Result;
	}

	Result.Kind = EModuleReferenceKind::Module;
	Result.Module = PathScope.Definition.Get()->Module;
	return Result;
}

void ModuleAliasQuery(IQueryContext& Context, TOutputHandle<FModuleReference> OutHandle, TQueryHandle<FDefinition> Alias)
{
	const FDefinition& Declaration = *Alias.Get();
	EDefinitionKind Kind = EDefinitionKind::Data;
	const bool bModuleAlias = GetDefinitionKind(Context, Declaration, Kind) && Kind == EDefinitionKind::ModuleAlias;
	check(bModuleAlias);

	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);
	const VerseInc::CExpressionBase& Value = *static_cast<const VerseInc::CExprDefinition&>(*Node).Value();
	check(Value.GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation);
	const VerseInc::CExprInvocation& Invocation = static_cast<const VerseInc::CExprInvocation&>(Value);

	FModuleReference Result;
	if (Invocation._CallsiteBracketStyle == VerseInc::CExprInvocation::EBracketingStyle::SquareBrackets
		|| !Invocation.GetArgument() || Invocation.GetArgument()->GetNodeType() != VerseInc::EAstNodeType::Literal_Path)
	{
		// TODO: `import[..]` and an argument that is no path are errors, and the legacy compiler makes no module alias
		// (AnalyzeImport, LSA:22566-22578): a lookup finds the member here (GetDefinitionKind)
	}
	else
	{
		// As the Deferred_Import task (LSA:22588-22596). An alias whose path names no module has none, and nothing more is reported.
		Result = ResolvePathToModule(Context, Declaration.Scope, static_cast<const VerseInc::CExprPath&>(*Invocation.GetArgument())._Path);
	}

	OutHandle.Finalize(MoveTemp(Result));
}

const VerseInc::CExpressionBase* GetUsingOperand(const VerseInc::CExprMacroCall& Using, EModuleReferenceKind& OutKind)
{
	// As AnalyzeMacroCall_Using before its task (LSA:7624-7634)
	// TODO: ErrSemantic_MalformedMacro, "`using` clause must contain a single path."
	// TODO: attributes on the name of the macro are an error (MaybeAppendAttributesNotAllowedError, AnalyzeMacroCall), and the
	// `using` is analyzed all the same
	if (!VerseInc::ValidateMacroForm(Using, VerseInc::ESimpleMacroForm::m1) || Using.Clauses().Num() != 1 || Using.Clauses()[0].Exprs().Num() != 1)
	{
		OutKind = EModuleReferenceKind::Nothing;
		return nullptr;
	}

	// The module is used whatever the attributes of the `using` are (AnalyzeUsingAttributes, then AddUsingScope, LSA:7850-7855)
	// TODO: the checks of the attributes, of which only `@deprecated` is allowed (AnalyzeUsingAttributes, LSA:13147-13192):
	// the analysis of attributes
	return Using.Clauses()[0].Exprs()[0].Get();
}

// What a `using` of a name that means Definition uses. As ResolveIdentifierToDefinition for an identifier whose result is
// dotted (LSA:13621-14047), and what the task of AnalyzeMacroCall_Using makes of the identifier's type (LSA:7835-7847).
// bOutRejected: the legacy compiler makes an error of the identifier.
static FModuleReference GetUsedModule(IQueryContext& Context, const TQueryHandle<FDefinition>& DefinitionHandle, bool& bOutRejected)
{
	FModuleReference Use;
	bOutRejected = false;

	const FDefinition& Definition = *DefinitionHandle.Get();
	EDefinitionKind Kind = EDefinitionKind::Data;
	if (!GetDefinitionKind(Context, Definition, Kind))
	{
		// The kind is not stated, as of a `union`
		return Use;
	}

	// TODO: the access and package dependency checks of the definition (DeferredRequireAccessible, LSA:13640), and of the used
	// module and each module around it (RequireAccessible, LSA:7857-7881): the checks of one use, which no query makes yet
	switch (Kind)
	{
	case EDefinitionKind::Module:
		Use.Kind = EModuleReferenceKind::Module;
		Use.Module = Definition.Module;
		break;
	case EDefinitionKind::ModuleAlias:
		// Its module, wherever the alias is defined
		Use = *Context.Execute(ModuleAliasQuery, DefinitionHandle).Get();
		bOutRejected = Use.Kind == EModuleReferenceKind::Nothing;
		break;
	case EDefinitionKind::Data:
		// The legacy compiler does not know the type of a module's data definition when it comes to the operand: the identifier
		// is the definition, nothing is used and no glitch is reported, whatever the type is (LSA:7835-7847, Expr.cpp:319)
		Use.Kind = EModuleReferenceKind::Nothing;
		break;
	case EDefinitionKind::Class:
	case EDefinitionKind::Enumeration:
	case EDefinitionKind::Enumerator:
	case EDefinitionKind::Function:
	case EDefinitionKind::TypeAlias:
	case EDefinitionKind::TypeVariable:
		// TODO: ErrSemantic_ExpectedModule for a class, an enumeration and an enumerator, and ErrSemantic_Unimplemented for a
		// type alias, a type variable and a function (LSA:13968-13972, 13993-13997, 13726-13735)
		Use.Kind = EModuleReferenceKind::Nothing;
		bOutRejected = true;
		break;
	case EDefinitionKind::Union:
	case EDefinitionKind::UnionVariant:
		// No query states these kinds (GetDefinitionKind)
		break;
	}
	return Use;
}

// How a name of the operand of a `using` is looked up: as any use, LookupName. A definition that is not accessible from the
// `using` never makes its name ambiguous, which the legacy compiler does not hold to here: it analyzes the operand before any
// level is set and drops none (LSA:14897), so with one of two not accessible it reports 3588 where this gives the other.
// The access filter asks for the level of each of two or more definitions. A level that takes a lookup of its own reads the
// `using`s of the scope its definition is in, which may be this one or one that waits for it: the lookup is then not handled,
// and no level is asked for.
static FIdentifierLookup LookupUsingOperandName(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier)
{
	FIdentifierLookup Lookup;
	Lookup.Kind = GetNameLookupKind(Context, Scope, Name, Qualifier);
	if (Lookup.Kind != EIdentifierLookupKind::Scope)
	{
		return Lookup;
	}

	// What the access filter of ResolveIdentifierQuery gets
	TArray<TQueryHandle<FDefinition>> Definitions = Context.Execute(ResolveDefinitionQuery, Scope, Name, Qualifier, Scope.Get()->Package).Get()->Definitions;
	FilterByPackageVisibility(Context, Scope, Definitions);
	if (Definitions.Num() > 1)
	{
		const TQueryHandle<FDesugaredProject> Project = GetProject(Scope);
		for (const TQueryHandle<FDefinition>& Definition : Definitions)
		{
			if (!HasAccessLevelWithNoLookup(Context, Project, Definition))
			{
				// TODO: a level that takes a lookup, where that lookup does not wait for this `using`
				Lookup.Kind = EIdentifierLookupKind::Access;
				return Lookup;
			}
		}
	}
	return LookupName(Context, Scope, Name, Qualifier);
}

FUsingOperandName AnalyzeUsingOperandName(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier)
{
	FUsingOperandName Name;
	const uLang::CUTF8String Text(Identifier._Symbol.GetText());

	if (Identifier.Context())
	{
		// As the context of AnalyzeIdentifier (LSA:14385-14396): what is on the left is analyzed as the operand is
		// TODO: a left side that is no identifier (AnalyzeExpressionAst): the analysis of expressions
		FModuleReference Left;
		if (Identifier.Context()->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			Left = AnalyzeUsingOperandName(Context, Scope, static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Identifier.Context())).Use;
		}
		if (Left.Kind != EModuleReferenceKind::Module)
		{
			// What is on the left names no module: the legacy compiler makes an error of it or of the name, which names none
			// either (LSA:14471-14550; inventory 2.5)
			// TODO: the enumerator the name is, with an enumeration on the left, as LookupMember finds it: an error all the
			// same (ErrSemantic_ExpectedModule)
			Name.Lookup = EIdentifierLookupKind::DottedName;
			Name.Use.Kind = Left.Kind;
			return Name;
		}
	}
	else
	{
		// The reserved names, before any lookup (LSA:14556-14775)
		// TODO: ErrSemantic_Unimplemented, ErrSemantic_ExpectedModule and the errors of `Self` and `super`
		const FUsingOperandWords& Words = *Context.GetQueryData<FUsingOperandWords>();
		if (Words.Nothing.Contains(Text) || Words.NotHandled.Contains(Text))
		{
			// TODO: such a name with a qualifier, which is an error of another kind or is looked up (LSA:14362-14380)
			Name.bReserved = true;
			Name.Use.Kind = Words.Nothing.Contains(Text) && !Identifier.Qualifier() ? EModuleReferenceKind::Nothing : EModuleReferenceKind::NotHandled;
			return Name;
		}
	}

	if (Identifier.Qualifier() && Identifier.Qualifier()->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		// As the TypeAlias case of AnalyzeIdentifier where a `using` calls it (LSA:13968-13972): a type alias is an error
		// there, whatever it names. A qualifier that is one, or that is an error for another reason, is an error, and the
		// name is not looked up (LSA:14347-14350).
		const FUsingOperandName Qualifier = AnalyzeUsingOperandName(Context, Scope, static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Identifier.Qualifier()));
		EDefinitionKind QualifierKind = EDefinitionKind::Data;
		const bool bTypeAlias = Qualifier.Resolved == EResolvedKind::Definition && GetDefinitionKind(Context, *Qualifier.Definition.Get(), QualifierKind) && QualifierKind == EDefinitionKind::TypeAlias;
		if (!Qualifier.bReserved && Qualifier.Lookup == EIdentifierLookupKind::Scope && (Qualifier.Resolved == EResolvedKind::Nothing || bTypeAlias))
		{
			Name.Use.Kind = EModuleReferenceKind::Nothing;
			return Name;
		}
	}

	// As AnalyzeQualifier, and then FindInstanceMember of the module on the left (LSA:14440-14447), or ResolveDefinition and
	// FilterByPackageVisibility (LSA:14805-14815). Of two or more, those that are not accessible are dropped, of its qualifier
	// and of what is on the left of its dot too (LookupUsingOperandName).
	const FIdentifierLookup Lookup = LookupIdentifier(Context, Scope, Identifier, &LookupUsingOperandName);
	Name.Lookup = Lookup.Kind;
	if (Lookup.Kind != EIdentifierLookupKind::Scope)
	{
		return Name;
	}
	Name.Resolved = Lookup.Resolved.Kind;
	Name.Definition = Lookup.Resolved.Definition;

	switch (Name.Resolved)
	{
	case EResolvedKind::Nothing:
		// TODO: ErrSemantic_UnknownIdentifier
		Name.Use.Kind = EModuleReferenceKind::Nothing;
		break;
	case EResolvedKind::MoreThanOne:
		// TODO: more than one is an error, and the legacy compiler then goes on with one of them where all but one are modules
		// (ResolveIdentifierToDefinitions, LSA:12843-13041)
		break;
	case EResolvedKind::Definition:
		Name.Use = GetUsedModule(Context, Name.Definition, Name.bRejected);
		break;
	case EResolvedKind::NotAccessible:
		// TODO: ErrSemantic_Inaccessible, "All references to .. are inaccessible" (LSA:14928-14935)
		Name.Use.Kind = EModuleReferenceKind::Nothing;
		break;
	case EResolvedKind::AccessNotHandled:
		// LookupName says Access of it
		break;
	}
	return Name;
}

void UsingQuery(IQueryContext& Context, TOutputHandle<FModuleReference> OutHandle, TQueryHandle<FScope> Scope, SAstNodeRef Using)
{
	// TODO: a `using` in a function, which adds to the scope of the code after it (LSA:7649-7782): local `using`
	const VerseInc::CExpressionBase* Node = Using.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::MacroCall);
	check(IsModuleOrSnippet(*Scope.Get()));

	FModuleReference Result;
	const VerseInc::CExpressionBase* Operand = GetUsingOperand(static_cast<const VerseInc::CExprMacroCall&>(*Node), Result.Kind);
	if (Operand == nullptr)
	{
		// Result.Kind says which
	}
	else if (Operand->GetNodeType() == VerseInc::EAstNodeType::Literal_Path)
	{
		// TODO: ErrSemantic_MalformedMacro for a path in "/localhost", which is resolved all the same (LSA:7800-7815)
		const uLang::CUTF8String& Path = static_cast<const VerseInc::CExprPath&>(*Operand)._Path;
		if (WasModuleGatedAfterUpload(*Context.GetQueryData<FModulesGatedAfterUpload>(), Path, GetUploadedAtFNVersion(*Scope.Get())))
		{
			// A `using` of it from that upload uses nothing, and nothing is reported
			Result.Kind = EModuleReferenceKind::Nothing;
		}
		else
		{
			Result = ResolvePathToModule(Context, Scope, Path);
		}
	}
	else if (Operand->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		Result = AnalyzeUsingOperandName(Context, Scope, static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Operand)).Use;
	}
	else if (Operand->GetNodeType() == VerseInc::EAstNodeType::Literal_Logic || Operand->GetNodeType() == VerseInc::EAstNodeType::Literal_Number
		|| Operand->GetNodeType() == VerseInc::EAstNodeType::Literal_Char || Operand->GetNodeType() == VerseInc::EAstNodeType::Literal_String)
	{
		// TODO: ErrSemantic_ExpectedModule (LSA:7835-7847)
		Result.Kind = EModuleReferenceKind::Nothing;
	}
	else
	{
		// TODO: any other expression, which is used if its type is a module (AnalyzeExpressionAst, LSA:7828-7847): the analysis
		// of expressions
		Result.Kind = EModuleReferenceKind::NotHandled;
	}

	OutHandle.Finalize(MoveTemp(Result));
}
