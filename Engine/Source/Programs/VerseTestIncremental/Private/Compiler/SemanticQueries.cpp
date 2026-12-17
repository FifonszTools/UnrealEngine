// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/SemanticQueries.h"

#include "Compiler/FilterQueries.h"
#include "Compiler/ParseQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Misc/AssertionMacros.h"

#include "Templates/UnrealTemplate.h"

#include "Compiler/Legacy/CompilerPasses/CompilerTypes.h"
#include "Compiler/Legacy/SourceProject/PackageRole.h"
#include "Compiler/Legacy/SourceProject/SourceProject.h"
#include "Compiler/Legacy/SourceProject/VerseScope.h"
#include "Compiler/Legacy/SourceProject/VerseVersion.h"

// 1 - initial version
// 2 - gives the toolchain the build's dialect
// 3 - reads the build's settings from BuildSettingsQuery
static constexpr uint32 GSemanticBuildQueryVersion = 3;

static void RegisterSemanticQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&SemanticBuildQuery, "SemanticBuildQuery")
		.AddVersion(GSemanticBuildQueryVersion);
}
static const FQueryRegistrar GSemanticQueriesRegistrar(&RegisterSemanticQueries);

// The Legacy toolchain takes one Vst a file: a snippet with a copy of every node of Parsed.
// Temporary, until nothing here goes through the Legacy toolchain.
static VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Snippet> MakeWholeSnippet(const FParsedSnippet& Parsed)
{
	using namespace VerseLegacy::Verse::Vst;

	const TNodeRef<Snippet> Whole = TNodeRef<Snippet>::New(Parsed.Path.ToStringView());
	Whole->_SnippetVersion = Snippet::AlwaysValidVersion;
	for (const FParsedSnippetMember& Member : Parsed.Members)
	{
		// A copy, as the member belongs to its handle
		const TNodeRef<Snippet> Copy = Member.Member.Get()->Vst.Root->CloneNode().As<Snippet>();
		if (Parsed.bScript)
		{
			return Copy;
		}
		Whole->SetForm(Copy->GetForm());
		Node::TransferChildren(Copy, Whole);
	}
	return Whole;
}

/** Gives every source snippet its Vst from the parse and filter queries, and reports their glitches */
static void SetSnippetVsts(IQueryContext& Context, const VerseLegacy::CSourceProject& Project, const FBuildSettings& Settings, VerseLegacy::CDiagnostics& Diagnostics)
{
	const FVstFilterSettings FilterSettings{Settings.bTargetVerseVM, Settings.bUObjectLeniency, Settings.bQualifyIdentifiers};

	for (const VerseLegacy::CSourceProject::SPackage& Package : Project._Packages)
	{
		const VerseLegacy::CSourcePackage::SSettings& PackageSettings = Package._Package->GetSettings();
		if (PackageSettings._Role == VerseLegacy::ExternalPackageRole && Package._Package->_Digest.IsSet())
		{
			continue;
		}

		// As CToolchain::FillInVst works them out
		const FParseSettings ParseSettings{
			PackageSettings._VerseVersion.Get(VerseLegacy::Verse::Version::Default),
			PackageSettings.GetUploadedAtFNVersion(Settings.UploadedAtFNVersion)};
		const bool bFilter = PackageSettings._VerseScope != VerseLegacy::EVerseScope::PublicUser;

		Package._Package->_RootModule->VisitAll([&Context, &ParseSettings, &FilterSettings, &Diagnostics, bFilter](const VerseLegacy::CSourceModule& Module)
		{
			TArray<TQueryHandle<FParsedSnippet>> ParsedSnippets;
			ParsedSnippets.Reserve(Module._SourceSnippets.Num());
			for (const uLang::TSRef<VerseLegacy::ISourceSnippet>& SourceSnippet : Module._SourceSnippets)
			{
				const uLang::CUTF8String SnippetPath = SourceSnippet->GetPath();
				if (bFilter)
				{
					const TQueryHandle<FParsedSnippet> Parsed = Context.Execute(ParseSnippetQuery, Context.ReadFile(SnippetPath), SnippetPath, ParseSettings);
					ParsedSnippets.Add(Context.ExecuteAndDemand(FilterSnippetQuery, Parsed, FilterSettings));
				}
				else
				{
					ParsedSnippets.Add(Context.ExecuteAndDemand(ParseSnippetQuery, Context.ReadFile(SnippetPath), SnippetPath, ParseSettings));
				}
			}
			int32 SnippetIndex = 0;
			for (const uLang::TSRef<VerseLegacy::ISourceSnippet>& SourceSnippet : Module._SourceSnippets)
			{
				const FParsedSnippet* Snippet = ParsedSnippets[SnippetIndex++].Get();
				for (const FGlitchRecord& Glitch : Snippet->Glitches)
				{
					Diagnostics.AppendGlitch(MakeGlitch(Glitch));
				}

				SourceSnippet->SetVst(MakeWholeSnippet(*Snippet));
			}
			return true;
		});
	}
}

void SemanticBuildQuery(IQueryContext& Context, TOutputHandle<FSemanticRecord> OutHandle, uLang::CUTF8String ProjectPath)
{
	const FBuildSettings Settings = *Context.Execute(BuildSettingsQuery).Get();
	checkf(Settings.bTargetVerseVM, TEXT("Targeting the BPVM is unsupported. The query based compiler targets the Verse VM only."));

	check(GCurrentBuildHost != nullptr);

	FSemanticRecord Record;

	// Stop-gap until we reference VST queries directly
	const uLang::TSRef<VerseLegacy::CDiagnostics> ProjectDiagnostics = uLang::TSRef<VerseLegacy::CDiagnostics>::New();
	const uLang::TSPtr<VerseLegacy::CSourceFileProject> Project = MakeProject(Context, ProjectPath, *ProjectDiagnostics);
	if (!Project || ProjectDiagnostics->HasErrors())
	{
		OutHandle.Finalize(MoveTemp(Record));
		return;
	}

	// Vsts from the parse and filter queries
	const uLang::TSRef<VerseLegacy::CDiagnostics> Diagnostics = uLang::TSRef<VerseLegacy::CDiagnostics>::New();
	SetSnippetVsts(Context, *Project, Settings, *Diagnostics);

	// As CToolchain::BuildProject, nothing is compiled if a snippet has a syntax error
	if (Diagnostics->HasErrors())
	{
		for (const uLang::TSRef<VerseLegacy::SGlitch>& Glitch : Diagnostics->GetGlitches())
		{
			Record.Glitches.Add(MakeGlitchRecord(*Glitch));
		}
		OutHandle.Finalize(MoveTemp(Record));
		return;
	}

	VerseLegacy::SBuildParams Params;
	Params._bSemanticAnalysisOnly = true;
	Params._bGenerateDigests = false;
	Params._bGenerateCode = false;
	Params._LinkType = VerseLegacy::SBuildParams::ELinkParam::Skip;
	Params._TargetVM = Settings.bTargetVerseVM ? VerseLegacy::SBuildParams::EWhichVM::VerseVM : VerseLegacy::SBuildParams::EWhichVM::BPVM;
	Params._bUObjectLeniency = Settings.bUObjectLeniency;
	Params._bQualifyIdentifiers = Settings.bQualifyIdentifiers;
	Params._UploadedAtFNVersion = Settings.UploadedAtFNVersion;
	Params._Dialect = Settings.Dialect;

	// CProgramBuildManager::Build, with the toolchain told to use the Vsts set above
	VerseLegacy::SBuildContext BuildContext(Diagnostics);
	BuildContext._Params = Params;
	BuildContext.bCloneValidSnippetVsts = true;

	VerseLegacy::CProgramBuildManager& BuildManager = *GCurrentBuildHost->BuildManager;
	BuildManager.SetSourceProject(Project.AsRef());
	BuildManager.ResetSemanticProgram();
	const VerseLegacy::SBuildResults Results = BuildManager.BuildProject(*Project, BuildContext);

	Record.bSucceeded = !Results.HasFailure();
	for (const uLang::TSRef<VerseLegacy::SGlitch>& Glitch : Diagnostics->GetGlitches())
	{
		Record.Glitches.Add(MakeGlitchRecord(*Glitch));
	}

	OutHandle.Finalize(MoveTemp(Record));
}
