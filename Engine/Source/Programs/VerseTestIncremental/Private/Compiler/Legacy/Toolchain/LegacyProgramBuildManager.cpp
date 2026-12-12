// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/Legacy/Toolchain/ProgramBuildManager.h"
#include "Compiler/Legacy/VerseLegacyPrelude.h"
#include "Compiler/Legacy/Toolchain/ModularFeatureManager.h"

namespace VerseLegacy
{

static TSRef<CSemanticProgram> MakeNewSemanticProgram()
{
    const auto NewSemanticProgram = TSRef<CSemanticProgram>::New();
    NewSemanticProgram->Initialize();
    NewSemanticProgram->PopulateCoreAPI();
    return NewSemanticProgram;
}

static SToolchainParams MakeToolchainParams(const SToolchainOverrides& ToolchainOverrides)
{
    SToolchainParams ToolchainParams;

    //
    // Pre-Parse Injections
    if (ToolchainOverrides.PreParseInjections.IsSet())
    {
        ToolchainParams.LayerInjections._PreParseInjections = *ToolchainOverrides.PreParseInjections;
    }
    else
    {
        ToolchainParams.LayerInjections._PreParseInjections = GetModularFeaturesOfType<IPreParseInjection>();
    }

    //
    // Parser
    if (ToolchainOverrides.Parser.IsSet())
    {
        if (ToolchainOverrides.Parser->IsValid())
        {
            ToolchainParams.Parser = ToolchainOverrides.Parser->AsRef();
        }
    }
    else
    {
        ToolchainParams.Parser = GetModularFeature<IParserPass>();
    }

    //
    // Post-Parse Injections
    if (ToolchainOverrides.PostParseInjections.IsSet())
    {
        ToolchainParams.LayerInjections._PostParseInjections = *ToolchainOverrides.PostParseInjections;
    }
    else
    {
        ToolchainParams.LayerInjections._PostParseInjections = GetModularFeaturesOfType<IPostParseInjection>();
    }

    //
    // Vst Filters
    if (ToolchainOverrides.PostVstFilters.IsSet())
    {
        ToolchainParams.PostVstFilters = *ToolchainOverrides.PostVstFilters;
    }
    else
    {
        ToolchainParams.PostVstFilters = GetModularFeaturesOfType<IPostVstFilter>();
    }

    //
    // Pre-SemanticAnalysis Injections
    if (ToolchainOverrides.PreSemAnalysisInjections.IsSet())
    {
        ToolchainParams.LayerInjections._PreSemAnalysisInjections = *ToolchainOverrides.PreSemAnalysisInjections;
    }
    else
    {
        ToolchainParams.LayerInjections._PreSemAnalysisInjections = GetModularFeaturesOfType<IPreSemAnalysisInjection>();
    }

    //
    // Semantic Analyzer
    if (ToolchainOverrides.SemanticAnalyzer.IsSet())
    {
        if (ToolchainOverrides.SemanticAnalyzer->IsValid())
        {
            ToolchainParams.SemanticAnalyzer = ToolchainOverrides.SemanticAnalyzer->AsRef();
        }
    }
    else
    {
        ToolchainParams.SemanticAnalyzer = GetModularFeature<ISemanticAnalyzerPass>();
    }

    //
    // Intra-SemanticAnalysis Injections
    if (ToolchainOverrides.IntraSemAnalysisInjections.IsSet())
    {
        ToolchainParams.LayerInjections._IntraSemAnalysisInjections = *ToolchainOverrides.IntraSemAnalysisInjections;
    }
    else
    {
        ToolchainParams.LayerInjections._IntraSemAnalysisInjections = GetModularFeaturesOfType<IIntraSemAnalysisInjection>();
    }

    //
    // Post-SemanticAnalysis Injections
    if (ToolchainOverrides.PostSemAnalysisInjections.IsSet())
    {
        ToolchainParams.LayerInjections._PostSemAnalysisInjections = *ToolchainOverrides.PostSemAnalysisInjections;
    }
    else
    {
        ToolchainParams.LayerInjections._PostSemAnalysisInjections = GetModularFeaturesOfType<IPostSemAnalysisInjection>();
    }

    //
    // AST Filters
    if (ToolchainOverrides.PostSemanticAnalysisFilters.IsSet())
    {
        ToolchainParams.PostSemanticAnalysisFilters = *ToolchainOverrides.PostSemanticAnalysisFilters;
    }
    else
    {
        ToolchainParams.PostSemanticAnalysisFilters = GetModularFeaturesOfType<IPostSemanticAnalysisFilter>();
    }

    //
    // IR Filters
    if (ToolchainOverrides.PostIrFilters.IsSet())
    {
        ToolchainParams.PostIrFilters = *ToolchainOverrides.PostIrFilters;
    }
    else
    {
        ToolchainParams.PostIrFilters = GetModularFeaturesOfType<IPostIrFilter>();
    }

    //
    // Pre-Translate Injections
    if (ToolchainOverrides.PreTranslateInjections.IsSet())
    {
        ToolchainParams.LayerInjections._PreTranslateInjections = *ToolchainOverrides.PreTranslateInjections;
    }
    else
    {
        ToolchainParams.LayerInjections._PreTranslateInjections = GetModularFeaturesOfType<IPreTranslateInjection>();
    }

    //
    // Pre-Link Injections
    if (ToolchainOverrides.PreLinkInjections.IsSet())
    {
        ToolchainParams.LayerInjections._PreLinkInjections = *ToolchainOverrides.PreLinkInjections;
    }
    else
    {
        ToolchainParams.LayerInjections._PreLinkInjections = GetModularFeaturesOfType<IPreLinkInjection>();
    }

    //
    // Post-Link Injections
    if (ToolchainOverrides.PostLinkInjections.IsSet())
    {
        ToolchainParams.LayerInjections._PostLinkInjections = *ToolchainOverrides.PostLinkInjections;
    }
    else
    {
        ToolchainParams.LayerInjections._PostLinkInjections = GetModularFeaturesOfType<IPostLinkInjection>();
    }

    //
    // Intermediate representation
    {
        ToolchainParams.IrGenerator = GetModularFeature<IIrGeneratorPass>();
    }

    //
    // Backend/Assembler
    if (ToolchainOverrides.Assembler.IsSet())
    {
        if (ToolchainOverrides.Assembler->IsValid())
        {
            ToolchainParams.Assembler = ToolchainOverrides.Assembler->AsRef();
        }
    }
    else
    {
        ToolchainParams.Assembler = GetModularFeature<IAssemblerPass>();
    }

    return ToolchainParams;
}

CProgramBuildManager::CProgramBuildManager(const SBuildManagerParams& Params)
    : _Toolchain(CreateToolchain(MakeToolchainParams(Params._ToolchainOverrides)))
    , _ProgramContext(Params._ExistingProgram.IsValid() ? Params._ExistingProgram.AsRef() : MakeNewSemanticProgram())
    , _SourceProject(TSRef<CSourceProject>::New("ProgramBuildManager"))
{
}

SBuildResults CProgramBuildManager::BuildProject(const CSourceProject& SourceProject, const SBuildContext& BuildContext)
{
    return _Toolchain->BuildProject(SourceProject, BuildContext, _ProgramContext);
}

ECompilerResult CProgramBuildManager::ParseSnippet(const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Snippet>& OutVst, const CUTF8StringView& TextViewSnippet, const SBuildContext& BuildContext)
{
    return _Toolchain->ParseSnippet(OutVst, TextViewSnippet, BuildContext);
}

ECompilerResult CProgramBuildManager::ParseSnippet(VerseLegacy::Verse::Vst::TNodePtr<VerseLegacy::Verse::Vst::Snippet>& OutVst, const CUTF8StringView& SnippetPath, const CUTF8StringView& TextViewSnippet, const SBuildContext& BuildContext)
{
    return _Toolchain->ParseSnippet(OutVst, SnippetPath, TextViewSnippet, BuildContext);
}

ECompilerResult CProgramBuildManager::SemanticAnalyzeVst(TOptional<TSRef<CSemanticProgram>>& OutProgram, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Project>& Vst, const SBuildContext& BuildContext)
{
    return _Toolchain->SemanticAnalyzeVst(OutProgram, Vst, BuildContext, _ProgramContext);
}

ECompilerResult CProgramBuildManager::IrGenerateProgram(const TSRef<CSemanticProgram>& Program, const SBuildContext& BuildContext)
{
    return _Toolchain->IrGenerateProgram(Program, BuildContext, _ProgramContext);
}

ECompilerResult CProgramBuildManager::AssembleProgram(const TSRef<CSemanticProgram>& Program, const SBuildContext& BuildContext)
{
    return _Toolchain->AssembleProgram(Program, BuildContext, _ProgramContext);
}

ELinkerResult CProgramBuildManager::Link(const SBuildContext& BuildContext)
{
    return _Toolchain->Link(BuildContext, _ProgramContext);
}

CProgramBuildManager::~CProgramBuildManager()
{
}

void CProgramBuildManager::SetSourceProject(const TSRef<CSourceProject>& Project)
{
    _SourceProject = Project;
}

void CProgramBuildManager::AddSourceSnippet(const TSRef<ISourceSnippet>& Snippet, const CUTF8StringView& PackageName, const CUTF8StringView& PackageVersePath)
{
    _SourceProject->AddSnippet(Snippet, PackageName, PackageVersePath);
}

void CProgramBuildManager::RemoveSourceSnippet(const TSRef<ISourceSnippet>& Snippet)
{
    _SourceProject->RemoveSnippet(Snippet);
}

const CSourceProject::SPackage& CProgramBuildManager::FindOrAddSourcePackage(const CUTF8StringView& PackageName, const CUTF8StringView& PackageVersePath)
{
    return _SourceProject->FindOrAddPackage(PackageName, PackageVersePath);
}

void CProgramBuildManager::ResetSemanticProgram()
{
    _ProgramContext = SProgramContext(MakeNewSemanticProgram());
}

void CProgramBuildManager::ReleaseCompilationArtifacts()
{
    // Not MakeNewSemanticProgram(): PopulateCoreAPI() would reallocate much of what this frees.
    _ProgramContext = SProgramContext(TSRef<CSemanticProgram>::New());

    // Only safe now that the AST holding references into these nodes is gone.
    _Toolchain->ResetProjectVst();

    // The snippets cache the project Vst's children, so they go with the project.
    _SourceProject = TSRef<CSourceProject>::New("ProgramBuildManager");

    _PackageUsage.Reset();
}

void CProgramBuildManager::EnablePackageUsage(bool bEnable)
{
    bEnablePackageUsage = bEnable;
}

void CProgramBuildManager::EnableVstReuse(bool bEnable)
{
    bEnableVstReuse = bEnable;
}

SBuildResults CProgramBuildManager::Build(const SBuildParams& Params, TSRef<CDiagnostics> Diagnostics)
{
    SBuildContext BuildContext(Diagnostics);
    BuildContext._Params = Params;
    BuildContext.bCloneValidSnippetVsts = bEnableVstReuse;
    if (bEnablePackageUsage)
    {
        BuildContext._PackageUsage.SetNew();
    }

    ResetSemanticProgram();

    //Jira SOL-1805, we may need to create a new source project here
    //_SourceProject = TSRef<CSourceProject>::New("ProgramBuildManager");
    SBuildResults Results = _Toolchain->BuildProject(*_SourceProject, BuildContext, _ProgramContext);

    _PackageUsage = Move(BuildContext._PackageUsage);
    return Results;
}
} // namespace uLang
