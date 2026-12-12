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
static constexpr uint32 GDesugarModuleQueryVersion = 2;

// 1 - initial version
// 2 - a package compiled from its digest has a root module whose one snippet is the digest
static constexpr uint32 GDesugarPackageQueryVersion = 2;

// 1 - initial version
// 2 - takes the build's dialect: in a BPVerse build every package is BPVerse
// 3 - reads the build's settings from BuildSettingsQuery
static constexpr uint32 GDesugarProjectQueryVersion = 3;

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
	Desugared.EffectiveVerseVersion = PackageSettings._VerseVersion.Get(VerseLegacy::Verse::Version::Default);
	Desugared.UploadedAtFNVersion = PackageSettings.GetUploadedAtFNVersion(UploadedAtFNVersion);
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

// As DesugarProject of the legacy desugarer
void DesugarProjectQuery(IQueryContext& Context, TOutputHandle<FDesugaredProject> OutHandle, uLang::CUTF8String ProjectPath)
{
	const FBuildSettings Settings = *Context.Execute(BuildSettingsQuery).Get();
	const uint32 UploadedAtFNVersion = Settings.UploadedAtFNVersion;
	const VerseLegacy::EVerseDialect BuildDialect = Settings.Dialect;
	const FVstFilterSettings FilterSettings{Settings.bTargetVerseVM, Settings.bUObjectLeniency, Settings.bQualifyIdentifiers};

	const FProjectLayout* Layout = Context.Execute(ProjectLayoutQuery, ProjectPath).Get();

	FDesugaredProject Project;
	Project.Name = uLang::FilePathUtils::GetNameFromFileOrDir(ProjectPath);
	Project.Glitches = Layout->Glitches;

	// One per package, for Tarjan's algorithm
	struct FPackageVertex
	{
		const FPackageSettings* Settings = nullptr;
		FCompilationUnitPackage Package;
		TArray<int32> Dependencies; // Indices of the vertices this package depends on
		int32 DepthIndex = INDEX_NONE;
		int32 LowLink = INDEX_NONE;
		bool bOnStack = false;
	};
	TArray<FPackageVertex> Vertices;

	// As CSourceProject::ComputePackageDialects, a BPVerse build overrides the dialect of every package.
	TQueryHandle<FPackageDialect> BuildDialectHandle;
	if (BuildDialect == VerseLegacy::EVerseDialect::BPVerse)
	{
		const TOutputHandle<FPackageDialect> Handle = Context.CreateHandle<FPackageDialect>();
		Handle.Finalize(FPackageDialect{BuildDialect});
		BuildDialectHandle = Handle;
	}

	for (const FProjectPackage& Package : Layout->Packages)
	{
		FPackageVertex& Vertex = Vertices.AddDefaulted_GetRef();
		Vertex.Settings = Package.Settings.Get();
		const TQueryHandle<FPackageDialect>& Dialect = BuildDialect == VerseLegacy::EVerseDialect::BPVerse ? BuildDialectHandle : Package.Dialect;
		Vertex.Package.Package = Context.Execute(DesugarPackageQuery, Package.Settings, Package.Files, Dialect, UploadedAtFNVersion, FilterSettings);
	}

	VerseLegacy::CDiagnostics Diagnostics;
	for (FPackageVertex& Vertex : Vertices)
	{
		for (const uLang::CUTF8String& DependencyName : Vertex.Settings->Settings._DependencyPackages)
		{
			const int32 DependencyIndex = Vertices.IndexOfByPredicate([&DependencyName](const FPackageVertex& Dependency) { return Dependency.Settings->Name == DependencyName; });
			if (DependencyIndex != INDEX_NONE)
			{
				Vertex.Dependencies.Add(DependencyIndex);
				Vertex.Package.Dependencies.Add(Vertices[DependencyIndex].Package.Package);
			}
			else if (Vertex.Settings->Settings._Role != VerseLegacy::ConstraintPackageRole)
			{
				Diagnostics.AppendGlitch({VerseLegacy::EDiagnostic::ErrSemantic_UnknownPackageDependency,
					uLang::CUTF8String("Package `%s` specifies dependency `%s` which does not exist.", *Vertex.Settings->Name, *DependencyName)});
			}
		}
	}
	for (const uLang::TSRef<VerseLegacy::SGlitch>& Glitch : Diagnostics.GetGlitches())
	{
		Project.Glitches.Add(MakeGlitchRecord(*Glitch));
	}

	// Tarjan's algorithm: each strongly connected component is a compilation unit.
	// It searches depth first, so a unit is made after the units it depends on.
	TArray<int32> Stack;
	int32 CurrentDepthIndex = 0;
	auto StrongConnect = [&Context, &Project, &Vertices, &Stack, &CurrentDepthIndex](int32 V, const auto& StrongConnectRef) -> void
	{
		{
			FPackageVertex& Vertex = Vertices[V];
			Vertex.DepthIndex = Vertex.LowLink = CurrentDepthIndex++;
			Stack.Push(V);
			Vertex.bOnStack = true;
		}

		for (int32 W : Vertices[V].Dependencies)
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
			int32 W;
			do
			{
				W = Stack.Pop();
				Vertices[W].bOnStack = false;
				Unit.Packages.Add(MoveTemp(Vertices[W].Package));
			} while (W != V);

			// TODO: packages of one unit that do not have one role are ErrSemantic_PackageRoleMismatch, as a package compiled from its
			// digest and a source package that depend on each other (AnalyzeCompilationUnit, LSA:4171-4187)

			const TOutputHandle<FCompilationUnit> UnitHandle = Context.CreateHandle<FCompilationUnit>();
			UnitHandle.Finalize(MoveTemp(Unit));
			Project.CompilationUnits.Add(UnitHandle);
		}
	};
	for (int32 Index = 0; Index < Vertices.Num(); ++Index)
	{
		if (Vertices[Index].DepthIndex == INDEX_NONE)
		{
			StrongConnect(Index, StrongConnect);
		}
	}

	OutHandle.Finalize(MoveTemp(Project));
}
