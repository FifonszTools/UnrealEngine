// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/DesugarQueries.h"

#include "Compiler/BuildQueries.h"

#include "Compiler/Ast/Desugarer.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Math/UnrealMathUtility.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/FilePathUtils.h"
#include "uLang/Common/Text/UTF8String.h"
#include "Compiler/Legacy/Diagnostics/Diagnostics.h"
#include "Compiler/Legacy/SourceProject/PackageRole.h"
#include "Compiler/Legacy/SourceProject/SourceProject.h"
#include "Compiler/Legacy/SourceProject/VerseScope.h"
#include "Compiler/Legacy/SourceProject/VerseVersion.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - the nodes of the Ast have ids
// 3 - a number literal has what the desugarer parses of it
// 4 - the Ast names a Vst node by its id, not its index
// 5 - each top-level member has a handle of its own, with its own name list
// 6 - runs DesugarMemberQuery on each top-level node
static constexpr uint32 GDesugarSnippetQueryVersion = 6;

// 1 - initial version
static constexpr uint32 GDesugarMemberQueryVersion = 1;

// 1 - initial version
// 2 - takes the module's own layout handle
// 3 - FDesugaredModule has the places of its submodules among its snippets: none of a directory
// 4 - FDesugaredModule has its file path, and the place of the macro that makes it in a test script
static constexpr uint32 GDesugarModuleQueryVersion = 4;

// 1 - initial version
// 2 - a package compiled from its digest has a root module whose one snippet is the digest
static constexpr uint32 GDesugarPackageQueryVersion = 2;

// 1 - initial version
// 2 - takes the build's dialect: in a BPVerse build every package is BPVerse
// 3 - reads the build's settings from BuildSettingsQuery
// 4 - reports the packages of one compilation unit that have different roles or allow native definitions
// 5 - the project has the build's current version
// 6 - the project has the limit of persistent `var`s, which no build sets
static constexpr uint32 GDesugarProjectQueryVersion = 6;

static void RegisterDesugarQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&DesugarMemberQuery, "DesugarMemberQuery")
		.AddVersion(GDesugarMemberQueryVersion);

	Session.RegisterQuery(&DesugarSnippetQuery, "DesugarSnippetQuery")
		.AddVersion(GDesugarSnippetQueryVersion);

	Session.RegisterQuery(&DesugarModuleQuery, "DesugarModuleQuery")
		.AddVersion(GDesugarModuleQueryVersion);

	Session.RegisterQuery(&DesugarPackageQuery, "DesugarPackageQuery")
		.AddVersion(GDesugarPackageQueryVersion);

	Session.RegisterQuery(&DesugarProjectQuery, "DesugarProjectQuery")
		.AddVersion(GDesugarProjectQueryVersion);
}
static const FQueryRegistrar GDesugarQueriesRegistrar(&RegisterDesugarQueries);

const VerseInc::CExpressionBase* SAstNodeRef::Get() const
{
	if (Member.IsNullOrEmpty())
	{
		return nullptr;
	}
	return Member.Get()->Ast.FindNode(Id);
}

SAstNodeRef MakeAstNodeRef(const SAstNodeRef& Ancestor, const VerseInc::CExpressionBase& Node)
{
	const VerseInc::SAstTree& Ast = Ancestor.Member.Get()->Ast;

	// What is under a node follows it in the tree's nodes
	int32 NodeIndex = Ast.FindNodeIndex(Ancestor.Id);
	check(NodeIndex != INDEX_NONE);
	while (NodeIndex < Ast.Nodes.Num() && Ast.Nodes[NodeIndex] != &Node)
	{
		++NodeIndex;
	}
	check(NodeIndex < Ast.Nodes.Num());
	return SAstNodeRef{Ancestor.Member, Ast.Ids[NodeIndex]};
}

void DesugarMemberQuery(IQueryContext& Context, TOutputHandle<FDesugaredMember> OutHandle, TQueryHandle<FParsedMember> Vst, FParseSettings Settings)
{
	// Made before the node is desugared, as the names in the Ast refer to it
	const TOutputHandle<VerseInc::CAstNameList> NamesHandle = Context.CreateHandle<VerseInc::CAstNameList>();

	VerseLegacy::CDiagnostics Diagnostics;
	VerseInc::SDesugarResult Result = VerseInc::DesugarSnippet(Vst.Get()->Vst, Vst, NamesHandle, Diagnostics, Settings.VerseVersion, Settings.UploadedAtFNVersion);
	check(Result.Members.Num() == 1);

	// The ids of the nodes are made with the names, so before the list is given away
	FDesugaredMember Member;
	Member.Ast = VerseInc::SAstTree(Result.Members[0], Result.Names);
	Member.Names = NamesHandle;
	NamesHandle.Finalize(MoveTemp(Result.Names));

	FDesugarGlitches Glitches;
	for (const uLang::TSRef<VerseLegacy::SGlitch>& Glitch : Diagnostics.GetGlitches())
	{
		Glitches.Glitches.Add(MakeGlitchRecord(*Glitch));
	}

	if (Glitches.Glitches.IsEmpty())
	{
		OutHandle.Finalize(MoveTemp(Member));
	}
	else
	{
		OutHandle.FinalizeWithMetadata(MoveTemp(Member), MoveTemp(Glitches));
	}
}

void DesugarSnippetQuery(IQueryContext& Context, TOutputHandle<FDesugaredSnippet> OutHandle, TQueryHandle<FParsedSnippet> Vst, FParseSettings Settings)
{
	const FParsedSnippet* Parsed = Vst.Get();

	FDesugaredSnippet Desugared;
	Desugared.Path = Parsed->Path;
	Desugared.Glitches = Parsed->Glitches;

	// As CToolchain::BuildProject, nothing is compiled after a syntax error.
	if (Parsed->HasErrors())
	{
		OutHandle.Finalize(MoveTemp(Desugared));
		return;
	}
	Desugared.bDesugared = true;

	if (!Parsed->bScript)
	{
		for (const FParsedSnippetMember& Member : Parsed->Members)
		{
			if (!Member.bComment)
			{
				Desugared.Members.Add(Context.Execute(DesugarMemberQuery, Member.Member, Settings));
			}
		}
		OutHandle.Finalize(MoveTemp(Desugared));
		return;
	}

	// A script snippet is one member of the Vst and several of the Ast
	const TQueryHandle<FParsedMember> Script = Parsed->Members[0].Member;
	const TOutputHandle<VerseInc::CAstNameList> NamesHandle = Context.CreateHandle<VerseInc::CAstNameList>();

	VerseLegacy::CDiagnostics Diagnostics;
	VerseInc::SDesugarResult Result = VerseInc::DesugarSnippet(Script.Get()->Vst, Script, NamesHandle, Diagnostics, Settings.VerseVersion, Settings.UploadedAtFNVersion);

	for (const uLang::TSRef<VerseLegacy::SGlitch>& Glitch : Diagnostics.GetGlitches())
	{
		Desugared.Glitches.Add(MakeGlitchRecord(*Glitch));
	}

	// The ids of a member's nodes are made with the names, so before the list is given away
	TArray<FDesugaredMember> Members;
	for (const uLang::TSRef<VerseInc::CExpressionBase>& Node : Result.Members)
	{
		FDesugaredMember& Member = Members.AddDefaulted_GetRef();
		Member.Ast = VerseInc::SAstTree(Node, Result.Names);
		Member.Names = NamesHandle;
	}
	NamesHandle.Finalize(MoveTemp(Result.Names));

	for (FDesugaredMember& Member : Members)
	{
		const TOutputHandle<FDesugaredMember> MemberHandle = Context.CreateHandle<FDesugaredMember>();
		MemberHandle.Finalize(MoveTemp(Member));
		Desugared.Members.Add(MemberHandle);
	}

	OutHandle.Finalize(MoveTemp(Desugared));
}

// As DesugarModule of the legacy desugarer
void DesugarModuleQuery(IQueryContext& Context, TOutputHandle<FDesugaredModule> OutHandle, TQueryHandle<FModuleLayout> Layout, FParseSettings ParseSettings, bool bFilter, FVstFilterSettings FilterSettings)
{
	const FModuleLayout* ModuleLayout = Layout.Get();

	FDesugaredModule Module;
	Module.Name = ModuleLayout->Name;
	Module.bLegacyPublic = ModuleLayout->FilePath.ToStringView().EndsWith(".vmodule");
	Module.FilePath = ModuleLayout->FilePath;

	for (const uLang::CUTF8String& SnippetPath : ModuleLayout->SnippetPaths)
	{
		TQueryHandle<FParsedSnippet> Parsed = Context.Execute(ParseSnippetQuery, Context.ReadFile(SnippetPath), SnippetPath, ParseSettings);
		if (bFilter)
		{
			Parsed = Context.Execute(FilterSnippetQuery, Parsed, FilterSettings);
		}
		Module.Snippets.Add(Context.Execute(DesugarSnippetQuery, Parsed, ParseSettings));
	}

	for (const TQueryHandle<FModuleLayout>& Submodule : ModuleLayout->Submodules)
	{
		Module.Submodules.Add(Context.Execute(DesugarModuleQuery, Submodule, ParseSettings, bFilter, FilterSettings));
	}

	OutHandle.Finalize(MoveTemp(Module));
}

// As the test of CToolchain::FillInVst (LegacyToolchain.cpp:369)
bool IsCompiledFromDigest(const FPackageSettings& Settings, const FPackageModules& Modules)
{
	return Settings.Settings._Role == VerseLegacy::ExternalPackageRole && !Modules.DigestPath.IsEmpty();
}

// As DesugarPackage of the legacy desugarer, and the part of CToolchain::FillInVst that chooses a package's snippets
void DesugarPackageQuery(IQueryContext& Context, TOutputHandle<FDesugaredPackage> OutHandle, TQueryHandle<FPackageSettings> Settings, TQueryHandle<FPackageFiles> Files, TQueryHandle<FPackageDialect> Dialect, uint32 UploadedAtFNVersion, FVstFilterSettings FilterSettings)
{
	const FPackageModules* Modules = Context.Execute(PackageModulesQuery, Settings, Files, UploadedAtFNVersion).Get();

	const FPackageSettings* Package = Settings.Get();
	const VerseLegacy::CSourcePackage::SSettings& PackageSettings = Package->Settings;

	FDesugaredPackage Desugared;
	Desugared.Settings = Settings;
	Desugared.Dialect = Dialect;
	SetPackageVersions(Desugared, PackageSettings, UploadedAtFNVersion);
	Desugared.Glitches = Modules->Glitches;

	if (Desugared.EffectiveVerseVersion < VerseLegacy::Verse::Version::Minimum
		|| Desugared.EffectiveVerseVersion > VerseLegacy::Verse::Version::Maximum)
	{
		VerseLegacy::CDiagnostics Diagnostics;
		Diagnostics.AppendGlitch({VerseLegacy::EDiagnostic::ErrSystem_InvalidVerseVersion,
			uLang::CUTF8String("Invalid Verse version for package %s: %u", Package->Name.AsCString(), Desugared.EffectiveVerseVersion)});
		for (const uLang::TSRef<VerseLegacy::SGlitch>& Glitch : Diagnostics.GetGlitches())
		{
			Desugared.Glitches.Add(MakeGlitchRecord(*Glitch));
		}
	}

	const FParseSettings ParseSettings{Desugared.EffectiveVerseVersion, Desugared.UploadedAtFNVersion};
	const bool bFilter = PackageSettings._VerseScope != VerseLegacy::EVerseScope::PublicUser;

	TQueryHandle<FModuleLayout> RootModule = Modules->RootModule;
	if (IsCompiledFromDigest(*Package, *Modules))
	{
		// As ProcessSnippet of the digest with the package's node as its parent (LegacyToolchain.cpp:369-377): the digest is the
		// one snippet of the package, where a snippet of its root module is, and no source file is read
		FModuleLayout DigestLayout;
		DigestLayout.SnippetPaths.Add(Modules->DigestPath);
		const TOutputHandle<FModuleLayout> DigestLayoutHandle = Context.CreateHandle<FModuleLayout>();
		DigestLayoutHandle.Finalize(MoveTemp(DigestLayout));
		RootModule = DigestLayoutHandle;
	}
	Desugared.RootModule = Context.Execute(DesugarModuleQuery, RootModule, ParseSettings, bFilter, FilterSettings);

	OutHandle.Finalize(MoveTemp(Desugared));
}

void SetPackageVersions(FDesugaredPackage& Package, const VerseLegacy::CSourcePackage::SSettings& Settings, uint32 DefaultUploadedAtFNVersion)
{
	Package.EffectiveVerseVersion = Settings._VerseVersion.Get(VerseLegacy::Verse::Version::Default);
	Package.UploadedAtFNVersion = Settings.GetUploadedAtFNVersion(DefaultUploadedAtFNVersion);
}

// As the first half of DesugarProject of the legacy desugarer
TArray<TArray<int32>> ResolvePackageDependencies(TArray<FCompilationUnitPackage>& Packages, TConstArrayView<TQueryHandle<FDesugaredPackage>> EarlierPackages,
	TConstArrayView<uLang::STextRange> Whences, TOffsetArray<FGlitchRecord>& OutGlitches)
{
	const auto HasName = [](const TQueryHandle<FDesugaredPackage>& Package, const uLang::CUTF8String& Name) { return Package.Get()->Settings.Get()->Name == Name; };

	TArray<TArray<int32>> Dependencies;
	Dependencies.SetNum(Packages.Num());
	for (int32 Index = 0; Index < Packages.Num(); ++Index)
	{
		const FPackageSettings& PackageSettings = *Packages[Index].Package.Get()->Settings.Get();
		for (const uLang::CUTF8String& DependencyName : PackageSettings.Settings._DependencyPackages)
		{
			const TQueryHandle<FDesugaredPackage>* EarlierPackage = EarlierPackages.FindByPredicate([&](const TQueryHandle<FDesugaredPackage>& Package) { return HasName(Package, DependencyName); });
			const int32 DependencyIndex = Packages.IndexOfByPredicate([&](const FCompilationUnitPackage& Package) { return HasName(Package.Package, DependencyName); });
			if (EarlierPackage != nullptr)
			{
				Packages[Index].Dependencies.Add(*EarlierPackage);
			}
			else if (DependencyIndex != INDEX_NONE)
			{
				Dependencies[Index].Add(DependencyIndex);
				Packages[Index].Dependencies.Add(Packages[DependencyIndex].Package);
			}
			else if (PackageSettings.Settings._Role != VerseLegacy::ConstraintPackageRole)
			{
				// On the package's node, which has no path
				OutGlitches.Add(MakeGlitchRecord(VerseLegacy::SGlitch(
					VerseLegacy::SGlitchResult(VerseLegacy::EDiagnostic::ErrSemantic_UnknownPackageDependency,
						uLang::CUTF8String("Package `%s` specifies dependency `%s` which does not exist.", *PackageSettings.Name, *DependencyName)),
					VerseLegacy::SGlitchLocus(uLang::CUTF8String(), Whences.IsEmpty() ? uLang::STextRange() : Whences[Index]))));
			}
		}
	}
	return Dependencies;
}

// As the second half of DesugarProject of the legacy desugarer
TArray<TQueryHandle<FCompilationUnit>> MakeCompilationUnits(IQueryContext& Context, TArray<FCompilationUnitPackage>&& Packages, const TArray<TArray<int32>>& Dependencies,
	TConstArrayView<uLang::STextRange> Whences, TOffsetArray<FGlitchRecord>& OutGlitches)
{
	// One per package, for Tarjan's algorithm
	struct FPackageVertex
	{
		FCompilationUnitPackage Package;
		int32 DepthIndex = INDEX_NONE;
		int32 LowLink = INDEX_NONE;
		bool bOnStack = false;
	};
	TArray<FPackageVertex> Vertices;
	for (FCompilationUnitPackage& Package : Packages)
	{
		Vertices.AddDefaulted_GetRef().Package = MoveTemp(Package);
	}

	// Tarjan's algorithm: each strongly connected component is a compilation unit.
	// It searches depth first, so a unit is made after the units it depends on.
	TArray<TQueryHandle<FCompilationUnit>> Units;
	TArray<int32> Stack;
	int32 CurrentDepthIndex = 0;
	auto StrongConnect = [&Context, &Units, &Vertices, &Dependencies, &Stack, &CurrentDepthIndex, &Whences, &OutGlitches](int32 V, const auto& StrongConnectRef) -> void
	{
		{
			FPackageVertex& Vertex = Vertices[V];
			Vertex.DepthIndex = Vertex.LowLink = CurrentDepthIndex++;
			Stack.Push(V);
			Vertex.bOnStack = true;
		}

		for (int32 W : Dependencies[V])
		{
			if (Vertices[W].DepthIndex == INDEX_NONE)
			{
				StrongConnectRef(W, StrongConnectRef);
				Vertices[V].LowLink = FMath::Min(Vertices[V].LowLink, Vertices[W].LowLink);
			}
			else if (Vertices[W].bOnStack)
			{
				// W is in the current component. Its depth index and not its low link, as in the original paper.
				Vertices[V].LowLink = FMath::Min(Vertices[V].LowLink, Vertices[W].DepthIndex);
			}
		}

		// V is the root of a component: the stack down to V is that component
		if (Vertices[V].LowLink == Vertices[V].DepthIndex)
		{
			FCompilationUnit Unit;
			const int32 First = Stack.Last();
			int32 W;
			do
			{
				W = Stack.Pop();
				Vertices[W].bOnStack = false;
				Unit.Packages.Add(MoveTemp(Vertices[W].Package));
			} while (W != V);

			// As AnalyzeCompilationUnit (LSA:4186-4214): each package of the unit against its first, on the first's node
			const uLang::STextRange Whence = Whences.IsEmpty() ? uLang::STextRange() : Whences[First];
			const FPackageSettings& FirstSettings = *Unit.Packages[0].Package.Get()->Settings.Get();
			for (int32 Index = 1; Index < Unit.Packages.Num(); ++Index)
			{
				const FPackageSettings& Settings = *Unit.Packages[Index].Package.Get()->Settings.Get();
				if (Settings.Settings._Role != FirstSettings.Settings._Role)
				{
					OutGlitches.Add(MakeGlitchRecord(VerseLegacy::SGlitch(
						VerseLegacy::SGlitchResult(VerseLegacy::EDiagnostic::ErrSemantic_PackageRoleMismatch,
							uLang::CUTF8String("The packages `%s` and `%s` mutually depend on each other but have different package roles (%s and %s).",
								*FirstSettings.Name, *Settings.Name, VerseLegacy::ToString(FirstSettings.Settings._Role), VerseLegacy::ToString(Settings.Settings._Role))),
						VerseLegacy::SGlitchLocus(uLang::CUTF8String(), Whence))));
				}
				// As CAstPackage::_bAllowNative (LegacyDesugarer.cpp:169)
				if (FirstSettings.Settings._VniDestDir.IsSet() || Settings.Settings._VniDestDir.IsSet())
				{
					OutGlitches.Add(MakeGlitchRecord(VerseLegacy::SGlitch(
						VerseLegacy::SGlitchResult(VerseLegacy::EDiagnostic::ErrSemantic_NativePackageDependencyCycle,
							uLang::CUTF8String("VNI packages must not participate in dependency cycles (the packages `%s` and `%s` mutually depend on each other).",
								*FirstSettings.Name, *Settings.Name)),
						VerseLegacy::SGlitchLocus(uLang::CUTF8String(), Whence))));
				}
			}

			const TOutputHandle<FCompilationUnit> UnitHandle = Context.CreateHandle<FCompilationUnit>();
			UnitHandle.Finalize(MoveTemp(Unit));
			Units.Add(UnitHandle);
		}
	};
	for (int32 Index = 0; Index < Vertices.Num(); ++Index)
	{
		if (Vertices[Index].DepthIndex == INDEX_NONE)
		{
			StrongConnect(Index, StrongConnect);
		}
	}
	return Units;
}

// As DesugarProject of the legacy desugarer
void DesugarProjectQuery(IQueryContext& Context, TOutputHandle<FDesugaredProject> OutHandle, uLang::CUTF8String ProjectPath)
{
	const FBuildSettings Settings = *Context.Execute(BuildSettingsQuery).Get();
	const uint32 UploadedAtFNVersion = Settings.UploadedAtFNVersion;
	const VerseLegacy::EVerseDialect BuildDialect = Settings.Dialect;
	const FVstFilterSettings FilterSettings{Settings.bTargetVerseVM, Settings.bUObjectLeniency, Settings.bQualifyIdentifiers};

	const FProjectLayout* Layout = Context.Execute(ProjectLayoutQuery, ProjectPath).Get();

	FDesugaredProject Project;
	Project.CurrentFNVersion = Settings.CurrentFNVersion;
	Project.Name = uLang::FilePathUtils::GetNameFromFileOrDir(ProjectPath);
	Project.Glitches = Layout->Glitches;

	// As CSourceProject::ComputePackageDialects, a BPVerse build overrides the dialect of every package.
	TQueryHandle<FPackageDialect> BuildDialectHandle;
	if (BuildDialect == VerseLegacy::EVerseDialect::BPVerse)
	{
		const TOutputHandle<FPackageDialect> Handle = Context.CreateHandle<FPackageDialect>();
		Handle.Finalize(FPackageDialect{BuildDialect});
		BuildDialectHandle = Handle;
	}

	TArray<FCompilationUnitPackage> Packages;
	for (const FProjectPackage& Package : Layout->Packages)
	{
		const TQueryHandle<FPackageDialect>& Dialect = BuildDialect == VerseLegacy::EVerseDialect::BPVerse ? BuildDialectHandle : Package.Dialect;
		Packages.AddDefaulted_GetRef().Package = Context.Execute(DesugarPackageQuery, Package.Settings, Package.Files, Dialect, UploadedAtFNVersion, FilterSettings);
	}

	const TArray<TArray<int32>> Dependencies = ResolvePackageDependencies(Packages, {}, {}, Project.Glitches);
	Project.CompilationUnits = MakeCompilationUnits(Context, MoveTemp(Packages), Dependencies, {}, Project.Glitches);

	OutHandle.Finalize(MoveTemp(Project));
}
