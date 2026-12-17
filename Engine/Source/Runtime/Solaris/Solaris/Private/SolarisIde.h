// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once 

#if WITH_VERSE_COMPILER

#include "ISolarisIde.h"

#include "AutoRTFM/Defines.h"
#include "IVplIde.h" // for IVplIde
#include "Templates/SharedPointer.h"
#include "CoreMinimal.h"
#include "SolIdeDataSource.h"
#include "SolarisBpVmAssembler.h"
#include "VerseMarketplaceInjection.h"
#include "VerseExportMetadataInjection.h"

#include "uLang/Semantics/SemanticProgram.h"
#include "uLang/Common/Containers/SharedPointer.h"
#include "uLang/Common/Containers/SharedPointerSet.h"
#include "uLang/Common/Text/Symbol.h"
#include "uLang/Toolchain/ProgramBuildManager.h"
#include "uLang/Toolchain/ModularFeatureManager.h"
#include "uLang/SourceProject/SourceProject.h"

// Forward declarations
class UPackage;
class UVerseClass;
class FSolIdeDataSource;
class ISolIdeDataSource;
class IVplHost;
class FVersePathInjection;
class FVerseSymbolIndexSourceInjection;

namespace UE::VersePackage
{
	class FAssetUsageInjection;
}

namespace uLang
{
	class CDeprecatedUsageTelemetryInjection;
	class CVplSourceFileSnippet;
}

/* FSolarisIde
 *****************************************************************************/

/** Private implementation of ISolarisIde -- interface point for client applications compiling source. */
class AUTORTFM_DISABLE FSolarisIde : public ISolarisIde, public IVplIde, public TSharedFromThis<FSolarisIde>
{
public:
	FSolarisIde(const FSolIdeConfig& Config, TSharedRef<FSolarisRuntime> InRuntime);
	virtual ~FSolarisIde();

	//
	// @TODO: A fair amount of this functionality can be promoted up into uLang 
	//        territory. However, we still need this Solaris "bridge" to  
	//        facilitate things like FString and UE delegates. We need to move
	//        some of this into the ProgramBuildManager.
	//

	//~ Begin ISolarisIde interface
	virtual bool SetSourceProject(const TSharedRef<ISolIdeSourceProject>& Project) override;
	virtual TSharedPtr<ISolarisRuntime> GetRuntime() const override;
	virtual const FSolIdeConfig& GetConfig() const override { return Config; }
	virtual TSharedRef<ISolIdeDataSource> AddDataSource(const uLang::CUTF8String& Path) override;
	virtual TSharedRef<ISolIdeDataSource> AddDataSource(uLang::TSRef<uLang::ISourceSnippet> InSnippet) override;
	virtual bool BuildAll(const FSolIdeBuildSettings& Settings, const TSharedRef<ISolarisIdeDiagnostics>& IdeDiagnostics) override;
	virtual TSharedRef<IVplHost> MakeVplFromDataSource(TSharedRef<ISolIdeDataSource> InDataSource) override;
	virtual void ReleaseCompilationArtifacts() override;
	virtual void UpdateUsedPluginDependencies() override;
	virtual bool GetUsedPluginDependencies(TMap<FString, TArray<FName>>& OutDependencyMap) override;
	virtual bool GetUsedAssetDependencies(TMap<FString, TArray<FName>>& OutAssetDependencyMap) override;
	virtual bool GetPersistentWeakMaps(TMap<FString, TArray<FName>>& OutWeakMaps, TMap<FString, TArray<FName>>& OutExternalWriteWeakMaps) override;
	virtual bool SetBuildManager(const uLang::TSRef<uLang::CProgramBuildManager>& InBuildManager) override;
	virtual uLang::TSPtr<uLang::CProgramBuildManager> GetBuildManager() const override;
	//~ End ISolarisIde interface	

	//~ Begin IVplIde interface
	virtual uLang::TSRef<uLang::CProgramBuildManager> GetBuildManagerRef() const override;
	virtual void SetBuildManagerRef(const uLang::TSRef<uLang::CProgramBuildManager>& InBuildManager) override;
	//~ End IVplIde interface

	uLang::CUTF8StringView GetVersePath() const;

	// The Content Worker will pass as a command-line argument the version where this island was last uploaded.
	// This is expected to follow the Fortnite release convention. For example, `28.20` would be `2820`.
	SOLARIS_API static uint32 GetVerseUploadedAtFNVersion();

private:
	/**
	* Store the fingerprints for a successfully compiled project's packages in the compiled package registry. These
	* fingerprints are stored so they may be compared against the next time we compile.
	*/
	void SetLastBuildFingerprintsForProject(const uLang::TSRef<uLang::CSourceProject>& SourceProject, const uLang::SBuildParams& BuildParams);

	/** Updates the global Verse Path Registry with the path information gathered from a successful compilation. */
	void UpdateVersePathRegistry(bool bBuildSuccess);

	/** Updates the exported metadata cache with the `exported_metadata` usage information gathered from a successful compilation. */
	void UpdateExportedMetadata();

	/** Commits the asset usage FAssetUsageInjection staged during a successful compilation. */
	void UpdateUsedAssetDependencies();

	/**
	* Records the diagnostics each just-compiled package produced, so they can be re-emitted while later
	* incremental builds skip that package. Packages skipped by this build keep what they cached before.
	*/
	void UpdateCachedBuildDiagnostics(const uLang::CDiagnostics& Diagnostics);
	
	/** Updates the compiled package registry with the module-scoped persistent `var`s gathered from a successful compilation. */
	void UpdatePersistentWeakMaps();

	/** Records what each just-compiled package contributed, for a later build that compiles nothing to replay. */
	void UpdateCachedBuildStatistics(const uLang::CDiagnostics& Diagnostics);

	/** Records the `<localizes>` definitions and string literals of each just-compiled package. */
	void UpdateLocalizationInfo();

	void EnsureDataSourcePackageExists();
#if DO_CHECK
	// Log a string listing all packages (external and source) so we can tell in a log file what was actually compiled
	void LogPackages() const;
#endif

	FSolIdeConfig Config;

	uLang::SemanticRevision BackendRevision;

	uLang::TSRef<uLang::CSourcePackage> SourcePackage;
	uLang::TSPtr<uLang::CProgramBuildManager> BuildManager;
	uLang::TSPtr<FVersePathInjection> VersePathInjection;
	uLang::TOptional<uLang::TModularFeatureRegHandle<UE::VersePackage::FAssetUsageInjection>> AssetUsageInjection;
	uLang::TOptional<uLang::TModularFeatureRegHandle<uLang::CDeprecatedUsageTelemetryInjection>> DeprecatedUsageTelemetryInjection;
	uLang::TOptional<uLang::TModularFeatureRegHandle<FVerseMarketplaceInjection>> MarketplaceInjection;
	uLang::TOptional<uLang::TModularFeatureRegHandle<FVerseExportMetadataInjection>> VerseExportMetadataInjection;
	uLang::TOptional<uLang::TModularFeatureRegHandle<FVerseSymbolIndexSourceInjection>> SymbolIndexInjection;
	

	TArray<TWeakPtr<FSolIdeDataSource>> DataSources; // Weak pointers to break reference cycle between IDE and data sources
	TOptional<TSharedRef<FSolarisRuntime>> TargetRuntime;
};

#endif // WITH_VERSE_COMPILER
