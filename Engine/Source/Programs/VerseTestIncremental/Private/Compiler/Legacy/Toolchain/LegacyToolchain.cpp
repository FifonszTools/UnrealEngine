// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/Legacy/Toolchain/Toolchain.h"
#include "Compiler/Legacy/VerseLegacyPrelude.h"
#include "Math/FloatStateSaveRestore.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Compiler/Legacy/VerseIterationScope.h"
#include "uLang/Common/Common.h"
#include "uLang/Common/Algo/Cases.h"
#include "Compiler/Legacy/Toolchain/ModularFeatureManager.h"
#include "Compiler/Legacy/Semantics/SemanticProgram.h"
#include "Compiler/Legacy/Semantics/Expression.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/Legacy/SourceProject/VerseVersion.h"
#include "Compiler/Legacy/VerseLocalizationGen.h"
#include "Compiler/Legacy/Syntax/VstPrint.h"
#include "Compiler/Legacy/Syntax/vsyntax_types.h" // HACK_VMSWITCH
#include "Compiler/Legacy/Semantics/QualifierUtils.h"

namespace VerseLegacy
{

namespace Private_ToolchainImpl
{
    template<class InjectionType, typename... ArgsType>
    bool InvokeApiInjections(const TSRefArray<InjectionType>& ToolchainInjections, const TSRefArray<InjectionType>& BuildInjections, const SBuildContext& BuildContext, ArgsType&&... Args)
    {
        bool bHalt = false;
        for (const TSRef<InjectionType>& Injection : ToolchainInjections)
        {
            bHalt = Injection->Ingest(uLang::ForwardArg<ArgsType>(Args)..., BuildContext);
            if (bHalt)
            {
                break;
            }
        }
        for (const TSRef<InjectionType>& Injection : BuildInjections)
        {
            bHalt = Injection->Ingest(uLang::ForwardArg<ArgsType>(Args)..., BuildContext);
            if (bHalt)
            {
                break;
            }
        }
        return bHalt;
    }

    // Same as InvokeApiInjections, but once the build has errors only injections that opt in with RunsWithErrors() run.
    bool InvokeIntraSemAnalysisInjections(const TSRefArray<IIntraSemAnalysisInjection>& ToolchainInjections, const TSRefArray<IIntraSemAnalysisInjection>& BuildInjections, const SBuildContext& BuildContext, const SIntraSemInjectArgs& Args, const SProgramContext& ProgramContext)
    {
        const bool bHasErrors = BuildContext._Diagnostics->HasErrors();
        bool bHalt = false;
        for (const TSRef<IIntraSemAnalysisInjection>& Injection : ToolchainInjections)
        {
            if (bHasErrors && !Injection->RunsWithErrors())
            {
                continue;
            }
            bHalt = Injection->Ingest(Args, ProgramContext, BuildContext);
            if (bHalt)
            {
                break;
            }
        }
        for (const TSRef<IIntraSemAnalysisInjection>& Injection : BuildInjections)
        {
            if (bHasErrors && !Injection->RunsWithErrors())
            {
                continue;
            }
            bHalt = Injection->Ingest(Args, ProgramContext, BuildContext);
            if (bHalt)
            {
                break;
            }
        }
        return bHalt;
    }

    template<class InjectionType, class PassType, typename... ArgsType>
    ECompilerResult RunCompilerPrePass(TOptional<TSRef<PassType>> Pass, const TSRefArray<InjectionType>& ToolchainInjections, const TSRefArray<InjectionType>& BuildInjections, const SBuildContext& BuildContext, ArgsType&&... Args)
    {
        ECompilerResult Result = ECompilerResult::Compile_NoOp;
        if (InvokeApiInjections(ToolchainInjections, BuildInjections, BuildContext, uLang::ForwardArg<ArgsType>(Args)...))
        {
            Result = ECompilerResult::Compile_SkippedByInjection;
        }
        else if (!Pass.IsSet())
        {
            Result = ECompilerResult::Compile_SkippedByEmptyPass;
        }

        return Result;
    }

    // HACK_VMSWITCH - remove this once VerseVM is fully brought up and auto qualification can handle vmodule.
    void HackVerseVMFilterInternal(const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& Vst, const SBuildContext& BuildContext)
    {
        using namespace VerseLegacy::Verse::Vst;

        // A filtered macro is removed, or replaced by any number of the expressions in its clause, so only filter the
        // macros in a list of expressions. Elsewhere, e.g. the operand of `w/verse_vm_only{}`, the parent needs exactly
        // one child, and the macro is left to be reported as an unknown identifier.
        const bool bIsExpressionList =
            Vst->IsA<Project>() || Vst->IsA<Package>() || Vst->IsA<Module>() || Vst->IsA<Snippet>()
            || Vst->IsA<Clause>() || Vst->IsA<Parens>() || Vst->IsA<Commas>();

        for (int32_t TopLevelChildIndex = 0; TopLevelChildIndex < Vst->GetChildCount(); ++TopLevelChildIndex)
        {
            TNodeRef<Node> TopLevelNode = Vst->GetChildren()[TopLevelChildIndex];

            HackVerseVMFilterInternal(TopLevelNode, BuildContext);

            if (bIsExpressionList && TopLevelNode->IsA<Macro>())
            {
                Macro& MacroNode = TopLevelNode->As<Macro>();

                if (const Identifier* MacroIdentifier = MacroNode.GetName()->AsNullable<Identifier>())
                {
                    const CUTF8String& MacroName = MacroIdentifier->GetSourceText();

                    const bool bBPOnly = (MacroName == "bp_vm_only" || MacroName == "verse_vm_todo");
                    const bool bVMOnly = (MacroName == "verse_vm_only");
                    const bool bULExclude = (MacroName == "strict_only");
                    const bool bULOnly = (MacroName == "lenient_only");
                    const bool bAQExclude = (MacroName == "auto_qualify_todo");
                    if (bBPOnly || bVMOnly || bULExclude || bULOnly || bAQExclude)
                    {
                        if (MacroNode.GetChildCount() != 2)
                        {
                            BuildContext._Diagnostics->AppendGlitch(
                                SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                    CUTF8String("'%s' macro must have exactly 1 clause.", *MacroName)),
                                SGlitchLocus(&MacroNode));
                            continue;
                        }
                        if (MacroNode.GetClause(0)->GetTag<VerseLegacy::vsyntax::res_t>() != VerseLegacy::vsyntax::res_none)
                        {
                            BuildContext._Diagnostics->AppendGlitch(
                                SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                    CUTF8String("'%s' macro clause must not be preceded by a keyword.", *MacroName)),
                                SGlitchLocus(MacroNode.GetClause(0)));
                            continue;
                        }

                        TopLevelNode->RemoveFromParent(TopLevelChildIndex--);

                        auto ShouldInclude = [&] {
                            if (MacroNode.GetClause(0)->GetChildCount() == 0)
                            {
                                return false;
                            }

                            if (bBPOnly && BuildContext._Params._TargetVM != SBuildParams::EWhichVM::BPVM)
                            {
                                return false;
                            }
                            if (bVMOnly && BuildContext._Params._TargetVM != SBuildParams::EWhichVM::VerseVM)
                            {
                                return false;
                            }

                            if (bULExclude && BuildContext._Params._bUObjectLeniency)
                            {
                                return false;
                            }
                            if (bULOnly && !BuildContext._Params._bUObjectLeniency)
                            {
                                return false;
                            }

                            if (bAQExclude && BuildContext._Params._bQualifyIdentifiers)
                            {
                                return false;
                            }

                            return true;
                        };

                        if (ShouldInclude())
                        {
                            // Hoist remaining children of this macro up to the top level
                            NodeArray ClauseChildren = MacroNode.GetClause(0)->TakeChildren();
                            // Need to keep any new lines before/after macro to make it possible to parse pretty printed code.
                            ClauseChildren[0]->SetNumNewLinesBefore(ClauseChildren[0]->NumNewLinesBefore() + MacroNode.NumNewLinesBefore());
                            ClauseChildren[ClauseChildren.Num() - 1]->SetNumNewLinesAfter(ClauseChildren[ClauseChildren.Num() - 1]->NumNewLinesAfter() + MacroNode.NumNewLinesAfter());
                            Vst->AccessChildren().Reserve(Vst->GetChildCount() + ClauseChildren.Num());
                            for (const TNodeRef<Node>& Child : ClauseChildren)
                            {
                                Vst->AppendChildAt(Child, ++TopLevelChildIndex);
                            }
                        }
                    }
                }
            }
        }
    }

}

// HACK_VMSWITCH - remove this once VerseVM is fully brought up
void HackVerseVMFilter(VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Snippet>& Vst, const SBuildContext& BuildContext)
{
    Private_ToolchainImpl::HackVerseVMFilterInternal(Vst, BuildContext);
}

/* Public toolchain API
 ******************************************************************************/

TSRef<CToolchain> CreateToolchain(const SToolchainParams& Params)
{
    return TSRef<CToolchain>::New(Params);
}

bool SBuildResults::HasFailure() const
{
    return _IOErrorsFound || IsCompileFailure(_CompilerResult) || (_LinkerResult == ELinkerResult::Link_Failure);
}

SBuildResults& SBuildResults::operator|=(const SBuildResults& Other)
{
    _CompilerResult |= Other._CompilerResult;
    if (_LinkerResult == ELinkerResult::Link_Success || Other._LinkerResult == ELinkerResult::Link_Failure)
    {
        _LinkerResult = Other._LinkerResult;
    }
    return *this;
}

namespace Private
{
bool CaselessLessThan(const CUTF8String& Lhs, const CUTF8String& Rhs)
{
    for (int32_t Index = 0; Index < Lhs.ByteLen() && Index < Rhs.ByteLen(); ++Index)
    {
        UTF8Char UnitA = CUnicode::ToLower_ASCII(Lhs[Index]);
        UTF8Char UnitB = CUnicode::ToLower_ASCII(Rhs[Index]);
        if (UnitA != UnitB)
        {
            return UnitA < UnitB;
        }
    }
    return Lhs.ByteLen() < Rhs.ByteLen();
};
}

/* CToolchain
 ******************************************************************************/

CToolchain::CToolchain(const SToolchainParams& Params)
    : _Params(Params)
{
}

void CToolchain::FillInVst(VerseLegacy::Verse::Vst::Project* VstProject, SBuildResults& BuildResults, const CSourceProject& SourceProject, const SBuildContext& BuildContext, const SProgramContext& ProgramContext)
{
    VERSE_ITERATION_SCOPE(Toolchain_FillInVst);
    using namespace Private_ToolchainImpl;

    TSPtr<CDiagnostics> SnippetDiagnostics = TSPtr<CDiagnostics>::New();

    // Each package's dialect: its settings and its dependencies decide, or the build's dialect when that is BPVerse. Hosts
    // that assemble a project settle this in the settings beforehand (CSourceProject::ApplyPackageDialects); a package added
    // since, a snippet package say, is resolved here the same way.
    const TArray<EVerseDialect> PackageDialects = SourceProject.ComputePackageDialects(BuildContext._Params._Dialect);

    // Loop over all packages and build a giant Vst
    for (int32_t PackageIndex = 0; PackageIndex < SourceProject._Packages.Num(); ++PackageIndex)
    {
        const CSourceProject::SPackage& Package = SourceProject._Packages[PackageIndex];
        VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Package> VstPackage = VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Package>::New(Package._Package->GetName(), Package._Package->GetPublicName());
        const CSourcePackage::SSettings& PackageSettings = Package._Package->GetSettings();
        VstPackage->_DirPath = Package._Package->GetDirPath();
        VstPackage->_FilePath = Package._Package->GetFilePath();
        VstPackage->_VersePath = PackageSettings._VersePath;
        VstPackage->_DependencyPackages = PackageSettings._DependencyPackages;
        VstPackage->_VniDestDir = PackageSettings._VniDestDir;
        VstPackage->_Role = PackageSettings._Role;
        VstPackage->_VerseScope = PackageSettings._VerseScope;
        VstPackage->_Dialect = PackageDialects[PackageIndex];
        VstPackage->_bTreatModulesAsImplicit = PackageSettings._bTreatModulesAsImplicit;
        VstPackage->_UploadedAtFNVersion = PackageSettings.GetUploadedAtFNVersion(BuildContext._Params._UploadedAtFNVersion);
        VstPackage->_VerseVersion = PackageSettings._VerseVersion;
        VstPackage->_bAllowExperimental = PackageSettings._bAllowExperimental;
        VstPackage->_bEnableAssetRedirectorReflection = PackageSettings._bEnableAssetRedirectorReflection;
        VstPackage->_DefaultAssetAccessSpecifier = PackageSettings._DefaultAssetAccessSpecifier;
        VstPackage->_AdditionalScopedAccessPaths = PackageSettings._AdditionalScopedAccessPaths;
        VstPackage->_bEnableVNI = PackageSettings._bEnableVNI;
        VstPackage->_RootModuleScopes = PackageSettings._RootModuleScopes;
        VstPackage->_AssetManifest = Package._Package->_AssetManifest;
        VstPackage->_AssetManifestClassImports = Package._Package->_AssetManifestClassImports;
        if (Package._Package->_AssetImportAsDependencies.IsSet())
        {
            VstPackage->_AssetImportAsDependencies.Emplace();
            VstPackage->_AssetImportAsDependencies->Reserve(Package._Package->_AssetImportAsDependencies->Num());
            for (const CSourcePackage::SImportAsPrefabDependencies& Prefab : *Package._Package->_AssetImportAsDependencies)
            {
                Verse::Vst::Package::SImportAsPrefabDependencies& DestPrefab = VstPackage->_AssetImportAsDependencies->Add_GetRef({});
                DestPrefab._PrefabPath = Prefab._PrefabPath;
                DestPrefab._InstancedClasses = Prefab._InstancedClasses;
                DestPrefab._ReferencedClasses = Prefab._ReferencedClasses;
            }
        }
        if (VstPackage->_FilePath.IsFilled())
        {
            VstPackage->SetWhence(VerseLegacy::Verse::SLocus(0, 0, 0, 0)); // Set locus to beginning of package file
        }
        VstPackage->AccessChildren().Reserve(Package._Package->_RootModule->_Submodules.Num());
        VstProject->AppendChild(VstPackage);

        // Lambda for processing a single snippet
        auto ProcessSnippet = [this, &BuildContext, &BuildResults, &SnippetDiagnostics](const TSRef<ISourceSnippet>& SourceSnippet, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& ParentVstNode, const uint32_t VerseVersion, const uint32_t UploadedAtFNVersion)
        {
            // Do we have a ready-made Vst snippet?
            const uLang::CUTF8String SourceSnippetPath = SourceSnippet->GetPath();
            const uLang::CUTF8String* Source = _PathToSource ? _PathToSource->Find(SourceSnippetPath) : nullptr;

            TOptional<VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Snippet>> VstSnippet = SourceSnippet->GetVst();
            if (VstSnippet.GetResult() == EResult::Error)
            {
                BuildContext._Diagnostics->AppendGlitch({
                VerseLegacy::EDiagnostic::ErrSystem_CannotReadVst,
                uLang::CUTF8String("Error getting Vst contents of snippet `%s`.", *SourceSnippetPath) });
                BuildResults._IOErrorsFound = true;
            }
            else
            {
                // If we have a valid cached VST, then we can just clone it and skip the file-parse
                // We should still call the post-parse API injection in case someone is depending on that.
                if (!Source && BuildContext.bCloneValidSnippetVsts && VstSnippet
                    && ((*VstSnippet)->_SnippetVersion == VerseLegacy::Verse::Vst::Snippet::AlwaysValidVersion || SourceSnippet->IsSnippetValid(*VstSnippet->Get())))
                {
                    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Snippet> ClonedSnippet = SourceSnippet->ReturnsVstCopies() ? *VstSnippet : (*VstSnippet)->CloneNode().As<VerseLegacy::Verse::Vst::Snippet>();
                    SourceSnippet->SetVst(ClonedSnippet);
                    ParentVstNode->AppendChild(ClonedSnippet);

                    // Temporarily swap diagnostics so each snippet sees a clean diagnostics object
                    // In this case, we're only concerned about the API injections seeing the clean slate
                    Swap(*BuildContext._Diagnostics, *SnippetDiagnostics);

                    // Not a real result, but we want to pretend we've put this through the parser
                    SBuildResults SnippetBuildResults;

                    if (InvokeApiInjections(_Params.LayerInjections._PostParseInjections, BuildContext._AddedInjections._PostParseInjections, BuildContext, ClonedSnippet))
                    {
                        SnippetBuildResults._CompilerResult = ECompilerResult::Compile_SkippedByInjection;
                    }
                    BuildResults |= SnippetBuildResults;

                    // Swap back diagnostics and merge glitches
                    Swap(*BuildContext._Diagnostics, *SnippetDiagnostics);
                    BuildContext._Diagnostics->Append(Move(*SnippetDiagnostics));
                }
                else
                {
                    // Generate Vst from text
                    TOptional<CUTF8String> Text = Source ? TOptional<CUTF8String>(*Source) : SourceSnippet->GetText();
                    if (Text)
                    {
                        SBuildResults SnippetBuildResults;

                        // Temporarily swap diagnostics so each snippet sees a clean diagnostics object
                        Swap(*BuildContext._Diagnostics, *SnippetDiagnostics);

                        VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Snippet> Snippet = VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Snippet>::New(SourceSnippetPath);
                        Snippet->_SnippetVersion = SourceSnippet->GetSourceVersion();
                        VstSnippet.Emplace(Snippet);
                        SourceSnippet->SetVst(Snippet);
                        ParentVstNode->AppendChild(*VstSnippet);
                        SnippetBuildResults._CompilerResult = ParseSnippet(*VstSnippet, *Text, BuildContext, VerseVersion, UploadedAtFNVersion);
                        BuildResults |= SnippetBuildResults;

                        // Swap back diagnostics and merge glitches
                        Swap(*BuildContext._Diagnostics, *SnippetDiagnostics);
                        BuildContext._Diagnostics->Append(Move(*SnippetDiagnostics));
                    }
                    else
                    {
                        ULANG_ENSUREF(Text.GetResult() != EResult::Unspecified, "ISourceSnippet has neither text nor Vst.");

                        BuildContext._Diagnostics->AppendGlitch({
                            VerseLegacy::EDiagnostic::ErrSystem_CannotReadText,
                            uLang::CUTF8String("Error getting text contents of snippet `%s`.", *SourceSnippet->GetPath()) });
                        BuildResults._IOErrorsFound = true;
                    }
                }
            }
        };

        // Determine if to process source or digest
        if (VstPackage->_Role == ExternalPackageRole && Package._Package->_Digest.IsSet())
        {
            // Just parse the digest of this package
            ProcessSnippet(Package._Package->_Digest->_Snippet, VstPackage, Package._Package->_Digest->_EffectiveVerseVersion, VstPackage->_UploadedAtFNVersion);

            // Use the digest's version instead of the source version.
            // This can differ when the digest comes from e.g. cooked content that wasn't created from the local source files.
            VstPackage->_VerseVersion.Emplace(Package._Package->_Digest->_EffectiveVerseVersion);
        }
        else
        {
            const bool bSortFiles = VerseLegacy::VerseFN::UploadedAtFNVersion::SortSourceFilesLexicographically(VstPackage->_UploadedAtFNVersion);
            const bool bSortSubmodules = VerseLegacy::VerseFN::UploadedAtFNVersion::SortSourceSubmodulesLexicographically(VstPackage->_UploadedAtFNVersion);

            // Parse the full source of this package
            auto ProcessModule = [&ProcessSnippet, bSortFiles, bSortSubmodules, &VstPackage](const CSourceModule& SourceModule, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& VstModule, auto& ProcessModule) -> void
            {
                // Ensure a consistent order for files within the module, which are not added in any particular order.
                // This makes the few remaining order-dependent behaviors in the compiler deterministic.
                // ASCII-case-insensitive lexicographic ordering is close to the typical NTFS ordering that many
                // source files are gathered with. (The asset registry typically reverses this order.)
                TSRefArray<ISourceSnippet> SortedSnippets = SourceModule._SourceSnippets;
                if (bSortFiles)
                {
                    SortedSnippets.Sort([](ISourceSnippet* A, ISourceSnippet* B) { return Private::CaselessLessThan(A->GetPath(), B->GetPath()); });
                }

                // Process source snippets
                for (const TSRef<ISourceSnippet>& SourceSnippet : SortedSnippets)
                {
                    ProcessSnippet(SourceSnippet, VstModule, VstPackage->_VerseVersion.Get(VerseLegacy::Verse::Version::Default), VstPackage->_UploadedAtFNVersion);
                }

                TSRefArray<CSourceModule> SortedSubmodules = SourceModule._Submodules;
                if (bSortSubmodules)
                {
                    SortedSubmodules.Sort([](CSourceModule* A, CSourceModule* B) { return Private::CaselessLessThan(A->GetFilePath(), B->GetFilePath()); });
                }

                // And recurse into submodules
                VstModule->AccessChildren().Reserve(SortedSubmodules.Num());
                for (const TSRef<CSourceModule>& Submodule : SortedSubmodules)
                {
                    // Create VST node equivalent for the submodule
                    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Module> VstSubmodule = VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Module>::New(Submodule->GetName());
                    VstSubmodule->_FilePath = Submodule->GetFilePath();
                    VstModule->AppendChild(VstSubmodule);
                    // And recursively process it
                    ProcessModule(*Submodule, VstSubmodule, ProcessModule);
                }
            };

            ProcessModule(*Package._Package->_RootModule, VstPackage, ProcessModule);
        }
    }
}

SBuildResults CToolchain::BuildProject(const CSourceProject& SourceProject, const SBuildContext& BuildContext, const SProgramContext& ProgramContext)
{
    UE::FFloatStateSaveRestoreGuard FloatStateScopeGuard;

    SBuildResults BuildResults;

    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Project> VstProject = VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Project>::New(SourceProject.GetName());
    VstProject->_FilePath = SourceProject.GetFilePath();
    VstProject->AccessChildren().Reserve(SourceProject._Packages.Num());
    _ProjectVst = VstProject;

    BuildContext._Diagnostics->BeginPhase(EBuildPhase::Parse);
    FillInVst(VstProject.Get(), BuildResults, SourceProject, BuildContext, ProgramContext);
    BuildContext._Diagnostics->EndPhase(EBuildPhase::Parse);

    if (!BuildResults.HasFailure())
    {
        if (BuildContext._Params._bQualifyIdentifiers)
        {
            // Not nice, but we don't need more than semanic analysis for auto qualification.
            // TGuardedValue doesn't work for bitfields
            bool OriginalValue = BuildContext._Params._bSemanticAnalysisOnly;
            const_cast<SBuildContext&>(BuildContext)._Params._bSemanticAnalysisOnly = true;
            const auto PreQualifySemanticProgram = TSRef<CSemanticProgram>::New();
            PreQualifySemanticProgram->Initialize();
            PreQualifySemanticProgram->PopulateCoreAPI();
            SProgramContext PreQualifyProgramContext(PreQualifySemanticProgram);

            {
                // Resolving identifiers analyses the same source the real pass below analyses again, so this
                // pass's statistics are duplicates. Diagnostics stay shared, as before.
                CDiagnostics::CStatisticsSuppressor SuppressStatistics(*BuildContext._Diagnostics);
                BuildResults._CompilerResult |= CompileVst(VstProject, BuildContext, PreQualifyProgramContext);
            }
            const_cast<SBuildContext&>(BuildContext)._Params._bSemanticAnalysisOnly = OriginalValue;

            if (!BuildResults.HasFailure())
            {
                // Auto qualifiy
                for (VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& Child : VstProject->AccessChildren())
                {
                    const TArray<VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>> FailedIdentification = QualifyAllAnalyzedIdentifiers(BuildContext._Params._bVerbose, PreQualifyProgramContext._Program, Child);
                    if (FailedIdentification.Num() != 0)
                    {
#if 1                            
                        BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::WarnSemantic_StricterErrorCheck,
                            CUTF8String("Found %d not qualified identifiers", FailedIdentification.Num())),
                            SGlitchLocus(FailedIdentification[0]));
#else

                        for (VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node> VstNode : FailedIdentification)
                        {
                            VerseLegacy::Verse::Vst::CAtom* Atom = VstNode.As<VerseLegacy::Verse::Vst::CAtom>();
                            BuildContext._Diagnostics->AppendGlitch(
                                SGlitchResult(EDiagnostic::WarnSemantic_StricterErrorCheck,
                                    CUTF8String("Not qualified: %s", Atom ? Atom->GetSourceCStr() : "(unknown source)")),
                                SGlitchLocus(VstNode));
                        }
#endif
                    }
                }
                // Create qualified source code
                // Restore to original value since it might be set to local storage.  
                TGuardValue<uLang::TMap<uLang::CUTF8String, uLang::CUTF8String>*> GuardPath(_PathToSource, _PathToSource);
                uLang::TMap<uLang::CUTF8String, uLang::CUTF8String> PathToSource;
                if (!_PathToSource)
                {
                    _PathToSource = &PathToSource;
                }
                for (const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& Child : VstProject->GetChildren())
                {
                    if (Child->IsA<VerseLegacy::Verse::Vst::Package>())
                    {
                        for (const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Node>& Descendant : Child->GetChildren())
                        {
                            const uLang::CUTF8String PrettyPrintedDescendant = VerseLegacy::Verse::PrintVst(Descendant);

                            CUTF8StringView Path = Descendant->IsA<VerseLegacy::Verse::Vst::Snippet>()
                                ? Descendant->As<VerseLegacy::Verse::Vst::Snippet>().GetSnippetPath().ToStringView()
                                : Descendant->IsA<VerseLegacy::Verse::Vst::Module>()
                                ? Descendant->As<VerseLegacy::Verse::Vst::Module>()._FilePath.ToStringView()
                                : CUTF8StringView("");

                            // Print qualified source code
                            if (BuildContext._Params._bPrintQualifiedCode)
                            {
                                // Print with line numbers, since it makes it much easier to find what went wrong.
                                const char* str = PrettyPrintedDescendant.AsCString();
                                CUTF8StringBuilder WithLineNumbers;
                                int Line = 1;
                                for (int Ix = 0; str[Ix]; ) {
                                    int PrevIx = Ix;
                                    while (str[Ix] && str[Ix] != '\n') { ++Ix; }
                                    WithLineNumbers.Append(CUTF8String("%8d:", Line));
                                    Line++;
                                    WithLineNumbers.Append(CUTF8StringView(str + PrevIx, Ix - PrevIx));
                                    WithLineNumbers.Append(str[Ix] == '\n' ? "\n" : "!!no eol!!\n");
                                    if (str[Ix]) { ++Ix; }
                                }

                                if (Descendant->IsA<VerseLegacy::Verse::Vst::Snippet>())
                                {
                                    ULANG_LOGF(Display,
                                        "# Qualified snippet:\n# %s\n# pretty-printed as:\n%s",
                                        Descendant->As<VerseLegacy::Verse::Vst::Snippet>().GetSnippetPath().AsCString(),
                                        WithLineNumbers.AsCString());
                                }
                                else if (Descendant->IsA<VerseLegacy::Verse::Vst::Module>())
                                {
                                    ULANG_LOGF(Display,
                                        "# Qualified module: %s (%s : %s)\n# pretty-printed as:\n%s\n\n",
                                        Descendant->As<VerseLegacy::Verse::Vst::Module>()._Name.AsCString(),
                                        Descendant->As<VerseLegacy::Verse::Vst::Module>()._FilePath.AsCString(),
                                        Descendant->As<VerseLegacy::Verse::Vst::Module>().GetSnippetPath().AsCString(),
                                        WithLineNumbers.AsCString());
                                }
                                else
                                {
                                    ULANG_LOGF(Error,
                                        "Unexpected node type in VST package generated: %s, expected a "
                                        "snippet/module instead.",
                                        Descendant->GetElementName());
                                }
                            }
                            if (Path.IsFilled())
                            {
                                    (*_PathToSource)[Path] = PrettyPrintedDescendant;
                            }
                            else
                            {
                                ULANG_LOGF(Error,
                                    "Unexpected node type in VST package generated: %s, expected a "
                                    "module/snippet instead.",
                                    Descendant->GetElementName());
                            }
                        }
                    }
                }

                // Create new Vst.
                VstProject = VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Project>::New(SourceProject.GetName());
                VstProject->_FilePath = SourceProject.GetFilePath();
                VstProject->AccessChildren().Reserve(SourceProject._Packages.Num());
                _ProjectVst = VstProject;
                const_cast<SBuildContext&>(BuildContext)._Params._bQualifyIdentifiers = false;
                BuildContext._Diagnostics->BeginPhase(EBuildPhase::Parse);
                FillInVst(VstProject.Get(), BuildResults, SourceProject, BuildContext, PreQualifyProgramContext);
                BuildContext._Diagnostics->EndPhase(EBuildPhase::Parse);
                const_cast<SBuildContext&>(BuildContext)._Params._bQualifyIdentifiers = true;
            }
        }
    }

    // Now, run semantic analysis on all Vst nodes
    if (!BuildResults.HasFailure())
    {
        bool OriginalValue = BuildContext._Params._bQualifyIdentifiers;
        // Not nice, but second round through the compiler should not have it set.
        const_cast<SBuildContext&>(BuildContext)._Params._bQualifyIdentifiers = false;
        BuildResults._CompilerResult |= CompileVst(VstProject, BuildContext, ProgramContext);
        const_cast<SBuildContext&>(BuildContext)._Params._bQualifyIdentifiers = OriginalValue;

        if (!IsAbortedCompile(BuildResults._CompilerResult) && !BuildContext._Params._bSemanticAnalysisOnly && BuildContext._Params._LinkType != SBuildParams::ELinkParam::Skip)
        {
            BuildContext._Diagnostics->BeginPhase(EBuildPhase::Link);
            BuildResults._LinkerResult = Link(BuildContext, ProgramContext);
            BuildContext._Diagnostics->EndPhase(EBuildPhase::Link);

            BuildResults._Statistics = BuildContext._Diagnostics->GetStatistics();
        }
    }
    return BuildResults;
}

ECompilerResult CToolchain::ParseSnippet(const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Snippet>& OutVst,
                                         const CUTF8StringView& TextViewSnippet,
                                         const SBuildContext& BuildContext,
                                         const uint32_t VerseVersion,
                                         const uint32_t UploadedAtFNVersion)
{
    using namespace Private_ToolchainImpl;
    UE::FFloatStateSaveRestoreGuard FloatStateScopeGuard;
    ECompilerResult Result = RunCompilerPrePass(_Params.Parser, _Params.LayerInjections._PreParseInjections, BuildContext._AddedInjections._PreParseInjections, BuildContext, TextViewSnippet);

    if (!IsAbortedCompile(Result))
    {
        (*_Params.Parser)->ProcessSnippet(OutVst, TextViewSnippet, BuildContext, VerseVersion, UploadedAtFNVersion);
        Result |= ECompilerResult::Compile_RanSyntaxPass;

        Verse::Vst::TNodeRef<Verse::Vst::Snippet> SnippetRef = OutVst;
        if (!BuildContext._Diagnostics->HasErrors())
        {
            // HACK_VMSWITCH - remove this once VerseVM is fully brought up
            const VerseLegacy::Verse::Vst::Package* SnippetPackage = SnippetRef->GetParentOfType<VerseLegacy::Verse::Vst::Package>();
            // Only filter code that is known to not be user code
            if (SnippetPackage
                && SnippetPackage->GetVerseScope() != VerseLegacy::EVerseScope::PublicUser)
            {
                HackVerseVMFilter(SnippetRef, BuildContext);
            }

            for (const TSRef<IPostVstFilter>& VstFilter : _Params.PostVstFilters)
            {
                VstFilter->Filter(SnippetRef, BuildContext);
            }
        }

        // If either the parser or an Vst filter produced errors, return that there was a syntax error.
        if (BuildContext._Diagnostics->HasErrors())
        {
            Result |= ECompilerResult::Compile_SyntaxError;
        }

        if (!IsAbortedCompile(Result) && InvokeApiInjections(_Params.LayerInjections._PostParseInjections, BuildContext._AddedInjections._PostParseInjections, BuildContext, OutVst))
        {
            Result |= ECompilerResult::Compile_SkippedByInjection;
        }
    }

    return Result;
}

ECompilerResult CToolchain::ParseSnippet(VerseLegacy::Verse::Vst::TNodePtr<VerseLegacy::Verse::Vst::Snippet>& OutVst,
                                         const CUTF8StringView& SnippetPath,
                                         const CUTF8StringView& TextViewSnippet,
                                         const SBuildContext& BuildContext,
                                         const uint32_t VerseVersion,
                                         const uint32_t UploadedAtFNVersion)
{
    VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Snippet> ParsedVst = VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Snippet>::New(SnippetPath);
    const ECompilerResult Result = ParseSnippet(ParsedVst, TextViewSnippet, BuildContext, VerseVersion, UploadedAtFNVersion);
    OutVst = ParsedVst;
    return Result;
}

ECompilerResult CToolchain::CompileVst(const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Project>& Vst, const SBuildContext& BuildContext, const SProgramContext& ProgramContext)
{
    UE::FFloatStateSaveRestoreGuard FloatStateScopeGuard;
    TOptional<TSRef<CSemanticProgram>> Program;

    BuildContext._Diagnostics->BeginPhase(EBuildPhase::SemanticAnalysis);
    ECompilerResult Result = SemanticAnalyzeVst(Program, Vst, BuildContext, ProgramContext);
    BuildContext._Diagnostics->EndPhase(EBuildPhase::SemanticAnalysis);

    if (!BuildContext._Params._bSemanticAnalysisOnly)
    {
        BuildContext._Diagnostics->BeginPhase(EBuildPhase::Localization);
        if (!IsAbortedCompile(Result))
        {
            Result |= ExtractLocalization(*Program, BuildContext, ProgramContext);
        }
        BuildContext._Diagnostics->EndPhase(EBuildPhase::Localization);

        BuildContext._Diagnostics->BeginPhase(EBuildPhase::IrGeneration);
        if (!IsAbortedCompile(Result))
        {
            Result |= IrGenerateProgram(*Program, BuildContext, ProgramContext);
        }
        BuildContext._Diagnostics->EndPhase(EBuildPhase::IrGeneration);

        BuildContext._Diagnostics->BeginPhase(EBuildPhase::CodeGen);
        if (!IsAbortedCompile(Result))
        {
            Result |= AssembleProgram(*Program, BuildContext, ProgramContext);
        }
        BuildContext._Diagnostics->EndPhase(EBuildPhase::CodeGen);
    }

    return Result;
}

ECompilerResult CToolchain::SemanticAnalyzeVst(TOptional<TSRef<CSemanticProgram>>& OutProgram, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Project>& Vst, const SBuildContext& BuildContext, const SProgramContext& ProgramContext)
{
    VERSE_ITERATION_SCOPE(Toolchain_SemanticAnalyzeVst);
    using namespace Private_ToolchainImpl;
    UE::FFloatStateSaveRestoreGuard FloatStateScopeGuard;

    ECompilerResult Result = RunCompilerPrePass(_Params.SemanticAnalyzer, _Params.LayerInjections._PreSemAnalysisInjections, BuildContext._AddedInjections._PreSemAnalysisInjections, BuildContext, Vst, ProgramContext);

    if (!IsAbortedCompile(Result))
    {
        TSRef<ISemanticAnalyzerPass> SemanticAnalyzer = *_Params.SemanticAnalyzer;
        SemanticAnalyzer->Initialize(BuildContext, ProgramContext);
        SIntraSemInjectArgs SemaInjectionArgs(ProgramContext._Program);
        for (ESemanticPass SemaPass = ESemanticPass::SemanticPass__MinValid;
            SemaPass <= ESemanticPass::SemanticPass__MaxValid;
            SemaPass = ESemanticPass(int32_t(SemaPass) + 1))
        {
            OutProgram = SemanticAnalyzer->ProcessVst(*Vst, static_cast<ESemanticPass>(SemaPass));
            SemaInjectionArgs._InjectionPass = static_cast<ESemanticPass>(SemaPass);
            if (InvokeIntraSemAnalysisInjections(_Params.LayerInjections._IntraSemAnalysisInjections, BuildContext._AddedInjections._IntraSemAnalysisInjections, BuildContext, SemaInjectionArgs, ProgramContext))
            {
                Result |= ECompilerResult::Compile_SkippedByInjection;
                break;
            }
        }
        SemanticAnalyzer->CleanUp();

        Result |= ECompilerResult::Compile_RanSemanticPass;

        if (!BuildContext._Diagnostics->HasErrors() && OutProgram.IsSet())
        {
            for (const TSRef<IPostSemanticAnalysisFilter>& PostSemanticAnalysisFilter : _Params.PostSemanticAnalysisFilters)
            {
                PostSemanticAnalysisFilter->FilterAst(*OutProgram, Vst, BuildContext, ProgramContext);
            }
        }
        else
        {
            Result |= ECompilerResult::Compile_SemanticError;
        }
    }

    if (!IsAbortedCompile(Result) && InvokeApiInjections(_Params.LayerInjections._PostSemAnalysisInjections, BuildContext._AddedInjections._PostSemAnalysisInjections, BuildContext, *OutProgram, ProgramContext))
    {
        Result |= ECompilerResult::Compile_SkippedByInjection;
    }

    return Result;
}

ECompilerResult CToolchain::ExtractLocalization(const TSRef<CSemanticProgram>& Program, const SBuildContext& BuildContext, const SProgramContext& ProgramContext)
{
    VERSE_ITERATION_SCOPE(Toolchain_ExtractLocalization);
    _LocalizationInfo.Empty();
    _StringInfo.Empty();
    FVerseLocalizationGen Gen;
    Gen(*Program, *BuildContext._Diagnostics, _LocalizationInfo, _StringInfo);
    return ECompilerResult::Compile_RanLocalizationPass;
}

TArray<FSolLocalizationInfo> CToolchain::TakeLocalizationInfo()
{
    return Move(_LocalizationInfo);
}

TArray<FSolLocalizationInfo> CToolchain::TakeStringInfo()
{
    return Move(_StringInfo);
}

void CToolchain::SetPathToSource(uLang::TMap<uLang::CUTF8String, uLang::CUTF8String>* PathToSource)
{
    _PathToSource = PathToSource;
}

ECompilerResult CToolchain::IrGenerateProgram(const TSRef<CSemanticProgram>& Program, const SBuildContext& BuildContext, const SProgramContext& ProgramContext)
{
    VERSE_ITERATION_SCOPE(Toolchain_IrGenerateProgram);
    using namespace Private_ToolchainImpl;
    UE::FFloatStateSaveRestoreGuard FloatStateScopeGuard;

    TSRef<IIrGeneratorPass> IrGenerator = *_Params.IrGenerator;
    IrGenerator->Initialize(BuildContext, ProgramContext);
    IrGenerator->ProcessAst(); // Updates Program
    IrGenerator->CleanUp();

    ECompilerResult Result = ECompilerResult::Compile_RanIrPass;
    if (!BuildContext._Diagnostics->HasErrors())
    {
        for (const TSRef<IPostIrFilter>& PostIrFilter : _Params.PostIrFilters)
        {
            PostIrFilter->FilterIr(Program, BuildContext, ProgramContext);
        }
    }
    else
    {
        Result |= ECompilerResult::Compile_IrError;
    }
    return Result;
}

ECompilerResult CToolchain::AssembleProgram(const TSRef<CSemanticProgram>& Program, const SBuildContext& BuildContext, const SProgramContext& ProgramContext)
{
    VERSE_ITERATION_SCOPE(Toolchain_AssembleProgram);
    using namespace Private_ToolchainImpl;
    UE::FFloatStateSaveRestoreGuard FloatStateScopeGuard;

    ECompilerResult Result = RunCompilerPrePass(_Params.Assembler, _Params.LayerInjections._PreTranslateInjections, BuildContext._AddedInjections._PreTranslateInjections, BuildContext, Program, ProgramContext);
    if (!IsAbortedCompile(Result))
    {
        (*_Params.Assembler)->TranslateExpressions(Program, BuildContext, ProgramContext);
        Result |= ECompilerResult::Compile_RanCodeGenPass;

        if (BuildContext._Diagnostics->HasErrors())
        {
            Result |= ECompilerResult::Compile_CodeGenError;
        }
    }

    return Result;
}

ELinkerResult CToolchain::Link(const SBuildContext& BuildContext, const SProgramContext& ProgramContext)
{
    VERSE_ITERATION_SCOPE(Toolchain_Link);
    UE::FFloatStateSaveRestoreGuard FloatStateScopeGuard;
    ELinkerResult Result = ELinkerResult::Link_Success;
    if (Private_ToolchainImpl::InvokeApiInjections(_Params.LayerInjections._PreLinkInjections, BuildContext._AddedInjections._PreLinkInjections, BuildContext, ProgramContext))
    {
        Result = ELinkerResult::Link_Skipped_ByInjection;
    }
    else if (!_Params.Assembler.IsSet())
    {
        Result = ELinkerResult::Link_Skipped_ByEmptyPass;
    }

    if (!Result)
    {
        Result = (*_Params.Assembler)->Link(BuildContext, ProgramContext);
    }

    if (!Result && Private_ToolchainImpl::InvokeApiInjections(_Params.LayerInjections._PostLinkInjections, BuildContext._AddedInjections._PostLinkInjections, BuildContext, ProgramContext))
    {
        Result = ELinkerResult::Link_Skipped_ByInjection;
    }

    return Result;
}

} // namespace uLang
