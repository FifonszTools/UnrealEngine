// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ModuleQueries.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/ScopeQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "Compiler/Legacy/CompilerPasses/CompilerTypes.h"
#include "Compiler/Legacy/SourceProject/PackageRole.h"
#include "Compiler/Legacy/SourceProject/VerseScope.h"

#include "uLang/Common/Text/UTF8StringBuilder.h"

#include <cstring>

// 1 - initial version
// 2 - the modules a package's Verse path implies above its root, each with a part of the package; a module has its project
// 3 - the modules of the built-in definitions, each with the built-in part first, whatever the packages are; no module of a
//     package whose role gives a compat constraint root
// 4 - lists the packages that have modules
// 5 - no part of a public user's directory whose module has parts already, and none of what is under it
// 6 - the root part of a package compiled from its digest has its module
// 7 - a part says whether it is an explicit definition
static constexpr uint32 GProjectModulesQueryVersion = 7;

// 1 - initial version
// 2 - a module has its project
// 3 - the parts of the `module{..}` definitions of the module's name, each before the part of its package's directory
// 4 - the root part of a package compiled from its digest has its module
// 5 - the part of a `module{..}` definition has the handle of DefinitionQuery, an FDefinition
// 6 - the parts are in the order of CModule::_Parts: those of `module{..}` definitions after every other
// 7 - a part says whether it is an explicit definition
static constexpr uint32 GModulePartsQueryVersion = 7;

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

	Session.RegisterQuery(&ModulePartsQuery, "ModulePartsQuery")
		.AddVersion(GModulePartsQueryVersion);

	Session.RegisterQuery(&BuiltInPackagesQuery, "BuiltInPackagesQuery")
		.AddVersion(GBuiltInPackagesQueryVersion)
		.AddData(MakeBuiltInPackageNames());

	Session.RegisterQuery(&PackageDependenciesQuery, "PackageDependenciesQuery")
		.AddVersion(GPackageDependenciesQueryVersion)
		.AddData(MakeBuiltInPackageNames());
}
static const FQueryRegistrar GModuleQueriesRegistrar(&RegisterModuleQueries);

// Index of the first element whose Member is not less than Value. Algo::LowerBound is ambiguous on uLang types.
template <typename TElement, typename TValue>
static int32 LowerBound(const TArray<TElement>& Elements, const TValue& Value, TValue TElement::* Member)
{
	int32 Begin = 0;
	int32 End = Elements.Num();
	while (Begin < End)
	{
		const int32 Middle = (Begin + End) / 2;
		if (Elements[Middle].*Member < Value)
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

static FModuleParts& FindOrAddModule(TArray<FModuleParts>& Modules, const uLang::CUTF8String& Path)
{
	const int32 Index = LowerBound(Modules, Path, &FModuleParts::Path);
	if (!Modules.IsValidIndex(Index) || !(Modules[Index].Path == Path))
	{
		Modules.InsertDefaulted(Index);
		Modules[Index].Path = Path;
	}
	return Modules[Index];
}

static void AddSubmoduleName(TArray<uLang::CUTF8String>& Names, const uLang::CUTF8String& Name)
{
	int32 NameIndex = 0;
	while (NameIndex < Names.Num() && Names[NameIndex] < Name)
	{
		++NameIndex;
	}
	if (!Names.IsValidIndex(NameIndex) || !(Names[NameIndex] == Name))
	{
		Names.Insert(Name, NameIndex);
	}
}

// As AnalyzeFileModule of the legacy compiler (LSA:4297-4372): the package's part of the module at Path, then of each directory
// module in it. The root module's part is of FindOrCreateModuleByPath, which has no test.
static void AddModuleTree(TArray<FModuleParts>& Modules, const uLang::CUTF8String& Path, const TQueryHandle<FDesugaredPackage>& Package, const TQueryHandle<FDesugaredModule>& ModuleHandle)
{
	FindOrAddModule(Modules, Path).Parts.Add(FModulePart{Package, ModuleHandle});

	const bool bPublicUser = Package.Get()->Settings.Get()->Settings._VerseScope == VerseLegacy::EVerseScope::PublicUser;
	for (const TQueryHandle<FDesugaredModule>& Submodule : ModuleHandle.Get()->Submodules)
	{
		const uLang::CUTF8String& Name = Submodule.Get()->Name;
		const uLang::CUTF8String SubmodulePath = GetSubmodulePath(Path, Name);

		// As Module->HasParts() && AstPackage._VerseScope == EVerseScope::PublicUser of the module the parent's logical scope has
		// of the name (LSA:4303-4311). The modules there are when a directory is come to are those of this table so far: every
		// directory is made before a snippet is analyzed (LSA:24626-24627).
		const int32 Index = LowerBound(Modules, SubmodulePath, &FModuleParts::Path);
		if (Modules.IsValidIndex(Index) && Modules[Index].Path == SubmodulePath && Modules[Index].Parts.Num() > 0 && bPublicUser)
		{
			// TODO: ErrSemantic_AmbiguousDefinition, "Duplicate explicit module definition" (LSA:4309).
			// The directory is an error: it gives no part, and nothing in it is analyzed.
			continue;
		}

		// TODO: ErrSemantic_AmbiguousDefinition of RequireUnambiguousDefinition(*Module, "file module") (LSA:4346): a directory named
		// as a module around it, which keeps its part

		// Found again each time, as the recursion below adds modules
		AddSubmoduleName(FindOrAddModule(Modules, Path).Submodules, Name);
		AddModuleTree(Modules, SubmodulePath, Package, Submodule);
	}
}

// As FindOrCreateModuleByPath of the legacy compiler: a module for each segment of the package's Verse path, each with a part of
// the package and a member of its name in the module before it. The last one is the package's root module.
// TODO: a path that is not valid (AnalyzePath)
static void AddPackageModules(TArray<FModuleParts>& Modules, const uLang::CUTF8String& VersePath, const TQueryHandle<FDesugaredPackage>& Package, const TQueryHandle<FDesugaredModule>& RootModule)
{
	const char* Begin = VersePath.AsCString();
	for (const char* Slash = *Begin != 0 ? std::strchr(Begin + 1, '/') : nullptr; Slash != nullptr; Slash = std::strchr(Slash + 1, '/'))
	{
		const char* NameBegin = Slash + 1;
		const char* NameEnd = std::strchr(NameBegin, '/');
		const uLang::CUTF8String Name = NameEnd != nullptr ? uLang::CUTF8String("%.*s", static_cast<int>(NameEnd - NameBegin), NameBegin) : uLang::CUTF8String(NameBegin);

		FModuleParts& Implied = FindOrAddModule(Modules, uLang::CUTF8String("%.*s", static_cast<int>(Slash - Begin), Begin));
		Implied.Parts.Add(FModulePart{Package, TQueryHandle<FDesugaredModule>()});
		AddSubmoduleName(Implied.Submodules, Name);
	}

	AddModuleTree(Modules, VersePath, Package, RootModule);
}

// As MakeBuiltInModule of CSemanticProgram::PopulateCoreAPI (LegacySemanticProgram.cpp:818-833): the module at Path and each
// module above it, each with one part of the legacy compiler's own package. Called before any package adds a part.
static void AddBuiltInModules(TArray<FModuleParts>& Modules, const uLang::CUTF8String& Path)
{
	const char* Begin = Path.AsCString();
	for (const char* Slash = *Begin != 0 ? std::strchr(Begin + 1, '/') : nullptr;; Slash = std::strchr(Slash + 1, '/'))
	{
		FModuleParts& Module = FindOrAddModule(Modules, Slash != nullptr ? uLang::CUTF8String("%.*s", static_cast<int>(Slash - Begin), Begin) : Path);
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

bool HasCompatConstraintRoot(const FDesugaredPackage& Package)
{
	return Package.Settings.Get()->Settings._Role == VerseLegacy::ConstraintPackageRole;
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
			if (HasCompatConstraintRoot(*Package))
			{
				// TODO: the modules of such a package are under its compat constraint root, apart from the program's
				// (GetRootScope, LSA:7336-7351): compat constraints
				continue;
			}
			AddPackageModules(Result.Modules, Package->Settings.Get()->Settings._VersePath, UnitPackage.Package, Package->RootModule);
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
	if (Declaration.bVar || Element->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		// TODO: ErrSemantic_LhsNotDefineable (AnalyzeTypeDefinition, LSA:22386-22392)
		return false;
	}
	const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Element);
	if (Identifier.Context() || DefinitionNode.ValueDomain())
	{
		// TODO: ErrSemantic_LhsNotDefineable (AnalyzeTypeDefinition, LSA:22386-22392)
		return false;
	}

	// TODO: ErrSemantic_Unimplemented, "Type definitions are not yet implemented outside of a module scope." and "Modules must be
	// defined at snippet or module scope." (LSA:22406-22410, 5132-5136)
	if (!IsModuleOrSnippet(*Declaration.Scope.Get()))
	{
		return false;
	}

	// TODO: the glitches of RequireNonReservedSymbol and MaybeAppendAttributesNotAllowedError (LSA:22402, 22434), which make no error of it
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
static TArray<FModulePart> MakeDefinitionParts(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const uLang::CUTF8String& Path)
{
	TArray<FModulePart> Parts;

	// The first module of a Verse path is in the program, where nothing is written
	const uLang::CUTF8String ParentPath = GetParentModulePath(Path);
	if (ParentPath.IsEmpty())
	{
		return Parts;
	}

	// As FindFirstDefinitionOfKind<CModule> in the logical scope the definition is written in: one module for the name there
	const uLang::CUTF8String Name(Path.AsCString() + ParentPath.ByteLen() + 1);
	const FModuleMember& Member = *Context.Execute(ModuleMemberQuery, Context.Execute(ModulePartsQuery, Project, ParentPath), Name).Get();
	if (!Member.bModuleDefinition)
	{
		return Parts;
	}

	// As Module->GetAstNode()->_SemanticModule->IsExplicitDefinition() and that part's package: the module's node is its first
	// explicit `module{..}` definition (LSA:5186-5189). The part of a directory or of a Verse path is not explicit.
	bool bOtherExplicitDefinitionExists = false;
	bool bOtherPackageTreatsModulesAsImplicit = false;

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
		const bool bPackageTreatsModulesAsImplicit = Settings._bTreatModulesAsImplicit;
		const bool bTreatAsImplicit = !bHasAttributes && bPackageTreatsModulesAsImplicit;

		// Two explicit definitions are partial definitions of one module only if either package treats its modules as implicit,
		// or this one is not a public user's
		if (bOtherExplicitDefinitionExists && Settings._VerseScope == VerseLegacy::EVerseScope::PublicUser
			&& !bPackageTreatsModulesAsImplicit && !bOtherPackageTreatsModulesAsImplicit)
		{
			// TODO: ErrSemantic_AmbiguousDefinition, "Duplicate explicit module definition" (LSA:5160): the glitches of a definition.
			// The definition is an error: it gives the module no part, and nothing in its body is analyzed.
			continue;
		}

		// TODO: ErrSemantic_AmbiguousDefinition of RequireUnambiguousDefinition(*Module, "module macro") (LSA:5304, 5013-5115), "The
		// module .. is ambiguous with ..": a module named as a module around it, which keeps its part and its members
		Parts.Add(FModulePart{Package, TQueryHandle<FDesugaredModule>(), Definition, !bTreatAsImplicit});

		if (!bOtherExplicitDefinitionExists)
		{
			bOtherExplicitDefinitionExists = !bTreatAsImplicit;
			bOtherPackageTreatsModulesAsImplicit = bPackageTreatsModulesAsImplicit;
		}
	}

	return Parts;
}

void ModulePartsQuery(IQueryContext& Context, TOutputHandle<FModuleParts> OutHandle, TQueryHandle<FDesugaredProject> Project, uLang::CUTF8String Path)
{
	const FProjectModules& Table = *Context.Execute(ProjectModulesQuery, Project).Get();

	FModuleParts Result;
	const int32 Index = LowerBound(Table.Modules, Path, &FModuleParts::Path);
	if (Table.Modules.IsValidIndex(Index) && Table.Modules[Index].Path == Path)
	{
		Result = Table.Modules[Index];
	}
	else
	{
		Result.Project = Project;
		Result.Path = Path;
	}

	// As CModule::CreatePart is called: the parts of the table are made of every package before a snippet is analyzed
	// (PopulateCoreAPI, then FindOrCreateModuleByPath and AnalyzeFileModule of each AnalyzePackage, LSA:4140-4147), the parts of
	// `module{..}` definitions as the snippets are analyzed after that (AnalyzeMacroCall_Module, LSA:5175)
	Result.Parts.Append(MakeDefinitionParts(Context, Project, Path));

	OutHandle.Finalize(MoveTemp(Result));
}
