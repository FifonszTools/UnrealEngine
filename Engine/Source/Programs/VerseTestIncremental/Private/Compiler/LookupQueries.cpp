// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/LookupQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/AvailableQueries.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/VerseScope.h"
#include "Compiler/Legacy/SourceProject/VerseVersion.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "Compiler/UsingQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Templates/UnrealTemplate.h"

// 1 - initial version
// 2 - a `module{..}` definition is found as its module, once, and not as a declaration
// 3 - outputs the handle of each definition
// 4 - each function of a built-in name is a definition of its own
// 5 - the definitions of a built-in name are those the table made, and the built-in definition is not opened
// 6 - of the scope of a function: its parameters and type variables of the name
// 7 - reads what the scope uses from its UsingScopesQuery: a snippet and the part of a `module{..}` definition use modules
// 8 - takes a qualifier: the definitions whose implicit qualifier it is, and for `(local:)` none of what the scope uses
// 9 - of the scope of an enumeration: its enumerators of the name
// 10 - takes a context package: a definition `@available` gates out for it is not found
// 11 - of the scope of a class: its own definitions of the name, then those it inherits
static constexpr uint32 GScopeDefinitionsQueryVersion = 11;

// 1 - initial version
// 2 - outputs the handle of each definition
// 3 - a scope that uses a module has definitions of its own, as a snippet with a `using`
// 4 - takes a qualifier: for `(local:)` the walk ends with the outermost function around the scope
// 5 - takes a context package, which each step of the walk gets
static constexpr uint32 GResolveDefinitionQueryVersion = 5;

// 1 - initial version
// 2 - takes the scope, and reads ResolveDefinitionQuery
// 3 - outputs the handle of the definition, which says what it is
// 4 - of two or more definitions, drops those the scope's package cannot see
// 5 - takes a qualifier
// 6 - of two or more definitions, drops those that are not accessible from the scope; the lookup is made for the scope's package
static constexpr uint32 GResolveIdentifierQueryVersion = 6;

// 1 - a qualifier is analyzed and filters the lookup, and a name with a context is looked up in the module on its left
// 2 - a name with an enumeration on its left is an enumerator of it; an enumerator has its enumeration as its implicit
//     qualifier; a lookup from a scope with the scope of a class on its chain is not handled
// 3 - of two or more definitions of a name those that are not accessible from the scope are dropped, unless the caller names
//     a function that looks its names up with no such filter; a member of a module is looked up for the scope's package
// 4 - a lookup from inside a class is made, unless what the class has of the name is not known or an extension method of the
//     name is found; a member of a class has its class as its implicit qualifier, of a parametric type the function
// 5 - a function is a qualifier; `(local:)` is one from a scope inside a function too, as that of the class of a parametric type
// 6 - `super` and `Self` are not looked up: `super` is the super class of the class around a function, `Self` no definition
// 7 - a lookup from inside a class made for a user package finds the members of a class of another package that `@available`
//     does not gate out; a member of a class and an enumerator are in their type, which is a definition around them
// 8 - of two or more definitions a name on the right of a dot has, those that are not accessible from the scope are dropped
//     if one is accessible, unless the caller names a function that looks its names up another way
static constexpr uint32 GIdentifierLookupVersion = 8;

// The qualifiers and names the legacy compiler takes before any lookup
struct FBuiltInQualifiers
{
	// `local`, from the Verse version LocalVersion on
	uLang::CUTF8String Local;
	uint32 LocalVersion = 0;

	// `super`, as a qualifier and as a name
	uLang::CUTF8String Super;

	// `Self`, as a name
	uLang::CUTF8String Self;
};
NESS_REFLECT_STRUCT(, FBuiltInQualifiers, void, Local, LocalVersion, Super, Self);

// From the reserved symbols and the Verse versions of the legacy compiler
static FBuiltInQualifiers MakeBuiltInQualifiers()
{
	FBuiltInQualifiers Qualifiers;
	Qualifiers.Local = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Local));
	Qualifiers.LocalVersion = VerseLegacy::Verse::Version::LocalQualifiers;
	Qualifiers.Super = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Super));
	Qualifiers.Self = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Self));
	return Qualifiers;
}

void AddIdentifierLookup(FQueryRegistration& Registration)
{
	Registration.AddVersion(GIdentifierLookupVersion)
		.AddData(MakeBuiltInQualifiers());
	AddTypeDeclarationWords(Registration);
	AddModulePathResolution(Registration);

	// For the filter of a name on the right of a dot
	AddAccessibility(Registration);
}

static void RegisterLookupQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&ScopeDefinitionsQuery, "ScopeDefinitionsQuery")
		.AddVersion(GScopeDefinitionsQueryVersion);

	Session.RegisterQuery(&ResolveDefinitionQuery, "ResolveDefinitionQuery")
		.AddVersion(GResolveDefinitionQueryVersion);

	AddAccessibility(Session.RegisterQuery(&ResolveIdentifierQuery, "ResolveIdentifierQuery")
			.AddVersion(GResolveIdentifierQueryVersion));
}
static const FQueryRegistrar GLookupQueriesRegistrar(&RegisterLookupQueries);

// What the program's name map has of Name: the first module of a package's Verse path (FindOrCreateModuleByPath)
static TArray<TQueryHandle<FDefinition>> FindProgramName(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const uLang::CUTF8String& Name)
{
	TArray<TQueryHandle<FDefinition>> Found;
	const uLang::CUTF8String Path("/%s", Name.AsCString());
	if (Context.Execute(ModulePartsQuery, Project, Path).Get()->Parts.Num() > 0)
	{
		Found.Add(Context.Execute(ModuleDefinitionQuery, Project, Path));
	}
	return Found;
}

// What the module's name map has of Name, in the order the legacy compiler adds them: a built-in definition, or each function
// of a built-in name of functions (PopulateCoreAPI), a module (AnalyzePackage), then the definitions of its snippets
// TODO: the definitions of the module this one constrains (CModule::FindDefinitions, Prog.cpp:136-147): compat constraints
static TArray<TQueryHandle<FDefinition>> FindModuleName(IQueryContext& Context, const TQueryHandle<FModuleParts>& Module, const uLang::CUTF8String& Name)
{
	TArray<TQueryHandle<FDefinition>> Found;
	const FModuleMember& Member = *Context.Execute(ModuleMemberQuery, Module, Name).Get();
	Found.Append(Member.BuiltInDefinitions);

	// A module is one definition, however many parts it has
	TQueryHandle<FModuleParts> Submodule;
	TQueryHandle<FDefinition> SubmoduleDefinition;
	if (Member.bSubmodule || Member.bModuleDefinition)
	{
		const FModuleParts& Parts = *Module.Get();
		const uLang::CUTF8String Path = GetSubmodulePath(Parts.Path, Name);
		Submodule = Context.Execute(ModulePartsQuery, Parts.Project, Path);
		SubmoduleDefinition = Context.Execute(ModuleDefinitionQuery, Parts.Project, Path);
	}
	bool bFoundSubmodule = Member.bSubmodule;
	if (bFoundSubmodule)
	{
		Found.Add(SubmoduleDefinition);
	}

	for (const TQueryHandle<FDefinition>& Declaration : Member.Declarations)
	{
		if (Member.bModuleDefinition && Declaration.Get()->Kind == EDeclarationKind::Module)
		{
			// As AnalyzeMacroCall_Module: the first `module{..}` definition that gives a part makes the module, if nothing has,
			// and no `module{..}` definition is a definition of its own
			if (!bFoundSubmodule && Submodule.Get()->Parts.ContainsByPredicate([&Declaration](const FModulePart& Part) { return Part.Definition == Declaration; }))
			{
				bFoundSubmodule = true;
				Found.Add(SubmoduleDefinition);
			}
			continue;
		}
		Found.Add(Declaration);
	}
	return Found;
}

bool GetImplicitQualifier(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FDefinition& Definition, FQualifier& OutQualifier)
{
	// As AsQualifier of the logical scope of the definition this one overrides, from the first (GetBaseOverriddenDefinition,
	// Def.cpp:262). A definition of a module, of a function, of an enumeration or of the program overrides none.
	OutQualifier = FQualifier::Unknown();
	if (IsModule(Definition))
	{
		// A module of the program has none: the program is no type (ScopeAsType)
		const FModuleParts& Parts = *Definition.Module.Get();
		const uLang::CUTF8String ParentPath = GetParentModulePath(Parts.Path);
		if (ParentPath.IsFilled())
		{
			OutQualifier = FQualifier::NominalType(Context.Execute(ModuleDefinitionQuery, Parts.Project, ParentPath));
		}
		return true;
	}

	if (IsBuiltIn(Definition))
	{
		// TODO: a data member of a built-in class, which has the class. No lookup finds one yet.
		OutQualifier = FQualifier::NominalType(Context.Execute(ModuleDefinitionQuery, Project, Definition.BuiltIn.Get()->ModulePath));
		return true;
	}

	// As _EnclosingScope.GetLogicalScope().AsQualifier() (Scope.cpp:1004-1020)
	const FScope& LogicalScope = *GetLogicalScope(Definition.Scope).Get();
	switch (LogicalScope.Kind)
	{
	case EScopeKind::Function:
		// As IsControlScope
		OutQualifier = FQualifier::Local();
		break;
	case EScopeKind::ModulePart:
	{
		const FModuleParts& Parts = *LogicalScope.Module.Get();
		OutQualifier = FQualifier::NominalType(Context.Execute(ModuleDefinitionQuery, Parts.Project, Parts.Path));
		break;
	}
	case EScopeKind::Class:
	{
		// The class itself when no super type of it has the name, of those of every version: the member then overrides nothing
		if (Context.Execute(ClassDefinitionsQuery, Project, LogicalScope.Type, Definition.Name, MAX_uint64).Get()->Kind != EClassDefinitionsKind::Found)
		{
			// TODO: a member that overrides one of a super type has the class of that one, from the first
			// (GetBaseOverriddenDefinition): override links (LinkOverrides, LSA:2499-2520)
			return false;
		}

		// Of the class of a parametric type, the function (Scope.cpp:1010-1013)
		OutQualifier = LogicalScope.Type.Get()->Kind == EDeclarationKind::Function ? FQualifier::LogicalScope(LogicalScope.Type) : FQualifier::NominalType(LogicalScope.Type);
		break;
	}
	case EScopeKind::Enumeration:
		OutQualifier = FQualifier::NominalType(LogicalScope.Type);
		break;
	case EScopeKind::Program:
	case EScopeKind::Snippet:
		break;
	}
	return true;
}

TQueryHandle<FDefinition> GetEnclosingDefinition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FDefinition& Definition)
{
	// As the first ScopeAsDefinition from _EnclosingScope outwards (Def.cpp:248-258): of a part its module, a function
	if (IsModule(Definition))
	{
		// A module is in the module around it (RegisterModule), and a module of the program in none
		const FModuleParts& Parts = *Definition.Module.Get();
		const uLang::CUTF8String ParentPath = GetParentModulePath(Parts.Path);
		return ParentPath.IsEmpty() ? TQueryHandle<FDefinition>() : Context.Execute(ModuleDefinitionQuery, Parts.Project, ParentPath);
	}

	if (IsBuiltIn(Definition))
	{
		// TODO: a data member of a built-in class, which is in the class. No lookup finds one yet.
		return Context.Execute(ModuleDefinitionQuery, Project, Definition.BuiltIn.Get()->ModulePath);
	}

	for (TQueryHandle<FScope> Scope = Definition.Scope; !Scope.Identity.IsZero(); Scope = Scope.Get()->Parent)
	{
		const FScope& ScopeData = *Scope.Get();
		if (ScopeData.Kind == EScopeKind::Function)
		{
			return ScopeData.Function;
		}
		if (ScopeData.Kind == EScopeKind::Class || ScopeData.Kind == EScopeKind::Enumeration)
		{
			// As CClass::ScopeAsDefinition and CEnumeration::ScopeAsDefinition: the type. The class of a parametric type is
			// known by its function's definition: the class the function is around is public and has no attribute of its own
			// (LSA:5577-5581), so what a walk outwards reads of it changes nothing.
			return ScopeData.Type;
		}
		if (ScopeData.Kind == EScopeKind::ModulePart)
		{
			const FModuleParts& Parts = *ScopeData.Module.Get();
			return Context.Execute(ModuleDefinitionQuery, Parts.Project, Parts.Path);
		}
	}
	return TQueryHandle<FDefinition>();
}

// As CLogicalScope::FindDefinitions of the legacy compiler (Scope.cpp:937-974), of what the scope's name map has of the name.
// Project is read with a qualifier or a context package alone.
static void FindDefinitions(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TArray<TQueryHandle<FDefinition>>& Found, const FQualifier& Qualifier,
	const TQueryHandle<FDesugaredPackage>& ContextPackage, TArray<TQueryHandle<FDefinition>>& Definitions)
{
	for (const TQueryHandle<FDefinition>& Definition : Found)
	{
		// TODO: the qualifier of the prototype of the definition (GetPrototypeDefinition, Scope.cpp:957): parametric classes
		if (!Qualifier.IsUnspecified())
		{
			// Not known of a member of a class that may override one of a super type. Only the walk through the scope of a
			// class finds a member, and where that class's definitions of the name are not known, as then those of the
			// member's class are not, GetNameLookupKind says that the lookup is not handled.
			FQualifier ImplicitQualifier;
			const bool bKnown = GetImplicitQualifier(Context, Project, *Definition.Get(), ImplicitQualifier);
			checkf(bKnown, TEXT("A lookup with a qualifier finds %hs, whose implicit qualifier is not known: GetNameLookupKind is to say that it is not handled."),
				Definition.Get()->Name.AsCString());
			if (!(Qualifier == ImplicitQualifier))
			{
				continue;
			}
		}

		// What `@available` gates out for the context package is not found (Scope.cpp:959-962)
		if (!ContextPackage.Identity.IsZero() && !IsDefinitionVisibleFromPackage(Context, Project, Definition, ContextPackage))
		{
			continue;
		}

		// What a definition found before overrides (TryMarkOverriddenAndConstrainedDefinitionsVisited, Scope.cpp:964-967) is
		// of a class alone: ClassDefinitionsQuery
		// TODO: what a definition found before constrains: compat constraints
		Definitions.Add(Definition);
	}
}

TArray<TQueryHandle<FDefinition>> FindProgramDefinitions(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const uLang::CUTF8String& Name)
{
	TArray<TQueryHandle<FDefinition>> Definitions;
	FindDefinitions(Context, Project, FindProgramName(Context, Project, Name), FQualifier(), TQueryHandle<FDesugaredPackage>(), Definitions);
	return Definitions;
}

TArray<TQueryHandle<FDefinition>> FindModuleDefinitions(IQueryContext& Context, const TQueryHandle<FModuleParts>& Module, const uLang::CUTF8String& Name, const FQualifier& Qualifier,
	const TQueryHandle<FDesugaredPackage>& ContextPackage)
{
	TArray<TQueryHandle<FDefinition>> Definitions;
	const bool bReadsProject = !Qualifier.IsUnspecified() || !ContextPackage.Identity.IsZero();
	const TQueryHandle<FDesugaredProject> Project = bReadsProject ? Module.Get()->Project : TQueryHandle<FDesugaredProject>();
	FindDefinitions(Context, Project, FindModuleName(Context, Module, Name), Qualifier, ContextPackage, Definitions);
	return Definitions;
}

// What the enumeration that Enumeration defines has of Name: its enumerators (CEnumeration has no FindDefinitions of its own)
static TArray<TQueryHandle<FDefinition>> FindEnumerationDefinitions(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Enumeration, const uLang::CUTF8String& Name, const FQualifier& Qualifier,
	const TQueryHandle<FDesugaredPackage>& ContextPackage)
{
	TArray<TQueryHandle<FDefinition>> Found;
	for (const FTypeMember& Member : Context.Execute(TypeMemberQuery, Enumeration, Name).Get()->Members)
	{
		Found.Add(Member.Definition);
	}

	TArray<TQueryHandle<FDefinition>> Definitions;
	FindDefinitions(Context, Project, Found, Qualifier, ContextPackage, Definitions);
	return Definitions;
}

void ScopeDefinitionsQuery(IQueryContext& Context, TOutputHandle<FResolvedDefinitions> OutHandle, TQueryHandle<FScope> ScopeHandle, uLang::CUTF8String Name, FQualifier Qualifier,
	TQueryHandle<FDesugaredPackage> ContextPackage)
{
	const FScope& Scope = *ScopeHandle.Get();
	const bool bReadsProject = !Qualifier.IsUnspecified() || !ContextPackage.Identity.IsZero() || Scope.Kind == EScopeKind::Class;
	const TQueryHandle<FDesugaredProject> Project = bReadsProject ? GetProject(ScopeHandle) : TQueryHandle<FDesugaredProject>();
	FResolvedDefinitions Result;

	// As the visit set, for this step alone: ResolveDefinitionQuery drops what a step before this one found
	TArray<TQueryHandle<FModuleParts>> Visited;

	// As AsLogicalScopeNullable: the program, the module of a part, a function, a class, or an enumeration. A snippet has none.
	if (Scope.Kind == EScopeKind::Program)
	{
		FindDefinitions(Context, Project, FindProgramName(Context, Scope.Project, Name), Qualifier, ContextPackage, Result.Definitions);
	}
	else if (Scope.Kind == EScopeKind::Function)
	{
		// What the function's name map has of Name: its parameters and type variables, in the order they are made
		TArray<TQueryHandle<FDefinition>> Found;
		for (const FFunctionMember& Member : Context.Execute(FunctionMemberQuery, Scope.Function, Name).Get()->Members)
		{
			Found.Add(Member.Definition);
		}
		FindDefinitions(Context, Project, Found, Qualifier, ContextPackage, Result.Definitions);
	}
	else if (Scope.Kind == EScopeKind::ModulePart)
	{
		Visited.Add(Scope.Module);
		FindDefinitions(Context, Project, FindModuleName(Context, Scope.Module, Name), Qualifier, ContextPackage, Result.Definitions);
	}
	else if (Scope.Kind == EScopeKind::Enumeration)
	{
		Result.Definitions = FindEnumerationDefinitions(Context, Project, Scope.Type, Name, Qualifier, ContextPackage);
	}
	else if (Scope.Kind == EScopeKind::Class && !Qualifier.IsLocal())
	{
		// As CClass::FindDefinitions (LegacySemanticClass.cpp:638-646): its own definitions of the name, then those it inherits
		// through the super types the context package has, each through the filters. No member of a class is local (AsQualifier).
		const FClassDefinitions& ClassDefinitions = *Context.Execute(ClassDefinitionsQuery, Project, Scope.Type, Name, GetSuperTypeContextVersion(ContextPackage)).Get();

		// GetNameLookupKind says that a lookup is not handled where what a class on its walk has of the name through the
		// super types of every version is not known, and the walk for a context package comes to no class that one does not
		checkf(ClassDefinitions.Kind == EClassDefinitionsKind::Found, TEXT("A lookup of %hs comes to the scope of %hs, whose definitions of the name are not known: GetNameLookupKind is to say that it is not handled."),
			Name.AsCString(), Scope.Type.Get()->Name.AsCString());
		TArray<TQueryHandle<FDefinition>> Found;
		for (const FClassDefinition& Definition : ClassDefinitions.Definitions)
		{
			Found.Add(Definition.Definition);
		}
		FindDefinitions(Context, Project, Found, Qualifier, ContextPackage, Result.Definitions);
	}

	// As GetUsingScopes, in the order of the scope's `using`s, and not for `(local:)` (Scope.cpp:552-562)
	if (!Qualifier.IsLocal() && !Scope.UsingScopes.Identity.IsZero())
	{
		for (const TQueryHandle<FModuleParts>& Using : Scope.UsingScopes.Get()->Modules)
		{
			if (!Visited.Contains(Using))
			{
				Visited.Add(Using);
				FindDefinitions(Context, Project, FindModuleName(Context, Using, Name), Qualifier, ContextPackage, Result.Definitions);
			}
		}
	}

	OutHandle.Finalize(MoveTemp(Result));
}

void ResolveDefinitionQuery(IQueryContext& Context, TOutputHandle<FResolvedDefinitions> OutHandle, TQueryHandle<FScope> ScopeHandle, uLang::CUTF8String Name, FQualifier Qualifier,
	TQueryHandle<FDesugaredPackage> ContextPackage)
{
	const FScope& Scope = *ScopeHandle.Get();

	// As LimitingScope (Scope.cpp:513-528): `(local:)` ends the walk with the outermost function around the scope, "to account
	// for the special case of parametric classes". Null if there is none, and the walk then goes to the program.
	TQueryHandle<FScope> LimitingScope;
	if (Qualifier.IsLocal())
	{
		for (TQueryHandle<FScope> Around = ScopeHandle; !Around.Identity.IsZero(); Around = Around.Get()->Parent)
		{
			if (Around.Get()->Kind == EScopeKind::Function)
			{
				LimitingScope = Around.Get()->Parent;
			}
		}
	}

	// TODO: the second walk, of the instances each scope uses, which `(local:)` does not make (Scope.cpp:565-594): `using` of
	// an instance

	// A scope that is no logical scope and uses none has nothing of its own, as a snippet with no `using`
	TQueryHandle<FResolvedDefinitions> Step;
	if (IsLogicalScope(Scope) || (!Qualifier.IsLocal() && !Scope.UsingScopes.Identity.IsZero() && Scope.UsingScopes.Get()->Modules.Num() > 0))
	{
		Step = Context.Execute(ScopeDefinitionsQuery, ScopeHandle, Name, Qualifier, ContextPackage);
	}

	// A handle is tested by its identity: asking whether it is empty would open it
	TQueryHandle<FResolvedDefinitions> Outer;
	if (!Scope.Parent.Identity.IsZero() && !(Scope.Parent == LimitingScope))
	{
		Outer = Context.Execute(ResolveDefinitionQuery, Scope.Parent, Name, Qualifier, ContextPackage);
	}

	if (Outer.Identity.IsZero())
	{
		if (Step.Identity.IsZero())
		{
			OutHandle.Finalize(FResolvedDefinitions());
		}
		else
		{
			OutHandle.FinalizeForward(Step);
		}
		return;
	}

	// The result of the scopes around this one is not opened when this one has nothing
	if (Step.Identity.IsZero() || Step.Get()->Definitions.Num() == 0)
	{
		OutHandle.FinalizeForward(Outer);
		return;
	}

	// As the visit set: a definition is found once, where the walk comes to its scope first
	FResolvedDefinitions Result = *Step.Get();
	const int32 NumStepDefinitions = Result.Definitions.Num();
	for (const TQueryHandle<FDefinition>& Definition : Outer.Get()->Definitions)
	{
		Result.Definitions.AddUnique(Definition);
	}

	if (Result.Definitions.Num() == NumStepDefinitions)
	{
		OutHandle.FinalizeForward(Step);
		return;
	}

	OutHandle.Finalize(MoveTemp(Result));
}

const char* ToString(EResolvedKind Kind)
{
	switch (Kind)
	{
	case EResolvedKind::Nothing: return "nothing";
	case EResolvedKind::MoreThanOne: return "more than one";
	case EResolvedKind::Definition: return "definition";
	case EResolvedKind::NotAccessible: return "not accessible";
	case EResolvedKind::AccessNotHandled: return "access not handled";
	}
	return "";
}

// As CAstPackage::CanSeePackage of the legacy compiler (LegacyExpression.cpp:1570-1584)
static bool CanSeePackage(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDesugaredPackage>& Package, const TQueryHandle<FDesugaredPackage>& DependencyPackage)
{
	if (!(DependencyPackage == Package))
	{
		if (Package.Get()->Settings.Get()->Settings._VerseScope == VerseLegacy::EVerseScope::PublicUser
			&& DependencyPackage.Get()->Settings.Get()->Settings._VerseScope == VerseLegacy::EVerseScope::InternalAPI)
		{
			return false;
		}
		else if (!Context.Execute(PackageDependenciesQuery, Project, Package).Get()->Packages.Contains(DependencyPackage))
		{
			return false;
		}
	}
	return true;
}

// As CAstPackage::CanSeeDefinition of the legacy compiler (LegacyExpression.cpp:1586-1609)
static bool CanSeeDefinition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDesugaredPackage>& Package, const FDefinition& Definition)
{
	if (IsBuiltIn(Definition))
	{
		return true;
	}
	else if (IsModule(Definition))
	{
		for (const FModulePart& Part : Definition.Module.Get()->Parts)
		{
			// The built-in part is of the legacy compiler's own package, `$BuiltIn`, which is no package's dependency
			if (!Part.Package.Identity.IsZero() && CanSeePackage(Context, Project, Package, Part.Package))
			{
				return true;
			}
		}
		return false;
	}
	else
	{
		// As _EnclosingScope.GetPackage()
		const TQueryHandle<FDesugaredPackage>& DefinitionPackage = Definition.Scope.Get()->Package;
		return DefinitionPackage.Identity.IsZero() || CanSeePackage(Context, Project, Package, DefinitionPackage);
	}
}

// As FilterByPackageVisibility of the legacy analyzer (LSA:14192-14209): "As long as there are 2 or more definitions present,
// remove definitions that are not visible from the current package"
void FilterByPackageVisibility(IQueryContext& Context, const TQueryHandle<FScope>& Scope, TArray<TQueryHandle<FDefinition>>& Definitions)
{
	if (Definitions.Num() >= 2)
	{
		// As _Context._Scope->GetPackage(). The program has none, and no identifier is analyzed in it.
		const TQueryHandle<FDesugaredPackage> Package = Scope.Get()->Package;
		if (Package.Identity.IsZero())
		{
			return;
		}

		const TQueryHandle<FDesugaredProject> Project = GetProject(Scope);
		for (int32 Index = Definitions.Num() - 1; Index >= 0; --Index)
		{
			if (!CanSeeDefinition(Context, Project, Package, *Definitions[Index].Get()))
			{
				Definitions.RemoveAtSwap(Index);
				if (Definitions.Num() < 2)
				{
					break;
				}
			}
		}
	}
}

void ResolveIdentifierQuery(IQueryContext& Context, TOutputHandle<FResolvedIdentifier> OutHandle, TQueryHandle<FScope> Scope, uLang::CUTF8String Name, FQualifier Qualifier)
{
	// TODO: `Self`, `super`, `local`, the innate macros and the reserved operators, before any lookup (AnalyzeIdentifier)
	// With a `Self`, LookupName does not ask where the extension method name has a definition (LSA:14808-14813)

	// Copied: the filters drop from it. The lookup is made for the scope's package, as _Context._Package (LSA:14805).
	TArray<TQueryHandle<FDefinition>> Definitions = Context.Execute(ResolveDefinitionQuery, Scope, Name, Qualifier, Scope.Get()->Package).Get()->Definitions;
	FilterByPackageVisibility(Context, Scope, Definitions);

	FResolvedIdentifier Result;

	// As the filter of AnalyzeIdentifier (LSA:14897-14937): of two or more, those that are not accessible are dropped, in order
	// TODO: Identifier._bAllowUnrestrictedAccess, which keeps every definition (LSA:14910): the names the compiler generates
	if (Definitions.Num() > 1)
	{
		const TQueryHandle<FDesugaredProject> Project = GetProject(Scope);
		TArray<TQueryHandle<FDefinition>> FilteredDefinitions;
		for (const TQueryHandle<FDefinition>& Definition : Definitions)
		{
			const EAccessible Accessible = IsAccessibleFrom(Context, Project, Definition, Scope);
			if (Accessible == EAccessible::NotHandled)
			{
				Result.Kind = EResolvedKind::AccessNotHandled;
				OutHandle.Finalize(MoveTemp(Result));
				return;
			}
			if (Accessible == EAccessible::Yes)
			{
				FilteredDefinitions.Add(Definition);
			}
		}

		if (FilteredDefinitions.Num() == 0)
		{
			// TODO: ErrSemantic_Inaccessible, "All references to `..` are inaccessible from context `..` in module `..`." (LSA:14919-14927)
			Result.Kind = EResolvedKind::NotAccessible;
			OutHandle.Finalize(MoveTemp(Result));
			return;
		}
		Definitions = MoveTemp(FilteredDefinitions);
	}

	if (Definitions.Num() > 1)
	{
		// TODO: choose among them (RemoveAliasesOfSameType, overload sets, one type among functions and
		// ErrSemantic_AmbiguousIdentifier in ResolveIdentifierToDefinitions, LSA:12843-13041)
		Result.Kind = EResolvedKind::MoreThanOne;
	}
	else if (Definitions.Num() == 1)
	{
		// The definition itself is not opened
		// TODO: the check of each use of the one definition a lookup leaves: ErrSemantic_Inaccessible where it is not accessible
		// from the scope (DeferredRequireAccessible, LSA:13637), and the error for a definition of a package the scope's
		// package does not depend on, 3507 (RequirePackageDependencyIsDeclared in RequireAccessible, LSA:1852, :2045)
		Result.Kind = EResolvedKind::Definition;
		Result.Definition = Definitions[0];
	}

	// TODO: for Nothing, the "Unknown identifier" glitch and its `using` hint (CreateGlitchForMissingUsing)

	OutHandle.Finalize(MoveTemp(Result));
}

EIdentifierLookupKind GetScopeLookupKind(const TQueryHandle<FScope>& Scope)
{
	if (HasCompatConstraintRoot(*Scope.Get()))
	{
		// TODO: the walk from a compat constraint package goes on to its compat constraint root, which finds the program's
		// definitions after its own (GetRootScope, LSA:7336-7351; CCompatConstraintRoot::FindDefinitions): compat constraints
		return EIdentifierLookupKind::CompatConstraint;
	}

	// The walk comes to what each scope uses (CScope::ResolveDefinition), and a `using` that is not handled may use a module
	for (TQueryHandle<FScope> Step = Scope; !Step.Identity.IsZero(); Step = Step.Get()->Parent)
	{
		const TQueryHandle<FUsingScopes>& UsingScopes = Step.Get()->UsingScopes;
		if (!UsingScopes.Identity.IsZero() && UsingScopes.Get()->bNotHandled)
		{
			return EIdentifierLookupKind::Using;
		}
	}
	return EIdentifierLookupKind::Scope;
}

bool IsScopeNotHandled(EIdentifierLookupKind Kind)
{
	switch (Kind)
	{
	case EIdentifierLookupKind::CompatConstraint:
	case EIdentifierLookupKind::Using:
	case EIdentifierLookupKind::SuperTypeScope:
	case EIdentifierLookupKind::ClassMember:
	case EIdentifierLookupKind::Override:
	case EIdentifierLookupKind::ExtensionMethod:
	case EIdentifierLookupKind::Super:
	case EIdentifierLookupKind::Access:
		return true;
	case EIdentifierLookupKind::Qualifier:
	case EIdentifierLookupKind::DottedName:
	case EIdentifierLookupKind::Scope:
		break;
	}
	return false;
}

// As _Context._Self of the legacy analyzer is set where a name is looked up from Scope: inside a class, struct or interface,
// whose members are analyzed with it (LSA:6268-6270), a method's signature with them
static bool HasSelf(const TQueryHandle<FScope>& Scope)
{
	for (TQueryHandle<FScope> Step = Scope; !Step.Identity.IsZero(); Step = Step.Get()->Parent)
	{
		if (Step.Get()->Kind == EScopeKind::Class)
		{
			return true;
		}
	}
	return false;
}

// As _Context._Function of the legacy analyzer is set where a name is looked up from Scope, and as GetScopeOfKind(Function)
// of the scope finds one: inside a function, as its signature is, and the members of the class of a parametric type
static bool HasFunction(const TQueryHandle<FScope>& Scope)
{
	for (TQueryHandle<FScope> Step = Scope; !Step.Identity.IsZero(); Step = Step.Get()->Parent)
	{
		if (Step.Get()->Kind == EScopeKind::Function)
		{
			return true;
		}
	}
	return false;
}

EIdentifierLookupKind GetClassDefinitionsLookupKind(const FClassDefinitions& Every)
{
	switch (Every.Kind)
	{
	case EClassDefinitionsKind::Found:
		break;
	case EClassDefinitionsKind::SuperType:
		// TODO: what a class inherits through a super type list that is not handled (SuperTypesQuery)
		return EIdentifierLookupKind::SuperTypeScope;
	case EClassDefinitionsKind::Member:
		// TODO: a member whose form is not handled (TypeMembersQuery)
		return EIdentifierLookupKind::ClassMember;
	case EClassDefinitionsKind::Override:
		// TODO: which of the definitions of the name the others hide (TryMarkOverriddenAndConstrainedDefinitionsVisited,
		// Def.h:164-186), and the implicit qualifier of each (GetBaseOverriddenDefinition): override links
		return EIdentifierLookupKind::Override;
	}
	return EIdentifierLookupKind::Scope;
}

// Whether what the classes on the walk from Scope have of Name is known: Scope, or else why not
static EIdentifierLookupKind GetClassLookupKind(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier)
{
	if (Qualifier.IsLocal())
	{
		// No member of a class is local (AsQualifier), whatever the class inherits
		return EIdentifierLookupKind::Scope;
	}

	for (TQueryHandle<FScope> Step = Scope; !Step.Identity.IsZero(); Step = Step.Get()->Parent)
	{
		if (Step.Get()->Kind != EScopeKind::Class)
		{
			continue;
		}

		// Through the super types of every version: what a member overrides, and with it its implicit qualifier, is found
		// through them all. What the walk for the scope's package finds is of these.
		const TQueryHandle<FDesugaredProject> Project = GetProject(Step);
		const EIdentifierLookupKind Kind = GetClassDefinitionsLookupKind(*Context.Execute(ClassDefinitionsQuery, Project, Step.Get()->Type, Name, MAX_uint64).Get());
		if (Kind != EIdentifierLookupKind::Scope)
		{
			return Kind;
		}
	}
	return EIdentifierLookupKind::Scope;
}

EIdentifierLookupKind GetResolveDefinitionKind(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier)
{
	EIdentifierLookupKind Kind = GetScopeLookupKind(Scope);
	if (Kind == EIdentifierLookupKind::Scope)
	{
		Kind = GetClassLookupKind(Context, Scope, Name, Qualifier);
	}
	return Kind;
}

EIdentifierLookupKind GetNameLookupKind(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier)
{
	EIdentifierLookupKind Kind = GetResolveDefinitionKind(Context, Scope, Name, Qualifier);
	if (Kind == EIdentifierLookupKind::Scope && HasSelf(Scope))
	{
		// As the second ResolveDefinition of AnalyzeIdentifier, where _Context._Self is set (LSA:14808-14813): what the
		// extension field name of the name means is found too, before any filter
		const uLang::CUTF8String ExtensionName = MakeExtensionFieldOpName(Name);
		Kind = GetClassLookupKind(Context, Scope, ExtensionName, Qualifier);
		if (Kind == EIdentifierLookupKind::Scope && Context.Execute(ResolveDefinitionQuery, Scope, ExtensionName, Qualifier, Scope.Get()->Package).Get()->Definitions.Num() > 0)
		{
			// TODO: a name that an extension method has too: what ResolveIdentifierToDefinitions makes of the definitions of
			// both names (LSA:12843-13042): extension methods
			Kind = EIdentifierLookupKind::ExtensionMethod;
		}
	}
	return Kind;
}

FIdentifierLookup LookupName(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier)
{
	FIdentifierLookup Lookup;
	Lookup.Kind = GetNameLookupKind(Context, Scope, Name, Qualifier);
	if (Lookup.Kind == EIdentifierLookupKind::Scope)
	{
		Lookup.Resolved = *Context.Execute(ResolveIdentifierQuery, Scope, Name, Qualifier).Get();
		if (Lookup.Resolved.Kind == EResolvedKind::AccessNotHandled)
		{
			Lookup.Kind = EIdentifierLookupKind::Access;
			Lookup.Resolved = FResolvedIdentifier();
		}
	}
	return Lookup;
}

FIdentifierLookup LookupNameWithNoAccessFilter(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier)
{
	FIdentifierLookup Lookup;
	Lookup.Kind = GetNameLookupKind(Context, Scope, Name, Qualifier);
	if (Lookup.Kind == EIdentifierLookupKind::Scope)
	{
		// Copied: the filter drops from it
		TArray<TQueryHandle<FDefinition>> Definitions = Context.Execute(ResolveDefinitionQuery, Scope, Name, Qualifier, Scope.Get()->Package).Get()->Definitions;
		FilterByPackageVisibility(Context, Scope, Definitions);
		if (Definitions.Num() > 1)
		{
			Lookup.Resolved.Kind = EResolvedKind::MoreThanOne;
		}
		else if (Definitions.Num() == 1)
		{
			Lookup.Resolved.Kind = EResolvedKind::Definition;
			Lookup.Resolved.Definition = Definitions[0];
		}
	}
	return Lookup;
}

bool FoundNothing(const FIdentifierLookup& Lookup)
{
	return Lookup.Kind == EIdentifierLookupKind::Scope && Lookup.Resolved.Kind == EResolvedKind::Nothing;
}

// As IsQualifierNamed of the legacy analyzer (LSA:12768-12782): whatever context or qualifier the identifier has
static bool IsQualifierNamed(const VerseInc::CExpressionBase& Qualifier, const uLang::CUTF8String& Name)
{
	// TODO: ErrSemantic_Unsupported, "Unsupported qualifier", for one that is no identifier and no path
	return Qualifier.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved
		&& Name.ToStringView() == static_cast<const VerseInc::CExprIdentifierUnresolved&>(Qualifier)._Symbol.GetText();
}

// The module Definition names, a module or a module alias: as CExprIdentifierModule::GetModule and CModuleAlias::Module
static FModuleReference GetNamedModule(IQueryContext& Context, const TQueryHandle<FDefinition>& Definition, EDefinitionKind Kind)
{
	FModuleReference Module;
	if (Kind == EDefinitionKind::Module)
	{
		Module.Kind = EModuleReferenceKind::Module;
		Module.Module = Definition.Get()->Module;
	}
	else if (Kind == EDefinitionKind::ModuleAlias)
	{
		// Its module, wherever the alias is defined
		Module = *Context.Execute(ModuleAliasQuery, Definition).Get();
	}
	return Module;
}

// As AnalyzeQualifier of the legacy analyzer (LSA:20750-20836), with what AnalyzeExpressionAst makes of the qualifier: a use
// that is looked up in Scope as any other
FAnalyzedQualifier AnalyzeQualifier(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const VerseInc::CExpressionBase& Expression, FLookupNameFunction LookupNameFunction)
{
	FAnalyzedQualifier Result;
	if (Expression.GetNodeType() == VerseInc::EAstNodeType::Literal_Path)
	{
		// From the root, with no filter (LSA:20808-20825). Nothing: the error is reported in ResolvePathToLogicalScope.
		const FPathReference Path = ResolvePathToLogicalScope(Context, Scope, static_cast<const VerseInc::CExprPath&>(Expression)._Path);
		if (Path.bNotHandled)
		{
			Result.Kind = EIdentifierLookupKind::Qualifier;
		}
		else if (!Path.Definition.Identity.IsZero())
		{
			if (Path.DefinitionKind == EDefinitionKind::Function)
			{
				Result.Qualifier = FQualifier::LogicalScope(Path.Definition);
			}
			else
			{
				Result.Qualifier = FQualifier::NominalType(Path.Definition);
			}
		}
		return Result;
	}

	if (Expression.GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		// TODO: any other expression, which is a qualifier if it is a nominal type, as an instance of a parametric class, and an
		// error if not, as `(M:c:)` (LSA:20730-20735): the analysis of expressions
		Result.Kind = EIdentifierLookupKind::Qualifier;
		return Result;
	}

	const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Expression);
	const FBuiltInQualifiers& BuiltIn = *Context.GetQueryData<FBuiltInQualifiers>();
	const FScope& ScopeData = *Scope.Get();
	if (BuiltIn.Local.ToStringView() == Identifier._Symbol.GetText() && ScopeData.Package.Get()->EffectiveVerseVersion >= BuiltIn.LocalVersion)
	{
		if (Identifier.Context() || Identifier.Qualifier())
		{
			// TODO: ErrSemantic_InvalidQualifierCombination (ValidateBuiltInQualifier, LSA:14118-14148), and what the qualifier
			// then is: a member of the context, `local` itself for `(super:)local`, an error for any other qualifier
			Result.Kind = EIdentifierLookupKind::Qualifier;
			return Result;
		}

		// The legacy compiler's two tests, of `local` (a function is being analyzed, LSA:14757-14759) and of the name it
		// qualifies (a function is around the scope, LSA:14351-14359), are one: a function is analyzed from its scope or from
		// one inside it, as the scope of the class of a parametric type
		// TODO: in a block of a class too (_ClassBlockClause): no query analyzes one
		if (HasFunction(Scope))
		{
			Result.Qualifier = FQualifier::Local();
		}
		// TODO: ErrSemantic_InvalidQualifier, "You can only use (local:) in a function."
		return Result;
	}

	const FIdentifierLookup Lookup = LookupIdentifier(Context, Scope, Identifier, LookupNameFunction);
	if (Lookup.Kind != EIdentifierLookupKind::Scope)
	{
		// Why the scope is not looked up from says more than that the qualifier is not analyzed
		Result.Kind = IsScopeNotHandled(Lookup.Kind) ? Lookup.Kind : EIdentifierLookupKind::Qualifier;
		return Result;
	}

	if (Lookup.Resolved.Kind == EResolvedKind::MoreThanOne)
	{
		// TODO: what ResolveIdentifierToDefinitions chooses among them (LSA:12843-13041)
		Result.Kind = EIdentifierLookupKind::Qualifier;
		return Result;
	}

	if (Lookup.Resolved.Kind == EResolvedKind::Nothing || Lookup.Resolved.Kind == EResolvedKind::NotAccessible)
	{
		// The qualifier is an error
		return Result;
	}

	const FDefinition& Definition = *Lookup.Resolved.Definition.Get();
	if (IsFunctionMember(Definition))
	{
		// TODO: a parameter or a type variable, which is the nominal type its type says it is, as `t:subtype(c)`, and an error
		// if it is none (LSA:20766-20775): the type of a value
		Result.Kind = EIdentifierLookupKind::Qualifier;
		return Result;
	}

	EDefinitionKind Kind = EDefinitionKind::Data;
	if (!GetDefinitionKind(Context, Definition, Kind))
	{
		// The kind is not stated, as of a `union`
		Result.Kind = EIdentifierLookupKind::Qualifier;
		return Result;
	}

	switch (Kind)
	{
	case EDefinitionKind::Module:
	case EDefinitionKind::ModuleAlias:
	{
		const FModuleReference Module = GetNamedModule(Context, Lookup.Resolved.Definition, Kind);
		if (Module.Kind == EModuleReferenceKind::NotHandled)
		{
			Result.Kind = EIdentifierLookupKind::Qualifier;
		}
		else if (Module.Kind == EModuleReferenceKind::Module)
		{
			const FModuleParts& Parts = *Module.Module.Get();
			Result.Qualifier = FQualifier::NominalType(Context.Execute(ModuleDefinitionQuery, Parts.Project, Parts.Path));
		}
		// TODO: ErrSemantic_InvalidQualifier, "Could not determine the aliased module referred to by this qualifier."
		break;
	}
	case EDefinitionKind::Class:
	case EDefinitionKind::Enumeration:
		// As GetNormalType().AsNominalType() of the type the identifier is (LSA:20766-20775)
		Result.Qualifier = FQualifier::NominalType(Lookup.Resolved.Definition);
		break;
	case EDefinitionKind::Function:
		// As SQualifier::LogicalScope of the function (LSA:20783-20786), which the members of the class of a parametric type have
		Result.Qualifier = FQualifier::LogicalScope(Lookup.Resolved.Definition);
		break;
	case EDefinitionKind::TypeAlias:
		// TODO: the nominal type the alias names, if it names one (LSA:20766-20779). The type of an alias of the source cannot be
		// asked for here, for two cycles: its lookups read the `using`s of the alias's scope, and it asks
		// ProjectTypeDependenciesQuery, which calls this. In the operand of a `using` an alias is an error
		// (AnalyzeUsingOperandName).
		Result.Kind = EIdentifierLookupKind::Qualifier;
		break;
	case EDefinitionKind::Data:
	case EDefinitionKind::TypeVariable:
		// TODO: data, which is the nominal type its type says it is, as `D:subtype(c) = c`, and an error if it is none
		// (LSA:20766-20775): the type of a value
		Result.Kind = EIdentifierLookupKind::Qualifier;
		break;
	case EDefinitionKind::Enumerator:
		// A value of its enumeration, and no type
		// TODO: ErrSemantic_InvalidQualifier, "Could not determine the type referred to by this qualifier."
		break;
	case EDefinitionKind::Union:
	case EDefinitionKind::UnionVariant:
		// No query states these kinds (GetDefinitionKind)
		Result.Kind = EIdentifierLookupKind::Qualifier;
		break;
	}
	return Result;
}

// As the context branch of AnalyzeIdentifier (LSA:14385-14550): a member of what is on the left of the dot alone, with no walk
// outwards, none of what a scope uses, and no package filter
static FIdentifierLookup LookupMember(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier, const FQualifier& Qualifier,
	FLookupNameFunction LookupNameFunction)
{
	FIdentifierLookup Lookup;
	if (Identifier.Context()->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		// TODO: a context that is no name (AnalyzeExpressionAst): the analysis of expressions
		Lookup.Kind = EIdentifierLookupKind::DottedName;
		return Lookup;
	}

	// The context is a use in Scope as any other, whose result is dotted
	const FIdentifierLookup Left = LookupIdentifier(Context, Scope, static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Identifier.Context()), LookupNameFunction);
	if (Left.Kind != EIdentifierLookupKind::Scope)
	{
		Lookup.Kind = Left.Kind;
		return Lookup;
	}

	if (Left.Resolved.Kind == EResolvedKind::MoreThanOne)
	{
		// TODO: what ResolveIdentifierToDefinitions chooses among them (LSA:12843-13041)
		Lookup.Kind = EIdentifierLookupKind::DottedName;
		return Lookup;
	}

	if (Left.Resolved.Kind == EResolvedKind::Nothing || Left.Resolved.Kind == EResolvedKind::NotAccessible)
	{
		// The context is an error, of the unknown type, which has no member: the identifier is an error too (LSA:14540-14547)
		return Lookup;
	}

	EDefinitionKind LeftKind = EDefinitionKind::Data;
	if (!GetDefinitionKind(Context, *Left.Resolved.Definition.Get(), LeftKind))
	{
		// The kind is not stated, as of a `union` or a parameter
		Lookup.Kind = EIdentifierLookupKind::DottedName;
		return Lookup;
	}

	TQueryHandle<FModuleParts> Module;
	TQueryHandle<FDefinition> Enumeration;
	switch (LeftKind)
	{
	case EDefinitionKind::Module:
	case EDefinitionKind::ModuleAlias:
	{
		const FModuleReference Named = GetNamedModule(Context, Left.Resolved.Definition, LeftKind);
		if (Named.Kind == EModuleReferenceKind::NotHandled)
		{
			Lookup.Kind = EIdentifierLookupKind::DottedName;
			return Lookup;
		}
		if (Named.Kind == EModuleReferenceKind::Nothing)
		{
			// An alias of no module is an error, as a context that is not found
			return Lookup;
		}
		Module = Named.Module;
		break;
	}
	case EDefinitionKind::Class:
		// As CTypeType::FindInstanceMember: the type members of a class, which has none (CNormalType::FindTypeMember)
		// TODO: ErrSemantic_UnknownIdentifier, "Unknown member `..` in `..`." (LSA:14540-14544)
		return Lookup;
	case EDefinitionKind::Enumeration:
		// As CTypeType::FindInstanceMember: the type members of an enumeration, its enumerators (CEnumeration::FindTypeMember,
		// LegacySemanticEnumeration.cpp:72-75)
		if (IsBuiltIn(*Left.Resolved.Definition.Get()))
		{
			// TODO: the enumerators of a built-in enumeration. The table has none.
			Lookup.Kind = EIdentifierLookupKind::DottedName;
			return Lookup;
		}
		Enumeration = Left.Resolved.Definition;
		break;
	case EDefinitionKind::TypeAlias:
		// TODO: a type member of what the alias names, as an enumerator. The type of an alias of the source cannot be asked
		// for here, for the two cycles AnalyzeQualifier names.
	case EDefinitionKind::Data:
	case EDefinitionKind::Enumerator:
	case EDefinitionKind::Function:
	case EDefinitionKind::TypeVariable:
	case EDefinitionKind::Union:
	case EDefinitionKind::UnionVariant:
		// TODO: a member of the type of a value (FindInstanceMember): the analysis of expressions
		Lookup.Kind = EIdentifierLookupKind::DottedName;
		return Lookup;
	}

	if (Qualifier.Type == FQualifier::EType::NominalType && !IsModule(*Qualifier.Definition.Get()))
	{
		// As !IsOkQualifier (LSA:14424-14433): neither a module nor the type of an enumeration is a subtype of a class or an
		// enumeration
		// TODO: ErrSemantic_UnknownIdentifier, "`..` is not a subtype of qualifier `..`."
		return Lookup;
	}

	// As CModule::FindInstanceMember (Prog.cpp:52-59), for the scope's package (_Context._Package), and
	// CEnumeration::FindTypeMember, which takes no package. More than one is not filtered by the package.
	// TODO: of a name that is called, the extension methods of the name too: extension methods
	const uLang::CUTF8String Name(Identifier._Symbol.GetText());
	TArray<TQueryHandle<FDefinition>> Definitions = !Enumeration.Identity.IsZero()
		? FindEnumerationDefinitions(Context, Qualifier.IsUnspecified() ? TQueryHandle<FDesugaredProject>() : GetProject(Scope), Enumeration, Name, Qualifier, TQueryHandle<FDesugaredPackage>())
		: FindModuleDefinitions(Context, Module, Name, Qualifier, Scope.Get()->Package);

	// As the filter of the context branch of AnalyzeIdentifier (LSA:14602-14617): of two or more, those that are not accessible
	// are dropped, unless none is. The legacy compiler has it once the level of every definition is set
	// (Deferred_ValidateAttributes); here it reads the level that is written, wherever the name is. A specifier and the operand
	// of a `using` look their names up their own way, and are left with more than one.
	// TODO: Identifier._bAllowUnrestrictedAccess, which keeps every definition: the names the compiler generates
	if (Definitions.Num() > 1 && LookupNameFunction == &LookupName)
	{
		const TQueryHandle<FDesugaredProject> Project = GetProject(Scope);
		TArray<TQueryHandle<FDefinition>> AccessibleDefinitions;
		for (const TQueryHandle<FDefinition>& Definition : Definitions)
		{
			const EAccessible Accessible = IsAccessibleFrom(Context, Project, Definition, Scope);
			if (Accessible == EAccessible::NotHandled)
			{
				Lookup.Kind = EIdentifierLookupKind::Access;
				return Lookup;
			}
			if (Accessible == EAccessible::Yes)
			{
				AccessibleDefinitions.Add(Definition);
			}
		}
		if (AccessibleDefinitions.Num() > 0)
		{
			Definitions = MoveTemp(AccessibleDefinitions);
		}
	}

	if (Definitions.Num() == 1)
	{
		Lookup.Resolved.Kind = EResolvedKind::Definition;
		Lookup.Resolved.Definition = Definitions[0];
	}
	else if (Definitions.Num() > 1)
	{
		Lookup.Resolved.Kind = EResolvedKind::MoreThanOne;
	}
	// TODO: for none, ErrSemantic_UnknownIdentifier, "Unknown member `..` in `..`." (LSA:14540-14544)
	return Lookup;
}

// As the `super` case of AnalyzeIdentifier (LSA:14701-14747): the super class of the class whose member a function is being
// analyzed in, and never a definition of the name
static FIdentifierLookup LookupSuper(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const FQualifier& Qualifier)
{
	FIdentifierLookup Lookup;
	if (!Qualifier.IsUnspecified() || !HasFunction(Scope))
	{
		// TODO: ErrSemantic_Unsupported, "Qualifier (..:) cannot be used on super"; ErrSemantic_UnexpectedIdentifier, "`super`
		// may only be used in a routine."
		return Lookup;
	}

	// As _Context._Self: the class whose members are being analyzed
	TQueryHandle<FScope> ClassScope = Scope;
	while (!ClassScope.Identity.IsZero() && ClassScope.Get()->Kind != EScopeKind::Class)
	{
		ClassScope = ClassScope.Get()->Parent;
	}
	if (ClassScope.Identity.IsZero())
	{
		// TODO: ErrSemantic_UnexpectedIdentifier, "`super` may only be used for classes."
		return Lookup;
	}

	const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, GetProject(ClassScope), ClassScope.Get()->Type).Get();
	if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
	{
		// TODO: the super class of a class whose super types are not handled (SuperTypesQuery)
		Lookup.Kind = EIdentifierLookupKind::SuperTypeScope;
		return Lookup;
	}
	if (SuperTypes.SuperClass.Definition.Identity.IsZero())
	{
		// A struct, an interface, or a class with no super class
		// TODO: ErrSemantic_NoSuperclass, "Class `..` does not have a superclass."
		return Lookup;
	}
	if (SuperTypes.SuperClass.Definition.Get()->Kind == EDeclarationKind::Function)
	{
		// TODO: a super class that is an instance of a parametric type: the identifier means the instance (CExprIdentifierClass
		// of _Superclass, LSA:14746), which is no definition. Waits for a resolved identifier that can be a type.
		Lookup.Kind = EIdentifierLookupKind::Super;
		return Lookup;
	}

	Lookup.Resolved.Kind = EResolvedKind::Definition;
	Lookup.Resolved.Definition = SuperTypes.SuperClass.Definition;
	return Lookup;
}

FIdentifierLookup LookupIdentifier(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier, FLookupNameFunction LookupNameFunction)
{
	// As AnalyzeIdentifier of the legacy analyzer (LSA:14307-14830)
	FIdentifierLookup Lookup;
	FQualifier Qualifier;
	if (Identifier.Qualifier())
	{
		if (IsQualifierNamed(*Identifier.Qualifier(), Context.GetQueryData<FBuiltInQualifiers>()->Super))
		{
			// TODO: `(super:)`, which names the function being defined and is not analyzed as a qualifier (LSA:14329-14334,
			// 14781-14803): override links and bodies
			Lookup.Kind = EIdentifierLookupKind::Qualifier;
			return Lookup;
		}

		const FAnalyzedQualifier Analyzed = AnalyzeQualifier(Context, Scope, *Identifier.Qualifier(), LookupNameFunction);
		if (Analyzed.Kind != EIdentifierLookupKind::Scope)
		{
			Lookup.Kind = Analyzed.Kind;
			return Lookup;
		}

		if (Analyzed.Qualifier.IsUnspecified())
		{
			// The qualifier is an error: so is the identifier, and its name is not looked up (LSA:14347-14350)
			return Lookup;
		}

		Qualifier = Analyzed.Qualifier;
	}

	if (Identifier.Context())
	{
		return LookupMember(Context, Scope, Identifier, Qualifier, LookupNameFunction);
	}

	// The names AnalyzeIdentifier takes before any lookup
	// TODO: the others of them: the innate macros, `true`, `false` and `local` (LSA:14556-14661, 14753-14775)
	const uLang::CUTF8String Name(Identifier._Symbol.GetText());
	const FBuiltInQualifiers& BuiltIn = *Context.GetQueryData<FBuiltInQualifiers>();
	if (Name == BuiltIn.Self)
	{
		// As the `Self` case (LSA:14663-14699): an error, or the instance, which is no definition
		// TODO: ErrSemantic_Unsupported for a qualifier; ErrSemantic_UnexpectedIdentifier, "`Self` may only be used in an
		// instance scope."; ErrSemantic_Unimplemented in the type of an instance data member
		return Lookup;
	}
	if (Name == BuiltIn.Super)
	{
		return LookupSuper(Context, Scope, Qualifier);
	}

	// As ResolveDefinition with the qualifier, and FilterByPackageVisibility (LSA:14805-14815)
	return LookupNameFunction(Context, Scope, Name, Qualifier);
}
