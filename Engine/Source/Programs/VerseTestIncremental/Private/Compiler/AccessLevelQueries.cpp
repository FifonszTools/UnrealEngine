// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/AccessLevelQueries.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/ProjectQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/Legacy/SourceProject/VerseVersion.h"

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
static constexpr uint32 GDefinitionAccessLevelQueryVersion = 18;

// 1 - initial version
// 2 - names are looked up from the scope the definition is written in
// 3 - not handled in a package with a compat constraint root
// 4 - a module's name is looked up with the `using`s written before the definition alone
// 5 - a name used where a `using` before the definition, or one of a scope around it, is not handled is not handled
// 6 - a module named with a qualifier or as a member of a module is looked up
// 7 - a module's name is looked up for the scope's package, and no definition of it is dropped for its access level
static constexpr uint32 GScopedAccessLevelDefinitionQueryVersion = 7;

// 1 - initial version
// 2 - the upload version of a scope in no package is data of the query
// 3 - a member of a class, struct, interface or enumeration is not handled
// 4 - a member of a class, struct or interface and an enumerator: `private` from its class, `protected` from a class that
//     inherits from its class, and the type it is in as a definition around it; not handled of a member whose name a super
//     type has too
// 5 - the upload version of the scoped enclosure rule is data
static constexpr uint32 GAccessibilityVersion = 5;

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
};
NESS_REFLECT_STRUCT(, FAccessLevelWords, void, ScopedMacro, StructFieldsMustBePublicVersion, AttributeScopeVersion, AssetModulesDefaultToProjectScopeVersion);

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

	return Words;
}

void AddAccessLevelAnalysis(FQueryRegistration& Registration)
{
	Registration.AddVersion(GDefinitionAccessLevelQueryVersion)
		.AddData(MakeAccessLevelWords());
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

	AddIdentifierLookup(Session.RegisterQuery(&ScopedAccessLevelDefinitionQuery, "ScopedAccessLevelDefinitionQuery")
			.AddVersion(GScopedAccessLevelDefinitionQueryVersion)
			.AddData(MakeAccessLevelWords()));
}
static const FQueryRegistrar GAccessLevelQueriesRegistrar(&RegisterAccessLevelQueries);

// The module an entry of `scoped{..}` names, as ResolveScopedModulePaths of the legacy compiler. False if not handled.
PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
static bool GetScopedModule(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, FLookupNameFunction LookupNameFunction,
	const VerseInc::CExpressionBase& ModuleReference, TQueryHandle<FModuleParts>& OutModule)
{
	switch (ModuleReference.GetNodeType())
	{
	case VerseInc::EAstNodeType::Literal_Path:
	{
		OutModule = Context.Execute(ModulePartsQuery, Project, static_cast<const VerseInc::CExprPath&>(ModuleReference)._Path);

		// TODO: a path that is no module here, which Legacy keeps as unresolved (TryResolvePathToModule)
		return OutModule.Get()->Parts.Num() > 0;
	}
	case VerseInc::EAstNodeType::Identifier_Unresolved:
	{
		const FIdentifierLookup Lookup = LookupIdentifier(Context, Scope, static_cast<const VerseInc::CExprIdentifierUnresolved&>(ModuleReference), LookupNameFunction);
		if (Lookup.Kind != EIdentifierLookupKind::Scope)
		{
			// TODO: a module name whose qualifier or context is not handled (LookupIdentifier)
			return false;
		}

		const FResolvedIdentifier& Resolved = Lookup.Resolved;
		if (Resolved.Kind != EResolvedKind::Definition || !IsModule(*Resolved.Definition.Get()))
		{
			// TODO: a module of an import, and ErrSemantic_ExpectedModule for anything else
			return false;
		}
		OutModule = Resolved.Definition.Get()->Module;

		return true;
	}
	default:
		// TODO: ErrSemantic_ExpectedModule
		return false;
	}
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

// The modules of `scoped{..}`, each once, as AnalyzeMacroCall_Scoped of the legacy compiler. Scope is the scope the macro is
// written in, and LookupNameFunction how the position of the macro looks a name up. False if not handled.
static bool GetScopedModules(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, FLookupNameFunction LookupNameFunction,
	const VerseInc::CExprMacroCall& MacroCall, TArray<TQueryHandle<FModuleParts>>& OutScopes)
{
	if (!VerseInc::IsPlainIdentifier(*MacroCall.Name(), Context.GetQueryData<FAccessLevelWords>()->ScopedMacro))
	{
		// TODO: any other macro as an attribute (AnalyzeAttributes)
		return false;
	}

	if (HasCompatConstraintRoot(*Scope.Get()))
	{
		// TODO: in a compat constraint package a path is a module under its compat constraint root
		// (TryResolvePathToModule, LSA:7490-7516; GetRootScope, LSA:7336-7351): compat constraints
		return false;
	}

	if (!VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		return false;
	}
	if (MacroCall.Clauses()[0].Exprs().IsEmpty())
	{
		// TODO: ErrSemantic_MalformedMacro, "`scoped` clause must contain 1 or more module references."
		return false;
	}

	for (const uLang::TSRef<VerseInc::CExpressionBase>& ModuleReference : MacroCall.Clauses()[0].Exprs())
	{
		TQueryHandle<FModuleParts> Module;
		if (!GetScopedModule(Context, Project, Scope, LookupNameFunction, *ModuleReference, Module))
		{
			return false;
		}

		// Each module once
		if (!OutScopes.Contains(Module))
		{
			OutScopes.Add(Module);
		}
	}

	return true;
}

// A level an access attribute says, with the modules of a scoped one
struct FStatedLevel
{
	EAccessLevel Level = EAccessLevel::Internal;
	TArray<TQueryHandle<FModuleParts>> Scopes;
};

// Whether Declaration is a definition of a scoped level, as `z_scope := scoped{..}`: as CScopedAccessLevelDefinition
static bool IsScopedLevelDefinition(IQueryContext& Context, const FDefinition& Declaration)
{
	EDefinitionKind Kind = EDefinitionKind::Data;
	if (!IsSourceMember(Declaration) || !GetDefinitionKind(Context, Declaration, Kind) || Kind != EDefinitionKind::Class)
	{
		return false;
	}
	const VerseInc::CExprMacroCall* MacroCall = GetTypeMacroCall(Declaration);
	return MacroCall != nullptr && VerseInc::IsPlainIdentifier(*MacroCall->Name(), Context.GetQueryData<FAccessLevelWords>()->ScopedMacro);
}

// The built-in access class Expression names by itself: the name of one, with no qualifier and no context, or a macro of that
// name. The compiler says what these names mean, so one is not looked up: a definition of the source that has the name is an
// error of its own. Null if Expression names none.
static const TQueryHandle<FBuiltInDefinition>* FindAccessSpecifierClass(const FBuiltInTable& Table, const VerseInc::CExpressionBase& Expression)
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

// What an access attribute that is a name counts as, as the class of the analyzed attribute in GetAccessLevelFromAttributes:
// a built-in access level, a definition of a scoped level, or nothing for any other built-in class. False if not handled.
// The name of a built-in access class is that class. Any other name is looked up with LookupNameFunction, and is not handled
// where that is null.
static bool GetNamedLevel(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, FLookupNameFunction LookupNameFunction,
	const VerseInc::CExprIdentifierUnresolved& Identifier, TArray<FStatedLevel>& OutLevels)
{
	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
	if (const TQueryHandle<FBuiltInDefinition>* Class = FindAccessSpecifierClass(Table, Identifier))
	{
		// As GetAttributeClassCount tells a level: by which class it is. Any other class counts as none.
		FStatedLevel Stated;
		if (FindAccessLevel(Table, *Class, Stated.Level))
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
	// TODO: ErrSemantic_Inaccessible of the attribute's class, as `epic_internal` in a user's package (the check of each use,
	// DeferredRequireAccessible, LSA:13637)

	const FDefinition& Resolution = *Resolved.Definition.Get();
	if (IsBuiltIn(Resolution))
	{
		if (Resolution.BuiltIn.Get()->Kind != EDefinitionKind::Class)
		{
			// TODO: a type alias of a level's class counts as the class (IsAttributeClassImpl), and the errors for what is no attribute
			return false;
		}

		// As GetAttributeClassCount tells a level: by which class it is. Any other class counts as none.
		FStatedLevel Stated;
		if (FindAccessLevel(Table, Resolution.BuiltIn, Stated.Level))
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
	if (IsScopedLevelDefinition(Context, Resolution))
	{
		// As GetScopedModulesFromAttribute
		const TQueryHandle<FScopedAccessLevelDefinition> DefinitionHandle = Context.Execute(ScopedAccessLevelDefinitionQuery, Project, Resolved.Definition);
		FStatedLevel Stated;
		Stated.Level = EAccessLevel::Scoped;
		Stated.Scopes = DefinitionHandle.Get()->Scopes;
		if (Stated.Scopes.Num() == 0)
		{
			// The modules of the definition are not handled
			return false;
		}
		OutLevels.Add(MoveTemp(Stated));

		return true;
	}

	// TODO: a class of the source, which is an attribute class or a subclass of `scoped` by its super types, and a type alias
	// of a level's class (IsAttributeClassImpl): attribute analysis. The errors for a name that is no attribute.
	return false;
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
PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
static bool GetStatedLevel(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, FLookupNameFunction LookupNameFunction,
	const VerseInc::SAttribute& Attribute, TArray<FStatedLevel>& OutLevels)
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
		if (!GetScopedModules(Context, Project, Scope, LookupNameFunction, MacroCall, Stated.Scopes))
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

// As GetAccessLevelFromAttributes of the legacy compiler (LSA:1739-1841), of what the analyzed access attributes count as.
// Scope is the scope the definition is in. False where no level is set.
static bool GetAccessLevelFromAttributes(IQueryContext& Context, const TArray<FStatedLevel>& Levels, const FScope& Scope, FStatedLevel& OutLevel)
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

	// TODO: ErrSemantic_AccessLevelConflict for more than one level, ErrSemantic_DuplicateAccessLevel for one level more than
	// once: the glitches of a definition. Neither returns.
	if (Find(EAccessLevel::Private) != nullptr && !IsClassScope(Scope))
	{
		// TODO: ErrSemantic_InvalidAccessLevel, "Access level private is only allowed inside classes and interfaces."
		return Set(EAccessLevel::Public);
	}
	// TODO: bClassConstructor, of the effect attributes of a class (_ConstructorAccessLevel)
	if (Find(EAccessLevel::Protected) != nullptr && !IsClassScope(Scope))
	{
		// TODO: ErrSemantic_InvalidAccessLevel, "Access level protected is only allowed on class constructors and inside classes and interfaces."
		return Set(EAccessLevel::Public);
	}
	if (Levels.Num() <= 1 && Find(EAccessLevel::Public) == nullptr && IsStructScope(Context, Scope))
	{
		// TODO: before that version WarnSemantic_DeprecatedNonPublicStructField, and the level is what the field says
		if (Scope.Package.Get()->EffectiveVerseVersion >= Context.GetQueryData<FAccessLevelWords>()->StructFieldsMustBePublicVersion && Levels.Num() == 1)
		{
			// TODO: ErrSemantic_InvalidAccessLevel, "Access level .. is not allowed in structs."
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
			if (Identifier.Qualifier() && bData)
			{
				// As any qualifier (AnalyzeQualifier, LSA:8339). None where it is an error: the name is then looked up with no
				// qualifier.
				const FAnalyzedQualifier Analyzed = AnalyzeQualifier(Context, Scope, *Identifier.Qualifier(), &LookupDataSpecifierName);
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
			// One lookup of the name: no extension field name is looked up with it, as for a use (AnalyzeIdentifier)
			const uLang::CUTF8String Name(Identifier._Symbol.GetText());
			if (GetResolveDefinitionKind(Context, Scope, Name, Qualifier) != EIdentifierLookupKind::Scope)
			{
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

// How a name of a specifier of a data definition is looked up. The legacy compiler analyzes these after the level of every
// definition of another kind is set (Deferred_DataAccessSpecifiers), so the lookup is that of any use: LookupName. Its access filter asks
// for the level of each of two or more definitions, and the level of a data definition among them is what such a lookup is part
// of: the lookup is then not handled, and no level is asked for.
FIdentifierLookup LookupDataSpecifierName(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier)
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
		for (const TQueryHandle<FDefinition>& Definition : Definitions)
		{
			EDefinitionKind Kind = EDefinitionKind::Data;
			if (IsSourceMember(*Definition.Get()) && GetDefinitionKind(Context, *Definition.Get(), Kind) && Kind == EDefinitionKind::Data)
			{
				// TODO: the level the legacy compiler has of that data definition when it analyzes this one: the default of its
				// scope until its own Deferred_DataAccessSpecifiers task has run, in the order of its work
				Lookup.Kind = EIdentifierLookupKind::Access;
				return Lookup;
			}
		}
	}
	return LookupName(Context, Scope, Name, Qualifier);
}

// As AnalyzeAttributes (LSA:10890-10941): where the names of an attribute of a definition analyzed in Scope are looked up from
static TQueryHandle<FScope> GetAttributeScope(IQueryContext& Context, const TQueryHandle<FScope>& Scope)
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

FAccessAttributes GetAccessAttributes(IQueryContext& Context, const TQueryHandle<FDefinition>& Definition, bool bNoLookup)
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

	PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
	switch (Kind)
	{
	case EDefinitionKind::Data:
		// As the Deferred_DataAccessSpecifiers task of AnalyzeDataDefinition (LSA:22044-22059): the access attributes of the
		// name, then of the definition. Any other attribute sets no level.
		// TODO: the attributes of `var` say who can write it (CDataDefinition::SetVarAccessLevel)
		Result.LookupNameFunction = &LookupDataSpecifierName;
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
			return Result;
		}
		const FModulePart* Explicit = Module.Get()->Parts.FindByPredicate([](const FModulePart& Part) { return !Part.Definition.Identity.IsZero() && Part.bExplicitDefinition; });
		if (Explicit == nullptr || Explicit->Definition != Definition)
		{
			return Result;
		}
		SeparateAccessAttributes(Context, Declaration.Scope, *Name, bNoLookup, false, Result);
		SeparateAccessAttributes(Context, Declaration.Scope, *Node, bNoLookup, false, Result);
		break;
	}

	case EDefinitionKind::Class:
		// A class, struct or interface (LSA:5490-5521), or a scoped level, which has those of its name alone (LSA:8275-8292)
		// TODO: the effect attributes of `class<..>` say who can construct it (_ConstructorAccessLevel)
		SeparateAccessAttributes(Context, Declaration.Scope, *Name, bNoLookup, false, Result);
		if (!IsScopedLevelDefinition(Context, Declaration))
		{
			SeparateAccessAttributes(Context, Declaration.Scope, *Node, bNoLookup, false, Result);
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
		break;
	}
	PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

	return Result;
}

// The level of a module, as CModule has it at the end of a compile: set where the module is made, and then by each `module{..}`
// definition of it up to the first explicit one, which sets what its access attributes say or nothing (LSA:5186-5240)
static FDefinitionAccessLevel AnalyzeModuleAccessLevel(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FModuleParts& Module, bool bNoLookup)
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

	bool bStated = false;
	FStatedLevel Stated;
	if (Module.Parts.ContainsByPredicate([](const FModulePart& Part) { return !Part.Definition.Identity.IsZero(); }))
	{
		// The first explicit definition sets the level last. With none, each sets nothing.
		const FModulePart* Explicit = Module.Parts.FindByPredicate([](const FModulePart& Part) { return !Part.Definition.Identity.IsZero() && Part.bExplicitDefinition; });
		if (Explicit != nullptr)
		{
			const FAccessAttributes Attributes = GetAccessAttributes(Context, Explicit->Definition, bNoLookup);
			if (Attributes.bNotHandled)
			{
				return Result;
			}
			TArray<FStatedLevel> Levels;
			for (const VerseInc::SAttribute* Attribute : Attributes.Attributes)
			{
				if (!GetStatedLevel(Context, Project, Attributes.Scope, bNoLookup ? nullptr : Attributes.LookupNameFunction, *Attribute, Levels))
				{
					return Result;
				}
			}
			bStated = GetAccessLevelFromAttributes(Context, Levels, *Explicit->Definition.Get()->Scope.Get(), Stated);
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

// As GetDefinitionAccessibilityRoot is the definition itself (Def.h:340-343): it overrides nothing. A member of a class may
// override one of the name that a super type of its class has. With none there, as ClassDefinitionsQuery says of the class
// and the name through the super types of every version, it overrides nothing. False where that is not known.
static bool IsAccessibilityRoot(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FDefinition& Definition)
{
	if (!IsSourceMember(Definition) || Definition.Scope.Get()->Kind != EScopeKind::Class)
	{
		// A definition of a module, of a function, of an enumeration or of the program overrides none
		// TODO: a data member of a built-in class. No lookup finds one yet.
		return true;
	}
	return Context.Execute(ClassDefinitionsQuery, Project, Definition.Scope.Get()->Type, Definition.Name, MAX_uint64).Get()->Kind == EClassDefinitionsKind::Found;
}

// As CDefinition::DerivedAccessLevel of the legacy compiler at the end of a compile: what the Deferred_AccessSpecifiers task of
// the definition's kind sets (of data the Deferred_Attributes task of AnalyzeDataDefinition), or the default of its scope.
// With bNoLookup no name is looked up and no class is asked what it inherits: a level that takes either is not handled.
static FDefinitionAccessLevel AnalyzeAccessLevel(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, bool bNoLookup)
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
		return AnalyzeModuleAccessLevel(Context, Project, *Declaration.Module.Get(), bNoLookup);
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
	if (!IsAccessibilityRoot(Context, Project, Declaration))
	{
		// TODO: the level of the member it overrides, from the first (GetDefinitionAccessibilityRoot, Def.h:340-343): override
		// links (LinkOverrides, LSA:2499-2520)
		return Result;
	}

	const FAccessAttributes Attributes = GetAccessAttributes(Context, Definition, bNoLookup);
	if (Attributes.bNotHandled)
	{
		return Result;
	}

	TArray<FStatedLevel> Levels;
	for (const VerseInc::SAttribute* Attribute : Attributes.Attributes)
	{
		if (!GetStatedLevel(Context, Project, Attributes.Scope, bNoLookup ? nullptr : Attributes.LookupNameFunction, *Attribute, Levels))
		{
			return Result;
		}
	}

	// TODO: fields of transform_component that are made public (SOL-820 in AnalyzeDataDefinition)
	// TODO: a class of a parametric type is public (LSA:5577-5581): it is no definition here, its function is
	// The scope the definition is in is _Context._Scope of GetAccessLevelFromAttributes: of a member of a class, the class
	const FScope& Scope = *Declaration.Scope.Get();
	Result.Kind = EDefinitionAccessLevelKind::HasLevel;
	FStatedLevel Stated;
	if (GetAccessLevelFromAttributes(Context, Levels, Scope, Stated))
	{
		Result.Level = Stated.Level;
		Result.bStated = true;
		Result.Scopes = MoveTemp(Stated.Scopes);
		return Result;
	}

	Result.Level = GetDefaultLevel(Context, Scope);
	return Result;
}

void DefinitionAccessLevelQuery(IQueryContext& Context, TOutputHandle<FDefinitionAccessLevel> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	OutHandle.Finalize(AnalyzeAccessLevel(Context, Project, Definition, false));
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
// set yet. False if not handled.
static bool GetDefinedScopes(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FDefinition& Declaration, TArray<TQueryHandle<FModuleParts>>& OutScopes)
{
	const VerseInc::CExprMacroCall* MacroCall = GetTypeMacroCall(Declaration);
	if (MacroCall == nullptr)
	{
		return false;
	}

	const TQueryHandle<FScope> Scope = Context.Execute(ScopeQuery, MakeScopeSeenFromKey(Declaration.Scope, Declaration.Node));
	return GetScopedModules(Context, Project, Scope, &LookupNameWithNoAccessFilter, *MacroCall, OutScopes);
}

void ScopedAccessLevelDefinitionQuery(IQueryContext& Context, TOutputHandle<FScopedAccessLevelDefinition> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	FScopedAccessLevelDefinition Result;

	TArray<TQueryHandle<FModuleParts>> Scopes;
	if (GetDefinedScopes(Context, Project, *Definition.Get(), Scopes))
	{
		Result.Scopes = MoveTemp(Scopes);
	}

	OutHandle.Finalize(MoveTemp(Result));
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

// As CheckScopedAccessLevelHelper (LegacySemanticScope.cpp:686-721), where the module of the scope is not in that of the
// definition. Not handled wherever a `scoped{..}` is asked whether it grants access.
static EAccessible CheckScopedAccessLevelHelper(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FDefinition& Definition, const FDefinitionAccessLevel& Level,
	uint32 UploadedAtFNVersion)
{
	if (Level.Level == EAccessLevel::Scoped)
	{
		// TODO: whether one of the modules the level names, or one a path of it names by now, has the scope's module
		// (ScopedAccessLevelGrantsAccess, LegacySemanticScope.cpp:654-684): `scoped{..}` grants
		return EAccessible::NotHandled;
	}

	if (UploadedAtFNVersion < Context.GetQueryData<FAccessRules>()->ScopedEnclosureVersion)
	{
		// Each definition around this one that is scoped may grant access
		for (TQueryHandle<FDefinition> Enclosing = GetEnclosingDefinition(Context, Project, Definition); !Enclosing.Identity.IsZero();
			 Enclosing = GetEnclosingDefinition(Context, Project, *Enclosing.Get()))
		{
			const FDefinitionAccessLevel& EnclosingLevel = *Context.Execute(DefinitionAccessLevelQuery, Project, Enclosing).Get();
			if (EnclosingLevel.Kind == EDefinitionAccessLevelKind::NotHandled || EnclosingLevel.Level == EAccessLevel::Scoped)
			{
				// TODO: ScopedAccessLevelGrantsAccess of that level: `scoped{..}` grants
				return EAccessible::NotHandled;
			}
		}
	}
	return EAccessible::No;
}

// As the switch of CScope::CanAccess (LegacySemanticScope.cpp:753-839): by the level alone
static EAccessible CanAccessLevel(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, const FDefinition& Definition,
	const FDefinitionAccessLevel& Level, uint32 UploadedAtFNVersion)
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
		return CheckScopedAccessLevelHelper(Context, Project, Definition, Level, UploadedAtFNVersion);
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
		// As DefinitionAsLogicalScopeNullable, or else _EnclosingScope: the scope of a function is in the scope the function
		// is written in, and no class has one of these levels (GetAccessLevelFromAttributes)
		const TQueryHandle<FScope> DefinitionClass = GetScopeClass(Definition.Scope);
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

EAccessible IsAccessibleFrom(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& DefinitionHandle, const TQueryHandle<FScope>& Scope)
{
	const FDefinition& Definition = *DefinitionHandle.Get();
	if (!IsAccessibilityRoot(Context, Project, Definition))
	{
		// TODO: the member this one overrides, from the first, is what is tested (GetDefinitionAccessibilityRoot,
		// LegacyDefinition.cpp:244): override links (LinkOverrides, LSA:2499-2520)
		return EAccessible::NotHandled;
	}

	// As CScope::CanAccess (LegacySemanticScope.cpp:723-751). A scope in no package, as the program, has the current rule.
	const FAccessRules& Rules = *Context.GetQueryData<FAccessRules>();
	const TQueryHandle<FDesugaredPackage>& Package = Scope.Get()->Package;
	const uint32 UploadedAtFNVersion = Package.Identity.IsZero() ? Rules.NoPackageUploadedAtFNVersion : Package.Get()->UploadedAtFNVersion;

	// The definition this one is in is accessible too
	EAccessible Enclosing = EAccessible::Yes;
	if (UploadedAtFNVersion >= Rules.EnclosingDefinitionVersion)
	{
		const TQueryHandle<FDefinition> EnclosingDefinition = GetEnclosingDefinition(Context, Project, Definition);
		if (!EnclosingDefinition.Identity.IsZero())
		{
			Enclosing = IsAccessibleFrom(Context, Project, EnclosingDefinition, Scope);
			if (Enclosing == EAccessible::No)
			{
				return EAccessible::No;
			}
		}
	}

	// No, whatever is not handled of a definition around this one
	const FDefinitionAccessLevel& Level = *Context.Execute(DefinitionAccessLevelQuery, Project, DefinitionHandle).Get();
	const EAccessible Own = CanAccessLevel(Context, Project, Scope, Definition, Level, UploadedAtFNVersion);
	return Own == EAccessible::No || Enclosing == EAccessible::Yes ? Own : EAccessible::NotHandled;
}
