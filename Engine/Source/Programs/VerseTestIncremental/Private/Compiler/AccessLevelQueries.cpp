// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/AccessLevelQueries.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/IdentifierQueries.h"
#include "Compiler/Legacy/CompilerPasses/VerseDialect.h"
#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/OverrideLinkQueries.h"
#include "Compiler/ProjectQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/TypeScopeQueries.h"
#include "Compiler/UsingQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/Legacy/SourceProject/VerseVersion.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - `scoped{..}` with module paths
// 3 - `scoped{..}` with submodule names, and a definition of a scoped level
// 4 - a built-in access level is a class that says it sets a level
// 5 - a built-in access level is a definition whose handle the built-in table names as one
// 6 - names are looked up from the scope the definition is written in
// 7 - not handled in a package with a compat constraint root: a name, `scoped{..}` and the default of the module
// 8 - a name used in a scope that a `using` that is not handled adds to is not handled
// 9 - a module of `scoped{..}` named with a qualifier or as a member of a module is looked up
// 10 - every kind of definition a lookup gives, with the attributes SeparateAccessAttributes takes and the default of its scope
// 11 - of a kind but data, a specifier that may name a scoped level of the source makes the level not handled
// 12 - `available{..}` of the built-in class counts as no level
// 13 - an `@attribute` that is a name or `scoped{..}` counts as the <specifier> does
// 14 - the names of the specifiers of data are looked up as any use, with a qualifier or as a member of a module too, and those
//      of any other kind with no access filter, with a path as a qualifier too; lookups are made for the scope's package
// 15 - a member of a class, struct or interface and an enumerator: the default of a class, a struct and an enumeration,
//      `private` and `protected` in a class, a level in a struct, and the names of a member's attributes looked up from the
//      scope the class is in; not handled of a member whose name a super type has too
// 16 - the upload versions the level reads are data of the query
// 17 - a specifier that is the name of a built-in access class, and `available{..}`, means that class and is not looked up
// 18 - of data the level is of the attributes SeparateAccessAttributes takes, as of any other kind: a name is one where the
//      scope the data is in has that one definition of it, a scoped level
// 19 - a path of `scoped{..}` that names no module is kept as an unresolved path of the level
// 20 - a member that overrides one has the level of the first definition of its chain (OverrideLinksQuery)
// 21 - a lookup of a specifier's name that is not handled says which guard declined it
// 22 - a specifier of data whose name means members of a class that override each other is no access attribute, with no
//      override link read
// 23 - a name of a specifier of data that data has too is looked up, unless the level of that data takes a lookup with the
//      access filter: a qualifier or a context of a specifier, a module of `scoped{..}` by its name, a member that may override
// 24 - whether the level of that data takes such a lookup is asked of the level's own code: one of a name with one definition
//      is none
// 25 - the chain is of the override candidates, and of the links from a member whose candidate needs types
// 26 - reports what GetAccessLevelFromAttributes and ResolveScopedModulePaths of the legacy compiler report of the access
//      attributes of the definition, of a module those of its first explicit definition
// 27 - the level and the access attributes of a module whose first explicit definition is not known are not handled
static constexpr uint32 GDefinitionAccessLevelQueryVersion = 27;

// 1 - initial version
// 2 - names are looked up from the scope the definition is written in
// 3 - not handled in a package with a compat constraint root
// 4 - a module's name is looked up with the `using`s written before the definition alone
// 5 - a name used where a `using` before the definition, or one of a scope around it, is not handled is not handled
// 6 - a module named with a qualifier or as a member of a module is looked up
// 7 - a module's name is looked up for the scope's package, and no definition of it is dropped for its access level
// 8 - a path that names no module is kept as an unresolved path
// 9 - reports the macro and each entry that is an error
static constexpr uint32 GScopedAccessLevelDefinitionQueryVersion = 9;

// 1 - initial version
// 2 - a type alias of a type alias of a built-in class names that class
// 3 - a path of `scoped{..}` that names no module is kept as an unresolved path of the attribute
// 4 - a lookup of an attribute's name that is not handled says which guard declined it
// 5 - a specifier of data whose name means members of a class that override each other is analyzed as an attribute that is
//     no access attribute
// 6 - a name of a specifier of data that data has too is looked up, as DefinitionAccessLevelQuery version 23
// 7 - as DefinitionAccessLevelQuery version 24
// 8 - reports the errors of a `scoped{..}` of an enumerator, of the macro's name and of `var`
// 9 - a name the legacy compiler takes before any lookup, as that of a built-in macro, is not handled
static constexpr uint32 GDefinitionAttributesQueryVersion = 9;

// 1 - initial version
// 2 - a `var` that overrides one has the level of the first definition of its chain (OverrideLinksQuery)
// 3 - the chain is of the override candidates, and of the links from a member whose candidate needs types
// 4 - reports what GetAccessLevelFromAttributes of the legacy compiler reports of the attributes of the `var`
// 5 - an attribute of the `var` whose class is a class of the source that is no subclass of `scoped` is no level
static constexpr uint32 GDefinitionVarAccessLevelQueryVersion = 5;

// 1 - initial version
// 2 - the upload version of a scope in no package is data of the query
// 3 - a member of a class, struct, interface or enumeration is not handled
// 4 - a member of a class, struct or interface and an enumerator: `private` from its class, `protected` from a class that
//     inherits from its class, and the type it is in as a definition around it; not handled of a member whose name a super
//     type has too
// 5 - the upload version of the scoped enclosure rule is data
// 6 - of a member that overrides one, the first definition of its chain is what is tested (OverrideLinksQuery)
// 7 - IsVarWritableFrom: who can write a `var`, by the level of its `var`
// 8 - IsAccessibleFrom says why it is not handled
// 9 - a `scoped{..}` level grants access to the modules it names and to what is in them; not handled only where none of them
//     grants it and the level has a path that names no module
// 10 - the chain of a member that overrides one is of the override candidates, and of the links from a member whose
//      candidate needs types; the definition another one is in is tested by the candidates alone;
//      IsAccessibleFromWithNoLink
// 11 - whether the class of a use inherits the class of a `protected` member is read from InheritanceClosureQuery
// 12 - IsConstructorAccessibleFrom: who can use the constructor of a class, by the level ClassSpecifiersQuery has of it. A
//      class tested with that level is its own scope, and the class of a parametric type is in its function, whose level
//      is the first that may grant access before the scoped enclosure rule.
// 13 - no level and no attribute reads an override link: a name of a specifier of data, or of an attribute looked up as any
//      use, that means members of a class of which one may override another is not handled, `overridden member`
// 14 - IsConstructorAccessibleFrom of a built-in class; IsAuthoredByEpic; RequireTypeNameUse, the checks of a use of the
//      name of a class or a type alias
// 15 - RequireTypeNameUse is gone: the checks of a use of a name are the rules of DefinitionUseChecks.h
// 16 - GetAccessibilityScope constrains first by an initial level; GetConstructorAccessibilityScope, the scope of a class
//      with the level of its constructor as the initial one; a `protected` level in a module has the module as its type
// 17 - GetAccessibilityScope of a `scoped{..}` level with a path that names no module of the program: the path adds none
static constexpr uint32 GAccessibilityVersion = 17;

struct FAccessLevelWords
{
	/** The name of the scoped macro */
	uLang::CUTF8String ScopedMacro;

	// The Verse version from which the default level of a struct's field is `public`, and a field says no other
	uint32 StructFieldsMustBePublicVersion = 0;

	// The upload version from which the attributes of a member of a class are looked up from the scope the class is in
	uint32 AttributeScopeVersion = 0;

	// The upload version from which a module of a package with implicit modules is not internal by default
	uint32 AssetModulesDefaultToProjectScopeVersion = 0;

	// The names AnalyzeIdentifier takes before any lookup (LSA:14556-14775), of whatever version
	TArray<uLang::CUTF8String> NamesBeforeLookup;
};
NESS_REFLECT_STRUCT(, FAccessLevelWords, void, ScopedMacro, StructFieldsMustBePublicVersion, AttributeScopeVersion, AssetModulesDefaultToProjectScopeVersion, NamesBeforeLookup);

// From the reserved symbols, the Verse versions and the upload version tests (UploadedAtFNVersion.h) of the legacy compiler
static FAccessLevelWords MakeAccessLevelWords()
{
	FAccessLevelWords Words;
	Words.ScopedMacro = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Scoped));
	Words.StructFieldsMustBePublicVersion = VerseLegacy::Verse::Version::StructFieldsMustBePublic;

	// DisallowInstanceInAttributeExpression
	Words.AttributeScopeVersion = 3410;

	// AssetModulesDefaultToProjectScope
	Words.AssetModulesDefaultToProjectScopeVersion = 4300;

	// The innate macros but `type`, which is one only where it is called, then `true`, `false`, `Self`, `super` and `local`
	// TODO: one list of these names. The others are MakeIdentifierWords (IdentifierAnalysis.cpp), which has `true`, `false`,
	// `Self` and `local` as fields of their own, MakeTypeExpressionWords (TypeExpressionQueries.cpp), which has `type` and
	// no `true` or `false`, and MakeUsingOperandWords (UsingQueries.cpp), which splits them by what a `using` reports.
	using VerseLegacy::EReservedSymbol;
	const FMacroWords MacroWords = MakeMacroWords();
	const uLang::CUTF8String Type(VerseLegacy::GetReservedSymbol(EReservedSymbol::Type));
	for (const uLang::CUTF8String& Word : MacroWords.Words)
	{
		if (!(Word == Type))
		{
			Words.NamesBeforeLookup.Add(Word);
		}
	}
	Words.NamesBeforeLookup.Append(MacroWords.AwaitWords);
	Words.NamesBeforeLookup.Add(MacroWords.BatchWord);
	Words.NamesBeforeLookup.Add(MacroWords.FirstWord);
	Words.NamesBeforeLookup.Add(MacroWords.ProfileWord);
	Words.NamesBeforeLookup.Add(MacroWords.UnionWord);
	for (const EReservedSymbol Symbol : {EReservedSymbol::True, EReservedSymbol::False, EReservedSymbol::Self, EReservedSymbol::Super, EReservedSymbol::Local})
	{
		Words.NamesBeforeLookup.Add(uLang::CUTF8String(VerseLegacy::GetReservedSymbol(Symbol)));
	}

	return Words;
}

void AddAccessLevelAnalysis(FQueryRegistration& Registration)
{
	Registration.AddVersion(GDefinitionAccessLevelQueryVersion)
		.AddData(MakeAccessLevelWords());
}

void AddAttributeAnalysis(FQueryRegistration& Registration)
{
	Registration.AddVersion(GDefinitionAttributesQueryVersion);
	AddAccessLevelAnalysis(Registration);
}

bool IsNameTakenBeforeLookup(IQueryContext& Context, const VerseInc::CExprIdentifierUnresolved& Identifier)
{
	// The test is under "no context" in AnalyzeIdentifier, whatever the qualifier
	return !Identifier.Context() && Context.GetQueryData<FAccessLevelWords>()->NamesBeforeLookup.ContainsByPredicate([&Identifier](const uLang::CUTF8String& Word)
	{
		return Word.ToStringView() == Identifier._Symbol.GetText();
	});
}

// What CScope::CanAccess of the legacy compiler tests a scope with
struct FAccessRules
{
	// The upload version from which a definition is accessible only where the definition it is in is
	uint32 EnclosingDefinitionVersion = 0;

	// The upload version of a scope that is in no package
	uint32 NoPackageUploadedAtFNVersion = 0;

	// The upload version before which a scoped definition around an internal one may grant access to it
	uint32 ScopedEnclosureVersion = 0;

	// What the path of a scope authored by Epic starts with
	TArray<uLang::CUTF8String> EpicInternalModulePrefixes;
};
NESS_REFLECT_STRUCT(, FAccessRules, void, EnclosingDefinitionVersion, NoPackageUploadedAtFNVersion, ScopedEnclosureVersion, EpicInternalModulePrefixes);

// As CScope::CanAccess (LegacySemanticScope.cpp:737), RespectExplicitAccessInScopedEnclosure (UploadedAtFNVersion.h) and
// CSemanticProgram::Initialize (LegacySemanticProgram.cpp:343-348)
static FAccessRules MakeAccessRules()
{
	FAccessRules Rules;
	Rules.EnclosingDefinitionVersion = 2810;
	Rules.NoPackageUploadedAtFNVersion = VerseLegacy::VerseFN::UploadedAtFNVersion::Latest;
	Rules.ScopedEnclosureVersion = 4200;
	Rules.EpicInternalModulePrefixes.Add("/Verse.org/");
	Rules.EpicInternalModulePrefixes.Add("/UnrealEngine.com/");
	Rules.EpicInternalModulePrefixes.Add("/Fortnite.com/");
	Rules.EpicInternalModulePrefixes.Add("/Script/");
	return Rules;
}

void AddAccessibility(FQueryRegistration& Registration)
{
	Registration.AddVersion(GAccessibilityVersion)
		.AddData(MakeAccessRules());
}

static void RegisterAccessLevelQueries(IQuerySession& Session)
{
	FQueryRegistration& Registration = Session.RegisterQuery(&DefinitionAccessLevelQuery, "DefinitionAccessLevelQuery");
	AddAccessLevelAnalysis(Registration);
	AddIdentifierLookup(Registration);

	FQueryRegistration& Attributes = Session.RegisterQuery(&DefinitionAttributesQuery, "DefinitionAttributesQuery");
	AddAttributeAnalysis(Attributes);
	AddIdentifierLookup(Attributes);

	FQueryRegistration& VarAccessLevel = Session.RegisterQuery(&DefinitionVarAccessLevelQuery, "DefinitionVarAccessLevelQuery")
		.AddVersion(GDefinitionVarAccessLevelQueryVersion);
	AddAccessLevelAnalysis(VarAccessLevel);
	AddTypeDeclarationWords(VarAccessLevel);

	AddIdentifierLookup(Session.RegisterQuery(&ScopedAccessLevelDefinitionQuery, "ScopedAccessLevelDefinitionQuery")
			.AddVersion(GScopedAccessLevelDefinitionQueryVersion)
			.AddData(MakeAccessLevelWords()));
}
static const FQueryRegistrar GAccessLevelQueriesRegistrar(&RegisterAccessLevelQueries);

// Whether Identifier, of an attribute whose names are looked up as any use, has a name whose lookup reads an override link
// (GetOverriddenMembers). No attribute reads one: the link of a method reads the attributes of the method, and the level of
// a `var` is of the attributes of the `var`.
static bool ReadsOverrideLink(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier, FLookupNameFunction LookupNameFunction)
{
	return LookupNameFunction == &LookupName && GetOverriddenMembers(Context, Scope, Identifier) != EOverriddenMembers::None;
}

// The module an entry of `scoped{..}` names, as ResolveScopedModulePaths of the legacy compiler: null of a path that names
// no module, which is kept as written. False if not handled, and of an entry that is an error, which is reported to Glitches
// unless that is null.
PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
static bool GetScopedModule(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, FLookupNameFunction LookupNameFunction,
	const VerseInc::CExprMacroCall& MacroCall, const VerseInc::CExpressionBase& ModuleReference, TQueryHandle<FModuleParts>& OutModule, FGlitchList* Glitches)
{
	// "Found %s in scoped-macro and expected a module reference" (LSA:8286-8296)
	const auto ReportExpectedModule = [Glitches](const VerseInc::CExpressionBase& Node, const uLang::CUTF8String& Description)
	{
		if (Glitches != nullptr)
		{
			ReportGlitch(*Glitches, Node, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedModule,
				uLang::CUTF8String("Found %s in scoped-macro and expected a module reference", Description.AsCString()));
		}
	};

	switch (ModuleReference.GetNodeType())
	{
	case VerseInc::EAstNodeType::Literal_Path:
	{
		// As TryResolvePathToModule: a path that names a class, an enumeration, nothing or two things is no error
		// TODO: the glitch of a path that is not well formed (AnalyzePath), which is kept as any other
		const FModuleReference Module = ResolvePathToModule(Context, Scope, static_cast<const VerseInc::CExprPath&>(ModuleReference)._Path);
		if (Module.Kind == EModuleReferenceKind::NotHandled)
		{
			return false;
		}
		OutModule = Module.Module;
		return true;
	}
	case VerseInc::EAstNodeType::Identifier_Unresolved:
	{
		const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(ModuleReference);
		if (ReadsOverrideLink(Context, Scope, Identifier, LookupNameFunction))
		{
			// TODO: a name that means members of a class of which one may override another, as in AnalyzeAttribute
			return false;
		}

		const FIdentifierLookup Lookup = LookupIdentifier(Context, Scope, Identifier, LookupNameFunction);
		if (Lookup.Kind != EIdentifierLookupKind::Scope)
		{
			// TODO: a module name whose qualifier or context is not handled (LookupIdentifier)
			return false;
		}

		const FResolvedIdentifier& Resolved = Lookup.Resolved;
		if (Resolved.Kind != EResolvedKind::Definition)
		{
			// TODO: nothing, more than one definition, or none that is accessible: the checks of one use
			return false;
		}
		const FDefinition& Definition = *Resolved.Definition.Get();
		if (IsModule(Definition))
		{
			OutModule = Definition.Module;
			return true;
		}

		// A name whose type is no module (LSA:8281-8289), on the macro, with what the analyzed name says it is (GetErrorDesc).
		// Data, a function and a type alias wherever the macro is written, as the legacy compiler has them on data.
		EDefinitionKind Kind = EDefinitionKind::Data;
		if (IsSourceMember(Definition) && !IsFunctionMember(Definition) && GetDefinitionKind(Context, Definition, Kind))
		{
			if (Kind == EDefinitionKind::Class && Definition.Kind != EDeclarationKind::Function && !IsScopedLevelDefinition(Context, Definition))
			{
				// As CExprIdentifierClass::GetErrorDesc: the code of the class
				ReportExpectedModule(MacroCall, Definition.Name);
			}
			else if (Kind == EDefinitionKind::Enumeration)
			{
				ReportExpectedModule(MacroCall, "enum type identifier");
			}
			else if (Kind == EDefinitionKind::Enumerator)
			{
				ReportExpectedModule(MacroCall, "enumerator");
			}
			else if (Kind == EDefinitionKind::Data)
			{
				// As CExprIdentifierData::GetErrorDesc: the code of the data
				ReportExpectedModule(MacroCall, Definition.Name);
			}
			else if (Kind == EDefinitionKind::Function)
			{
				ReportExpectedModule(MacroCall, "function identifier");
			}
			else if (Kind == EDefinitionKind::TypeAlias)
			{
				ReportExpectedModule(MacroCall, "type alias identifier");
			}
		}

		// TODO: a module of an import. ErrSemantic_ExpectedModule for any other name that is no module: a scoped level, the
		// class of a parametric type, a `union`, a parameter and a built-in definition, which the legacy compiler reports
		// with the other errors of the use of the name.
		return false;
	}
	default:
		// "Whatever is here, it isn't a module path or resolvable to a module path" (LSA:8291-8297), by what the entry is
		// before it is analyzed: a number is an integer until then
		ReportExpectedModule(ModuleReference,
			ModuleReference.GetNodeType() == VerseInc::EAstNodeType::Literal_Number ? uLang::CUTF8String("integer literal") : ModuleReference.GetErrorDesc());
		return false;
	}
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

// The modules of `scoped{..}` and its paths that name none, each once, as AnalyzeMacroCall_Scoped of the legacy compiler.
// Scope is the scope the macro is written in, and LookupNameFunction how the position of the macro looks a name up. False if
// not handled, and where the macro or an entry is an error. Glitches: where the errors are reported, null of a caller that
// is not the one that reports them.
static bool GetScopedModules(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, FLookupNameFunction LookupNameFunction,
	const VerseInc::CExprMacroCall& MacroCall, TArray<TQueryHandle<FModuleParts>>& OutScopes, TArray<uLang::CUTF8String>& OutUnresolvedScopePaths, FGlitchList* Glitches)
{
	if (!VerseInc::IsPlainIdentifier(*MacroCall.Name(), Context.GetQueryData<FAccessLevelWords>()->ScopedMacro))
	{
		// TODO: any other macro as an attribute (AnalyzeAttributes)
		return false;
	}

	if (MacroCall.Name()->_Attributes.Num() > 0)
	{
		// TODO: ErrSemantic_AttributesNotAllowed, "Attributes are not allowed on scoped expressions." (MaybeAppendAttributesNotAllowedError)
		return false;
	}

	if (HasCompatConstraintRoot(*Scope.Get()))
	{
		// TODO: in a compat constraint package a path is a module under its compat constraint root
		// (TryResolvePathToModule, LSA:7490-7516; GetRootScope, LSA:7336-7351): compat constraints
		return false;
	}

	// As AnalyzeMacroCall_Scoped (LSA:8423-8434)
	VerseLegacy::EDiagnostic FormGlitch{};
	if (!VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1, VerseInc::EMacroClauseTag::None, FormGlitch))
	{
		if (Glitches != nullptr)
		{
			ReportGlitch(*Glitches, MacroCall, FormGlitch, FormGlitch == VerseLegacy::EDiagnostic::ErrSyntax_UnexpectedClauseTag ? "Unexpected clause tag for macro." : "");
		}
		return false;
	}
	if (MacroCall.Clauses()[0].Exprs().IsEmpty())
	{
		if (Glitches != nullptr)
		{
			ReportGlitch(*Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_MalformedMacro, "`scoped` clause must contain 1 or more module references.");
		}
		return false;
	}

	// Each entry is resolved, and reported, whatever the others are (LSA:8249-8303)
	// TODO: the level the legacy compiler has of a macro with an entry that is an error: the modules of its other entries
	bool bHandled = true;
	for (const uLang::TSRef<VerseInc::CExpressionBase>& ModuleReference : MacroCall.Clauses()[0].Exprs())
	{
		TQueryHandle<FModuleParts> Module;
		if (!GetScopedModule(Context, Project, Scope, LookupNameFunction, MacroCall, *ModuleReference, Module, Glitches))
		{
			if (Glitches == nullptr)
			{
				return false;
			}
			bHandled = false;
			continue;
		}

		// Each module and each path once
		if (Module.Identity.IsZero())
		{
			OutUnresolvedScopePaths.AddUnique(static_cast<const VerseInc::CExprPath&>(*ModuleReference)._Path);
		}
		else if (!OutScopes.Contains(Module))
		{
			OutScopes.Add(Module);
		}
	}

	return bHandled;
}

// A level an access attribute says, with the modules of a scoped one and its paths that name none
struct FStatedLevel
{
	EAccessLevel Level = EAccessLevel::Internal;
	TArray<TQueryHandle<FModuleParts>> Scopes;
	TArray<uLang::CUTF8String> UnresolvedScopePaths;
};

bool IsScopedLevelDefinition(IQueryContext& Context, const FDefinition& Declaration)
{
	EDefinitionKind Kind = EDefinitionKind::Data;
	if (!IsSourceMember(Declaration) || !GetDefinitionKind(Context, Declaration, Kind) || Kind != EDefinitionKind::Class)
	{
		return false;
	}
	const VerseInc::CExprMacroCall* MacroCall = GetTypeMacroCall(Declaration);
	return MacroCall != nullptr && VerseInc::IsPlainIdentifier(*MacroCall->Name(), Context.GetQueryData<FAccessLevelWords>()->ScopedMacro);
}

const TQueryHandle<FBuiltInDefinition>* FindAccessSpecifierClass(const FBuiltInTable& Table, const VerseInc::CExpressionBase& Expression)
{
	const VerseInc::CExpressionBase* Name = &Expression;
	if (Expression.GetNodeType() == VerseInc::EAstNodeType::MacroCall)
	{
		Name = static_cast<const VerseInc::CExprMacroCall&>(Expression).Name().Get();
	}
	for (const TQueryHandle<FBuiltInDefinition>* Class : {&Table.PublicClass, &Table.ProtectedClass, &Table.PrivateClass, &Table.InternalClass, &Table.EpicInternalClass,
			 &Table.ScopedClass, &Table.AvailableClass, &Table.ExposeToWebDataSyncServiceReadsClass, &Table.ExposeToWebDataSyncServiceWritesClass})
	{
		if (VerseInc::IsPlainIdentifier(*Name, Class->Get()->Name))
		{
			return Class;
		}
	}
	return nullptr;
}

bool MeansAccessSpecifierClass(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const VerseInc::CExpressionBase& Expression, FLookupNameFunction LookupNameFunction)
{
	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
	const TQueryHandle<FBuiltInDefinition>* Class = FindAccessSpecifierClass(Table, Expression);
	if (Class == nullptr || Class == &Table.ScopedClass)
	{
		// `scoped` by itself: "Can't use built-in macros other than to invoke them."
		return false;
	}

	const VerseInc::CExpressionBase& Name = Expression.GetNodeType() == VerseInc::EAstNodeType::MacroCall ? *static_cast<const VerseInc::CExprMacroCall&>(Expression).Name() : Expression;
	const FIdentifierLookup Lookup = LookupIdentifier(Context, Scope, static_cast<const VerseInc::CExprIdentifierUnresolved&>(Name), LookupNameFunction);
	return Lookup.Kind == EIdentifierLookupKind::Scope && Lookup.Resolved.Kind == EResolvedKind::Definition && IsBuiltIn(*Lookup.Resolved.Definition.Get())
		&& Lookup.Resolved.Definition.Get()->BuiltIn == *Class;
}

// What the class of an analyzed attribute counts as in GetAccessLevelFromAttributes, as GetAttributeClassCount tells a level
// by which class it is: a built-in access level, a definition of a scoped level, or nothing for any other built-in class.
// False if not handled.
static bool AddClassLevel(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& ClassHandle, TArray<FStatedLevel>& OutLevels)
{
	const FDefinition& Class = *ClassHandle.Get();
	if (IsBuiltIn(Class))
	{
		FStatedLevel Stated;
		if (FindAccessLevel(*Context.Execute(BuiltInTableQuery).Get(), Class.BuiltIn, Stated.Level))
		{
			if (Stated.Level == EAccessLevel::Scoped)
			{
				// TODO: the class `scoped` itself, a scoped level with no modules (GetScopedModulesFromAttribute)
				return false;
			}
			OutLevels.Add(MoveTemp(Stated));
		}
		return true;
	}
	if (IsScopedLevelDefinition(Context, Class))
	{
		// As GetScopedModulesFromAttribute
		const FScopedAccessLevelDefinition& Defined = *Context.Execute(ScopedAccessLevelDefinitionQuery, Project, ClassHandle).Get();
		FStatedLevel Stated;
		Stated.Level = EAccessLevel::Scoped;
		Stated.Scopes = Defined.Scopes;
		Stated.UnresolvedScopePaths = Defined.UnresolvedScopePaths;
		if (Stated.Scopes.Num() == 0 && Stated.UnresolvedScopePaths.Num() == 0)
		{
			// The modules of the definition are not handled: a handled level has a module or a path
			return false;
		}
		OutLevels.Add(MoveTemp(Stated));
		return true;
	}

	// TODO: a class of the source that is a subclass of `scoped` by its super types (FindAttributeSubclassExprs), a scoped
	// level with no modules (GetScopedModulesFromAttribute). And one that is none where the level of a definition is asked:
	// the super types of the class are type expressions, whose lookups ask the levels of what they find.
	return false;
}

// What an access attribute that is a name counts as: what the class it means counts as (AddClassLevel). False if not handled.
// The name of a built-in access class is that class. Any other name is looked up with LookupNameFunction, and is not handled
// where that is null.
static bool GetNamedLevel(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, FLookupNameFunction LookupNameFunction,
	const VerseInc::CExprIdentifierUnresolved& Identifier, TArray<FStatedLevel>& OutLevels)
{
	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
	if (const TQueryHandle<FBuiltInDefinition>* Class = FindAccessSpecifierClass(Table, Identifier))
	{
		return AddClassLevel(Context, Project, FindLookupDefinition(Table, *Class), OutLevels);
	}
	if (LookupNameFunction == nullptr)
	{
		return false;
	}

	// With a qualifier or as a member of a module too, as any name (AnalyzeIdentifier)
	const FIdentifierLookup Lookup = LookupIdentifier(Context, Scope, Identifier, LookupNameFunction);
	if (Lookup.Kind != EIdentifierLookupKind::Scope)
	{
		return false;
	}

	const FResolvedIdentifier& Resolved = Lookup.Resolved;
	if (Resolved.Kind != EResolvedKind::Definition)
	{
		// TODO: nothing, more than one definition, or none that is accessible
		return false;
	}
	// ErrSemantic_Inaccessible of the attribute's class, as `epic_internal` in a user's package, is a check of the use of
	// the name (DeferredRequireAccessible, LSA:13637): DefinitionAttributeGlitchesQuery's

	const FDefinition& Resolution = *Resolved.Definition.Get();
	if (IsBuiltIn(Resolution) && Resolution.BuiltIn.Get()->Kind != EDefinitionKind::Class)
	{
		// TODO: the errors for what is no attribute
		return false;
	}

	// TODO: a type alias of a level's class counts as the class (IsAttributeClassImpl): reading the alias's type asks the
	// levels of the definitions its names may mean. The errors for a name that is no attribute.
	return AddClassLevel(Context, Project, Resolved.Definition, OutLevels);
}

// Whether MacroCall is `available{..}`, by its name (FindAccessSpecifierClass). It counts as no level: the legacy compiler
// counts an attribute by its analyzed class (LSA:1741-1748, IsAttributeClassImpl).
static bool IsAvailableAttribute(IQueryContext& Context, const VerseInc::CExprMacroCall& MacroCall)
{
	return VerseInc::IsPlainIdentifier(*MacroCall.Name(), Context.Execute(BuiltInTableQuery).Get()->AvailableClass.Get()->Name);
}

// Adds what the access attribute counts as to OutLevels, as AnalyzeAttributes and then the counts of
// GetAccessLevelFromAttributes. Scope is where its names are looked up from, and LookupNameFunction how: with null no name is
// looked up, and an attribute that takes a lookup is not handled. False if it is not handled.
// Glitches: where a `scoped{..}` reports, null of a caller that is not the one that reports of the attribute.
PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
static bool GetStatedLevel(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, FLookupNameFunction LookupNameFunction,
	const VerseInc::SAttribute& Attribute, TArray<FStatedLevel>& OutLevels, FGlitchList* Glitches = nullptr)
{
	// An `@attribute` is analyzed and counted as a <specifier> is
	// TODO: ErrSemantic_InvalidAttributeScope, "Attribute public can only be used as a <specifier>." (LSA:11169-11178)
	switch (Attribute._Expression->GetNodeType())
	{
	case VerseInc::EAstNodeType::Identifier_Unresolved:
		return GetNamedLevel(Context, Project, Scope, LookupNameFunction, static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Attribute._Expression), OutLevels);
	case VerseInc::EAstNodeType::MacroCall:
	{
		const VerseInc::CExprMacroCall& MacroCall = static_cast<const VerseInc::CExprMacroCall&>(*Attribute._Expression);
		if (IsAvailableAttribute(Context, MacroCall))
		{
			return true;
		}
		if (LookupNameFunction == nullptr)
		{
			return false;
		}

		// TODO: any other macro (AnalyzeAttributes): attribute analysis
		FStatedLevel Stated;
		Stated.Level = EAccessLevel::Scoped;
		if (!GetScopedModules(Context, Project, Scope, LookupNameFunction, MacroCall, Stated.Scopes, Stated.UnresolvedScopePaths, Glitches))
		{
			return false;
		}
		OutLevels.Add(MoveTemp(Stated));
		return true;
	}
	default:
		// TODO: an attribute with arguments, as `@doc(..)`, and any other form (AnalyzeAttributes): attribute analysis
		return false;
	}
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

// As CModule::GetDefaultDefinitionAccessLevel of the legacy compiler. False if the default is not handled.
static bool GetModuleDefaultLevel(IQueryContext& Context, const FModuleParts& Module, EAccessLevel& OutLevel)
{
	const FAccessLevelWords& Words = *Context.GetQueryData<FAccessLevelWords>();
	for (const FModulePart& Part : Module.Parts)
	{
		if (Part.Package.Identity.IsZero())
		{
			// The built-in part, whose package does not treat its modules as implicit (PopulateCoreAPI, LegacySemanticProgram.cpp:797-813)
			OutLevel = EAccessLevel::Internal;
			return true;
		}

		const FDesugaredPackage& Package = *Part.Package.Get();
		if (!Package.Settings.Get()->Settings._bTreatModulesAsImplicit
			|| Package.UploadedAtFNVersion < Words.AssetModulesDefaultToProjectScopeVersion)
		{
			OutLevel = EAccessLevel::Internal;
			return true;
		}
	}

	// TODO: a module whose parts are all of packages with implicit modules: scoped to the packages' root modules, or epic_internal
	return false;
}

// As CScope::GetKind() == CScope::EKind::Class of the scope a definition is in: a class, a struct or an interface
static bool IsClassScope(const FScope& Scope)
{
	return Scope.Kind == EScopeKind::Class;
}

// As CScope::AsClass(EClassKind::Struct) of the scope a definition is in
static bool IsStructScope(IQueryContext& Context, const FScope& Scope)
{
	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	return Scope.Kind == EScopeKind::Class && GetClassMacroCall(Context, *Scope.Type.Get(), ClassKind) != nullptr && ClassKind == EClassDefinitionKind::Struct;
}

// As GetDefaultDefinitionAccessLevel of the scope a member of the source, or a parameter or type variable, is in:
// its _EnclosingScope, which is the snippet or the part it is written in and not their module
static EAccessLevel GetDefaultLevel(IQueryContext& Context, const FScope& Scope)
{
	switch (Scope.Kind)
	{
	// CScope::GetDefaultDefinitionAccessLevel, which none of these overrides
	case EScopeKind::Program:
	case EScopeKind::ModulePart:
	case EScopeKind::Snippet:
	case EScopeKind::Function:
		break;
	case EScopeKind::Class:
		// As CClass::GetDefaultDefinitionAccessLevel (LegacySemanticClass.cpp:575-581)
		if (IsStructScope(Context, Scope)
			&& (Scope.Package.Identity.IsZero() || Scope.Package.Get()->EffectiveVerseVersion >= Context.GetQueryData<FAccessLevelWords>()->StructFieldsMustBePublicVersion))
		{
			return EAccessLevel::Public;
		}
		break;
	case EScopeKind::Enumeration:
		// As CEnumeration::GetDefaultDefinitionAccessLevel (LegacySemanticEnumeration.cpp:82-85)
		return EAccessLevel::Public;
	}
	return EAccessLevel::Internal;
}

// Where GetAccessLevelFromAttributes reports
struct FAccessLevelErrors
{
	// Null where nothing is reported
	FGlitchList* Glitches = nullptr;

	// As its ErrorNode: the node the glitches are on
	const VerseInc::CExpressionBase* Node = nullptr;
};

// As GetAccessLevelFromAttributes of the legacy compiler (LSA:1739-1841), of what the analyzed access attributes count as.
// Scope is the scope the definition is in. False where no level is set.
static bool GetAccessLevelFromAttributes(IQueryContext& Context, const TArray<FStatedLevel>& Levels, const FScope& Scope, FStatedLevel& OutLevel, bool bClassConstructor = false,
	const FAccessLevelErrors& Errors = FAccessLevelErrors())
{
	const auto Find = [&Levels](EAccessLevel Level)
	{
		return Levels.FindByPredicate([Level](const FStatedLevel& Stated) { return Stated.Level == Level; });
	};
	const auto Set = [&OutLevel](EAccessLevel Level)
	{
		OutLevel = FStatedLevel();
		OutLevel.Level = Level;
		return true;
	};
	const auto Report = [&Errors](VerseLegacy::EDiagnostic Id, uLang::CUTF8String Message = uLang::CUTF8String())
	{
		if (Errors.Glitches != nullptr)
		{
			ReportGlitch(*Errors.Glitches, *Errors.Node, Id, MoveTemp(Message));
		}
	};

	// As GetLevelsString: each level that is said, in this order
	const auto GetLevelsString = [&Find]()
	{
		uLang::CUTF8StringBuilder LevelsStr;
		for (const EAccessLevel Level : {EAccessLevel::Public, EAccessLevel::Protected, EAccessLevel::Private, EAccessLevel::Internal, EAccessLevel::EpicInternal, EAccessLevel::Scoped})
		{
			if (Find(Level) != nullptr)
			{
				if (LevelsStr.IsFilled())
				{
					LevelsStr.Append(", ");
				}
				LevelsStr.Append(ToString(Level));
			}
		}
		return LevelsStr.MoveToString();
	};

	// More than one level, or one level more than once. Neither returns.
	if (Levels.Num() > 1)
	{
		if (Levels.ContainsByPredicate([&Levels](const FStatedLevel& Stated) { return Stated.Level != Levels[0].Level; }))
		{
			Report(VerseLegacy::EDiagnostic::ErrSemantic_AccessLevelConflict,
				uLang::CUTF8String("Conflicting access levels:%s. Only one access level may be used or omit for default access.", GetLevelsString().AsCString()));
		}
		else
		{
			Report(VerseLegacy::EDiagnostic::ErrSemantic_DuplicateAccessLevel,
				uLang::CUTF8String("Duplicate access levels:%s. Only one access level may be used or omit for default access.", GetLevelsString().AsCString()));
		}
	}
	if (Find(EAccessLevel::Private) != nullptr && !IsClassScope(Scope))
	{
		Report(VerseLegacy::EDiagnostic::ErrSemantic_InvalidAccessLevel, "Access level private is only allowed inside classes and interfaces.");
		return Set(EAccessLevel::Public);
	}
	if (Find(EAccessLevel::Protected) != nullptr && !bClassConstructor && !IsClassScope(Scope))
	{
		Report(VerseLegacy::EDiagnostic::ErrSemantic_InvalidAccessLevel, "Access level protected is only allowed on class constructors and inside classes and interfaces.");
		return Set(EAccessLevel::Public);
	}
	if (Levels.Num() <= 1 && Find(EAccessLevel::Public) == nullptr && IsStructScope(Context, Scope))
	{
		if (Scope.Package.Get()->EffectiveVerseVersion < Context.GetQueryData<FAccessLevelWords>()->StructFieldsMustBePublicVersion)
		{
			// "For old versions, warn about the non-public accessibility and keep going": the level is what the field says
			Report(VerseLegacy::EDiagnostic::WarnSemantic_DeprecatedNonPublicStructField);
		}
		else if (Levels.Num() == 1)
		{
			Report(VerseLegacy::EDiagnostic::ErrSemantic_InvalidAccessLevel, uLang::CUTF8String("Access level %s is not allowed in structs.", GetLevelsString().AsCString()));
			return Set(EAccessLevel::Public);
		}
	}

	for (const EAccessLevel Level : {EAccessLevel::Public, EAccessLevel::Protected, EAccessLevel::Internal, EAccessLevel::Private, EAccessLevel::EpicInternal})
	{
		if (Find(Level) != nullptr)
		{
			return Set(Level);
		}
	}
	if (const FStatedLevel* Scoped = Find(EAccessLevel::Scoped))
	{
		// The modules of the first one (ScopedAttributes[0])
		OutLevel = *Scoped;
		return true;
	}
	return false;
}

// Whether Definition is one of the classes SeparateAccessAttributes lists
static bool IsAccessSpecifierClass(const FBuiltInTable& Table, const TQueryHandle<FBuiltInDefinition>& Definition)
{
	return Definition == Table.PublicClass || Definition == Table.ProtectedClass || Definition == Table.PrivateClass || Definition == Table.InternalClass
		|| Definition == Table.EpicInternalClass || Definition == Table.ScopedClass || Definition == Table.AvailableClass
		|| Definition == Table.ExposeToWebDataSyncServiceReadsClass || Definition == Table.ExposeToWebDataSyncServiceWritesClass;
}

// As IsAttributeHack of one of those classes, before the attribute is analyzed: the class's name with no context or
// qualifier, or a macro call of that name
static bool IsAccessSpecifierName(const FBuiltInTable& Table, const VerseInc::CExpressionBase& Expression)
{
	return FindAccessSpecifierClass(Table, Expression) != nullptr;
}

static FIdentifierLookup LookupDataSpecifierName(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier);

// As SeparateAccessAttributes of the legacy compiler (LSA:8307-8369): adds the access attributes among those of Attributed.
// Scope is the scope the definition is in. With bNoLookup a name that is not one of the built-in access classes is not
// handled: whether it is an access attribute takes a lookup. bData: of data, which the legacy compiler separates once every
// definition and `using` is made (Deferred_DataAccessSpecifiers).
static void SeparateAccessAttributes(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const VerseInc::CExpressionBase& Attributed, bool bNoLookup, bool bData, FAccessAttributes& OutAttributes)
{
	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();

	// Whether Attribute is an access attribute is not known. Of data its name is looked up the same way if it is or not.
	const auto SetNotHandled = [&OutAttributes, bData](const VerseInc::SAttribute& Attribute)
	{
		OutAttributes.bNotHandled = true;
		OutAttributes.NotHandledAttributes.Add(&Attribute);
		if (bData)
		{
			OutAttributes.OtherAttributes.Add(&Attribute);
		}
	};

	for (const VerseInc::SAttribute& Attribute : Attributed._Attributes)
	{
		bool bIsAccessSpecifierType = IsAccessSpecifierName(Table, *Attribute._Expression);
		if (!bIsAccessSpecifierType && Attribute._Expression->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Attribute._Expression);
			if (bNoLookup)
			{
				SetNotHandled(Attribute);
				continue;
			}
			if (Identifier.Context() && !bData)
			{
				// TODO: a dotted name. The legacy compiler takes it by its name alone, looked up from the scope (LSA:8342), and then
				// analyzes the whole of it as a member of what is on its left. Of data that is what is done below.
				SetNotHandled(Attribute);
				continue;
			}

			FQualifier Qualifier;
			if (Identifier.Qualifier() && bData && Identifier.Qualifier()->GetNodeType() != VerseInc::EAstNodeType::Literal_Path)
			{
				// TODO: a qualifier that is a name: the legacy compiler then finds nothing of the attribute's name
				// (ErrSemantic_UnknownIdentifier), a module's member as a scoped level too
				SetNotHandled(Attribute);
				continue;
			}
			if (Identifier.Qualifier() && bData)
			{
				// As any qualifier (AnalyzeQualifier, LSA:8339). None where it is an error: the name is then looked up with no
				// qualifier.
				const FAnalyzedQualifier Analyzed = AnalyzeQualifier(Context, Scope, *Identifier.Qualifier(), OutAttributes.LookupNameFunction);
				if (Analyzed.Kind != EIdentifierLookupKind::Scope)
				{
					SetNotHandled(Attribute);
					continue;
				}
				Qualifier = Analyzed.Qualifier;
			}
			else if (Identifier.Qualifier())
			{
				if (Identifier.Qualifier()->GetNodeType() != VerseInc::EAstNodeType::Literal_Path)
				{
					// TODO: a qualifier that is a name, which the legacy compiler analyzes when it first comes to the definition
					// (AnalyzeQualifier, LSA:8232-8235): with the `using`s and the definitions made earlier in its order of work
					SetNotHandled(Attribute);
					continue;
				}

				// A path is resolved from the root, whatever has been analyzed. None where the path is an error: the name is then
				// looked up with no qualifier.
				const FAnalyzedQualifier Analyzed = AnalyzeQualifier(Context, Scope, *Identifier.Qualifier(), &LookupNameWithNoAccessFilter);
				if (Analyzed.Kind != EIdentifierLookupKind::Scope)
				{
					SetNotHandled(Attribute);
					continue;
				}
				Qualifier = Analyzed.Qualifier;
			}
			// One lookup of the name: no extension field name is looked up with it, as for a use (AnalyzeIdentifier).
			// It reads no override link: the level of a definition is what a link's accessibility test asks for.
			const uLang::CUTF8String Name(Identifier._Symbol.GetText());
			bool bFindsClassMember = false;
			const EIdentifierLookupKind LookupKind = GetResolveDefinitionKindWithNoLink(Context, Scope, Name, Qualifier, Scope.Get()->Package, bFindsClassMember);
			if (bFindsClassMember && bData)
			{
				// The lookup finds a member of a class the data is in. One definition or more, it is no access attribute
				// (LSA:8347-8357): a member of a class is no class, whichever of the members the override links leave.
				OutAttributes.OtherAttributes.Add(&Attribute);
				continue;
			}
			if (LookupKind != EIdentifierLookupKind::Scope)
			{
				// TODO: of a definition that is not data, a name that means members of a class: the legacy compiler looks it up
				// when it first comes to the definition, with the members made earlier in its order of work
				SetNotHandled(Attribute);
				continue;
			}

			// As CScope::ResolveDefinition for the scope's package (_Context._Package), with no filter by package or access (LSA:8342)
			const FResolvedDefinitions& Definitions = *Context.Execute(ResolveDefinitionQuery, Scope, Name, Qualifier, Scope.Get()->Package).Get();
			if (bData)
			{
				// The one definition of the name, a scoped level or one of the listed classes (LSA:8347-8358). With none or more
				// than one, as where a class the data is in inherits a member of the name, it is no access attribute.
				if (Definitions.Definitions.Num() == 1)
				{
					const FDefinition& Resolved = *Definitions.Definitions[0].Get();
					bIsAccessSpecifierType = IsScopedLevelDefinition(Context, Resolved) || (IsBuiltIn(Resolved) && IsAccessSpecifierClass(Table, Resolved.BuiltIn));
				}
			}
			else if (Definitions.Definitions.ContainsByPredicate([&Context](const TQueryHandle<FDefinition>& Candidate) { return IsScopedLevelDefinition(Context, *Candidate.Get()); }))
			{
				// TODO: a scoped level of the source (LSA:8237-8252). The legacy compiler takes the name only if its lookup, made
				// when it first comes to the definition, gives that one definition: with no `using`, and with the definitions
				// made earlier in its order of work.
				SetNotHandled(Attribute);
				continue;
			}
			else if (Definitions.Definitions.Num() == 1)
			{
				// One of the listed classes
				const FDefinition& Resolved = *Definitions.Definitions[0].Get();
				bIsAccessSpecifierType = IsBuiltIn(Resolved) && IsAccessSpecifierClass(Table, Resolved.BuiltIn);
			}
		}

		if (bIsAccessSpecifierType)
		{
			OutAttributes.Attributes.Add(&Attribute);
		}
		else if (bData)
		{
			OutAttributes.OtherAttributes.Add(&Attribute);
		}
	}
}

static bool HasLevelWithNoFilteredLookup(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition);

// What the access filter of ResolveIdentifierQuery gets of a name
static TArray<TQueryHandle<FDefinition>> GetFilterCandidates(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier)
{
	TArray<TQueryHandle<FDefinition>> Definitions = Context.Execute(ResolveDefinitionQuery, Scope, Name, Qualifier, Scope.Get()->Package).Get()->Definitions;
	FilterByPackageVisibility(Context, Scope, Definitions);
	return Definitions;
}

// Whether a name of a specifier of a data definition is looked up: Scope, or else why not. As GetNameLookupKind, with no
// override link read: a link reads the value domains and the signatures of the members of its name, and a name in one of
// those that two or more definitions have asks for the level this lookup is made for.
static EIdentifierLookupKind GetDataSpecifierNameLookupKind(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier)
{
	if (!Qualifier.IsLocal() && GetOverriddenMembers(Context, Scope, Name).Kind != EOverriddenMembers::None)
	{
		// TODO: a name that means members of a class of which one may override another: which of them is found takes the
		// candidates of a link, with no type read (OverrideCandidatesQuery)
		return EIdentifierLookupKind::OverriddenMember;
	}

	// No class on the walk has the name with a class it inherits from: no link is read
	return GetNameLookupKind(Context, Scope, Name, Qualifier);
}

// LookupDataSpecifierName where the access filter runs on nothing: with two or more definitions the name is not handled, and
// no level is asked for. HasLevelWithNoFilteredLookup runs the level's code with it.
static FIdentifierLookup LookupDataSpecifierNameWithNoFilter(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier)
{
	FIdentifierLookup Lookup;
	Lookup.Kind = GetDataSpecifierNameLookupKind(Context, Scope, Name, Qualifier);
	if (Lookup.Kind == EIdentifierLookupKind::Scope && GetFilterCandidates(Context, Scope, Name, Qualifier).Num() > 1)
	{
		Lookup.Kind = EIdentifierLookupKind::AccessInDataSpecifier;
	}
	return Lookup.Kind == EIdentifierLookupKind::Scope ? LookupName(Context, Scope, Name, Qualifier) : Lookup;
}

// How a name of a specifier of a data definition is looked up. The legacy compiler analyzes these after the level of every
// definition of another kind is set (Deferred_DataAccessSpecifiers), so the lookup is that of any use, with no override link
// read (GetDataSpecifierNameLookupKind). Its access filter asks for the level of each of two or more definitions. The level of
// a data definition among them may take such a lookup too, which may be this one or one that waits for it: the lookup is then
// not handled, and no level is asked for. It is made where the level of each data definition among them takes none
// (HasLevelWithNoFilteredLookup).
FIdentifierLookup LookupDataSpecifierName(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier)
{
	FIdentifierLookup Lookup;
	Lookup.Kind = GetDataSpecifierNameLookupKind(Context, Scope, Name, Qualifier);
	if (Lookup.Kind != EIdentifierLookupKind::Scope)
	{
		return Lookup;
	}

	const TArray<TQueryHandle<FDefinition>> Definitions = GetFilterCandidates(Context, Scope, Name, Qualifier);
	if (Definitions.Num() > 1)
	{
		const TQueryHandle<FDesugaredProject> Project = GetProject(Scope);
		for (const TQueryHandle<FDefinition>& Definition : Definitions)
		{
			EDefinitionKind Kind = EDefinitionKind::Data;
			if (IsSourceMember(*Definition.Get()) && GetDefinitionKind(Context, *Definition.Get(), Kind) && Kind == EDefinitionKind::Data
				&& !HasLevelWithNoFilteredLookup(Context, Project, Definition))
			{
				// TODO: a data definition whose level takes a lookup with the access filter, where that lookup does not wait
				// for this one: a ring of such lookups is to be found from the specifiers as they are written. The legacy
				// compiler has of that data the level it has when it analyzes this one: the default of its scope until its
				// own Deferred_DataAccessSpecifiers task has run, in the order of its work.
				Lookup.Kind = EIdentifierLookupKind::AccessInDataSpecifier;
				return Lookup;
			}
		}
	}
	return LookupName(Context, Scope, Name, Qualifier);
}

TQueryHandle<FScope> GetAttributeScope(IQueryContext& Context, const TQueryHandle<FScope>& Scope)
{
	// "Attributes cannot see the instance of the class they're in"
	if (GetUploadedAtFNVersion(*Scope.Get()) >= Context.GetQueryData<FAccessLevelWords>()->AttributeScopeVersion)
	{
		// As GetEnclosingClassOrInterface: the first class, struct or interface from the scope outwards, and the scope it is in
		// TODO: a `getter(..)` or `setter(..)` attribute, which is looked up from the class (LSA:10915-10926): the analysis of
		// an attribute that is a call, which GetStatedLevel does not handle
		for (TQueryHandle<FScope> Step = Scope; !Step.Identity.IsZero(); Step = Step.Get()->Parent)
		{
			if (Step.Get()->Kind == EScopeKind::Class)
			{
				return Step.Get()->Parent;
			}
		}
	}

	// Before that version a member's attributes are looked up from its class. Read from the legacy compiler and run by
	// nothing: every package the queries build is at the latest version.
	return Scope;
}

// DataLookupNameFunction: how the names of the specifiers of data are looked up
static FAccessAttributes GetAccessAttributes(IQueryContext& Context, const TQueryHandle<FDefinition>& Definition, bool bNoLookup, FLookupNameFunction DataLookupNameFunction);

FAccessAttributes GetAccessAttributes(IQueryContext& Context, const TQueryHandle<FDefinition>& Definition, bool bNoLookup)
{
	return GetAccessAttributes(Context, Definition, bNoLookup, &LookupDataSpecifierName);
}

static FAccessAttributes GetAccessAttributes(IQueryContext& Context, const TQueryHandle<FDefinition>& Definition, bool bNoLookup, FLookupNameFunction DataLookupNameFunction)
{
	FAccessAttributes Result;
	Result.LookupNameFunction = &LookupNameWithNoAccessFilter;

	const FDefinition& Declaration = *Definition.Get();
	if (!IsSourceMember(Declaration))
	{
		return Result;
	}
	if (IsFunctionMember(Declaration))
	{
		// TODO: ErrSemantic_AttributesNotAllowed, "Attributes are not allowed on parameters." (LSA:9108-9118). They are never analyzed.
		return Result;
	}

	// The scope the definition is in is what its Deferred_AccessSpecifiers or Deferred_Attributes task analyzes its attributes
	// with (LSA:21836, 10032, 6970, 22481, 22616), and AnalyzeAttributes then goes out of a class
	Result.Scope = GetAttributeScope(Context, Declaration.Scope);

	const FScope& DefinitionScope = *Declaration.Scope.Get();
	if (DefinitionScope.Kind == EScopeKind::Enumeration)
	{
		// No level is set of an enumerator (AnalyzeMacroCall_Enum, LSA:6925-6945): whatever attributes it has, it has the
		// default of its enumeration
		return Result;
	}

	// A member of a class, struct or interface: a function or a data definition, as TypeMembersQuery lists it
	const bool bClassMember = DefinitionScope.Kind == EScopeKind::Class
		&& (Declaration.Kind == EDeclarationKind::Function || (Declaration.Kind == EDeclarationKind::Data && GetDataMemberName(Declaration) != nullptr));

	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	EDefinitionKind Kind = EDefinitionKind::Data;
	if ((!IsModuleOrSnippet(DefinitionScope) && !bClassMember) || Node == nullptr || Node->GetNodeType() != VerseInc::EAstNodeType::Definition
		|| !GetDefinitionKind(Context, Declaration, Kind))
	{
		// TODO: a `union` (AnalyzeMacroCall_Union, LSA:7235), the function of a `type{..}`, and the forms the legacy compiler
		// makes no definition of, in a class too
		Result.bNotHandled = true;
		return Result;
	}
	const VerseInc::CExprDefinition& DefinitionNode = static_cast<const VerseInc::CExprDefinition&>(*Node);
	const VerseInc::CExprIdentifierUnresolved* Name = GetDefinedName(DefinitionNode);
	if (Name == nullptr)
	{
		Result.bNotHandled = true;
		return Result;
	}

	// Set back where the kind has no attributes that are read
	Result.Name = Name;
	Result.Definition = Node;

	PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
	switch (Kind)
	{
	case EDefinitionKind::Data:
		// As the Deferred_DataAccessSpecifiers task of AnalyzeDataDefinition (LSA:22044-22059): the access attributes of the
		// name, then of the definition. Any other attribute sets no level.
		// The attributes of `var`, which say who can write it, are those of DefinitionAttributesQuery
		Result.LookupNameFunction = DataLookupNameFunction;
		SeparateAccessAttributes(Context, Declaration.Scope, *Name, bNoLookup, true, Result);
		SeparateAccessAttributes(Context, Declaration.Scope, *Node, bNoLookup, true, Result);
		break;

	case EDefinitionKind::Module:
	{
		// As AnalyzeMacroCall_Module (LSA:5207-5240): the module has the attributes of its first explicit definition.
		// Those of a later one are analyzed and dropped (LSA:5258-5298).
		// TODO: ErrSemantic_MismatchedPartialAttributes for a later definition whose level is another
		const TQueryHandle<FModuleParts> Module = GetDefinedModule(Context, Definition);
		if (Module.Identity.IsZero())
		{
			// An error in the legacy compiler: it gives no part
			Result.bNotHandled = true;
			Result.Name = nullptr;
			Result.Definition = nullptr;
			return Result;
		}
		const FModulePart* NodePart = nullptr;
		if (!GetModuleNodePart(*Module.Get(), NodePart))
		{
			// Which definition is the first explicit one is not known
			Result.bNotHandled = true;
			Result.Name = nullptr;
			Result.Definition = nullptr;
			return Result;
		}
		if (NodePart == nullptr || !NodePart->bExplicitDefinition || NodePart->Definition != Definition)
		{
			Result.Name = nullptr;
			Result.Definition = nullptr;
			return Result;
		}
		SeparateAccessAttributes(Context, Declaration.Scope, *Name, bNoLookup, false, Result);
		SeparateAccessAttributes(Context, Declaration.Scope, *Node, bNoLookup, false, Result);
		break;
	}

	case EDefinitionKind::Class:
		// A class, struct or interface (LSA:5490-5521), or a scoped level, which has those of its name alone (LSA:8275-8292)
		// The attributes of `class<..>`, which say who can construct it, are those of DefinitionAttributesQuery
		SeparateAccessAttributes(Context, Declaration.Scope, *Name, bNoLookup, false, Result);
		if (!IsScopedLevelDefinition(Context, Declaration))
		{
			SeparateAccessAttributes(Context, Declaration.Scope, *Node, bNoLookup, false, Result);
		}
		else
		{
			Result.Definition = nullptr;
		}
		break;

	case EDefinitionKind::Function:
	case EDefinitionKind::Enumeration:
	case EDefinitionKind::TypeAlias:
	case EDefinitionKind::ModuleAlias:
		// LSA:10018-10038, 6952-6975, 22468-22486, 22603-22621
		SeparateAccessAttributes(Context, Declaration.Scope, *Name, bNoLookup, false, Result);
		SeparateAccessAttributes(Context, Declaration.Scope, *Node, bNoLookup, false, Result);
		break;

	default:
		Result.bNotHandled = true;
		Result.Name = nullptr;
		Result.Definition = nullptr;
		break;
	}
	PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

	return Result;
}

// The class the definition a name of an attribute means is, as GetAttributeType of a name (LSA:10975-11014) and then
// IsAttributeClassImpl: the class, or the class a type alias names. False if it is none or not handled.
static bool GetNamedAttributeClass(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, FDefinitionAttribute& OutAttribute)
{
	const FDefinition& Resolution = *Definition.Get();
	EDefinitionKind Kind = EDefinitionKind::Data;
	if (IsBuiltIn(Resolution))
	{
		Kind = Resolution.BuiltIn.Get()->Kind;
	}
	else if (!IsSourceMember(Resolution) || !GetDefinitionKind(Context, Resolution, Kind))
	{
		return false;
	}

	if (Kind == EDefinitionKind::Class)
	{
		OutAttribute.Class = Definition;
		return true;
	}
	if (Kind == EDefinitionKind::TypeAlias && !IsBuiltIn(Resolution))
	{
		// As the positive type of the type type of a CExprIdentifierTypeAlias
		const FDeclaredType& Declared = *Context.Execute(DeclaredTypeQuery, Project, Definition).Get();
		if (Declared.Kind != ETypeExpressionKind::IsType)
		{
			// An alias of a built-in class, which TypeExpressionQuery says no type of and has as the definition the name means,
			// or an alias of such an alias: as CClass::GetTypeType of that class, which each alias has as its type
			TArray<TQueryHandle<FDefinition>, TInlineAllocator<4>> Visited;
			for (TQueryHandle<FDefinition> Alias = Definition; !Visited.Contains(Alias);)
			{
				Visited.Add(Alias);

				const FDefinition& AliasDeclaration = *Alias.Get();
				const VerseInc::CExpressionBase* Aliased = GetAliasedExpression(Context, AliasDeclaration);
				if (Aliased == nullptr)
				{
					return false;
				}
				const TQueryHandle<FDefinition> AliasedDefinition = Context.Execute(TypeExpressionQuery, Project, AliasDeclaration.Scope, MakeAstNodeRef(AliasDeclaration.Node, *Aliased)).Get()->Definition;
				if (AliasedDefinition.Identity.IsZero())
				{
					return false;
				}

				const FDefinition& AliasedDeclaration = *AliasedDefinition.Get();
				if (IsBuiltIn(AliasedDeclaration))
				{
					if (AliasedDeclaration.BuiltIn.Get()->Kind != EDefinitionKind::Class)
					{
						return false;
					}
					OutAttribute.Class = AliasedDefinition;
					OutAttribute.bAlias = true;
					return true;
				}

				EDefinitionKind AliasedKind = EDefinitionKind::Data;
				if (!IsSourceMember(AliasedDeclaration) || !GetDefinitionKind(Context, AliasedDeclaration, AliasedKind) || AliasedKind != EDefinitionKind::TypeAlias)
				{
					return false;
				}
				Alias = AliasedDefinition;
			}

			// The aliases are in a ring
			return false;
		}
		const FClassType* ClassType = GetNormalType(Declared.PositiveType).Get()->As<FClassType>();
		if (ClassType == nullptr || ClassType->TypeVariableSubstitutions.Num() > 0 || !ClassType->Definition.ClassName.IsEmpty())
		{
			// TODO: an alias of an instance of a parametric class: flow types and instantiation
			return false;
		}
		OutAttribute.Class = ClassType->Definition.Declaration.Identity.IsZero()
			? FindLookupDefinition(*Context.Execute(BuiltInTableQuery).Get(), ClassType->Definition.BuiltIn)
			: ClassType->Definition.Declaration;
		OutAttribute.bAlias = true;
		return true;
	}

	// TODO: ErrSemantic_InvalidAttribute for a name that means no class (DeferredValidateAndPropagateAttributes, LSA:11084-11096)
	return false;
}

// One attribute as AnalyzeAttributes analyzes it (LSA:11016-11067), with the class GetAttributeType says it is. Root is the
// definition's node, Scope where its names are looked up from, and LookupNameFunction how. Glitches: where a `scoped{..}`
// reports, null where another query reports of the attribute.
PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
static FDefinitionAttribute AnalyzeAttribute(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const SAstNodeRef& Root, const TQueryHandle<FScope>& Scope,
	FLookupNameFunction LookupNameFunction, const VerseInc::SAttribute& Attribute, FGlitchList* Glitches)
{
	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();

	FDefinitionAttribute Result;
	Result.Node = MakeAstNodeRef(Root, *Attribute._Expression).Id;
	Result.Type = Attribute._Type;

	switch (Attribute._Expression->GetNodeType())
	{
	case VerseInc::EAstNodeType::Identifier_Unresolved:
	{
		const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Attribute._Expression);
		if (FindAccessSpecifierClass(Table, Identifier) == nullptr && IsNameTakenBeforeLookup(Context, Identifier))
		{
			// TODO: a name AnalyzeIdentifier takes before any lookup (LSA:14556-14775), whatever the source defines of it: a
			// built-in macro, which is an error unless it is called (ErrSemantic_Unimplemented), `true`, `false`, `Self`,
			// `super` and `local`. Those of an upload version or a Verse version are looked up below it.
			Result.bNotHandled = true;
			return Result;
		}

		FIdentifierLookup Lookup;
		if (ReadsOverrideLink(Context, Scope, Identifier, LookupNameFunction))
		{
			// TODO: a name that means members of a class of which one may override another: which of them is found takes the
			// candidates of a link, with no type read (OverrideCandidatesQuery)
			Lookup.Kind = EIdentifierLookupKind::OverriddenMember;
		}
		else
		{
			Lookup = LookupIdentifier(Context, Scope, Identifier, LookupNameFunction);
		}
		Result.bName = true;
		Result.LookupKind = Lookup.Kind;
		// Not the definitions of a name that means several, which no reader of the attributes chooses among
		Result.Resolved.Kind = Lookup.Resolved.Kind;
		Result.Resolved.Definition = Lookup.Resolved.Definition;
		Result.Resolved.AccessNotHandled = Lookup.Resolved.AccessNotHandled;

		if (const TQueryHandle<FBuiltInDefinition>* Class = FindAccessSpecifierClass(Table, Identifier))
		{
			// The name of a built-in access class is that class, as DefinitionAccessLevelQuery takes it
			Result.Class = FindLookupDefinition(Table, *Class);
		}
		else if (Lookup.Kind != EIdentifierLookupKind::Scope || Lookup.Resolved.Kind != EResolvedKind::Definition
			|| !GetNamedAttributeClass(Context, Project, Lookup.Resolved.Definition, Result))
		{
			// TODO: a lookup that is not handled; a name with no definition, which is an error, or with more than one, which
			// is one or a choice among several definitions
			Result.bNotHandled = true;
		}
		return Result;
	}
	case VerseInc::EAstNodeType::MacroCall:
	{
		const VerseInc::CExprMacroCall& MacroCall = static_cast<const VerseInc::CExprMacroCall&>(*Attribute._Expression);
		if (IsAvailableAttribute(Context, MacroCall))
		{
			// The class is `available` by its name, as DefinitionAvailableVersionQuery takes it
			// TODO: its arguments: attribute expressions
			Result.Class = FindLookupDefinition(Table, Table.AvailableClass);
		}
		else if (GetScopedModules(Context, Project, Scope, LookupNameFunction, MacroCall, Result.Scopes, Result.UnresolvedScopePaths, Glitches))
		{
			Result.bScoped = true;
		}
		else
		{
			// TODO: a `scoped{..}` that is not handled, and the class of an archetype, `@c{..}` (GetAttributeType,
			// LSA:10995-11001): the analysis of an archetype instantiation
			Result.Scopes.Reset();
			Result.UnresolvedScopePaths.Reset();
			Result.bNotHandled = true;
		}
		return Result;
	}
	default:
		// TODO: the class of a call, `@f(..)`, is the return type of its callee (GetAttributeType, LSA:10982-10993), which the
		// analysis of the invocation chooses among overloads and instantiates: calls, and choosing among several definitions
		Result.bNotHandled = true;
		return Result;
	}
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

FDefinitionAttribute AnalyzeUseAttribute(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const SAstNodeRef& Root, const TQueryHandle<FScope>& Scope,
	const VerseInc::SAttribute& Attribute, FGlitchList& Glitches)
{
	return AnalyzeAttribute(Context, Project, Root, Scope, &LookupName, Attribute, &Glitches);
}

// Adds each attribute of Attributed, analyzed in Scope. Access: what SeparateAccessAttributes said of them, null where the
// legacy compiler does not separate them. An access attribute is looked up as DefinitionAccessLevelQuery looks it up
// (Deferred_AccessSpecifiers), any other as any use (Deferred_Attributes). Glitches: as of AnalyzeAttribute.
static void AddAttributes(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const SAstNodeRef& Root, const FAccessAttributes* Access, const TQueryHandle<FScope>& Scope,
	const VerseInc::CExpressionBase& Attributed, TArray<FDefinitionAttribute>& OutAttributes, FGlitchList* Glitches)
{
	for (const VerseInc::SAttribute& Attribute : Attributed._Attributes)
	{
		FLookupNameFunction LookupNameFunction = &LookupName;
		if (Access != nullptr && Access->Attributes.Contains(&Attribute))
		{
			LookupNameFunction = Access->LookupNameFunction;
		}
		else if (Access != nullptr && Access->NotHandledAttributes.Contains(&Attribute))
		{
			if (!Access->OtherAttributes.Contains(&Attribute))
			{
				// TODO: whether it is an access attribute, which says when and how the legacy compiler looks its name up, is
				// not handled (SeparateAccessAttributes): a scoped level by name, a name with a context or a qualifier that is
				// a name, on a definition that is not data
				FDefinitionAttribute& NotHandled = OutAttributes.AddDefaulted_GetRef();
				NotHandled.Node = MakeAstNodeRef(Root, *Attribute._Expression).Id;
				NotHandled.Type = Attribute._Type;
				NotHandled.bNotHandled = true;
				continue;
			}

			// Of data the name is looked up the same way if it is an access attribute or not
			LookupNameFunction = Access->LookupNameFunction;
		}
		OutAttributes.Add(AnalyzeAttribute(Context, Project, Root, Scope, LookupNameFunction, Attribute, Glitches));
	}
}

bool IsAttributeClass(const FDefinitionAttribute& Attribute, const TQueryHandle<FBuiltInDefinition>& Class)
{
	return !Attribute.bNotHandled && !Attribute.Class.Identity.IsZero() && IsBuiltIn(*Attribute.Class.Get()) && Attribute.Class.Get()->BuiltIn == Class;
}

// As SeparateAccessAttributes of the macro's name of a class, struct or interface in the Deferred_AccessSpecifiers task of
// AnalyzeMacroCall_Class (LSA:5544-5548), in the scope the class is in, of the class of a parametric type its function's.
// Scope: where the attributes are then looked up from.
static FAccessAttributes GetClassMacroAccessAttributes(IQueryContext& Context, const FDefinition& Declaration, const VerseInc::CExprMacroCall& ClassMacro)
{
	const TQueryHandle<FScope> ClassParentScope = Declaration.Kind == EDeclarationKind::Function ? GetFunctionScope(Context, Declaration.Node, Declaration.Scope) : Declaration.Scope;
	FAccessAttributes MacroAccess;
	MacroAccess.LookupNameFunction = &LookupNameWithNoAccessFilter;
	SeparateAccessAttributes(Context, ClassParentScope, *ClassMacro.Name(), false, false, MacroAccess);
	MacroAccess.Scope = GetAttributeScope(Context, ClassParentScope);
	return MacroAccess;
}

void DefinitionAttributesQuery(IQueryContext& Context, TOutputHandle<FDefinitionAttributes> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	FDefinitionAttributes Result;

	// What a `scoped{..}` reports, of those no level of the definition analyzes: of an enumerator, of the macro's name and of `var`
	FGlitchList Glitches;

	const FDefinition& Declaration = *Definition.Get();
	const VerseInc::CExpressionBase* Node = IsSourceMember(Declaration) ? Declaration.Node.Get() : nullptr;
	if (Node == nullptr || IsFunctionMember(Declaration))
	{
		// TODO: ErrSemantic_AttributesNotAllowed, "Attributes are not allowed on parameters." (LSA:9108-9118). They are never analyzed.
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	if (Declaration.Scope.Get()->Kind == EScopeKind::Enumeration)
	{
		// As AnalyzeMacroCall_Enum (LSA:6978-6993): the attributes of an enumerator are analyzed as any use, in the scope the
		// enumeration is in
		AddAttributes(Context, Project, Declaration.Node, nullptr, GetAttributeScope(Context, Declaration.Scope.Get()->Parent), *Node, Result.Attributes, &Glitches);
		FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
		return;
	}

	// The attributes of the name, then of the definition: as GetAttributes of the definition has them
	const FAccessAttributes Access = GetAccessAttributes(Context, Definition);
	if (Access.Name == nullptr)
	{
		// A `module{..}` definition after the first explicit one of its module has none (LSA:5258-5298)
		// TODO: a `union` (AnalyzeMacroCall_Union, LSA:7272-7342), and the forms GetAccessAttributes does not handle
		Result.bNotHandled = Access.bNotHandled;
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}
	// DefinitionAccessLevelQuery reports of a `scoped{..}` among these
	AddAttributes(Context, Project, Declaration.Node, &Access, Access.Scope, *Access.Name, Result.Attributes, nullptr);
	if (Access.Definition != nullptr)
	{
		AddAttributes(Context, Project, Declaration.Node, &Access, Access.Scope, *Access.Definition, Result.Attributes, nullptr);
	}

	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	if (const VerseInc::CExprMacroCall* ClassMacro = GetClassMacroCall(Context, Declaration, ClassKind))
	{
		// As the Deferred_AccessSpecifiers task of AnalyzeMacroCall_Class (LSA:5544-5586), in the scope the class is in, of
		// the class of a parametric type its function's: the access attributes among those of the macro's name are
		// separated as those of the class's name are, and say who can construct the class
		const FAccessAttributes MacroAccess = GetClassMacroAccessAttributes(Context, Declaration, *ClassMacro);
		AddAttributes(Context, Project, Declaration.Node, &MacroAccess, MacroAccess.Scope, *ClassMacro->Name(), Result.MacroAttributes, &Glitches);

		if (Declaration.Kind == EDeclarationKind::Function)
		{
			// As the Deferred_PropagateAttributes task of AnalyzeFunctionDefinition (LSA:10188-10213): the function of a
			// parametric type gives its class its first `native` and its first `predicts_compatible`, and keeps no `native`:
			// a repeated one is in no list
			// TODO: those it gives the class and keeps: a custom attribute handler, `attribscope_class`, `attribscope_struct`
			// and `attribscope_data`. No query reads the attributes of the class of a parametric type.
			const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
			bool bNative = false;
			bool bPredictsCompatible = false;
			for (int32 Index = 0; Index < Result.Attributes.Num(); ++Index)
			{
				const bool bIsNative = IsAttributeClass(Result.Attributes[Index], Table.NativeClass);
				const bool bMoved = bIsNative ? !bNative : !bPredictsCompatible && IsAttributeClass(Result.Attributes[Index], Table.PredictsCompatibleClass);
				if (bMoved)
				{
					bNative = bNative || bIsNative;
					bPredictsCompatible = bPredictsCompatible || !bIsNative;
					Result.MovedAttributes.Add(Result.Attributes[Index]);
				}
				if (bMoved || bIsNative)
				{
					Result.Attributes.RemoveAt(Index--);
				}
			}
		}
	}
	else if (const VerseInc::CExprMacroCall* EnumMacro = GetEnumMacroCall(Context, Declaration))
	{
		// As AnalyzeMacroCall_Enum (LSA:7029-7037): each is analyzed as any use, in the scope the enumeration is in
		AddAttributes(Context, Project, Declaration.Node, nullptr, Access.Scope, *EnumMacro->Name(), Result.MacroAttributes, &Glitches);
	}

	// As the Deferred_Attributes task of AnalyzeDataDefinition (LSA:22123-22124): those of `var` are analyzed as any use.
	// The level they say is DefinitionVarAccessLevelQuery's.
	for (const VerseInc::CExpressionBase* Element = static_cast<const VerseInc::CExprDefinition&>(*Node).Element().Get(); Element != nullptr;
		Element = static_cast<const VerseInc::CExprUnaryOp&>(*Element).Operand().Get())
	{
		if (Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Var)
		{
			AddAttributes(Context, Project, Declaration.Node, nullptr, Access.Scope, *Element, Result.VarAttributes, &Glitches);
		}
		else if (Element->GetNodeType() != VerseInc::EAstNodeType::Definition_Live)
		{
			break;
		}
	}

	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}

FDefinitionAccessLevel GetAttributesAccessLevel(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, TConstArrayView<FDefinitionAttribute> Attributes, const FScope& Scope,
	bool bClassConstructor, FGlitchList* Glitches, const VerseInc::CExpressionBase* ErrorNode)
{
	FDefinitionAccessLevel Result;
	TArray<FStatedLevel> Levels;
	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
	for (const FDefinitionAttribute& Attribute : Attributes)
	{
		if (Attribute.bNotHandled)
		{
			return Result;
		}

		if (Attribute.bScoped)
		{
			FStatedLevel Stated;
			Stated.Level = EAccessLevel::Scoped;
			Stated.Scopes = Attribute.Scopes;
			Stated.UnresolvedScopePaths = Attribute.UnresolvedScopePaths;
			Levels.Add(MoveTemp(Stated));
		}
		else if (IsSourceMember(*Attribute.Class.Get()) && !IsScopedLevelDefinition(Context, *Attribute.Class.Get())
			&& IsSubtypeOf(Context, Project, Attribute.Class, FindLookupDefinition(Table, Table.ScopedClass)) == ESubtype::No)
		{
			// A class of the source that is no subclass of `scoped` (FindAttributeSubclassExprs) is no level
		}
		else if (!AddClassLevel(Context, Project, Attribute.Class, Levels))
		{
			return Result;
		}
	}

	Result.Kind = EDefinitionAccessLevelKind::HasLevel;
	FStatedLevel Stated;
	FAccessLevelErrors Errors;
	if (Glitches != nullptr && ErrorNode != nullptr)
	{
		Errors.Glitches = Glitches;
		Errors.Node = ErrorNode;
	}
	if (GetAccessLevelFromAttributes(Context, Levels, Scope, Stated, bClassConstructor, Errors))
	{
		Result.Level = Stated.Level;
		Result.bStated = true;
		Result.Scopes = MoveTemp(Stated.Scopes);
		Result.UnresolvedScopePaths = MoveTemp(Stated.UnresolvedScopePaths);
	}
	return Result;
}

// As the ErrorNode of GetAccessLevelFromAttributes where the level of a definition of Kind is set: the macro of a class, a
// struct, an interface, an enumeration, a scoped level and a `module{..}`, and the definition of any other
static const VerseInc::CExpressionBase& GetAccessLevelErrorNode(const FDefinition& Declaration, EDefinitionKind Kind)
{
	if (Kind == EDefinitionKind::Class || Kind == EDefinitionKind::Enumeration || Kind == EDefinitionKind::Module)
	{
		if (const VerseInc::CExprMacroCall* MacroCall = GetTypeMacroCall(Declaration))
		{
			return *MacroCall;
		}
	}
	return *Declaration.Node.Get();
}

// What each of the access attributes counts as (GetStatedLevel). False if one is not handled. With Glitches each is
// analyzed whatever the others are, and each `scoped{..}` reports there.
static bool GetStatedLevels(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FAccessAttributes& Attributes, bool bNoLookup, TArray<FStatedLevel>& OutLevels,
	FGlitchList* Glitches)
{
	bool bHandled = true;
	for (const VerseInc::SAttribute* Attribute : Attributes.Attributes)
	{
		if (!GetStatedLevel(Context, Project, Attributes.Scope, bNoLookup ? nullptr : Attributes.LookupNameFunction, *Attribute, OutLevels, Glitches))
		{
			if (Glitches == nullptr)
			{
				return false;
			}
			bHandled = false;
		}
	}
	return bHandled;
}

// GetAccessLevelFromAttributes of Levels, what the access attributes of Declaration count as, where the level of
// Declaration, a definition of Kind, is set. What it reports is added to Glitches, unless that is null.
static bool GetDefinitionLevelFromAttributes(IQueryContext& Context, const FDefinition& Declaration, EDefinitionKind Kind, const TArray<FStatedLevel>& Levels, FStatedLevel& OutLevel,
	FGlitchList* Glitches)
{
	// The scope the definition is in is _Context._Scope of GetAccessLevelFromAttributes: of a member of a class, the class
	FAccessLevelErrors Errors;
	if (Glitches != nullptr)
	{
		Errors.Glitches = Glitches;
		Errors.Node = &GetAccessLevelErrorNode(Declaration, Kind);
	}
	return GetAccessLevelFromAttributes(Context, Levels, *Declaration.Scope.Get(), OutLevel, false, Errors);
}

// The level of a module, as CModule has it at the end of a compile: set where the module is made, and then by each `module{..}`
// definition of it up to the first explicit one, which sets what its access attributes say or nothing (LSA:5186-5240).
// Glitches: where that definition's attributes report, null of a caller that is not the query of the level.
static FDefinitionAccessLevel AnalyzeModuleAccessLevel(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FModuleParts& Module, bool bNoLookup,
	FGlitchList* Glitches)
{
	FDefinitionAccessLevel Result;
	if (Module.Parts.Num() == 0)
	{
		return Result;
	}

	for (const FModulePart& Part : Module.Parts)
	{
		if (Part.Package.Identity.IsZero())
		{
			continue;
		}
		const VerseLegacy::CSourcePackage::SSettings& Settings = Part.Package.Get()->Settings.Get()->Settings;
		if (Settings._RootModuleScopes.Num() > 0 && Settings._VersePath == Module.Path)
		{
			// TODO: the root module of a package that scopes it (ApplyRootModuleScopes, LSA:7552-7590; AreRootModuleScopesEnabled)
			return Result;
		}
	}

	const FModulePart* NodePart = nullptr;
	if (!GetModuleNodePart(Module, NodePart))
	{
		// Which definition is the first explicit one is not known
		return Result;
	}

	bool bStated = false;
	FStatedLevel Stated;
	if (NodePart != nullptr)
	{
		// The first explicit definition sets the level last. With none, each sets nothing.
		const FModulePart* Explicit = NodePart->bExplicitDefinition ? NodePart : nullptr;
		if (Explicit != nullptr)
		{
			const FAccessAttributes Attributes = GetAccessAttributes(Context, Explicit->Definition, bNoLookup);
			if (Attributes.bNotHandled)
			{
				return Result;
			}
			TArray<FStatedLevel> Levels;
			if (!GetStatedLevels(Context, Project, Attributes, bNoLookup, Levels, Glitches))
			{
				return Result;
			}
			bStated = GetDefinitionLevelFromAttributes(Context, *Explicit->Definition.Get(), EDefinitionKind::Module, Levels, Stated, Glitches);
		}
	}
	else
	{
		// What makes the module is its first part
		const FModulePart& First = Module.Parts[0];
		if (First.Package.Identity.IsZero())
		{
			// MakeBuiltInModule (LegacySemanticProgram.cpp:824)
			bStated = true;
		}
		else if (First.Module.Identity.IsZero() || First.Package.Get()->Settings.Get()->Settings._VersePath == Module.Path)
		{
			// "Assume all modules implicitly defined via a VersePath are public" (FindOrCreateModuleByPath, LSA:7536)
			bStated = true;
		}
		else
		{
			// "Emulate legacy behavior of vmodule files" (AnalyzeFileModule, LSA:4335-4338)
			bStated = First.Module.Get()->bLegacyPublic;
		}
		Stated.Level = EAccessLevel::Public;
	}

	if (bStated)
	{
		Result.Kind = EDefinitionAccessLevelKind::HasLevel;
		Result.Level = Stated.Level;
		Result.bStated = true;
		Result.Scopes = MoveTemp(Stated.Scopes);
		Result.UnresolvedScopePaths = MoveTemp(Stated.UnresolvedScopePaths);
		return Result;
	}

	// The default of the scope the module is in (RegisterModule): the module around it, or the program
	const uLang::CUTF8String ParentPath = GetParentModulePath(Module.Path);
	if (ParentPath.IsEmpty())
	{
		Result.Kind = EDefinitionAccessLevelKind::HasLevel;
		Result.Level = EAccessLevel::Internal;
	}
	else if (GetModuleDefaultLevel(Context, *Context.Execute(ModulePartsQuery, Project, ParentPath).Get(), Result.Level))
	{
		Result.Kind = EDefinitionAccessLevelKind::HasLevel;
	}
	return Result;
}

// Whether Definition is known to override nothing with no override candidate or link read: it is no member of a class, or no
// class its class inherits from has the name, as ClassDefinitionsQuery says of the class and the name through the super types
// of every version.
static bool OverridesNothingByName(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FDefinition& Definition)
{
	if (!IsSourceMember(Definition) || Definition.Scope.Get()->Kind != EScopeKind::Class)
	{
		return true;
	}
	return Context.Execute(ClassDefinitionsQuery, Project, Definition.Scope.Get()->Type, Definition.Name, MAX_uint64).Get()->Kind == EClassDefinitionsKind::Found;
}

// As CDefinition::DerivedAccessLevel of the legacy compiler at the end of a compile: what the Deferred_AccessSpecifiers task of
// the definition's kind sets (of data the Deferred_Attributes task of AnalyzeDataDefinition), or the default of its scope.
// With bNoLookup no name is looked up and no class is asked what it inherits: a level that takes either is not handled.
// Glitches: where the definition's own attributes report, null of a caller that is not the query of the level.
static FDefinitionAccessLevel AnalyzeSelfAccessLevel(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, bool bNoLookup,
	FGlitchList* Glitches = nullptr, FLookupNameFunction DataLookupNameFunction = &LookupDataSpecifierName);

static FDefinitionAccessLevel AnalyzeAccessLevel(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, bool bNoLookup,
	FGlitchList* Glitches = nullptr)
{
	FDefinitionAccessLevel Result;

	const FDefinition& Declaration = *Definition.Get();
	if (IsBuiltIn(Declaration))
	{
		// Set where PopulateCoreAPI makes the definition
		Result.Kind = EDefinitionAccessLevelKind::HasLevel;
		Result.Level = Declaration.BuiltIn.Get()->DefinitionAccess;
		Result.bStated = true;
		return Result;
	}
	if (IsModule(Declaration))
	{
		return AnalyzeModuleAccessLevel(Context, Project, *Declaration.Module.Get(), bNoLookup, Glitches);
	}
	if (Declaration.Kind == EDeclarationKind::Module)
	{
		// A `module{..}` definition is no definition of the legacy compiler: its module is
		return Result;
	}

	if (bNoLookup && Declaration.Scope.Get()->Kind == EScopeKind::Class)
	{
		// What the member overrides is asked of its class
		return Result;
	}

	// As GetDefinitionAccessibilityRoot (Def.h:341-344): the first definition of the chain a member of a class overrides
	TQueryHandle<FDefinition> Root;
	if (!GetAccessibilityRoot(Context, Project, Definition, Root))
	{
		// TODO: a candidate or a link that is not handled (OverrideCandidatesQuery, OverrideLinksQuery)
		if (Glitches != nullptr)
		{
			// What the member's own attributes report is of no other definition
			AnalyzeSelfAccessLevel(Context, Project, Definition, bNoLookup, Glitches);
		}
		return Result;
	}
	if (!(Root == Definition))
	{
		// As DerivedAccessLevel (LegacyDefinition.cpp:102-113): the root's level, or the default of the root's scope. Whether
		// a level is stated is of the member's own attributes (SelfAccessLevel).
		const FDefinitionAccessLevel Self = AnalyzeSelfAccessLevel(Context, Project, Definition, bNoLookup, Glitches);
		const FDefinitionAccessLevel& RootLevel = *Context.Execute(DefinitionAccessLevelQuery, Project, Root).Get();
		if (Self.Kind == EDefinitionAccessLevelKind::HasLevel && RootLevel.Kind == EDefinitionAccessLevelKind::HasLevel)
		{
			Result = RootLevel;
			Result.bStated = Self.bStated;
		}
		return Result;
	}
	return AnalyzeSelfAccessLevel(Context, Project, Definition, bNoLookup, Glitches);
}

// As what the Deferred_AccessSpecifiers task of the definition's kind sets of its own attributes (_AccessLevel), or the
// default of its scope. Definition is no module and no built-in definition.
static FDefinitionAccessLevel AnalyzeSelfAccessLevel(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, bool bNoLookup,
	FGlitchList* Glitches, FLookupNameFunction DataLookupNameFunction)
{
	FDefinitionAccessLevel Result;
	const FDefinition& Declaration = *Definition.Get();

	const FAccessAttributes Attributes = GetAccessAttributes(Context, Definition, bNoLookup, DataLookupNameFunction);
	if (Attributes.bNotHandled)
	{
		return Result;
	}

	TArray<FStatedLevel> Levels;
	if (!GetStatedLevels(Context, Project, Attributes, bNoLookup, Levels, Glitches))
	{
		return Result;
	}

	// An enumerator, a parameter and a type variable: the legacy compiler sets no level of one, and reports nothing
	EDefinitionKind Kind = EDefinitionKind::Data;
	if (Attributes.Name == nullptr || !GetDefinitionKind(Context, Declaration, Kind))
	{
		Glitches = nullptr;
	}

	// TODO: fields of transform_component that are made public (SOL-820 in AnalyzeDataDefinition)
	// TODO: a class of a parametric type is public (LSA:5577-5581): it is no definition here, its function is
	const FScope& Scope = *Declaration.Scope.Get();
	Result.Kind = EDefinitionAccessLevelKind::HasLevel;
	FStatedLevel Stated;
	if (GetDefinitionLevelFromAttributes(Context, Declaration, Kind, Levels, Stated, Glitches))
	{
		Result.Level = Stated.Level;
		Result.bStated = true;
		Result.Scopes = MoveTemp(Stated.Scopes);
		Result.UnresolvedScopePaths = MoveTemp(Stated.UnresolvedScopePaths);
		return Result;
	}

	Result.Level = GetDefaultLevel(Context, Scope);
	return Result;
}

void DefinitionAccessLevelQuery(IQueryContext& Context, TOutputHandle<FDefinitionAccessLevel> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	FGlitchList Glitches;
	FDefinitionAccessLevel Result = AnalyzeAccessLevel(Context, Project, Definition, false, &Glitches);
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}

// The `var` of a data definition, null if it has none
static const VerseInc::CExpressionBase* GetVarElement(const VerseInc::CExpressionBase& Node)
{
	if (Node.GetNodeType() != VerseInc::EAstNodeType::Definition)
	{
		return nullptr;
	}
	for (const VerseInc::CExpressionBase* Element = static_cast<const VerseInc::CExprDefinition&>(Node).Element().Get(); Element != nullptr;
		Element = static_cast<const VerseInc::CExprUnaryOp&>(*Element).Operand().Get())
	{
		if (Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Var)
		{
			return Element;
		}
		if (Element->GetNodeType() != VerseInc::EAstNodeType::Definition_Live)
		{
			break;
		}
	}
	return nullptr;
}

void DefinitionVarAccessLevelQuery(IQueryContext& Context, TOutputHandle<FDefinitionAccessLevel> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	FDefinitionAccessLevel Result;

	const FDefinition& Declaration = *Definition.Get();
	if (!IsSourceMember(Declaration) || Declaration.Kind != EDeclarationKind::Data || !Declaration.bVar)
	{
		// The legacy compiler has the level of a `var` alone (SelfVarAccessLevel, DataDefinition.h:158-162)
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Project, Definition).Get();
	if (Attributes.bNotHandled)
	{
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	// As SetVarAccessLevel in the Deferred_Attributes task of AnalyzeDataDefinition (LSA:22089-22126): GetAccessLevelFromAttributes
	// of the analyzed attributes of the `var`, in the scope the data is in, on the `var`
	// TODO: ErrSemantic_VarAttributeMustBeInClassOrModule, and the glitches of DeferredValidateAndPropagateAttributes of them
	FGlitchList Glitches;
	Result = GetAttributesAccessLevel(Context, Project, Attributes.VarAttributes, *Declaration.Scope.Get(), false, &Glitches, GetVarElement(*Declaration.Node.Get()));
	if (Result.Kind == EDefinitionAccessLevelKind::HasLevel && !Result.bStated)
	{
		// As DerivedVarAccessLevel: DefaultVarAccessLevelKind
		Result.Level = EAccessLevel::Public;
	}

	// As DerivedVarAccessLevel (DataDefinition.h:190-194): of GetDefinitionAccessibilityRoot, the first definition of the
	// chain the data overrides. What the `var`'s own attributes report is of no other definition.
	TQueryHandle<FDefinition> Root;
	if (!GetAccessibilityRoot(Context, Project, Definition, Root))
	{
		// TODO: a candidate or a link that is not handled (OverrideCandidatesQuery, OverrideLinksQuery)
		FinalizeWithGlitches(OutHandle, FDefinitionAccessLevel(), MoveTemp(Glitches));
		return;
	}
	if (!(Root == Definition) && !(Root.Get()->Kind == EDeclarationKind::Data && Root.Get()->bVar))
	{
		// TODO: a root that is no `var`, where the legacy compiler has no level and DerivedVarAccessLevel asserts
		FinalizeWithGlitches(OutHandle, FDefinitionAccessLevel(), MoveTemp(Glitches));
		return;
	}
	if (!(Root == Definition))
	{
		// The root's level. Whether a level is stated is of the data's own `var` (SelfVarAccessLevel).
		const FDefinitionAccessLevel Self = MoveTemp(Result);
		Result = FDefinitionAccessLevel();
		const FDefinitionAccessLevel& RootLevel = *Context.Execute(DefinitionVarAccessLevelQuery, Project, Root).Get();
		if (Self.Kind == EDefinitionAccessLevelKind::HasLevel && RootLevel.Kind == EDefinitionAccessLevelKind::HasLevel)
		{
			Result = RootLevel;
			Result.bStated = Self.bStated;
		}
	}
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}

// Whether the level of Definition, a data definition of the source, takes no lookup that drops definitions by their access:
// the level's own code has a level where it looks every name of a specifier up with LookupDataSpecifierNameWithNoFilter
static bool HasLevelWithNoFilteredLookup(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition)
{
	if (IsFunctionMember(*Definition.Get()))
	{
		// The attributes of a parameter are never analyzed (GetAccessAttributes)
		return true;
	}
	if (!OverridesNothingByName(Context, Project, *Definition.Get()))
	{
		// The level of the first definition of its chain, by the override candidates, which ask levels, or by the links,
		// which read types.
		// TODO: reached by nothing from upload version 3410: no lookup of a specifier of data finds a member of a class
		return false;
	}
	return AnalyzeSelfAccessLevel(Context, Project, Definition, false, nullptr, &LookupDataSpecifierNameWithNoFilter).Kind == EDefinitionAccessLevelKind::HasLevel;
}

bool HasAccessLevelWithNoLookup(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition)
{
	for (TQueryHandle<FDefinition> Step = Definition; !Step.Identity.IsZero(); Step = GetEnclosingDefinition(Context, Project, *Step.Get()))
	{
		if (AnalyzeAccessLevel(Context, Project, Step, true).Kind != EDefinitionAccessLevelKind::HasLevel)
		{
			return false;
		}
	}
	return true;
}

// As AnalyzeScopedAccessLevelDefinition of the legacy compiler: the modules resolve in the scope of the definition as the
// definition sees it, with the `using`s written before it alone, as the operand of a `using` (the task of
// AnalyzeMacroCall_Scoped, LSA:8305-8313), and as for that operand no definition is dropped for its access level: no level is
// set yet. False if not handled, and where the macro or an entry is an error, which is reported to Glitches.
static bool GetDefinedScopes(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FDefinition& Declaration, FScopedAccessLevelDefinition& OutLevel,
	FGlitchList& Glitches)
{
	const VerseInc::CExprMacroCall* MacroCall = GetTypeMacroCall(Declaration);
	if (MacroCall == nullptr)
	{
		return false;
	}

	const TQueryHandle<FScope> Scope = Context.Execute(ScopeQuery, MakeScopeSeenFromKey(Declaration.Scope, Declaration.Node));
	return GetScopedModules(Context, Project, Scope, &LookupNameWithNoAccessFilter, *MacroCall, OutLevel.Scopes, OutLevel.UnresolvedScopePaths, &Glitches);
}

void ScopedAccessLevelDefinitionQuery(IQueryContext& Context, TOutputHandle<FScopedAccessLevelDefinition> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	FScopedAccessLevelDefinition Result;
	FGlitchList Glitches;
	if (!GetDefinedScopes(Context, Project, *Definition.Get(), Result, Glitches))
	{
		Result = FScopedAccessLevelDefinition();
	}

	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}

uLang::CUTF8String GetScopedLevelCode(TConstArrayView<TQueryHandle<FModuleParts>> Scopes, TConstArrayView<uLang::CUTF8String> UnresolvedScopePaths)
{
	uLang::CUTF8StringBuilder Builder;
	Builder.Append("scoped{");
	const char* Separator = "";
	for (const TQueryHandle<FModuleParts>& Scope : Scopes)
	{
		Builder.AppendFormat("%s%s", Separator, Scope.Get()->Path.AsCString());
		Separator = ", ";
	}
	for (const uLang::CUTF8String& Path : UnresolvedScopePaths)
	{
		Builder.AppendFormat("%s%s", Separator, Path.AsCString());
		Separator = ", ";
	}
	Builder.Append('}');
	return Builder.MoveToString();
}

uLang::CUTF8String GetLevelCode(const FDefinitionAccessLevel& Level)
{
	return Level.Level == EAccessLevel::Scoped ? GetScopedLevelCode(Level.Scopes, Level.UnresolvedScopePaths) : uLang::CUTF8String(ToString(Level.Level));
}

// As CScope::GetModule: the module of the first part from Scope outwards. Null of the program.
static TQueryHandle<FModuleParts> GetScopeModule(const TQueryHandle<FScope>& Scope)
{
	for (TQueryHandle<FScope> Step = Scope; !Step.Identity.IsZero(); Step = Step.Get()->Parent)
	{
		if (Step.Get()->Kind == EScopeKind::ModulePart)
		{
			return Step.Get()->Module;
		}
	}
	return TQueryHandle<FModuleParts>();
}

// As Definition._EnclosingScope.GetModule(). Null of a module of the program.
static TQueryHandle<FModuleParts> GetEnclosingScopeModule(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FDefinition& Definition)
{
	if (IsModule(Definition))
	{
		const FModuleParts& Parts = *Definition.Module.Get();
		const uLang::CUTF8String ParentPath = GetParentModulePath(Parts.Path);
		return ParentPath.IsEmpty() ? TQueryHandle<FModuleParts>() : Context.Execute(ModulePartsQuery, Parts.Project, ParentPath);
	}
	if (IsBuiltIn(Definition))
	{
		return Context.Execute(ModulePartsQuery, Project, Definition.BuiltIn.Get()->ModulePath);
	}
	return GetScopeModule(Definition.Scope);
}

// As CScope::IsSameOrChildOf of two modules: Module is Other, or is in it. A module is its Verse path in its project.
static bool IsSameOrChildOf(const FModuleParts& Module, const FModuleParts& Other)
{
	const uLang::CUTF8StringView Path = Module.Path.ToStringView();
	const uLang::CUTF8StringView OtherPath = Other.Path.ToStringView();
	return Module.Project == Other.Project && Path.StartsWith(OtherPath) && (Path.ByteLen() == OtherPath.ByteLen() || Path[OtherPath.ByteLen()] == '/');
}

// As CScope::IsAuthoredByEpic: the path of a scope is that of its module, then the names of the functions it is in
static bool IsAuthoredByEpic(const FAccessRules& Rules, const TQueryHandle<FScope>& Scope)
{
	const TQueryHandle<FModuleParts> Module = GetScopeModule(Scope);
	const uLang::CUTF8String ScopePath("%s/", Module.Identity.IsZero() ? "" : Module.Get()->Path.AsCString());
	return Rules.EpicInternalModulePrefixes.ContainsByPredicate([&ScopePath](const uLang::CUTF8String& Prefix) { return ScopePath.ToStringView().StartsWith(Prefix.ToStringView()); });
}

// As CScope::CanAccessEpicInternal
static bool CanAccessEpicInternal(const FAccessRules& Rules, const TQueryHandle<FScope>& Scope)
{
	const TQueryHandle<FDesugaredPackage>& Package = Scope.Get()->Package;
	return (!Package.Identity.IsZero() && Package.Get()->Settings.Get()->Settings._VerseScope == VerseLegacy::EVerseScope::InternalUser) || IsAuthoredByEpic(Rules, Scope);
}

bool CanAccessEpicInternal(IQueryContext& Context, const TQueryHandle<FScope>& Scope)
{
	return CanAccessEpicInternal(*Context.GetQueryData<FAccessRules>(), Scope);
}

bool IsAuthoredByEpic(IQueryContext& Context, const TQueryHandle<FScope>& Scope)
{
	return IsAuthoredByEpic(*Context.GetQueryData<FAccessRules>(), Scope);
}

// As GetScopeClass of CScope::CanAccess (LegacySemanticScope.cpp:742-752): the first class, struct or interface from Scope
// outwards. Null if there is none.
static TQueryHandle<FScope> GetScopeClass(const TQueryHandle<FScope>& Scope)
{
	for (TQueryHandle<FScope> Step = Scope; !Step.Identity.IsZero(); Step = Step.Get()->Parent)
	{
		if (Step.Get()->Kind == EScopeKind::Class)
		{
			return Step;
		}
	}
	return TQueryHandle<FScope>();
}

static bool IsSameOrChildOf(const FModuleParts& Module, const FModuleParts& Other);

// As ScopedAccessLevelGrantsAccess (LegacySemanticScope.cpp:654-684): whether one of the modules the scoped level names is
// ReferenceModule or has it.
static EAccessible ScopedAccessLevelGrantsAccess(const FDefinitionAccessLevel& Level, const FModuleParts& ReferenceModule)
{
	// TODO: OrConstrained, the module the reference module constrains: compat constraints. No lookup is made from such a scope.
	for (const TQueryHandle<FModuleParts>& Scope : Level.Scopes)
	{
		if (IsSameOrChildOf(ReferenceModule, *Scope.Get()))
		{
			return EAccessible::Yes;
		}
	}
	if (Level.UnresolvedScopePaths.Num() > 0)
	{
		// TODO: a path that named no module when the level was analyzed, which the legacy compiler looks up again here
		// (FindDefinitionByVersePath, LegacySemanticScope.cpp:671-682): whether that finds what ResolvePathToModule does not
		return EAccessible::NotHandled;
	}
	return EAccessible::No;
}

// As CheckScopedAccessLevelHelper (LegacySemanticScope.cpp:686-721), where ReferenceModule, the module of the scope, is not in
// that of the definition. EnclosingDefinition: the definition the tested one is in, or null.
static EAccessible CheckScopedAccessLevelHelper(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& EnclosingDefinition,
	const FDefinitionAccessLevel& Level, const FModuleParts& ReferenceModule, uint32 UploadedAtFNVersion)
{
	// No, or not handled, unless a level grants access
	EAccessible Result = EAccessible::No;
	if (Level.Level == EAccessLevel::Scoped)
	{
		Result = ScopedAccessLevelGrantsAccess(Level, ReferenceModule);
		if (Result == EAccessible::Yes)
		{
			return Result;
		}
	}

	if (UploadedAtFNVersion < Context.GetQueryData<FAccessRules>()->ScopedEnclosureVersion)
	{
		// Each definition around this one that is scoped may grant access
		// TODO: run by nothing: every package the queries build is at the latest upload version
		for (TQueryHandle<FDefinition> Enclosing = EnclosingDefinition; !Enclosing.Identity.IsZero(); Enclosing = GetEnclosingDefinition(Context, Project, *Enclosing.Get()))
		{
			const FDefinitionAccessLevel& EnclosingLevel = *Context.Execute(DefinitionAccessLevelQuery, Project, Enclosing).Get();
			if (EnclosingLevel.Kind == EDefinitionAccessLevelKind::NotHandled)
			{
				Result = EAccessible::NotHandled;
			}
			else if (EnclosingLevel.Level == EAccessLevel::Scoped)
			{
				const EAccessible Granted = ScopedAccessLevelGrantsAccess(EnclosingLevel, ReferenceModule);
				if (Granted == EAccessible::Yes)
				{
					return Granted;
				}
				if (Granted == EAccessible::NotHandled)
				{
					Result = Granted;
				}
			}
		}
	}
	return Result;
}

// As the switch of CScope::CanAccess (LegacySemanticScope.cpp:753-839): by the level alone. EnclosingDefinition and
// ClassScope: as CanAccess has them.
static EAccessible CanAccessLevel(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, const FDefinition& Definition,
	const TQueryHandle<FDefinition>& EnclosingDefinition, const TQueryHandle<FScope>& ClassScope, const FDefinitionAccessLevel& Level, uint32 UploadedAtFNVersion)
{
	if (Level.Kind == EDefinitionAccessLevelKind::NotHandled)
	{
		return EAccessible::NotHandled;
	}

	switch (Level.Level)
	{
	case EAccessLevel::Public:
		return EAccessible::Yes;

	case EAccessLevel::Scoped:
	case EAccessLevel::Internal:
	{
		const TQueryHandle<FModuleParts> ReferenceSiteModule = GetScopeModule(Scope);
		if (ReferenceSiteModule.Identity.IsZero())
		{
			return EAccessible::No;
		}
		// A definition with one of these levels is in a module: a module of the program is public, or its level is not handled
		const TQueryHandle<FModuleParts> DefinitionModule = GetEnclosingScopeModule(Context, Project, Definition);

		// TODO: OrConstrained, the module the scope's module constrains: compat constraints. No lookup is made from such a scope.
		if (IsSameOrChildOf(*ReferenceSiteModule.Get(), *DefinitionModule.Get()))
		{
			return EAccessible::Yes;
		}
		return CheckScopedAccessLevelHelper(Context, Project, EnclosingDefinition, Level, *ReferenceSiteModule.Get(), UploadedAtFNVersion);
	}

	case EAccessLevel::Protected:
	case EAccessLevel::Private:
	{
		const TQueryHandle<FScope> ReferencingClass = GetScopeClass(Scope);
		if (ReferencingClass.Identity.IsZero())
		{
			return EAccessible::No;
		}
		if (!IsSourceMember(Definition))
		{
			// TODO: a member of a built-in class, which is in the class. No lookup finds one yet.
			return EAccessible::NotHandled;
		}
		// As DefinitionAsLogicalScopeNullable, or else _EnclosingScope: a class tested with the level of its constructor is
		// its own scope. The scope of a function is in the scope the function is written in, and no class has one of these
		// levels itself (GetAccessLevelFromAttributes).
		const TQueryHandle<FScope> DefinitionClass = GetScopeClass(ClassScope.Identity.IsZero() ? Definition.Scope : ClassScope);
		if (DefinitionClass.Identity.IsZero())
		{
			return EAccessible::No;
		}
		if (ReferencingClass == DefinitionClass)
		{
			return EAccessible::Yes;
		}
		if (Level.Level == EAccessLevel::Private)
		{
			// "Must be in same class or interface"
			return EAccessible::No;
		}

		// The legacy compiler grants no access until the inheritance of the referencing class is initialized
		// (LegacySemanticScope.cpp:807): here it is what it is at the end of a compile
		switch (IsSubtypeOf(Context, Project, ReferencingClass.Get()->Type, DefinitionClass.Get()->Type))
		{
		case ESubtype::No: return EAccessible::No;
		case ESubtype::Yes: return EAccessible::Yes;
		case ESubtype::NotHandled: break;
		}
		return EAccessible::NotHandled;
	}

	case EAccessLevel::EpicInternal:
		return CanAccessEpicInternal(*Context.GetQueryData<FAccessRules>(), Scope) ? EAccessible::Yes : EAccessible::No;
	}
	return EAccessible::NotHandled;
}

static EAccessible IsAccessibleFrom(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Tested, const TQueryHandle<FScope>& Scope, bool bNoLink,
	EAccessNotHandled& OutNotHandled);

// As CScope::CanAccess (LegacySemanticScope.cpp:723-751) of DefinitionHandle with Level, from Scope. A scope in no package,
// as the program, has the current rule. ClassScope: null, or of a class tested with the level of its constructor the scope
// of the class, where DefinitionHandle is its definition, of the class of a parametric type the function's.
static EAccessible CanAccess(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, const TQueryHandle<FDefinition>& DefinitionHandle,
	const TQueryHandle<FScope>& ClassScope, const FDefinitionAccessLevel& Level, EAccessNotHandled& OutNotHandled)
{
	const FDefinition& Definition = *DefinitionHandle.Get();
	const FAccessRules& Rules = *Context.GetQueryData<FAccessRules>();
	const TQueryHandle<FDesugaredPackage>& Package = Scope.Get()->Package;
	const uint32 UploadedAtFNVersion = Package.Identity.IsZero() ? Rules.NoPackageUploadedAtFNVersion : Package.Get()->UploadedAtFNVersion;

	// The class of a parametric type is in its function
	const bool bClassOfFunction = !ClassScope.Identity.IsZero() && Definition.Kind == EDeclarationKind::Function;
	const TQueryHandle<FDefinition> EnclosingDefinition = bClassOfFunction ? DefinitionHandle : GetEnclosingDefinition(Context, Project, Definition);

	// The definition this one is in is accessible too
	EAccessible Enclosing = EAccessible::Yes;
	if (UploadedAtFNVersion >= Rules.EnclosingDefinitionVersion && !EnclosingDefinition.Identity.IsZero())
	{
		// TODO: the method a parameter or a type variable is in, where which function it overrides takes types (`override`
		// among two or more inherited functions): the root of its chain (GetDefinitionAccessibilityRoot,
		// LegacyDefinition.cpp:243-247) is of its link then. Its link reads its signature, and a lookup made for the
		// signature asks this of what it finds: no link is read here, and that one is not handled. A parameter of such a
		// method looked up from the method's body is not handled too: finding the ring from syntax narrows it.
		Enclosing = IsAccessibleFrom(Context, Project, EnclosingDefinition, Scope, true, OutNotHandled);
		if (Enclosing == EAccessible::No)
		{
			return EAccessible::No;
		}
	}

	// No, whatever is not handled of a definition around this one
	const EAccessible Own = CanAccessLevel(Context, Project, Scope, Definition, EnclosingDefinition, ClassScope, Level, UploadedAtFNVersion);
	if (Own == EAccessible::NotHandled && OutNotHandled == EAccessNotHandled::None)
	{
		OutNotHandled = EAccessNotHandled::Level;
	}
	return Own == EAccessible::No || Enclosing == EAccessible::Yes ? Own : EAccessible::NotHandled;
}

// bNoLink: no override link is read, as of the definition another one is in: not handled where the first definition of the
// chain takes one (EAccessNotHandled::EnclosingMethod)
static EAccessible IsAccessibleFrom(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Tested, const TQueryHandle<FScope>& Scope, bool bNoLink,
	EAccessNotHandled& OutNotHandled)
{
	// As GetDefinitionAccessibilityRoot (LegacyDefinition.cpp:243-247): of a member that overrides one, the first definition
	// of its chain is what is tested
	bool bNeedsTypes = false;
	TQueryHandle<FDefinition> DefinitionHandle;
	if (bNoLink ? !GetBaseOverrideCandidate(Context, Project, Tested, DefinitionHandle, bNeedsTypes) : !GetAccessibilityRoot(Context, Project, Tested, DefinitionHandle))
	{
		// TODO: a candidate or a link that is not handled (OverrideCandidatesQuery, OverrideLinksQuery)
		if (bNeedsTypes)
		{
			OutNotHandled = EAccessNotHandled::EnclosingMethod;
		}
		else if (OutNotHandled == EAccessNotHandled::None)
		{
			OutNotHandled = EAccessNotHandled::Level;
		}
		return EAccessible::NotHandled;
	}
	return CanAccess(Context, Project, Scope, DefinitionHandle, TQueryHandle<FScope>(), *Context.Execute(DefinitionAccessLevelQuery, Project, DefinitionHandle).Get(), OutNotHandled);
}

EAccessible IsAccessibleFrom(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, const TQueryHandle<FScope>& Scope,
	EAccessNotHandled* OutNotHandled)
{
	// The first cause found. Asked whether it is handled or not: an answer that is handled has none.
	EAccessNotHandled NotHandled = EAccessNotHandled::None;
	const EAccessible Accessible = IsAccessibleFrom(Context, Project, Definition, Scope, false, NotHandled);
	if (OutNotHandled != nullptr)
	{
		*OutNotHandled = Accessible == EAccessible::NotHandled ? NotHandled : EAccessNotHandled::None;
	}
	return Accessible;
}

EAccessible IsAccessibleFromWithNoLink(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, const TQueryHandle<FScope>& Scope)
{
	EAccessNotHandled NotHandled = EAccessNotHandled::None;
	return IsAccessibleFrom(Context, Project, Definition, Scope, true, NotHandled);
}

EAccessible IsVarWritableFrom(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, const TQueryHandle<FScope>& Scope)
{
	// As CDataDefinition::IsVarWritableFrom (LegacyDataDefinition.cpp:102-106): GetDefinitionVarAccessibilityRoot is the
	// first definition of the chain, and DerivedVarAccessLevel is of it too
	TQueryHandle<FDefinition> Root;
	if (!GetAccessibilityRoot(Context, Project, Definition, Root))
	{
		// TODO: a candidate or a link that is not handled (OverrideCandidatesQuery, OverrideLinksQuery)
		return EAccessible::NotHandled;
	}
	EAccessNotHandled NotHandled = EAccessNotHandled::None;
	return CanAccess(Context, Project, Scope, Root, TQueryHandle<FScope>(), *Context.Execute(DefinitionVarAccessLevelQuery, Project, Definition).Get(), NotHandled);
}

EAccessible IsConstructorAccessibleFrom(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, const TQueryHandle<FType>& Instance,
	const TQueryHandle<FScope>& Scope)
{
	// As CClass::IsConstructorAccessibleFrom (LegacySemanticClass.cpp:282-285): CScope::CanAccess of the class with
	// DerivedConstructorAccessLevel
	FDefinitionAccessLevel Level = Context.Execute(ClassSpecifiersQuery, Project, Class).Get()->ConstructorAccess;
	if (Level.Kind != EDefinitionAccessLevelKind::NotHandled && Level.Level == EAccessLevel::Protected && Class.Get()->Kind == EDeclarationKind::Function)
	{
		// The class the legacy compiler tests is the instance: as the Protected case of CScope::CanAccess
		// (LegacySemanticScope.cpp:779-812), whether the referencing class inherits from it
		const TQueryHandle<FScope> ReferencingClass = GetScopeClass(Scope);
		if (ReferencingClass.Identity.IsZero())
		{
			return EAccessible::No;
		}
		const TQueryHandle<FDefinition>& Referencing = ReferencingClass.Get()->Type;
		const FInheritanceClosure& Closure = *Context.Execute(InheritanceClosureQuery, Project, Referencing).Get();
		if (Referencing == Class || Closure.bCyclic || Closure.bNotHandled)
		{
			// TODO: from the class of the parametric type itself, which is no instance; a closure that is not known
			return EAccessible::NotHandled;
		}
		if (!Closure.OriginalAndInherited.ContainsByPredicate([&Class](const FClassAtVersion& Inherited) { return Inherited.Class == Class; }))
		{
			return EAccessible::No;
		}
		const auto IsInstance = [&Class, &Instance](const FSuperType& SuperType) { return SuperType.Definition == Class && SuperType.PositiveType == Instance; };
		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Referencing).Get();
		if (SuperTypes.Kind != ESuperTypesKind::Analyzed || !(IsInstance(SuperTypes.SuperClass) || SuperTypes.SuperInterfaces.ContainsByPredicate(IsInstance)))
		{
			// TODO: an instance that is no super type of the referencing class's own: whether it inherits that one through
			// another class takes the arguments of what a class inherits, and the closure has the class alone
			// (InheritanceClosureQuery)
			return EAccessible::NotHandled;
		}

		// The level grants it: what is left is the function the class is in
		Level.Level = EAccessLevel::Public;
	}

	// A built-in class has no scope: its constructor is public (CreateAttributeClass of PopulateCoreAPI), which reads none
	EAccessNotHandled NotHandled = EAccessNotHandled::None;
	return CanAccess(Context, Project, Scope, Class, IsBuiltIn(*Class.Get()) ? TQueryHandle<FScope>() : TQueryHandle<FScope>(Context.Execute(ScopeQuery, MakeClassScopeKey(Class))), Level, NotHandled);
}

// As CScope::IsAuthoredByEpic of a scope of an accessibility scope
static bool IsAuthoredByEpic(const FAccessRules& Rules, const FAccessibilityScopeEntry& Entry)
{
	if (Entry.Module.Identity.IsZero())
	{
		return IsAuthoredByEpic(Rules, Entry.Scope);
	}
	const uLang::CUTF8String ScopePath("%s/", Entry.Module.Get()->Path.AsCString());
	return Rules.EpicInternalModulePrefixes.ContainsByPredicate([&ScopePath](const uLang::CUTF8String& Prefix) { return ScopePath.ToStringView().StartsWith(Prefix.ToStringView()); });
}

// As CScope::IsSameOrChildOf of two scopes of accessibility scopes: Entry is Other, or is in it
static bool IsSameOrChildOf(const FAccessibilityScopeEntry& Entry, const FAccessibilityScopeEntry& Other)
{
	if (!Other.Module.Identity.IsZero())
	{
		const TQueryHandle<FModuleParts> Module = Entry.Module.Identity.IsZero() ? GetScopeModule(Entry.Scope) : Entry.Module;
		return !Module.Identity.IsZero() && IsSameOrChildOf(*Module.Get(), *Other.Module.Get());
	}

	// No module is in a class or a function
	if (Entry.Scope.Identity.IsZero())
	{
		return false;
	}
	for (TQueryHandle<FScope> Step = Entry.Scope; !Step.Identity.IsZero(); Step = Step.Get()->Parent)
	{
		if (Step == Other.Scope)
		{
			return true;
		}
	}
	return false;
}

bool GetAccessibilityScope(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, const FDefinitionAccessLevel& InitialAccessLevel,
	const TQueryHandle<FScope>& EnclosingScope, FAccessibilityScope& OutScope)
{
	// As GetAccessibilityScope (LegacyAccessibilityScope.cpp:118-188)
	OutScope = FAccessibilityScope();

	// As ConstrainByAccessLevel (LegacyAccessibilityScope.cpp:122-163). Scope is the enclosing scope of Of that constrains:
	// null of a module and of a built-in definition. False where it is not handled.
	const auto ConstrainByAccessLevel = [&Context, &Project, &OutScope](const FDefinitionAccessLevel& Level, const FDefinition& Of, const TQueryHandle<FScope>& Scope)
	{
		const bool bInModule = Scope.Identity.IsZero() || Scope.Get()->Kind == EScopeKind::ModulePart;
		if (Level.Level == EAccessLevel::Protected)
		{
			// As EnclosingScope.ScopeAsType(): the class or the module, and none of a snippet or a function
			OutScope.SuperType = TQueryHandle<FType>();
			if (bInModule)
			{
				if (IsBuiltIn(Of))
				{
					// TODO: a member of a built-in class, which is in the class. No lookup finds one yet.
					return false;
				}
				const TQueryHandle<FModuleParts> Module = GetEnclosingScopeModule(Context, Project, Of);
				if (!Module.Identity.IsZero())
				{
					OutScope.SuperType = GetModuleType(Context, Context.Execute(ModuleDefinitionQuery, Module.Get()->Project, Module.Get()->Path));
				}
			}
			else if (Scope.Get()->Kind == EScopeKind::Class)
			{
				if (Scope.Get()->Type.Get()->Kind == EDeclarationKind::Function)
				{
					// TODO: the class of a parametric type as a type, `c(t)`
					return false;
				}
				const FDeclaredType& Class = *Context.Execute(DeclaredTypeQuery, Project, Scope.Get()->Type).Get();
				if (Class.Kind != ETypeExpressionKind::IsType)
				{
					// TODO: a class whose type is not handled
					return false;
				}
				OutScope.SuperType = Class.PositiveType;
			}
			else if (Scope.Get()->Kind == EScopeKind::Enumeration)
			{
				// TODO: an enumeration as a type
				return false;
			}
		}

		// The innermost definition that is internal, private or scoped says the scopes
		if (!OutScope.Scopes.IsEmpty())
		{
			return true;
		}
		if (Level.Level == EAccessLevel::EpicInternal)
		{
			OutScope.Kind = FAccessibilityScope::EKind::EpicInternal;
		}
		else if (Level.Level == EAccessLevel::Private && !bInModule)
		{
			// As &EnclosingScope
			OutScope.Scopes.Add(FAccessibilityScopeEntry{TQueryHandle<FModuleParts>(), Scope});
		}
		else if (Level.Level == EAccessLevel::Private || Level.Level == EAccessLevel::Internal || Level.Level == EAccessLevel::Scoped)
		{
			if (Level.Level == EAccessLevel::Private && IsBuiltIn(Of))
			{
				// TODO: a member of a built-in class, which is in the class. No lookup finds one yet.
				return false;
			}

			// As EnclosingScope.GetModule(), which is the scope itself of a private definition of a module
			const TQueryHandle<FModuleParts> Module = GetEnclosingScopeModule(Context, Project, Of);
			if (Module.Identity.IsZero())
			{
				// TODO: a definition of the program with one of these levels, for which the legacy compiler adds a null scope
				return false;
			}
			OutScope.Scopes.Add(FAccessibilityScopeEntry{Module, TQueryHandle<FScope>()});
			if (Level.Level == EAccessLevel::Scoped)
			{
				for (const TQueryHandle<FModuleParts>& LevelScope : Level.Scopes)
				{
					OutScope.Scopes.AddUnique(FAccessibilityScopeEntry{LevelScope, TQueryHandle<FScope>()});
				}
				// As LegacyAccessibilityScope.cpp:149-155: a path that names no module of the program adds none
				for (const uLang::CUTF8String& Path : Level.UnresolvedScopePaths)
				{
					if (Context.Execute(ModulePartsQuery, Project, Path).Get()->Parts.Num() > 0)
					{
						// TODO: a module at a path of which a segment names two things, where FindDefinitionByVersePath takes
						// the first definition of the name (LegacySemanticProgram.cpp:2387-2430)
						return false;
					}
				}
			}
		}
		return true;
	};

	// The initial level first, in Definition._EnclosingScope itself
	if (InitialAccessLevel.Kind == EDefinitionAccessLevelKind::NotHandled || !ConstrainByAccessLevel(InitialAccessLevel, *Definition.Get(), EnclosingScope))
	{
		return false;
	}

	for (TQueryHandle<FDefinition> DefinitionIt = Definition; !DefinitionIt.Identity.IsZero(); DefinitionIt = GetEnclosingDefinition(Context, Project, *DefinitionIt.Get()))
	{
		// As GetDefinitionAccessibilityRoot, DerivedAccessLevel and _EnclosingScope.GetLogicalScope() of it
		TQueryHandle<FDefinition> Root;
		if (!GetAccessibilityRoot(Context, Project, DefinitionIt, Root))
		{
			// TODO: a candidate or a link that is not handled (OverrideCandidatesQuery, OverrideLinksQuery)
			return false;
		}
		const FDefinitionAccessLevel& Level = *Context.Execute(DefinitionAccessLevelQuery, Project, Root).Get();
		if (Level.Kind == EDefinitionAccessLevelKind::NotHandled)
		{
			return false;
		}
		const FDefinition& Constraining = *Root.Get();
		if (!ConstrainByAccessLevel(Level, Constraining, IsSourceMember(Constraining) ? GetLogicalScope(Constraining.Scope) : TQueryHandle<FScope>()))
		{
			return false;
		}
	}

	if (!OutScope.Scopes.IsEmpty())
	{
		if (OutScope.Kind == FAccessibilityScope::EKind::EpicInternal)
		{
			// Only the scopes Epic authors: with none left the definition is accessible from nowhere
			const FAccessRules& Rules = *Context.GetQueryData<FAccessRules>();
			OutScope.Scopes.RemoveAll([&Rules](const FAccessibilityScopeEntry& Entry) { return !IsAuthoredByEpic(Rules, Entry); });
		}
		OutScope.Kind = FAccessibilityScope::EKind::Scope;
	}
	return true;
}

bool GetAccessibilityScope(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, FAccessibilityScope& OutScope)
{
	// As GetAccessibilityScope (LegacyAccessibilityScope.cpp:190-193): a public level constrains nothing and reads no scope
	FDefinitionAccessLevel Public;
	Public.Kind = EDefinitionAccessLevelKind::HasLevel;
	Public.Level = EAccessLevel::Public;
	return GetAccessibilityScope(Context, Project, Definition, Public, TQueryHandle<FScope>(), OutScope);
}

bool GetConstructorAccessibilityScope(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, FAccessibilityScope& OutScope)
{
	// As GetConstructorAccessibilityScope (LegacyAccessibilityScope.cpp:195-198)
	const FClassSpecifiers& Specifiers = *Context.Execute(ClassSpecifiersQuery, Project, Class).Get();
	if (!Specifiers.bClass)
	{
		// No class to the legacy compiler
		OutScope = FAccessibilityScope();
		return false;
	}

	// As Class._EnclosingScope: the class of a parametric type is in its function
	const FDefinition& Declaration = *Class.Get();
	return GetAccessibilityScope(Context, Project, Class, Specifiers.ConstructorAccess,
		Declaration.Kind == EDeclarationKind::Function ? TQueryHandle<FScope>(Context.Execute(ScopeQuery, MakeFunctionScopeKey(Class))) : Declaration.Scope, OutScope);
}

EAccessible IsSubsetOf(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FAccessibilityScope& Scope, const FAccessibilityScope& Other, uint32 UploadedAtFNVersion)
{
	// As SAccessibilityScope::IsSubsetOf (LegacyAccessibilityScope.cpp:54-115), as it is written
	if (!Other.SuperType.Identity.IsZero())
	{
		if (Scope.SuperType.Identity.IsZero())
		{
			return EAccessible::No;
		}
		FTypeRelationContext Relation{Context, Project, UploadedAtFNVersion};
		switch (IsSubtype(Relation, Scope.SuperType, Other.SuperType))
		{
		case ESubtype::Yes: return EAccessible::No;
		case ESubtype::No: break;
		case ESubtype::NotHandled: return EAccessible::NotHandled;
		}
	}

	switch (Other.Kind)
	{
	case FAccessibilityScope::EKind::Universal:
		return EAccessible::Yes;

	case FAccessibilityScope::EKind::EpicInternal:
	{
		if (Scope.Kind != FAccessibilityScope::EKind::Scope)
		{
			return Scope.Kind == FAccessibilityScope::EKind::EpicInternal ? EAccessible::Yes : EAccessible::No;
		}
		const FAccessRules& Rules = *Context.GetQueryData<FAccessRules>();
		for (const FAccessibilityScopeEntry& Entry : Scope.Scopes)
		{
			if (!IsAuthoredByEpic(Rules, Entry))
			{
				return EAccessible::No;
			}
		}
		return EAccessible::Yes;
	}

	case FAccessibilityScope::EKind::Scope:
		if (Scope.Kind != FAccessibilityScope::EKind::Scope)
		{
			return EAccessible::No;
		}
		for (const FAccessibilityScopeEntry& Entry : Scope.Scopes)
		{
			if (!Other.Scopes.ContainsByPredicate([&Entry](const FAccessibilityScopeEntry& OtherEntry) { return IsSameOrChildOf(Entry, OtherEntry); }))
			{
				return EAccessible::No;
			}
		}
		return EAccessible::Yes;
	}
	return EAccessible::NotHandled;
}

bool DescribeAccessibilityScope(IQueryContext& Context, const FAccessibilityScope& Scope, uLang::CUTF8String& OutText)
{
	// As SAccessibilityScope::Describe (LegacyAccessibilityScope.cpp:16-52)
	uLang::CUTF8StringBuilder Result;
	if (!Scope.SuperType.Identity.IsZero())
	{
		if (IsCodeNotHandled(Scope.SuperType))
		{
			return false;
		}
		Result.AppendFormat("from subtypes of %s, ", AsCode(Context, *Scope.SuperType.Get()).AsCString());
	}
	switch (Scope.Kind)
	{
	case FAccessibilityScope::EKind::Universal: Result.Append("universally"); break;
	case FAccessibilityScope::EKind::EpicInternal: Result.Append("from any Epic-internal path"); break;
	case FAccessibilityScope::EKind::Scope:
		if (Scope.Scopes.IsEmpty())
		{
			Result.Append("from nowhere");
			break;
		}
		Result.Append("from subpaths of ");
		for (int32 Index = 0; Index < Scope.Scopes.Num(); ++Index)
		{
			const FAccessibilityScopeEntry& Entry = Scope.Scopes[Index];
			Result.AppendFormat("%s%s", Index > 0 ? ", " : "", (Entry.Module.Identity.IsZero() ? GetScopePath(Entry.Scope) : Entry.Module.Get()->Path).AsCString());
		}
		break;
	}
	OutText = Result.MoveToString();
	return true;
}
