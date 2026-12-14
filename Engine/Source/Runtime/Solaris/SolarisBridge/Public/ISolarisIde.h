// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AutoRTFM/Defines.h"
#include "CoreMinimal.h"
#include "Templates/SharedPointer.h"
#include "Delegates/DelegateCombinations.h"
#include "Delegates/Delegate.h"
#include "Hash/Blake3.h"
#include "Hash/xxhash.h"
#include "IO/IoHash.h"
#include "Misc/EnumClassFlags.h"
#include "Logging/LogVerbosity.h"
#include "uLang/CompilerPasses/CompilerTypes.h"
#include "uLang/Syntax/VstNode.h"
#include "uLang/SourceProject/SourceProject.h"
#include "uLang/Digests/DigestUtils.h"

class FString;
class ISolIdeDataSource;
class ISolIdeSourceProject;
class UVerseClass;
class ISolarisRuntime;
class IVplHost;
class IVplIde;

namespace Verse
{
struct FDiagnostic;
}
using FSolDiagnostic = Verse::FDiagnostic;

namespace uLang 
{
	class CProgramBuildManager; 
}	

enum class ESolIdeFlags : uint8
{
    None                          = 0,
    WithNoBackend                 = (1 << 0),
    WithPackageUsage              = (1 << 1),
    WithAssetUsage                = (1 << 2),
    WithDefinitionUsageTelemetry  = (1 << 3),
    WithVerseExportMetadata       = (1 << 4),
};
ENUM_CLASS_FLAGS(ESolIdeFlags);

/** Configuration params for dev-environment instances. */
struct FSolIdeConfig
{
	ESolIdeFlags Flags = ESolIdeFlags::None;
	uLang::CUTF8StringView VersePath = "/localhost";
    uLang::CUTF8String DataSourcePackageDir;  // for testing
	uLang::EVerseScope VerseScope = uLang::EVerseScope::PublicUser;
	uLang::TOptional<uint32_t> VerseVersion;
    bool bAllowExperimental = false;
};

class AUTORTFM_DISABLE FBlake3FingerprintGenerator : public uLang::ISolFingerprintGenerator
{
public:

    FBlake3FingerprintGenerator(uLang::TSPtr<uLang::FSolFingerprintDiagnostics> Diagnostics = nullptr)
        :_Diagnostics(Diagnostics)
    {
    }

    virtual void Reset() override
    {
        _Hasher.Reset();
        if (_Diagnostics.IsValid())
        {
            _Diagnostics->_Updates.Empty();
        }
    }

    virtual void Update(const void* Data, uint64_t Size, const char* DebugContext) override
    {
        _Hasher.Update(Data, Size);
        if (DebugContext && _Diagnostics.IsValid())
        {
            _Diagnostics->_Updates.Emplace("%s - XXHash3: %x", DebugContext, FXxHash64::HashBuffer(Data, Size));
        }
    }

    virtual uLang::FSolFingerprint Finalize(const char* DebugContext) override
    {
        // Convert to hash fingerprint since FIoHash isn't available to all layers of Solaris
        uLang::FSolFingerprint Fingerprint;
        FIoHash Hash = _Hasher.Finalize();
        static_assert(sizeof(Hash.GetBytes()) == sizeof(Fingerprint), "FSolFingerprint should mirror FIoHash.");
        memcpy(&Fingerprint, Hash.GetBytes(), sizeof(Fingerprint));

        if (_Diagnostics.IsValid())
        {
            uLang::CUTF8StringBuilder Builder;
            Builder.AppendFormat("%s:\n", DebugContext ? DebugContext : "");
            for (uLang::CUTF8String& Update : _Diagnostics->_Updates)
            {
                Builder.AppendFormat("\t%s\n", Update.AsCString());
            }

            // Log using display as diagnostics are guarded by a cvar currently, so if they are enabled they want to be seen
            ULANG_LOGF(Display, "Finalize Fingerprint %s - %s", Fingerprint.ToCUTF8String().AsCString(), Builder.AsCString());
        }

        return Fingerprint;
    }
private:
    FBlake3 _Hasher;
    uLang::TSPtr<uLang::FSolFingerprintDiagnostics> _Diagnostics;
};

/** Setting for builds performed by a Solaris IDE */
struct FSolIdeBuildSettings
{
    int32 MaxNumPersistentVars = 0;
    int32 MaxNumConcreteEntitlementSubclasses = 0;
    uLang::SBuildParams::ELinkParam LinkSettings = uLang::SBuildParams::ELinkParam::Default;
    uLang::EVerseDialect Dialect = uLang::EVerseDialect::Standard;

    bool bSemanticAnalysisOnly : 1 = false;
    bool bGenerateDigests : 1 = true;
    bool bGenerateCode : 1 = true;
    bool bGenerateAutoRTFMBytecode : 1 = true;
    bool bGenerateAutoRTFMBytecodeForBPVerse : 1 = true; // See SBuildParams::_bGenerateAutoRTFMBytecodeForBPVerse; the editor's builds turn it off.
    bool bUObjectLeniency : 1 = false;
    bool bGenerateDebugData : 1 = true;

    // If set to `true`, any un-qualified identifiers will be mutated to be qualified in-place.
    bool bQualifyIdentifiers : 1 = false;
    bool bPrintQualifiedCode : 1 = false;
    bool bVerbose : 1 = false;

    // Names of the packages this build replaces, whose instances may already be loaded or cooked against the old types.
    uLang::TArray<uLang::CUTF8String> PackagesToOverwriteForHotReload;
};

/** Interface for callbacks from the compiler to do logging and stats gathering */
struct ISolarisIdeDiagnostics
{
    AUTORTFM_DISABLE virtual void OnBuildDiagnostic(const FSolDiagnostic& Diagnostic) = 0;
    AUTORTFM_DISABLE virtual void OnBuildStatistic(const uLang::SBuildEventInfo& EventInfo) = 0;
};

/** Helper template method that creates an Ide diagnostics object from two lambdas */
template <typename BuildDiagnosticLambda, typename BuildStatisticLambda>
struct TSolarisIdeDiagnostics : ISolarisIdeDiagnostics, TSharedFromThis<TSolarisIdeDiagnostics<BuildDiagnosticLambda, BuildStatisticLambda>>
{
    TSolarisIdeDiagnostics(BuildDiagnosticLambda&& InBuildDiagnostic, BuildStatisticLambda&& InBuildStatistic)
        : BuildDiagnostic(MoveTempIfPossible(InBuildDiagnostic))
        , BuildStatistic(MoveTemp(InBuildStatistic))
    {
    }

    virtual ~TSolarisIdeDiagnostics() = default;

    BuildDiagnosticLambda BuildDiagnostic;
    BuildStatisticLambda BuildStatistic;

    AUTORTFM_DISABLE virtual void OnBuildDiagnostic(const FSolDiagnostic& Diagnostic) override
    {
        BuildDiagnostic(Diagnostic);
    }

    AUTORTFM_DISABLE virtual void OnBuildStatistic(const uLang::SBuildEventInfo& EventInfo) override
    {
        BuildStatistic(EventInfo);
    }
};

/** Helper methods to create Ide diagnostics from lambdas */
template<typename BuildDiagnosticLambda>
const TSharedRef<ISolarisIdeDiagnostics> MakeIdeDiagnostics(BuildDiagnosticLambda&& InBuildDiagnostic)
{
    auto InBuildStatistic = [](const uLang::SBuildEventInfo& EventInfo) {};
    auto Diagnostic = MakeShared<TSolarisIdeDiagnostics<BuildDiagnosticLambda, decltype(InBuildStatistic)>>(MoveTempIfPossible(InBuildDiagnostic), MoveTemp(InBuildStatistic));
    return StaticCastSharedRef<ISolarisIdeDiagnostics>(Diagnostic);
}

template<typename BuildDiagnosticLambda, typename BuildStatisticLambda>
const TSharedRef<ISolarisIdeDiagnostics> MakeIdeDiagnostics(BuildDiagnosticLambda&& InBuildDiagnostic, BuildStatisticLambda&& InBuildStatistic)
{
    auto Diagnostic = MakeShared<TSolarisIdeDiagnostics<BuildDiagnosticLambda, BuildStatisticLambda>>(MoveTempIfPossible(InBuildDiagnostic), MoveTemp(InBuildStatistic));
    return StaticCastSharedRef<ISolarisIdeDiagnostics>(Diagnostic);
}

/** From an Ide diagnostics object, create the uLang diagnostics object */
AUTORTFM_DISABLE uLang::TSRef<uLang::CDiagnostics> CreateDiagnostics(const TSharedRef<ISolarisIdeDiagnostics>& IdeDiagnostics);

/**
 * Point of interface for client applications to compile their script source.
 * There can be multiple instances of these, each representing its own distinct program.
 */
class AUTORTFM_DISABLE ISolarisIde
{
public:
	/**
	 * Merges a package of modules into the current workspace
	 */
	virtual bool SetSourceProject(const TSharedRef<ISolIdeSourceProject>& Package) = 0;

	/**
	 * Retrieves the runtime used by the dev-environment.
	 */
	virtual TSharedPtr<ISolarisRuntime> GetRuntime() const = 0;

	/**
	 * The configuration the dev-environment was made with, which is fixed for its lifetime: e.g. whether its builds
	 * collect asset usage, whatever the CVars that chose its flags say now.
	 */
	virtual const FSolIdeConfig& GetConfig() const = 0;

	/**
	 * Adds script source to the program -- think of this as equivalent to
	 * adding a new file to you VS project. "Data Sources" are used to construct a VPL from.
	 * IMPORTANT: You (the caller) own the added data source, and must store the returned shared ref, as the Ide will _not_ hold on to it.
	 */
	virtual TSharedRef<ISolIdeDataSource> AddDataSource(const uLang::CUTF8String& FilePath) = 0;
	virtual TSharedRef<ISolIdeDataSource> AddDataSource(uLang::TSRef<uLang::ISourceSnippet> InSnippet) = 0;

	/// Re-calculates the plugin-level dependencies for all packages within the current source project.
	virtual void UpdateUsedPluginDependencies() = 0;
	
	/// Gets the plugin dependencies for all packages within the current source project.
	virtual bool GetUsedPluginDependencies(TMap<FString, TArray<FName>>& OutDependencyMap) = 0;

    /**
     * Gets, for each package within the current source project, the UPackages of every asset its Verse code reaches,
	 * sorted lexically.  Reflects the most recent build of each package; requires the `WithAssetUsage` flag to have
	 * been used.
	 */
	virtual bool GetUsedAssetDependencies(TMap<FString, TArray<FName>>& OutDependencyMap) = 0;

	/// Gets the module-scoped persistent `var`s declared by each package within the current source project, by
	/// full Verse path. These come from the compiled package registry, so a package an incremental build
	/// skipped still reports what it declared when it was last compiled.
	/// The externally writable ones appear in both maps.
	virtual bool GetPersistentWeakMaps(TMap<FString, TArray<FName>>& OutWeakMaps, TMap<FString, TArray<FName>>& OutExternalWriteWeakMaps) = 0;

	virtual bool SetBuildManager(const uLang::TSRef<uLang::CProgramBuildManager>& InBuildManager) = 0;
	virtual uLang::TSPtr<uLang::CProgramBuildManager> GetBuildManager() const = 0;

	/**
	 * Attempts to compile all added source elements (all the stale/dirty ones).
	 *
	 * @return    `true` if the Verse build succeeded without any warnings/errors.
	 */
	virtual bool BuildAll(const FSolIdeBuildSettings& Settings, const TSharedRef<ISolarisIdeDiagnostics>& IdeDiagnostics) = 0;

	virtual TSharedRef<IVplHost> MakeVplFromDataSource(TSharedRef<ISolIdeDataSource> InDataSource) = 0;

	/**
	 * Frees the semantic program, cached VST and source project from the last BuildAll(). Call SetSourceProject()
	 * before building again. Not for the interactive editor: the Verse Explorer and VPL read the program live.
	 */
	virtual void ReleaseCompilationArtifacts() = 0;

private:
	ISolarisIde() {} // Force user to use ISolarisModule::MakeDevEnvironment()
	friend class FSolarisIde;
};

// TODO: (YiLiangSiew) Deprecate this interface and use the `VplTextBuffer` interface directly.
// but for now this has callback signals hooked so we'll just continue to use this wrapper instead.
/**
 * Represents a piece of source added to the program/project. Used to serialize
 * the VPL's backing to/from text.
 */
class AUTORTFM_DISABLE ISolIdeDataSource
{
public:
	virtual ~ISolIdeDataSource() = default;

	/** Retrieve the location of this data's source on disk */
	virtual uLang::CUTF8String GetPath() const = 0;
	/** Serializes text out for this data source. */
	virtual uLang::CUTF8String GenSourceText() const = 0;
	/** Serializes text in, reparsing/building this as a result. */
	virtual void ResetFromSourceTextNoBroadcasts(const uLang::CUTF8String& NewSourceText) = 0;	
	/** Same as `ResetFromSourceTextNoBroadcasts`, but also emits `OnDataUpdate` for all subscribers. */
	virtual void ResetFromSourceText(const uLang::CUTF8String& NewSourceText) = 0;

	virtual TSharedRef<IVplIde> GetOwningEnvironment() const = 0;
	virtual const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& GenVst() = 0;
	virtual void SetVst(Verse::Vst::TNodeRef<Verse::Vst::Snippet>) = 0;
	virtual const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& GetVst() const = 0;
	virtual void OnVstMutated(const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& NewVst) = 0;

	DECLARE_MULTICAST_DELEGATE(FOnDataUpdate);
	FOnDataUpdate& OnDataUpdate() { return OnDataUpdate_Delegate; }

	virtual bool ReloadFromDisk() = 0;
	virtual bool SaveToDisk() = 0;
	virtual bool Build(const TSharedRef<ISolarisIdeDiagnostics>& IdeDiagnostics) = 0;

	static inline const char* const DefaultDataSourceName = "SolIdeDataSources";

protected:
	FOnDataUpdate OnDataUpdate_Delegate;
};

/**
 * Represents a project containing source code
 */
class ISolIdeSourceProject
{
public:
	virtual FString GetProjectName() const = 0;
	virtual const uLang::TSRef<uLang::CSourceProject>& GetProject() const = 0;
	AUTORTFM_DISABLE virtual void Filter(uint32 PackageTypeFlags) = 0;
	virtual bool RequiresInternalAPI() const = 0;
	AUTORTFM_DISABLE virtual TSharedRef<ISolIdeSourceProject> MakeShallowCopy() const = 0;
	virtual TArray<FString> HackGetAllVModuleFiles() const = 0; // #SUPPORT_LEGACY_VMODULES
};
