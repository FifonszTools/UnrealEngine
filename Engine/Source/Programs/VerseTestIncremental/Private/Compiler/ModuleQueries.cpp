// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ModuleQueries.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/AvailableQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/ScopeQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Misc/AssertionMacros.h"
#include "Templates/Tuple.h"
#include "Templates/UnrealTemplate.h"

#include "Compiler/Legacy/CompilerPasses/CompilerTypes.h"
#include "Compiler/Legacy/SourceProject/PackageRole.h"
#include "Compiler/Legacy/SourceProject/VerseScope.h"

#include "uLang/Common/Text/UTF8StringBuilder.h"

#include <cstring>

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - the modules a package's Verse path implies above its root, each with a part of the package; a module has its project
// 3 - the modules of the built-in definitions, each with the built-in part first, whatever the packages are; no module of a
//     package whose role gives a compat constraint root
// 4 - lists the packages that have modules
// 5 - no part of a public user's directory whose module has parts already, and none of what is under it
// 6 - the root part of a package compiled from its digest has its module
// 7 - a part says whether it is an explicit definition
// 8 - no module of a package whose Verse path is not valid
// 9 - a module says whether the order of its `module{..}` parts is known: the table has none
// 10 - a module has its root, and the modules of a package whose role gives a compat constraint root are under that root
static constexpr uint32 GProjectModulesQueryVersion = 10;

// 1 - initial version
// 2 - a module has its project
// 3 - the parts of the `module{..}` definitions of the module's name, each before the part of its package's directory
// 4 - the root part of a package compiled from its digest has its module
// 5 - the part of a `module{..}` definition has the handle of DefinitionQuery, an FDefinition
// 6 - the parts are in the order of CModule::_Parts: those of `module{..}` definitions after every other
// 7 - a part says whether it is an explicit definition
// 8 - reports a `module{..}` definition that gives no part, a second explicit definition of a public user's module, and
//     the first part whose `@available` is not the module's
// 9 - says whether the order of the parts of `module{..}` definitions is known
// 10 - keyed by the root the module is under
static constexpr uint32 GModulePartsQueryVersion = 10;

// 1 - initial version
static constexpr uint32 GBuiltInPackagesQueryVersion = 1;

// 1 - initial version
static constexpr uint32 GPackageDependenciesQueryVersion = 1;

// From the build context of the legacy compiler
static FBuiltInPackageNames MakeBuiltInPackageNames()
{
	FBuiltInPackageNames BuiltIn;
	for (const uLang::CUTF8String& Name : VerseLegacy::SBuildContext()._BuiltInPackageNames)
	{
		BuiltIn.Names.Add(Name);
	}
	return BuiltIn;
}

static void RegisterModuleQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&ProjectModulesQuery, "ProjectModulesQuery")
		.AddVersion(GProjectModulesQueryVersion)
		.AddData(MakeBuiltInModule());

	AddAvailableWords(Session.RegisterQuery(&ModulePartsQuery, "ModulePartsQuery")
			.AddVersion(GModulePartsQueryVersion));

	Session.RegisterQuery(&BuiltInPackagesQuery, "BuiltInPackagesQuery")
		.AddVersion(GBuiltInPackagesQueryVersion)
		.AddData(MakeBuiltInPackageNames());

	Session.RegisterQuery(&PackageDependenciesQuery, "PackageDependenciesQuery")
		.AddVersion(GPackageDependenciesQueryVersion)
		.AddData(MakeBuiltInPackageNames());
}
static const FQueryRegistrar GModuleQueriesRegistrar(&RegisterModuleQueries);


// Index of the first module that is not before the one of Root at Path, in the order of the table: by root, then by path
static int32 LowerBoundModule(TConstArrayView<FModuleParts> Modules, VerseLegacy::EPackageRole Root, const uLang::CUTF8String& Path)
{
	int32 Begin = 0;
	int32 End = Modules.Num();
	while (Begin < End)
	{
		const int32 Middle = (Begin + End) / 2;
		const FModuleParts& Module = Modules[Middle];
		if (Module.Root < Root || (Module.Root == Root && Module.Path < Path))
		{
			Begin = Middle + 1;
		}
		else
		{
			End = Middle;
		}
	}
	return Begin;
}

static const FModuleParts* FindModule(TConstArrayView<FModuleParts> Modules, VerseLegacy::EPackageRole Root, const uLang::CUTF8String& Path)
{
	const int32 Index = LowerBoundModule(Modules, Root, Path);
	return Modules.IsValidIndex(Index) && Modules[Index].Root == Root && Modules[Index].Path == Path ? &Modules[Index] : nullptr;
}

static FModuleParts& FindOrAddModule(TOffsetArray<FModuleParts>& Modules, VerseLegacy::EPackageRole Root, const uLang::CUTF8String& Path)
{
	const int32 Index = LowerBoundModule(Modules, Root, Path);
	if (!Modules.IsValidIndex(Index) || Modules[Index].Root != Root || !(Modules[Index].Path == Path))
	{
		Modules.InsertDefaulted(Index);
		Modules[Index].Root = Root;
		Modules[Index].Path = Path;
	}
	return Modules[Index];
}

static void AddSubmoduleName(TOffsetArray<FOffsetString>& Names, const uLang::CUTF8String& Name)
{
	int32 NameIndex = 0;
	while (NameIndex < Names.Num() && Names[NameIndex] < Name)
	{
		++NameIndex;
	}
	if (!Names.IsValidIndex(NameIndex) || !(Names[NameIndex] == Name))
	{
		Names.InsertDefaulted(NameIndex);
		Names[NameIndex] = Name;
	}
}

// As AnalyzeFileModule of the legacy compiler (LSA:4297-4372): the package's part of the module at Path, then of each directory
// module in it. The root module's part is of FindOrCreateModuleByPath, which has no test.
static void AddModuleTree(TOffsetArray<FModuleParts>& Modules, VerseLegacy::EPackageRole Root, const uLang::CUTF8String& Path, const TQueryHandle<FDesugaredPackage>& Package, const TQueryHandle<FDesugaredModule>& ModuleHandle)
{
	FindOrAddModule(Modules, Root, Path).Parts.Add(FModulePart{Package, ModuleHandle});

	const bool bPublicUser = Package.Get()->Settings.Get()->Settings._VerseScope == VerseLegacy::EVerseScope::PublicUser;
	for (const TQueryHandle<FDesugaredModule>& Submodule : ModuleHandle.Get()->Submodules)
	{
		const uLang::CUTF8String& Name = Submodule.Get()->Name;
		const uLang::CUTF8String SubmodulePath = GetSubmodulePath(Path, Name);

		// As Module->HasParts() && AstPackage._VerseScope == EVerseScope::PublicUser of the module the parent's logical scope has
		// of the name (LSA:4303-4311). The modules there are when a directory is come to are those of this table so far: every
		// directory is made before a snippet is analyzed (LSA:24626-24627).
		const FModuleParts* Existing = FindModule(Modules, Root, SubmodulePath);
		if (Existing != nullptr && Existing->Parts.Num() > 0 && bPublicUser)
		{
			// TODO: ErrSemantic_AmbiguousDefinition, "Duplicate explicit module definition" (LSA:4309), on the directory: the
			// glitches of a package, which no query lists yet.
			// The directory is an error: it gives no part, and nothing in it is analyzed.
			continue;
		}

		// ErrSemantic_AmbiguousDefinition of RequireUnambiguousDefinition(*Module, "file module") (LSA:4361) is
		// DefinitionConflictsQuery's: of the module's definition where the module's node is the directory, of the
		// `module{..}` definition that is the node elsewhere.

		// Found again each time, as the recursion below adds modules
		AddSubmoduleName(FindOrAddModule(Modules, Root, Path).Submodules, Name);
		AddModuleTree(Modules, Root, SubmodulePath, Package, Submodule);
	}
}

// As FindOrCreateModuleByPath of the legacy compiler: a module for each segment of the package's Verse path, each with a part of
// the package and a member of its name in the module before it, under Root (GetRootScope). The last one is the package's
// root module.
static void AddPackageModules(TOffsetArray<FModuleParts>& Modules, VerseLegacy::EPackageRole Root, const uLang::CUTF8String& VersePath, const TQueryHandle<FDesugaredPackage>& Package, const TQueryHandle<FDesugaredModule>& RootModule)
{
	const char* Begin = VersePath.AsCString();
	for (const char* Slash = *Begin != 0 ? std::strchr(Begin + 1, '/') : nullptr; Slash != nullptr; Slash = std::strchr(Slash + 1, '/'))
	{
		const char* NameBegin = Slash + 1;
		const char* NameEnd = std::strchr(NameBegin, '/');
		const uLang::CUTF8String Name = NameEnd != nullptr ? uLang::CUTF8String("%.*s", static_cast<int>(NameEnd - NameBegin), NameBegin) : uLang::CUTF8String(NameBegin);

		FModuleParts& Implied = FindOrAddModule(Modules, Root, uLang::CUTF8String("%.*s", static_cast<int>(Slash - Begin), Begin));
		Implied.Parts.Add(FModulePart{Package, TQueryHandle<FDesugaredModule>()});
		AddSubmoduleName(Implied.Submodules, Name);
	}

	AddModuleTree(Modules, Root, VersePath, Package, RootModule);
}

bool IsValidVersePath(const uLang::CUTF8String& Path)
{
	const char* Begin = Path.AsCString();
	if (*Begin != '/')
	{
		return false;
	}
	for (const char* Slash = Begin; Slash != nullptr; Slash = std::strchr(Slash + 1, '/'))
	{
		if (Slash[1] == '/' || Slash[1] == 0)
		{
			return false;
		}
	}
	return true;
}

// As MakeBuiltInModule of CSemanticProgram::PopulateCoreAPI (LegacySemanticProgram.cpp:818-833): the module at Path and each
// module above it, each with one part of the legacy compiler's own package. Called before any package adds a part.
static void AddBuiltInModules(TOffsetArray<FModuleParts>& Modules, const uLang::CUTF8String& Path)
{
	const char* Begin = Path.AsCString();
	for (const char* Slash = *Begin != 0 ? std::strchr(Begin + 1, '/') : nullptr;; Slash = std::strchr(Slash + 1, '/'))
	{
		FModuleParts& Module = FindOrAddModule(Modules, VerseLegacy::EPackageRole::Source, Slash != nullptr ? uLang::CUTF8String("%.*s", static_cast<int>(Slash - Begin), Begin) : Path);
		if (Module.Parts.Num() == 0)
		{
			// As CreatePart(ParentScope, true) of MakeBuiltInModule
			FModulePart& Part = Module.Parts.AddDefaulted_GetRef();
			Part.bExplicitDefinition = true;
		}
		if (Slash == nullptr)
		{
			break;
		}

		const char* NameBegin = Slash + 1;
		const char* NameEnd = std::strchr(NameBegin, '/');
		AddSubmoduleName(Module.Submodules, NameEnd != nullptr ? uLang::CUTF8String("%.*s", static_cast<int>(NameEnd - NameBegin), NameBegin) : uLang::CUTF8String(NameBegin));
	}
}

VerseLegacy::EPackageRole GetRootRole(VerseLegacy::EPackageRole Role)
{
	switch (Role)
	{
	case VerseLegacy::EPackageRole::GeneralCompatConstraint:
	case VerseLegacy::EPackageRole::PersistenceCompatConstraint:
	case VerseLegacy::EPackageRole::PersistenceSoftCompatConstraint:
		return Role;
	case VerseLegacy::EPackageRole::Source:
	case VerseLegacy::EPackageRole::External:
	default:
		return VerseLegacy::EPackageRole::Source;
	}
}

VerseLegacy::EPackageRole GetRootRole(const FDesugaredPackage& Package)
{
	return GetRootRole(Package.Settings.Get()->Settings._Role);
}


void ProjectModulesQuery(IQueryContext& Context, TOutputHandle<FProjectModules> OutHandle, TQueryHandle<FDesugaredProject> Project)
{
	FProjectModules Result;

	const FBuiltInModule& BuiltInModule = *Context.GetQueryData<FBuiltInModule>();
	AddBuiltInModules(Result.Modules, BuiltInModule.Path);
	AddBuiltInModules(Result.Modules, BuiltInModule.NativePath);

	for (const TQueryHandle<FCompilationUnit>& Unit : Project.Get()->CompilationUnits)
	{
		for (const FCompilationUnitPackage& UnitPackage : Unit.Get()->Packages)
		{
			const FDesugaredPackage* Package = UnitPackage.Package.Get();
			if (!IsValidVersePath(Package->Settings.Get()->Settings._VersePath))
			{
				// As AnalyzePackage (LSA:4222-4227): no root module, and nothing of the package is analyzed
				continue;
			}
			AddPackageModules(Result.Modules, GetRootRole(*Package), Package->Settings.Get()->Settings._VersePath, UnitPackage.Package, Package->RootModule);
			Result.Packages.Add(UnitPackage.Package);
		}
	}

	for (FModuleParts& Module : Result.Modules)
	{
		Module.Project = Project;
	}

	OutHandle.Finalize(MoveTemp(Result));
}

void BuiltInPackagesQuery(IQueryContext& Context, TOutputHandle<FPackageList> OutHandle, TQueryHandle<FDesugaredProject> Project)
{
	FPackageList Result;
	for (const uLang::CUTF8String& Name : Context.GetQueryData<FBuiltInPackageNames>()->Names)
	{
		// As CAstProject::FindPackageByName
		bool bFound = false;
		for (const TQueryHandle<FCompilationUnit>& Unit : Project.Get()->CompilationUnits)
		{
			for (const FCompilationUnitPackage& UnitPackage : Unit.Get()->Packages)
			{
				if (!bFound && UnitPackage.Package.Get()->Settings.Get()->Name == Name)
				{
					bFound = true;
					Result.Packages.Add(UnitPackage.Package);
				}
			}
		}
	}
	OutHandle.Finalize(MoveTemp(Result));
}

void PackageDependenciesQuery(IQueryContext& Context, TOutputHandle<FPackageList> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDesugaredPackage> Package)
{
	FPackageList Result;

	// As the desugarer of the legacy compiler makes _Dependencies of the dependency list (LegacyDesugarer.cpp:54-62)
	for (const TQueryHandle<FCompilationUnit>& Unit : Project.Get()->CompilationUnits)
	{
		for (const FCompilationUnitPackage& UnitPackage : Unit.Get()->Packages)
		{
			if (UnitPackage.Package == Package)
			{
				Result.Packages = UnitPackage.Dependencies;
			}
		}
	}

	// As AnalyzeCompilationUnit: "Make all packages implicitly dependent on the built-in packages"
	if (!Context.GetQueryData<FBuiltInPackageNames>()->Names.Contains(Package.Get()->Settings.Get()->Name))
	{
		for (const TQueryHandle<FDesugaredPackage>& BuiltInPackage : Context.Execute(BuiltInPackagesQuery, Project).Get()->Packages)
		{
			Result.Packages.AddUnique(BuiltInPackage);
		}
	}

	OutHandle.Finalize(MoveTemp(Result));
}

uLang::CUTF8String GetParentModulePath(const uLang::CUTF8String& Path)
{
	// TODO: a module whose name has a `/` (`operator'/' := module:`, an error in the legacy compiler) is split here and gets no part
	const char* Begin = Path.AsCString();
	const char* LastSlash = std::strrchr(Begin, '/');
	if (LastSlash == nullptr || LastSlash == Begin)
	{
		return uLang::CUTF8String();
	}
	return uLang::CUTF8String("%.*s", static_cast<int>(LastSlash - Begin), Begin);
}

uLang::CUTF8String GetSubmodulePath(const uLang::CUTF8String& ParentPath, const uLang::CUTF8String& Name)
{
	return uLang::CUTF8String("%s/%s", ParentPath.AsCString(), Name.AsCString());
}

bool IsDirectoryPart(const FModuleParts& Module, const FModulePart& Part)
{
	// The root part of a package has its directory, and is of FindOrCreateModuleByPath
	return !Part.Module.IsNullOrEmpty() && !(Module.Path == Part.Package.Get()->Settings.Get()->Settings._VersePath);
}

bool GetModuleNodePart(const FModuleParts& Module, const FModulePart*& OutPart)
{
	OutPart = nullptr;
	if (!Module.bDefinitionOrderKnown)
	{
		// TODO: the order the legacy compiler comes to the definitions in where a directory is before a snippet of the module
		// it is in (the Deferred_Module tasks, LSA:4368-4386)
		return false;
	}
	for (const FModulePart& Part : Module.Parts)
	{
		if (!Part.Definition.Identity.IsZero())
		{
			OutPart = &Part;
			if (Part.bExplicitDefinition)
			{
				break;
			}
		}
	}
	return true;
}

bool HasSubmoduleBeforeSnippet(const FDesugaredPackage& Package, const uLang::CUTF8String& Path)
{
	// From the package's root module, which is at its Verse path, down the directories named by the rest of Path
	const uLang::CUTF8String& PackagePath = Package.Settings.Get()->Settings._VersePath;
	const char* Rest = Path.AsCString() + PackagePath.ByteLen();
	if (Path.ByteLen() < PackagePath.ByteLen() || std::strncmp(Path.AsCString(), PackagePath.AsCString(), PackagePath.ByteLen()) != 0 || (*Rest != 0 && *Rest != '/'))
	{
		return false;
	}

	const FDesugaredModule* Module = Package.RootModule.Get();
	while (Module != nullptr)
	{
		for (const int32 Place : Module->SubmodulePlaces)
		{
			if (Place < Module->Snippets.Num())
			{
				return true;
			}
		}
		if (*Rest == 0)
		{
			break;
		}

		++Rest;
		const char* SegmentEnd = std::strchr(Rest, '/');
		const uLang::CUTF8String Name = SegmentEnd != nullptr ? uLang::CUTF8String("%.*s", static_cast<int>(SegmentEnd - Rest), Rest) : uLang::CUTF8String(Rest);
		Rest += Name.ByteLen();

		const TQueryHandle<FDesugaredModule>* Submodule = Module->Submodules.FindByPredicate([&Name](const TQueryHandle<FDesugaredModule>& Candidate) { return Candidate.Get()->Name == Name; });
		Module = Submodule != nullptr ? Submodule->Get() : nullptr;
	}
	return false;
}

// As what AnalyzeTypeDefinition and AnalyzeMacroCall_Module of the legacy compiler test of a `module` definition before they look
// for its module: false where they make an error of it. bOutHasAttributes: as bHasAttributes of AnalyzeMacroCall_Module.
static bool IsModuleDefinition(const FDefinition& Declaration, bool& bOutHasAttributes)
{
	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);
	const VerseInc::CExprDefinition& DefinitionNode = static_cast<const VerseInc::CExprDefinition&>(*Node);

	// With no `var` or parameters, the element is the identifier, or `live` of it
	const VerseInc::CExpressionBase* Element = DefinitionNode.Element().Get();
	if (Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Live)
	{
		Element = static_cast<const VerseInc::CExprLive&>(*Element).Operand().Get();
	}
	// A Module declaration has no `var`, context or value domain (AnalyzeTypeDefinition, LSA:22616-22623)
	check(!Declaration.bVar && Element->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && !DefinitionNode.ValueDomain());
	const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Element);
	check(!Identifier.Context());

	// A `module{..}` outside a module or snippet is an error: of a member of a class TypeMembersQuery reports it, of a local
	// the analysis of the body (AnalyzeTypeDefinition, LSA:22637-22641)
	if (!IsModuleOrSnippet(*Declaration.Scope.Get()))
	{
		return false;
	}

	// TODO: the glitches of MaybeAppendAttributesNotAllowedError (LSA:22434), which make no error of it
	const VerseInc::CExprMacroCall* MacroCall = GetTypeMacroCall(Declaration);
	check(MacroCall != nullptr);
	if (!VerseInc::ValidateMacroForm(*MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		return false;
	}

	bOutHasAttributes = Identifier._Attributes.Num() > 0 || DefinitionNode._Attributes.Num() > 0;
	return true;
}

// As AnalyzeMacroCall_Module of the legacy compiler (LSA:5117-5176): the part each `module{..}` definition of the name of the
// module at Path gives it, in the order the legacy compiler comes to them, which is that of the name's entry in the module
// they are written in: package by package, and of one the snippets of a module, each `module{..}` body in its place in the
// source, before those of the directories in it (the Deferred_Module tasks, LSA:4390-4399, 4451-4485)
static TArray<FModulePart> MakeDefinitionParts(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, VerseLegacy::EPackageRole Root, const uLang::CUTF8String& Path, FGlitchList& OutGlitches, bool& bOutOrderKnown)
{
	TArray<FModulePart> Parts;
	bOutOrderKnown = true;

	// The first module of a Verse path is in the program or a compat constraint root, where nothing is written
	const uLang::CUTF8String ParentPath = GetParentModulePath(Path);
	if (ParentPath.IsEmpty())
	{
		return Parts;
	}

	// As FindFirstDefinitionOfKind<CModule> in the logical scope the definition is written in: one module for the name there
	const uLang::CUTF8String Name(Path.AsCString() + ParentPath.ByteLen() + 1);
	const FModuleMember& Member = *Context.Execute(ModuleMemberQuery, Context.Execute(ModulePartsQuery, Project, Root, ParentPath), Name).Get();
	if (!Member.bModuleDefinition)
	{
		return Parts;
	}

	// As Module->GetAstNode()->_SemanticModule->IsExplicitDefinition() and that part's package: the module's node is its first
	// explicit `module{..}` definition (LSA:5186-5189). The part of a directory or of a Verse path is not explicit.
	bool bOtherExplicitDefinitionExists = false;
	bool bOtherPackageTreatsModulesAsImplicit = false;
	TArray<TPair<TQueryHandle<FDesugaredPackage>, TQueryHandle<FScope>>> WrittenIns;

	for (const TQueryHandle<FDefinition>& Definition : Member.Declarations)
	{
		const FDefinition& Declaration = *Definition.Get();
		bool bHasAttributes = false;
		if (Declaration.Kind != EDeclarationKind::Module || !IsModuleDefinition(Declaration, bHasAttributes))
		{
			continue;
		}

		const TQueryHandle<FDesugaredPackage>& Package = Declaration.Scope.Get()->Package;
		const VerseLegacy::CSourcePackage::SSettings& Settings = Package.Get()->Settings.Get()->Settings;

		// Definitions of one scope are in the order of its snippets and their source. Those of two scopes of a package are in
		// the order of the snippets and the directories of each module around.
		// TODO: that order where a submodule is before a snippet, which the order of the parts here is not
		const TQueryHandle<FScope> WrittenIn = Declaration.Scope.Get()->Kind == EScopeKind::Snippet ? Declaration.Scope.Get()->Parent : Declaration.Scope;
		for (const TPair<TQueryHandle<FDesugaredPackage>, TQueryHandle<FScope>>& Other : WrittenIns)
		{
			if (Other.Key == Package && !(Other.Value == WrittenIn) && HasSubmoduleBeforeSnippet(*Package.Get(), ParentPath))
			{
				bOutOrderKnown = false;
			}
		}
		WrittenIns.Emplace(Package, WrittenIn);
		const bool bPackageTreatsModulesAsImplicit = Settings._bTreatModulesAsImplicit;
		const bool bTreatAsImplicit = !bHasAttributes && bPackageTreatsModulesAsImplicit;

		// Two explicit definitions are partial definitions of one module only if either package treats its modules as implicit,
		// or this one is not a public user's
		if (bOtherExplicitDefinitionExists && Settings._VerseScope == VerseLegacy::EVerseScope::PublicUser
			&& !bPackageTreatsModulesAsImplicit && !bOtherPackageTreatsModulesAsImplicit)
		{
			// The definition is an error: it gives the module no part, and nothing in its body is analyzed. The text has the
			// module as GetQualifiedNameString says it.
			ReportGlitch(OutGlitches, *GetTypeMacroCall(Declaration), VerseLegacy::EDiagnostic::ErrSemantic_AmbiguousDefinition,
				uLang::CUTF8String("Duplicate explicit module definition (module has been previously defined as `(%s:)%s`).", ParentPath.AsCString(), Name.AsCString()));
			continue;
		}

		// ErrSemantic_AmbiguousDefinition of RequireUnambiguousDefinition(*Module, "module macro") (LSA:5319), "The module ..
		// is ambiguous with ..", is of DefinitionConflictsQuery: the module keeps its part and its members
		Parts.Add(FModulePart{Package, TQueryHandle<FDesugaredModule>(), Definition, !bTreatAsImplicit});

		if (!bOtherExplicitDefinitionExists)
		{
			bOtherExplicitDefinitionExists = !bTreatAsImplicit;
			bOtherPackageTreatsModulesAsImplicit = bPackageTreatsModulesAsImplicit;
		}
	}

	return Parts;
}

// As DeferredEnsureMultipartModulesHaveSameAvailableVersion (LSA:5308-5335): each part of the module has the version of
// the module's `@available`, or none where it has none
static void ReportModulePartVersions(IQueryContext& Context, TConstArrayView<FModulePart> Parts, FGlitchList& OutGlitches)
{
	// The module's attributes are those of its first explicit `module{..}` definition, and the check is queued by each
	// definition up to that one (AnalyzeMacroCall_Module, LSA:5207-5223)
	const FModulePart* First = nullptr;
	int32 NumChecks = 0;
	for (const FModulePart& Part : Parts)
	{
		if (!Part.Definition.Identity.IsZero())
		{
			++NumChecks;
			if (Part.bExplicitDefinition)
			{
				First = &Part;
				break;
			}
		}
	}
	const VerseInc::CExpressionBase* FirstNode = First != nullptr ? First->Definition.Get()->Node.Get() : nullptr;
	if (FirstNode == nullptr || FirstNode->GetNodeType() != VerseInc::EAstNodeType::Definition)
	{
		// The definitions before it have no attributes, and the module no version
		return;
	}
	const FAvailableVersion ModuleVersion = GetModuleDefinitionAvailableVersion(Context, static_cast<const VerseInc::CExprDefinition&>(*FirstNode), /*bWithName =*/true);

	bool bAfterFirst = false;
	for (const FModulePart& Part : Parts)
	{
		// A part of a directory, of a Verse path or of the built-in definitions has no version, and a definition before the
		// first explicit one no attributes. A definition after it has the version of the attributes of its definition, not
		// of its name (CModulePart::SetAvailableVersion, LSA:5240-5252, 5275-5285).
		FAvailableVersion PartVersion;
		if (&Part == First)
		{
			PartVersion = ModuleVersion;
			bAfterFirst = true;
		}
		else if (bAfterFirst && !Part.Definition.Identity.IsZero())
		{
			PartVersion = GetModuleDefinitionAvailableVersion(Context, static_cast<const VerseInc::CExprDefinition&>(*Part.Definition.Get()->Node.Get()), /*bWithName =*/false);
		}
		if (PartVersion.bHasVersion == ModuleVersion.bHasVersion && (!PartVersion.bHasVersion || PartVersion.Version == ModuleVersion.Version))
		{
			continue;
		}

		// The first part that differs alone, with the module's node: its first explicit definition
		const uLang::CUTF8String Message("Multi-part module `%s` has an @available attribute. All module parts must use the same version value.", First->Definition.Get()->Name.AsCString());
		for (int32 Check = 0; Check < NumChecks; ++Check)
		{
			ReportGlitch(OutGlitches, *GetTypeMacroCall(*First->Definition.Get()), VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, Message);
			if (!Part.Definition.Identity.IsZero())
			{
				ReportGlitch(OutGlitches, *GetTypeMacroCall(*Part.Definition.Get()), VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, Message);
			}
			// TODO: the glitch on the part of a directory: the glitches of a package, which no query lists yet
		}
		break;
	}
}

void ModulePartsQuery(IQueryContext& Context, TOutputHandle<FModuleParts> OutHandle, TQueryHandle<FDesugaredProject> Project, VerseLegacy::EPackageRole Root, uLang::CUTF8String Path)
{
	const FProjectModules& Table = *Context.Execute(ProjectModulesQuery, Project).Get();

	FModuleParts Result;
	if (const FModuleParts* Module = FindModule(Table.Modules, Root, Path))
	{
		Result = *Module;
	}
	else
	{
		Result.Project = Project;
		Result.Root = Root;
		Result.Path = Path;
	}

	// As CModule::CreatePart is called: the parts of the table are made of every package before a snippet is analyzed
	// (PopulateCoreAPI, then FindOrCreateModuleByPath and AnalyzeFileModule of each AnalyzePackage, LSA:4140-4147), the parts of
	// `module{..}` definitions as the snippets are analyzed after that (AnalyzeMacroCall_Module, LSA:5175)
	FGlitchList Glitches;
	bool bOrderKnown = true;
	Result.Parts.Append(MakeDefinitionParts(Context, Project, Root, Path, Glitches, bOrderKnown));
	Result.bDefinitionOrderKnown = bOrderKnown;
	if (bOrderKnown)
	{
		ReportModulePartVersions(Context, Result.Parts, Glitches);
	}
	else
	{
		// Which definition is the first is not known: nothing is reported of them
		Glitches = FGlitchList();
	}

	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}
