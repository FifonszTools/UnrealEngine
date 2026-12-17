// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ScopeQueries.h"

#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/UsingQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Templates/UnrealTemplate.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - the key of a snippet has the package and module path of its part, and no parent; only the program has the project
// 3 - the part of a `module{..}` definition, keyed by the definition and the scope it is written in
// 4 - the scope of a function, keyed by its definition
// 5 - what a scope uses is a handle of UsingScopesQuery; a snippet has its snippet; a scope as a place in it sees it
// 6 - the scope of a class and of an enumeration, keyed by its definition
// 7 - the scope of a union, keyed by its definition
// 8 - the scope of the union of a parametric type is in its function's
// 9 - a compat constraint root; the part of a package whose role gives one has its module under that root, and the root
//     above the first module of its Verse path
static constexpr uint32 GScopeQueryVersion = 9;

// 1 - initial version
// 2 - a compat constraint root uses the Verse module, as the program
static constexpr uint32 GUsingScopesQueryVersion = 2;

// As CSemanticProgram::PopulateCoreAPI of the legacy compiler, which has the program use the Verse module
static FRootUsing MakeRootUsing()
{
	FRootUsing RootUsing;
	RootUsing.ModulePaths.Add(MakeBuiltInModule().Path);
	return RootUsing;
}

static void RegisterScopeQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&ScopeQuery, "ScopeQuery")
		.AddVersion(GScopeQueryVersion);

	Session.RegisterQuery(&UsingScopesQuery, "UsingScopesQuery")
		.AddVersion(GUsingScopesQueryVersion)
		.AddData(MakeRootUsing());
}
static const FQueryRegistrar GScopeQueriesRegistrar(&RegisterScopeQueries);

FScopeKey MakeProgramScopeKey(const TQueryHandle<FDesugaredProject>& Project)
{
	FScopeKey Key;
	Key.Kind = EScopeKind::Program;
	Key.Project = Project;
	return Key;
}

FScopeKey MakeCompatConstraintRootScopeKey(const TQueryHandle<FDesugaredProject>& Project, VerseLegacy::EPackageRole Role)
{
	FScopeKey Key;
	Key.Kind = EScopeKind::CompatConstraintRoot;
	Key.Project = Project;
	Key.Root = Role;
	return Key;
}

FScopeKey MakeRootScopeKey(const TQueryHandle<FDesugaredProject>& Project, VerseLegacy::EPackageRole Root)
{
	return Root == VerseLegacy::EPackageRole::Source ? MakeProgramScopeKey(Project) : MakeCompatConstraintRootScopeKey(Project, Root);
}

FScopeKey MakeModulePartScopeKey(const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDesugaredPackage>& Package, const uLang::CUTF8String& ModulePath)
{
	FScopeKey Key;
	Key.Kind = EScopeKind::ModulePart;
	Key.Project = Project;
	Key.Package = Package;
	Key.ModulePath = ModulePath;
	return Key;
}

FScopeKey MakeSnippetScopeKey(const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDesugaredPackage>& Package, const uLang::CUTF8String& ModulePath, const TQueryHandle<FDesugaredSnippet>& Snippet)
{
	FScopeKey Key = MakeModulePartScopeKey(Project, Package, ModulePath);
	Key.Kind = EScopeKind::Snippet;
	Key.Snippet = Snippet;
	return Key;
}

FScopeKey MakeModuleDefinitionScopeKey(const SAstNodeRef& Definition, const TQueryHandle<FScope>& Parent)
{
	FScopeKey Key;
	Key.Kind = EScopeKind::ModulePart;
	Key.Definition = Definition;
	Key.Parent = Parent;
	return Key;
}

FScopeKey MakeFunctionScopeKey(const TQueryHandle<FDefinition>& Function)
{
	FScopeKey Key;
	Key.Kind = EScopeKind::Function;
	Key.Function = Function;
	return Key;
}

FScopeKey MakeClassScopeKey(const TQueryHandle<FDefinition>& Definition)
{
	FScopeKey Key;
	Key.Kind = EScopeKind::Class;
	Key.Type = Definition;
	return Key;
}

FScopeKey MakeEnumerationScopeKey(const TQueryHandle<FDefinition>& Definition)
{
	FScopeKey Key;
	Key.Kind = EScopeKind::Enumeration;
	Key.Type = Definition;
	return Key;
}

FScopeKey MakeUnionScopeKey(const TQueryHandle<FDefinition>& Definition)
{
	FScopeKey Key;
	Key.Kind = EScopeKind::Union;
	Key.Type = Definition;
	return Key;
}

FScopeKey MakeScopeSeenFromKey(const TQueryHandle<FScope>& Scope, const SAstNodeRef& Place)
{
	FScopeKey Key;
	Key.Scope = Scope;
	Key.Place = Place;
	return Key;
}

void ScopeQuery(IQueryContext& Context, TOutputHandle<FScope> OutHandle, FScopeKey Key)
{
	if (!Key.Scope.Identity.IsZero())
	{
		// The scope with what it uses when the legacy compiler comes to the place (LSA:7790-7855)
		FScope Scope = *Key.Scope.Get();
		check(!Scope.UsingScopes.Identity.IsZero());
		Scope.UsingScopes = Context.Execute(UsingScopesQuery, Key);
		if (!Scope.Definition.Member.Identity.IsZero())
		{
			// The `module{..}` definition is the member of the scope around it that the place is in
			Scope.Parent = Context.Execute(ScopeQuery, MakeScopeSeenFromKey(Scope.Parent, Scope.Definition));
		}
		OutHandle.Finalize(MoveTemp(Scope));
		return;
	}

	FScope Scope;
	Scope.Kind = Key.Kind;

	switch (Key.Kind)
	{
	case EScopeKind::Program:
	{
		Scope.Project = Key.Project;
		Scope.UsingScopes = Context.Execute(UsingScopesQuery, Key);
		break;
	}
	case EScopeKind::CompatConstraintRoot:
	{
		// As CCompatConstraintRoot, which uses the Verse module as the program does (PopulateCoreAPI)
		Scope.Project = Key.Project;
		Scope.Root = Key.Root;
		Scope.UsingScopes = Context.Execute(UsingScopesQuery, Key);
		break;
	}
	case EScopeKind::ModulePart:
	{
		if (!Key.Parent.Identity.IsZero())
		{
			// As CreatePart and SetAstPackage of AnalyzeMacroCall_Module (LSA:5175-5176): in the scope the definition is written
			// in, with that scope's package
			Scope.Parent = Key.Parent;
			Scope.Package = Key.Parent.Get()->Package;
			Scope.Definition = Key.Definition;

			// The module of the definition's name in the logical scope it is written in (LSA:5148, 5168)
			const FModuleParts& EnclosingModule = *GetLogicalScope(Key.Parent).Get()->Module.Get();
			const uLang::CUTF8String& Name = Context.Execute(DefinitionQuery, Key.Definition, TLazyQueryHandle<FScope>(Key.Parent), EDefinitionSite::Member).Get()->Name;
			Scope.Module = Context.Execute(ModulePartsQuery, EnclosingModule.Project, EnclosingModule.Root, GetSubmodulePath(EnclosingModule.Path, Name));

			// As AddUsingScope of AnalyzeMacroCall_Using (LSA:7855), for each `using` in the body
			Scope.UsingScopes = Context.Execute(UsingScopesQuery, Key);
			break;
		}

		// As CreatePart and SetAstPackage of FindOrCreateModuleByPath and AnalyzeFileModule
		Scope.Package = Key.Package;

		// The module at the path under the root of the package's role (GetRootScope, LSA:7435-7451)
		const VerseLegacy::EPackageRole Root = GetRootRole(*Key.Package.Get());
		Scope.Module = Context.Execute(ModulePartsQuery, Key.Project, Root, Key.ModulePath);

		// The package's part of the module this one is in, and the root scope for the first segment of the path
		const uLang::CUTF8String ParentPath = GetParentModulePath(Key.ModulePath);
		if (ParentPath.IsFilled())
		{
			Scope.Parent = Context.Execute(ScopeQuery, MakeModulePartScopeKey(Key.Project, Key.Package, ParentPath));
		}
		else
		{
			Scope.Parent = Context.Execute(ScopeQuery, MakeRootScopeKey(Key.Project, Root));
		}
		break;
	}
	case EScopeKind::Snippet:
	{
		// As GetOrCreateSnippet of AnalyzeSnippet: in the package's part of the snippet's directory
		Scope.Parent = Context.Execute(ScopeQuery, MakeModulePartScopeKey(Key.Project, Key.Package, Key.ModulePath));

		// As CScope::GetPackage: that of the first part from the snippet outwards
		Scope.Package = Key.Package;

		// As AddUsingScope of AnalyzeMacroCall_Using (LSA:7855), for each `using` among the snippet's top-level members
		Scope.Snippet = Key.Snippet;
		Scope.UsingScopes = Context.Execute(UsingScopesQuery, Key);
		break;
	}
	case EScopeKind::Function:
	{
		// As CreateFunction of AnalyzeFunctionDefinition (LSA:9737): in the scope the function is written in, whose package is
		// what CScope::GetPackage finds
		// TODO: the scope of a `type{..}` is between its function and the scope it is in (CreateNestedTypeScope, LSA:8069): it has
		// the function, `_`, and the data of `type{X:t where ..}`. It comes with body scopes.
		Scope.Function = Key.Function;
		Scope.Parent = Key.Function.Get()->Scope;
		Scope.Package = Scope.Parent.Get()->Package;
		break;
	}
	case EScopeKind::Class:
	{
		// As CreateClass of AnalyzeMacroCall_Class (LSA:5453): in the scope the macro is analyzed in, which for the body of a
		// function, a parametric type, is the function (LSA:10193)
		Scope.Type = Key.Type;
		const FDefinition& Definition = *Key.Type.Get();
		Scope.Parent = Definition.Kind == EDeclarationKind::Function ? Context.Execute(ScopeQuery, MakeFunctionScopeKey(Key.Type)) : Definition.Scope;
		Scope.Package = Scope.Parent.Get()->Package;
		break;
	}
	case EScopeKind::Enumeration:
	{
		// As CreateEnumeration of AnalyzeMacroCall_Enum (LSA:6860)
		Scope.Type = Key.Type;
		Scope.Parent = Key.Type.Get()->Scope;
		Scope.Package = Scope.Parent.Get()->Package;
		break;
	}
	case EScopeKind::Union:
	{
		// As CreateUnion of AnalyzeMacroCall_Union (LSA:7114): in the scope the macro is analyzed in, which for the body of a
		// function, a parametric type, is the function (LSA:7096-7105)
		Scope.Type = Key.Type;
		const FDefinition& Definition = *Key.Type.Get();
		Scope.Parent = Definition.Kind == EDeclarationKind::Function ? Context.Execute(ScopeQuery, MakeFunctionScopeKey(Key.Type)) : Definition.Scope;
		Scope.Package = Scope.Parent.Get()->Package;
		break;
	}
	default:
		checkNoEntry();
		break;
	}

	OutHandle.Finalize(MoveTemp(Scope));
}

void UsingScopesQuery(IQueryContext& Context, TOutputHandle<FUsingScopes> OutHandle, FScopeKey Key)
{
	FUsingScopes Result;

	const bool bSeenFromPlace = !Key.Scope.Identity.IsZero();
	if (!bSeenFromPlace && (Key.Kind == EScopeKind::Program || Key.Kind == EScopeKind::CompatConstraintRoot))
	{
		// As AddUsingScope(_VerseModule) of CSemanticProgram::PopulateCoreAPI, of the program and of each compat constraint
		// root: the program's module
		for (const uLang::CUTF8String& Path : Context.GetQueryData<FRootUsing>()->ModulePaths)
		{
			Result.Modules.Add(Context.Execute(ModulePartsQuery, Key.Project, VerseLegacy::EPackageRole::Source, Path));
		}
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	// The scope with every `using`, which is the scope its members are made with
	const TQueryHandle<FScope> ScopeHandle = bSeenFromPlace ? Key.Scope : Context.Execute(ScopeQuery, Key);
	const FScope& Scope = *ScopeHandle.Get();

	TQueryHandle<FSnippetDeclarations> Declarations;
	if (Scope.Kind == EScopeKind::Snippet)
	{
		Declarations = Context.Execute(SnippetDeclarationsQuery, Scope.Snippet, TLazyQueryHandle<FScope>(ScopeHandle));
	}
	else
	{
		check(!Scope.Definition.Member.Identity.IsZero());
		Declarations = Context.Execute(ModuleBodyDeclarationsQuery, Context.Execute(DefinitionQuery, Scope.Definition, TLazyQueryHandle<FScope>(Scope.Parent), EDefinitionSite::Member));
	}

	// The member the place is, null with no place
	TQueryHandle<FDefinition> Place;
	if (bSeenFromPlace)
	{
		Place = Context.Execute(DefinitionQuery, Key.Place, TLazyQueryHandle<FScope>(ScopeHandle), EDefinitionSite::Member);
	}

	// As the Deferred_ModuleReferences tasks of AnalyzeMacroCall_Using, which run in the order of the source (LSA:7790): each
	// resolves its operand in the scope as the tasks before it left it, then adds its module (AddUsingScope, Scope.h: each once)
	for (const TQueryHandle<FDefinition>& Declaration : Declarations.Get()->Declarations)
	{
		if (Declaration == Place)
		{
			break;
		}
		if (Declaration.Get()->Kind != EDeclarationKind::Using)
		{
			continue;
		}

		const SAstNodeRef& Using = Declaration.Get()->Node;
		const FModuleReference& Used = *Context.Execute(UsingQuery, Context.Execute(ScopeQuery, MakeScopeSeenFromKey(ScopeHandle, Using)), Using).Get();
		if (Used.Kind == EModuleReferenceKind::Module)
		{
			Result.Modules.AddUnique(Used.Module);
		}
		else if (Used.Kind == EModuleReferenceKind::NotHandled)
		{
			Result.bNotHandled = true;
		}
	}

	OutHandle.Finalize(MoveTemp(Result));
}

bool IsLogicalScope(const FScope& Scope)
{
	return Scope.Kind == EScopeKind::Program || Scope.Kind == EScopeKind::CompatConstraintRoot || Scope.Kind == EScopeKind::ModulePart
		|| Scope.Kind == EScopeKind::Function || Scope.Kind == EScopeKind::Class || Scope.Kind == EScopeKind::Enumeration || Scope.Kind == EScopeKind::Union;
}

bool IsRootScope(const FScope& Scope)
{
	return Scope.Kind == EScopeKind::Program || Scope.Kind == EScopeKind::CompatConstraintRoot;
}

bool IsModuleOrSnippet(const FScope& Scope)
{
	return Scope.Kind == EScopeKind::ModulePart || Scope.Kind == EScopeKind::Snippet;
}

TQueryHandle<FScope> GetLogicalScope(const TQueryHandle<FScope>& Scope)
{
	TQueryHandle<FScope> LogicalScope = Scope;
	while (!IsLogicalScope(*LogicalScope.Get()))
	{
		LogicalScope = LogicalScope.Get()->Parent;
	}
	return LogicalScope;
}

TQueryHandle<FDesugaredProject> GetProject(const TQueryHandle<FScope>& Scope)
{
	TQueryHandle<FScope> Program = Scope;
	while (!Program.Get()->Parent.Identity.IsZero())
	{
		Program = Program.Get()->Parent;
	}
	check(IsRootScope(*Program.Get()));
	return Program.Get()->Project;
}


VerseLegacy::EPackageRole GetRootRole(const FScope& Scope)
{
	return Scope.Package.Identity.IsZero() ? Scope.Root : GetRootRole(*Scope.Package.Get());
}

uint32 GetUploadedAtFNVersion(const FScope& Scope)
{
	return Scope.Package.Get()->UploadedAtFNVersion;
}
