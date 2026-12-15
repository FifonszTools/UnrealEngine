// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"
#include "ISolarisRuntime.h"
#include "Misc/Optional.h"
#include "Misc/PackagePath.h"
#include "UObject/GCObject.h"
#include "SolarisDebugDatabase.h"

#include "UObject/ObjectMacros.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

#include "uLang/Common/Containers/Array.h"
#include "uLang/Common/Text/UTF8String.h"
#include "uLang/CompilerPasses/CompilerTypes.h"

#if WITH_VERSE_COMPILER
#include "VerseUObjectGenerator.h"
#include "uLang/SourceProject/SourceDataProject.h"
#endif

#if WITH_VERSE_VM
#include "VerseVM/VVMPackage.h"
#endif

class UPackage;
class UVerseClass;
class UVerseDebugData;
class UVerseDigest;
struct FCompiledPackageRegistry;
class FSolarisDebugDatabase;
struct FCoreRedirect;

namespace Verse
{
struct FDiagnostic;
}
using FSolDiagnostic = Verse::FDiagnostic;

namespace uLang { class CSourcePackage; class CSourceProject; }

#if WITH_EDITORONLY_DATA
namespace UE::Private { struct IClassReinstancer; }
#endif // WITH_EDITORONLY_DATA

class FSolarisRuntime : public ISolarisRuntime, public TSharedFromThis<FSolarisRuntime>
{
public:
	AUTORTFM_DISABLE FSolarisRuntime();
	AUTORTFM_DISABLE virtual ~FSolarisRuntime();

	//~ Begin ISolarisRuntime interface
	virtual UPackage* CreateUClassPackage(const TCHAR* UClassPackagePath) override;
	virtual void AddCompiledUPackage(UPackage* Package) override;
	virtual bool IsFullyLinked() const override;
#if WITH_VERSE_COMPILER
	virtual bool TryLink(TArray<FSolDiagnostic>& OutDiagnostics, bool bRequireCompleteLink) override;
	virtual void GetLinkStatus(TArray<FSolDiagnostic>& OutDiagnostics) override;
	virtual bool ForceLinking(TArray<FSolDiagnostic>& OutDiagnostics) override;
	virtual void DeleteAllLinkTasks() override;
	virtual void GatherAllGeneratedTypesForPackage(FName VersePackageName, TArray<UObject*>& OutGeneratedTypes) const override;
	virtual TOptional<FVersionedDigestCode> GetDigestCodeForPackage(FName VersePackageName) const override;
#if WITH_VERSE_VM
	virtual bool TryGetAssetManifestForPackage(FName VersePackageName, Verse::FAssetManifest& OutAssetManifest) const override;
	virtual TOptional<Verse::FImportAsDependencies> GetImportAsDependenciesForPackage(FName VersePackageName) const override;
#endif
	virtual UObject* GetDebugDataForPackage(FName VersePackageName) const override;
#if WITH_EDITORONLY_DATA
	virtual void AddActiveDeadClass(UVerseClass* MissingClass) override;
	virtual void ClearActiveDeadClasses() override;
	UVerseClass* FindActiveDeadClass(const FString& PathName);

	void UpdateEditorClassReferences(const TMap<UClass*, UClass*>& OldClassToNewClass);
#endif // WITH_EDITORONLY_DATA
#endif // WITH_VERSE_COMPILER

	virtual UObject* GetInstantiationOuter() const override;
	virtual EObjectFlags GetInstantiationFlags() const override;
	AUTORTFM_DISABLE virtual void ReleasePackage(TConstArrayView<FName> VersePackageNames) override;
	void SetGeneratedTypes(FName VersePackageName, const TArray<TObjectPtr<UObject>>& Types, const TArray<FCoreRedirect>& Redirects);
#if WITH_EDITORONLY_DATA
	void AddRedirects(FName VersePackageName, const TArray<FCoreRedirect>& Redirects);
	bool HasRedirects(FName VersePackageName);
#if WITH_VERSE_BPVM
	AUTORTFM_DISABLE virtual void GatherAllModuleScopedInstances(TArray<FModuleScopedInstance>& OutInstances, UClass* SubTypeOf, FName VersePackageNameToFilterBy) const override;
	AUTORTFM_DISABLE virtual void GatherAllEditableClasses(TArray<UVerseClass*>& OutClasses, UClass* SubTypeOf, FName VersePackageNameToFilterBy) const override;
#endif  // WITH_VERSE_BPVM
#endif // WITH_EDITORONLY_DATA
	virtual void EnqueueReinstancingTask(UClass* OldClass, UVerseClass* NewClass) override;
	virtual void ProcessReinstancingQueue() override;

	virtual bool IsAssetPackageReachableFrom(const UE::VersePackage::FPackageSet& Roots, const FName AssetPackageName) override;
	virtual void ForEachSoftObjectPathReachableFrom(const UE::VersePackage::FPackageSet& Roots, TFunctionRef<void(const FSoftObjectPath&)> Visitor) override;
	virtual bool GetPackagePreloadDependencies(const FName VersePackageName, TSet<FPrimaryAssetId>& OutPreloadDependencies) override;
	virtual bool GetVerseClassAssetDependencies(const UClass* VerseClass, TSet<FName>& OutAssetPackages) override;
	virtual bool GetVerseClassesReferencingAsset(const FName AssetPackageName, TArray<TPair<FName, uLang::CUTF8String>>& OutVerseClasses) override;
	AUTORTFM_DISABLE virtual TSharedPtr<const UE::VersePackage::IAssetUsageGraph> GetPackageAssetUsage(const FName VersePackageName) override;
	virtual void GetAllCompiledPackageNames(TArray<FName>& OutPackageNames) override;
	virtual bool GetPackagePluginDependencies(const FName VersePackageName, TArray<FName>& OutPluginDependencies) override;
	virtual bool SetPackagePluginDependencies(const FName VersePackageName, const TArray<FName>& PluginDependencies) override;
	virtual bool GetPackageUsedVniPackages(const FName VersePackageName, TArray<FName>& OutVniPackageNames) override;
	virtual bool SetPackageUsedVniPackages(const FName VersePackageName, const TArray<FName>& VniPackageNames) override;

	/** Call when build succeeds.  Any staged usages become source of truth. */
	void CommitStagedAssetUsage();

	/** Call when build fails. */
	void DiscardStagedAssetUsage();

	FCompiledPackageRegistry& GetCompiledPackageRegistry();

	virtual bool GetPackageExportedMetadata(const FName VersePackageName, uLang::TArray<uLang::SExportedMetadata>& OutEntries) override;
	virtual bool SetPackageExportedMetadata(const FName VersePackageName, const uLang::TArray<uLang::SExportedMetadata>& Entries) override;
	virtual uLang::TArray<uLang::SExportedMetadata> GetAllExportedMetadata() override;
	virtual int32 ClearAllPackagesExportedMetadata() override;
#if WITH_VERSE_COMPILER
	virtual bool GetPackageBuildDiagnostics(const FName VersePackageName, TArray<FSolDiagnostic>& OutDiagnostics) override;
	virtual bool SetPackageBuildDiagnostics(const FName VersePackageName, const TArray<FSolDiagnostic>& Diagnostics) override;
	virtual bool GetPackageBuildStatistics(const FName VersePackageName, uLang::SBuildStatistics& OutStatistics) override;
	virtual bool SetPackageBuildStatistics(const FName VersePackageName, const uLang::SBuildStatistics& Statistics) override;
	virtual bool GetPackageLocalizationInfo(const FName VersePackageName, uLang::TArray<uLang::FSolLocalizationInfo>& OutLocalizationInfo, uLang::TArray<uLang::FSolLocalizationInfo>& OutStringInfo) override;
	virtual bool SetPackageLocalizationInfo(const FName VersePackageName, uLang::TArray<uLang::FSolLocalizationInfo>&& LocalizationInfo, uLang::TArray<uLang::FSolLocalizationInfo>&& StringInfo) override;
#endif // WITH_VERSE_COMPILER

	virtual bool GetPackagePersistentWeakMaps(const FName VersePackageName, TArray<FName>& OutWeakMaps, TArray<FName>& OutExternalWriteWeakMaps) override;
	virtual bool SetPackagePersistentWeakMaps(const FName VersePackageName, const TArray<FName>& WeakMaps, const TArray<FName>& ExternalWriteWeakMaps) override;
#if WITH_VERSE_COMPILER
	AUTORTFM_DISABLE virtual TSharedRef<const UE::VersePackage::FPackageStateSnapshot> CreatePackageStateSnapshot() const override;
	AUTORTFM_DISABLE virtual bool GetPackagesChangedSince(const UE::VersePackage::FPackageStateSnapshot& Snapshot, TArray<FName>& OutPackageNames) const override;
#endif // WITH_VERSE_COMPILER
	//~ End ISolarisRuntime interface

	static UPackage* FindOrCreateMetadataPackage(const TCHAR* VersePackageName, const TCHAR* MetadataName);

	void AddEmptyPackage(FName VersePackageName);
	void AddDigest(FName VersePackageName, const uLang::CUTF8String& DigestCode, const TCHAR* PackageProjectName, uint32 VerseVersion, const TArray<FName>& DigestDependencyPackageNames);
	void AddDigestNotes(FName VersePackageName, const uLang::CUTF8String& DigestNotes);
#if WITH_VERSE_BPVM
	void AddManifest(FName VersePackageName, const uLang::CUTF8String& Manifest, const TSet<uLang::CUTF8String>& InDependencyPackages, const TSet<FSoftObjectPath>& InClassImports);
#endif
	void ResetDigests(FName VersePackageName);
	void ResetManifest(FName VersePackageName);
	bool TryGetManifest(FName VersePackageName, uLang::CUTF8String& OutManifest, TSet<uLang::CUTF8String>* OutDependencyPackages, TSet<FSoftObjectPath>* OutClassImports);
	virtual const uLang::FSolFingerprint& GetLastBuildFingerprint(FName VersePackageName, const uLang::SBuildParams& BuildParams) override;
	void SetLastBuildFingerprint(FName VersePackageName, const uLang::FSolFingerprint& Fingerprint, const uLang::SBuildParams& BuildParams);
	void SetLastBuildPackageFingerprint(FName VersePackageName, const uLang::FSolFingerprint& Fingerprint);

	// Removes all compiled packages from the CompiledPackageRegistry
	void ReleaseAllCompiledPackages();

#if WITH_VERSE_COMPILER

	/*
	* Adds the cooked UPackages of mounted Verse packages to CookedVersePackagesForHotReload, skipping excluded packages.
	* BPVM searches Asset Registry for Verse digests and generated types; VerseVM uses the mounted packages' content and assets UPackages
	*/
	virtual void GatherCookedVersePackagesForHotReload(TSet<FName>* InExcludeVersePackages = nullptr) override;

	/*
	* Loads the UPackages in CookedVersePackagesForHotReload, skipping any whose Verse package is already compiled.
	* BPVM registers each one with the compiled package registry; a VerseVM package registers itself while it loads
	*/
	AUTORTFM_DISABLE virtual void LoadCookedVersePackagesForHotReload() override;
#endif // WITH_VERSE_COMPILER

	virtual Verse::EVersePackageCompiled IsCompiled(FName VersePackageName) const override;
	int32 GetNumGeneratedTypesForPackage(FName VersePackageName) const;
#if WITH_VERSE_COMPILER && WITH_VERSE_BPVM
	void SetObjectGenerator(TSharedRef<Verse::FUObjectGenerator> Generator, TArray<FSolDiagnostic>& OutDiagnostics);
#endif // WITH_VERSE_COMPILER && WITH_VERSE_BPVM
	void SetProgramRevision(const uint32_t InProgramRevision);
	uint32_t GetProgramRevision() const { return ProgramRevision; }

	AUTORTFM_DISABLE void AllowDebugging(bool bAllow);
	AUTORTFM_DISABLE virtual void DebugDataLoaded(FName VersePackageName, UVerseDebugData* DebugData) override;
	AUTORTFM_DISABLE virtual void CacheManifestFromDigest(FName VersePackageName, const UVerseDigest* Digest) override;
	virtual const uLang::CUTF8String* GetDigestNotes(FName VersePackageName) const override;
#if WITH_VERSE_COMPILER
	AUTORTFM_DISABLE virtual void ResetDebugDatabase() override;
	virtual bool HasDebugDatabase() const override;
#endif // WITH_VERSE_COMPILER
	void ReleaseDebugData(FName VersePackageName);
	bool IsDebuggingAllowed() const;
	AUTORTFM_DISABLE TSharedRef<FSolarisDebugDatabase> GetOrCreateDebugDatabase();
#if WITH_VERSE_BPVM
	bool GetDebugCallstack(
		Verse::FAddDiagnosticEntry&& AddDiagnosticEntry,
		FSolarisMapPathToClient&& MapPathToClient,
		Verse::ECallstackOptions Options,
		const FFrame* StackFrame);
#endif
#if WITH_EDITORONLY_DATA
	AUTORTFM_DISABLE void StoreIdentities(const uLang::TSRef<uLang::CSemanticProgram>& SemanticResult);
#endif

private:
	UPackage* CreateNewUClassPackage(const TCHAR* UClassPackagePath);
	void OnContentPathDismounted(const FString& RootPath, const FString& RelativeContentPath);

	AUTORTFM_DISABLE void EnsureCompiledPackageRegistryExists();

	// Wrapped in a TUniquePtr<> so that we defer FGCObject instantiation -- if 
	// instantiated too early, before the UObject system is ready, it'll blow up
	TUniquePtr<FCompiledPackageRegistry> CompiledPackageRegistry;

#if WITH_VERSE_COMPILER && WITH_VERSE_BPVM
	mutable TSharedPtr<Verse::FUObjectGenerator> UObjectGenerator;
	bool bIsLinking = false;
#endif

	uint32_t ProgramRevision = 0;
	static TCHAR const* const VerseSubPath;
	static TCHAR const* const VniSubPath;

	// Old class to New class
	TMap<UClass*, UClass*> ReinstancingQueue;
#if WITH_EDITORONLY_DATA
	TUniquePtr<UE::Private::IClassReinstancer> Reinstancer;
#endif//WITH_EDITORONLY_DATA

	// Digests
	static TCHAR const* const DigestName;

	// Diagnostic debug-data support
	static TCHAR const* const DebugDataName;
	TSharedPtr<FSolarisDebugDatabase> DebugDatabase;
	bool bDebuggingAllowed = false;

	// Debug data add/remove listeners
	FDelegateHandle OnContentPathDismountedHandle;

#if WITH_VERSE_COMPILER

	/**
	* Names of UPackages holding the digests and generated types the compiler needs kept alive
	*/
	TSet<FName> CookedVersePackagesForHotReload;

#if WITH_EDITORONLY_DATA
	TMap<FString, TWeakObjectPtr<UVerseClass>> ActiveDeadClasses;
#endif // WITH_EDITORONLY_DATA
#endif // WITH_VERSE_COMPILER

	friend struct FCompiledPackageRegistry;
};
