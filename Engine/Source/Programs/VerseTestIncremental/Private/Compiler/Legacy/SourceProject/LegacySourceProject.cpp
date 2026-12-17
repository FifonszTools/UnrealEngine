// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/Legacy/SourceProject/SourceProject.h"
#include "Compiler/Legacy/VerseLegacyPrelude.h"
#include "uLang/Common/Common.h"
#include "Compiler/Legacy/SourceProject/SourceDataProject.h"
#include "Compiler/Legacy/SourceProject/SourceProjectUtils.h"
#include "uLang/Common/Text/FilePathUtils.h"
#include "HAL/IConsoleManager.h"

static FAutoConsoleVariable CVarShowBuiltInVerseSource(TEXT("verse.ShowBuiltInSource"), false, TEXT("When true, surface built-in Verse packages as their on-disk source rather than amalgamating them under shared digest folders."), EConsoleVariableFlags::ECVF_Default);

namespace VerseLegacy
{

//====================================================================================
// CSourceModule implementation
//====================================================================================

CUTF8StringView CSourceModule::GetNameFromFile() const
{
    return GetNameFromFile(GetFilePath());
}

CUTF8StringView CSourceModule::GetNameFromFile(const CUTF8StringView& ModuleFilePath)
{
    if (ModuleFilePath.IsEmpty())
    {
        return CUTF8StringView();
    }

    CUTF8StringView DirPath, FileName;
    FilePathUtils::SplitPath(ModuleFilePath, DirPath, FileName);
    CUTF8StringView Stem, Extension;
    FilePathUtils::SplitFileName(FileName, Stem, Extension);
    return Stem;
}

TOptional<TSRef<CSourceModule>> CSourceModule::FindSubmodule(const CUTF8StringView& ModuleName) const
{
    return _Submodules.FindByKey(ModuleName);
}

void CSourceModule::AddSnippet(const TSRef<ISourceSnippet>& Snippet)
{
    ULANG_ASSERTF(!_SourceSnippets.Contains(Snippet), "Duplicate Snippet `%s`!", *Snippet->GetPath());

    _SourceSnippets.Add(Snippet);
}

bool CSourceModule::RemoveSnippet(const TSRef<ISourceSnippet>& Snippet, bool bRecursive)
{
    return !VisitAll([&Snippet, bRecursive](CSourceModule& Module)
        {
            return Module._SourceSnippets.Remove(Snippet) == 0 && bRecursive;
        });
}

//====================================================================================
// CSourcePackage implementation
//====================================================================================

int32_t CSourcePackage::GetNumSnippets() const
{
    int32_t NumSnippets = 0;
    _RootModule->VisitAll([&NumSnippets](const CSourceModule& Module)
        {
            NumSnippets += Module._SourceSnippets.Num();
            return true;
        });
    return NumSnippets;
}

void CSourcePackage::SetDependencyPackages(TArray<CUTF8String>&& PackageNames)
{
    _Settings._DependencyPackages = Move(PackageNames);
}

void CSourcePackage::AddDependencyPackage(const CUTF8StringView& PackageName)
{
    _Settings._DependencyPackages.Add(PackageName);
}

bool CSourcePackage::RemoveSnippet(const uLang::TSRef<ISourceSnippet>& Snippet)
{
    return _RootModule->RemoveSnippet(Snippet, true);
}

void CSourcePackage::GenerateFingerprint(uLang::TSRef<VerseLegacy::ISolFingerprintGenerator>& Generator) const
{
    // Hash Package Settings
    _Settings.GenerateFingerprint(Generator);
   
    // This package might be meant to be compiled from source or is a package that was already built and we have a digest for it.
    // Generate the fingerprint appropriately so that we are only fingerprinting data that will be an input to the compilation
    // process and not any data that ends up as an output artifact.
    if (_Settings._Role == ExternalPackageRole && _Digest.IsSet())
    {
        _Digest->GenerateFingerprint(Generator);
    }
    else
    {
        // Gather all snippets recursively across all submodules, sort them, and hash
        TArray<const VerseLegacy::ISourceSnippet*> Snippets;
        _RootModule->VisitAll([&Snippets](const VerseLegacy::CSourceModule& Module)
            {
                for (const uLang::TSRef<VerseLegacy::ISourceSnippet>& SourceSnippet : Module._SourceSnippets)
                {
                    Snippets.Add(SourceSnippet.Get());
                }
                return true;
            });

        Algo::Sort(Snippets, [](const VerseLegacy::ISourceSnippet* LHS, const VerseLegacy::ISourceSnippet* RHS)
            {
                return LHS->GetPath().ToStringView() < RHS->GetPath().ToStringView();
            });
        
        const CUTF8StringView DirPath = GetDirPath().ToStringView();
        const auto IsSeparator = [](UTF8Char Char)
            {
                return Char == '/' || Char == '\\';
            };
        for (const VerseLegacy::ISourceSnippet* SourceSnippet : Snippets)
        {
            uLang::TOptional<uLang::CUTF8String> Text = SourceSnippet->GetText();
            if (Text.IsSet())
            {
            	// Make the path relative to the project directory to keep fingerprints stable if the plugin moves but all content is the same
                const CUTF8String SnippetPath = SourceSnippet->GetPath();
                CUTF8StringView PathToHash = SnippetPath.ToStringView();
                if (DirPath.IsFilled() && PathToHash.StartsWith(DirPath))
                {
                    const CUTF8StringView RelativePath = PathToHash.SubViewTrimBegin(DirPath.ByteLen());
                    if (IsSeparator(DirPath.LastByte()))
                    {
                        PathToHash = RelativePath;
                    }
                    else if (IsSeparator(RelativePath.FirstByte()))
                    {
                        PathToHash = RelativePath.SubViewTrimBegin(1);
                    }
                }
                const CUTF8String PathLabel("Snippet Path - %.*s", PathToHash.ByteLen(), PathToHash.Data());
                Generator->Update(PathToHash.Data(), PathToHash.ByteLen(), PathLabel.AsCString());
                Generator->Update(Text->AsCString(), Text->ByteLen(), CUTF8String("Snippet - %s", *SourceSnippet->GetPath()).AsCString());
            }
        }
    }
}

CSourceProject::CSourceProject(const CSourceProject& Other)
    : _Packages(Other._Packages)
    , _Name(Other._Name)
{
}

int32_t CSourceProject::GetNumSnippets() const
{
    int32_t NumSnippets = 0;
    for (const SPackage& Package : _Packages)
    {
        NumSnippets += Package._Package->GetNumSnippets();
    }
    return NumSnippets;
}

const CSourceProject::SPackage* CSourceProject::FindPackage(const CUTF8StringView& PackageName, const CUTF8StringView& PackageVersePath) const
{
    return _Packages.FindByPredicate([&PackageName, &PackageVersePath](const SPackage& Package)
    {
        return
            Package._Package->GetName() == PackageName &&
            Package._Package->GetSettings()._VersePath == PackageVersePath;
    });
}

const CSourceProject::SPackage& CSourceProject::FindOrAddPackage(const CUTF8StringView& PackageName, const CUTF8StringView& PackageVersePath)
{
    const SPackage* Package = FindPackage(PackageName, PackageVersePath);
    if (Package)
    {
        return *Package;
    }

    SPackage& NewPackage = _Packages[_Packages.Add({TSRef<CSourcePackage>::New(PackageName, TSRef<CSourceModule>::New("")), false})];
    NewPackage._Package->SetVersePath(PackageVersePath);
    return NewPackage;
}

void CSourceProject::AddSnippet(const uLang::TSRef<ISourceSnippet>& Snippet, const CUTF8StringView& PackageName, const CUTF8StringView& PackageVersePath)
{
    FindOrAddPackage(PackageName, PackageVersePath)._Package->_RootModule->AddSnippet(Snippet);
}

bool CSourceProject::RemoveSnippet(const TSRef<ISourceSnippet>& Snippet)
{
    for (const SPackage& Package : _Packages)
    {
        if (Package._Package->RemoveSnippet(Snippet))
        {
            return true;
        }
    }

    return false;
}

TArray<EVerseDialect> CSourceProject::ComputePackageDialects(EVerseDialect BuildDialect) const
{
    TArray<EVerseDialect> Dialects;
    Dialects.SetNumUninitialized(_Packages.Num());
    if (BuildDialect == EVerseDialect::BPVerse)
    {
        for (EVerseDialect& Dialect : Dialects)
        {
            Dialect = EVerseDialect::BPVerse;
        }
        return Dialects;
    }

    uLang::TMap<CUTF8String, int32_t> IndexByName;
    for (int32_t Index = 0; Index < _Packages.Num(); ++Index)
    {
        IndexByName.Insert(_Packages[Index]._Package->GetName(), Index);
    }

    // A package is BPVerse if its settings say so or any package it depends on is. Memoized over the dependency graph; a
    // package reached again while its own dependencies are being resolved (a cycle, an error the build reports itself)
    // contributes nothing to that resolution.
    enum class EState : uint8_t { Unresolved, Resolving, Standard, BPVerse };
    TArray<EState> States;
    States.SetNumZeroed(_Packages.Num());
    auto Resolve = [this, &IndexByName, &States](int32_t Index, auto& ResolveFn) -> bool
    {
        if (States[Index] != EState::Unresolved)
        {
            return States[Index] == EState::BPVerse;
        }
        States[Index] = EState::Resolving;
        const CSourcePackage::SSettings& Settings = _Packages[Index]._Package->GetSettings();
        bool bBPVerse = Settings._Dialect == EVerseDialect::BPVerse;
        for (int32_t DependencyIndex = 0; !bBPVerse && DependencyIndex < Settings._DependencyPackages.Num(); ++DependencyIndex)
        {
            if (const int32_t* Dependency = IndexByName.Find(Settings._DependencyPackages[DependencyIndex]))
            {
                bBPVerse = ResolveFn(*Dependency, ResolveFn);
            }
        }
        States[Index] = bBPVerse ? EState::BPVerse : EState::Standard;
        return bBPVerse;
    };
    for (int32_t Index = 0; Index < _Packages.Num(); ++Index)
    {
        Dialects[Index] = Resolve(Index, Resolve) ? EVerseDialect::BPVerse : EVerseDialect::Standard;
    }
    return Dialects;
}

void CSourceProject::ApplyPackageDialects(EVerseDialect BuildDialect)
{
    const TArray<EVerseDialect> Dialects = ComputePackageDialects(BuildDialect);
    for (int32_t Index = 0; Index < _Packages.Num(); ++Index)
    {
        _Packages[Index]._Package->SetDialect(Dialects[Index]);
    }
}

void CSourceProject::PopulateTransitiveDependencyMap(uLang::TMap<const CSourcePackage*, uLang::TArray<const CSourcePackage*>>& OutPackageToSortedDependencies)
{
    // Mapping used when walking dependencies
    uLang::TMap<CUTF8String, const CSourcePackage*> PackageNameMap;
    for (int32_t Index = 0; Index < _Packages.Num(); ++Index)
    {
        CSourcePackage* SourcePackage = _Packages[Index]._Package;
        PackageNameMap.Insert(SourcePackage->GetName(), SourcePackage);
    }

    uLang::TSet<const CSourcePackage*> Visited;
    auto PopulateDependencyMapRecursive = [&OutPackageToSortedDependencies, &PackageNameMap, &Visited](
        const CSourcePackage* Package,
        uLang::TSet<const CSourcePackage*>& TransitiveDependencies,
        auto& PopulateDependencyMapRecursiveFn) -> void 
        {
            // Walk each package once per root. This also stops cycles in the graph
            if (Visited.Contains(Package))
            {
                return;
            }
            Visited.Insert(Package);

            // If we already found all transitive dependencies, append them here
            if (OutPackageToSortedDependencies.Contains(Package))
            {
                const uLang::TArray<const CSourcePackage*>& SortedDeps = *OutPackageToSortedDependencies.Find(Package);
                for (const CSourcePackage* Dependency : SortedDeps)
                {
                    TransitiveDependencies.Insert(Dependency);
                }
                return;
            }

            // This is a package we haven't walked before, append its dependencies recursively
            for (const CUTF8String& DependencyName : Package->GetSettings()._DependencyPackages)
            {
                const CSourcePackage** DependentPackage = PackageNameMap.Find(DependencyName);
                if (ULANG_ENSUREF(DependentPackage, "Cannot find package for: dependency %s", DependencyName.AsCString()))
                {
                    TransitiveDependencies.Insert(*DependentPackage);
                    PopulateDependencyMapRecursiveFn(*DependentPackage, TransitiveDependencies, PopulateDependencyMapRecursiveFn);
                }
            }
        };

    for (int32_t Index = 0; Index < _Packages.Num(); ++Index)
    {
        CSourcePackage* SourcePackage = _Packages[Index]._Package;

        Visited.Empty();
        TSet<const CSourcePackage*> TransitiveDependencies;
        PopulateDependencyMapRecursive(SourcePackage, TransitiveDependencies, PopulateDependencyMapRecursive);

        uLang::TArray<const CSourcePackage*> SortedDeps;
        SortedDeps.Reserve(TransitiveDependencies.Num());
        for (const CSourcePackage* Dependency : TransitiveDependencies)
        {
            SortedDeps.Add(Dependency);
        }
        SortedDeps.StableSort([](const CSourcePackage& A, const CSourcePackage& B) -> bool 
            {
                return A.GetName().ToStringView() < B.GetName().ToStringView();
            });

        // Store this package's transitive dependencies now that we have seen them all.
        // This will accelerate future lookups referring to the same node
        OutPackageToSortedDependencies.Insert(SourcePackage, uLang::MoveIfPossible(SortedDeps));
    }
}

void CSourceProject::GeneratePackageFingerprints(TSRef<ISolFingerprintGenerator>& Generator)
{
    // To ensure we generate fingerprints that will be invalidated when a dependent package changes, while also handling cycles within the dependency graph, we do the following:
    // 1) Generate a fingerprint for each package that doesn't account for its dependencies
    // 2) Find the sorted set of transitive dependencies a package has
    // 3) Generate a fingerprint for a package based on the fingerprint generated in step 1) plus all dependent fingerprints found in step 2)
    // 
    // Note, there is an optimization opportunity here we are avoiding. We are generating fingerprints using the fingerprint of the dependencies
    // directly which implies that a whitespace change in a dependent package will cause a rebuild of dependees which is unnecessary. Follow-up work should
    // look to move fingerprints of dependencies to be more careful about the actual relationship dependencies have for package invalidation.
     
    // Step 1) Generate initial fingerprint for all packages (doesn't account for dependency fingerprints)
    TMap<const CSourcePackage*, FSolFingerprint> PackageInitialFingerprints;
    for (int32_t Index = 0; Index < _Packages.Num(); ++Index)
    {
        CSourcePackage* SourcePackage = _Packages[Index]._Package;

        FSolFingerprint Fingerprint = SourcePackage->GetFingerprint();
        if (Fingerprint == FSolFingerprint::Zero)
        {
            // We haven't set the fingerprint before so do so now
            Generator->Reset();
            SourcePackage->GenerateFingerprint(Generator);
            Fingerprint = Generator->Finalize(CUTF8String("GeneratePackageFingerprints_InitialPackageFingerprint - %s", SourcePackage->GetName().AsCString()).AsCString());
            SourcePackage->SetPackageFingerprint(Fingerprint);
        }

        PackageInitialFingerprints.Insert(SourcePackage, Fingerprint);
    }

    // Step 2) Find transitive dependencies
    uLang::TMap<const CSourcePackage*, uLang::TArray<const CSourcePackage*>> PackageToSortedDependencies;
    PopulateTransitiveDependencyMap(PackageToSortedDependencies);

    // Step 3) Accumulate initial fingerprints for the package and its transitive dependencies
    for (int32_t Index = 0; Index < _Packages.Num(); ++Index)
    {
        CSourcePackage* SourcePackage = _Packages[Index]._Package;
        
        Generator->Reset();

        const FSolFingerprint& InitialPackageFingerprint = *PackageInitialFingerprints.Find(SourcePackage);
        ULANG_ASSERT(InitialPackageFingerprint != FSolFingerprint::Zero);

        Generator->Update(&InitialPackageFingerprint, sizeof(InitialPackageFingerprint),
            CUTF8String("PackageFingerprint (%s : %s)", SourcePackage->GetName().AsCString(), InitialPackageFingerprint.ToCUTF8String().AsCString()).AsCString());

        TArray<const CSourcePackage*>& SortedTransitiveDependencies = *PackageToSortedDependencies.Find(SourcePackage);
        for (const CSourcePackage* DependencyPackage : SortedTransitiveDependencies)
        {
            const FSolFingerprint& DependencyPackageFingerprint = *PackageInitialFingerprints.Find(DependencyPackage);
            Generator->Update(&DependencyPackageFingerprint, sizeof(DependencyPackageFingerprint),
                CUTF8String("\tDependencyFingerprint (%s : %s)", DependencyPackage->GetName().AsCString(), DependencyPackageFingerprint.ToCUTF8String().AsCString()).AsCString());
        }

        const FSolFingerprint CompletePackageFingerprint = Generator->Finalize(CUTF8String("GeneratePackageFingerprints - %s", SourcePackage->GetName().AsCString()).AsCString());
        SourcePackage->SetFingerprint(CompletePackageFingerprint);
    }
}

/* Amalgamated
 *****************************************************************************/



const VRIToAmalgamate* GetVRIsToAmalgamate()
{
    // TODO: (yiliang.siew) For now, we are manually choosing these specific VRIs to amalgamate. In future we should probably expose a way to allow choosing of which specific ones to be amalgamated. So far this was tested with amalgamating both `/Fortnite.com/Devices` and `/Fortnite.com/AI` together.
    // Must be topologically sorted in order of dependency for the algorithm in SolIdeSourceProject to work
    static const VRIToAmalgamate VRIsToAmalgamate[] = {
    { "/Verse.org", "Verse" },
    { "/UnrealEngine.com", "UnrealEngine" },
    { "/Fortnite.com", "Fortnite" },
    };
    return VRIsToAmalgamate;
}

int NumVRIsToAmalgamate()
{
    return CVarShowBuiltInVerseSource->GetBool() ? 0 : 3;
}

TOptional<CUTF8String> GetBuiltInBaseName(const CUTF8StringView VersePath)
{
    const VRIToAmalgamate* VRIsToAmalgamate = GetVRIsToAmalgamate();
    const int Num = NumVRIsToAmalgamate();
    for (int Index = 0; Index < Num; ++Index)
    {
        const VRIToAmalgamate& VRI = VRIsToAmalgamate[Index];
    
        if (VersePath.StartsWith(VRI.RootVRI))
        {
            return {VRI.DigestBaseName};
        }
    }
    return {};
}

}
