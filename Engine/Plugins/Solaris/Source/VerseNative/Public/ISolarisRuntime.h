// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "AutoRTFM/Defines.h"
#include "Containers/ArrayView.h"
#include "Containers/VersePath.h"
#include "Misc/Optional.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/ObjectMacros.h"
#include "UObject/SoftObjectPath.h"
#include "uLang/CompilerPasses/CompilerTypes.h"
#include "uLang/Diagnostics/Diagnostics.h"
#include "uLang/VerseLocalizationGen.h"

#include "ISolarisRuntime.generated.h"

class FPackagePath;
class UClass;
class UVerseClass;
class UVerseDebugData;
class UVerseDigest;
struct FSoftObjectPath;

namespace UE::VersePackage
{
	class FPackageSet;
	class IAssetUsageGraph; // IVerseAssetUsageGraph.h

	/** The state of the user Verse packages at one point in time.  Opaque outside the Solaris module. */
	class FPackageStateSnapshot;

	/**
	 * Appends Path's UPackage to InOutPackages unless it is the one most recently appended.  Fed every path of a
	 * lexically ordered sequence (e.g. ISolarisRuntime::ForEachSoftObjectPathReachableFrom), this collects each
	 * UPackage once, in order.
	 */
	inline void AddAssetPackageOfSortedPath(TArray<FName>& InOutPackages, const FSoftObjectPath& Path)
	{
		const FName AssetPackage = Path.GetLongPackageFName();
		if (!AssetPackage.IsNone() && (InOutPackages.IsEmpty() || InOutPackages.Last() != AssetPackage))
		{
			InOutPackages.Add(AssetPackage);
		}
	}
}

namespace Verse
{
struct FAssetManifest;
struct FDiagnostic;
struct FImportAsDependencies;

// Status of a Verse package in memory
enum class EVersePackageCompiled : uint8
{
	None,
	Compiled,
	Loaded
};

}
using FSolDiagnostic = Verse::FDiagnostic;

#if WITH_EDITORONLY_DATA
struct FModuleScopedInstance
{
	UE::Core::FVersePath VersePath;
	UVerseClass* PropertyClass;
	UObject* Object;
};
#endif

USTRUCT()
struct FVersionedDigestCode
{
	GENERATED_BODY()
	
	UPROPERTY()
	FString ProjectName;

	UPROPERTY()
	TArray<uint8> Code;

	UPROPERTY()
	uint32 EffectiveVerseVersion{};

	UPROPERTY()
	TArray<FName> DependencyPackageNames;
};

class ISolarisRuntime
{
public:
	virtual UPackage* CreateUClassPackage(const TCHAR* UClassPackagePath) = 0;
	virtual void AddCompiledUPackage(UPackage* Package) = 0;

	virtual bool IsFullyLinked() const = 0;

#if WITH_VERSE_COMPILER
	virtual bool TryLink(TArray<FSolDiagnostic>& OutDiagnostics, bool bRequireCompleteLink = false) = 0;
	virtual void GetLinkStatus(TArray<FSolDiagnostic>& OutDiagnostics) = 0;
	virtual bool ForceLinking(TArray<FSolDiagnostic>& OutDiagnostics) = 0;
	virtual void DeleteAllLinkTasks() = 0;
	virtual void GatherAllGeneratedTypesForPackage(FName VersePackageName, TArray<UObject*>& OutGeneratedTypes) const = 0;
	virtual void GatherCookedVersePackagesForHotReload(TSet<FName>* InExcludeVersePackages = nullptr) = 0;
	AUTORTFM_DISABLE virtual void LoadCookedVersePackagesForHotReload() = 0;
	
	/**
	 * Gets digest code for existing (compiled) package
	 * @param PackageName Name of the package to get the digest code for
	 * @return Digest code for the provided package name
	 */
	virtual TOptional<FVersionedDigestCode> GetDigestCodeForPackage(FName VersePackageName) const = 0;
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	virtual bool TryGetAssetManifestForPackage(FName VersePackageName, Verse::FAssetManifest& OutAssetManifest) const = 0;
	virtual TOptional<Verse::FImportAsDependencies> GetImportAsDependenciesForPackage(FName VersePackageName) const = 0;
#endif
	virtual UObject* GetDebugDataForPackage(FName VersePackageName) const = 0;
	AUTORTFM_OVERRIDE_MAY_DISABLE virtual void ResetDebugDatabase() = 0;
	virtual bool HasDebugDatabase() const = 0;
#if WITH_EDITORONLY_DATA
	virtual void AddActiveDeadClass(UVerseClass* MissingClass) = 0;
	virtual void ClearActiveDeadClasses() = 0;
#endif // WITH_EDITORONLY_DATA
#endif // WITH_VERSE_COMPILER
	AUTORTFM_OVERRIDE_MAY_DISABLE virtual void DebugDataLoaded(FName VersePackageName, UVerseDebugData* DebugData) = 0;

	// Copies an assets package's manifest out of a cooked digest into storage that survives the package being unloaded
	AUTORTFM_OVERRIDE_MAY_DISABLE virtual void CacheManifestFromDigest(FName VersePackageName, const UVerseDigest* Digest) = 0;

	/// Gets the notes that asset reflection reported for an assets package, to be prepended to its digests
	virtual const uLang::CUTF8String* GetDigestNotes(FName VersePackageName) const = 0;

	virtual Verse::EVersePackageCompiled IsCompiled(FName VersePackageName) const = 0;
	virtual const uLang::FSolFingerprint& GetLastBuildFingerprint(FName VersePackageName, const uLang::SBuildParams& BuildParams) = 0;

	virtual UObject* GetInstantiationOuter() const = 0;
	virtual EObjectFlags GetInstantiationFlags() const = 0;

	/**
	* Releases a collection of packages together. Pass every package that goes away at the same time in one call rather than
	* releasing them one at a time, since they may depend on each other (e.g. packages released when unmounting a plugin).
	* A single package can be passed as { VersePackageName }.
	*/
	AUTORTFM_OVERRIDE_MAY_DISABLE virtual void ReleasePackage(TConstArrayView<FName> VersePackageNames) = 0;

#if WITH_EDITORONLY_DATA && WITH_VERSE_BPVM
	AUTORTFM_DISABLE virtual void GatherAllModuleScopedInstances(TArray<FModuleScopedInstance>& OutInstances, UClass* SubTypeOf = nullptr, FName VersePackageNameToFilterBy = NAME_None) const = 0;
	AUTORTFM_DISABLE virtual void GatherAllEditableClasses(TArray<UVerseClass*>& OutClasses, UClass* SubTypeOf = nullptr, FName VersePackageNameToFilterBy = NAME_None) const = 0;
#endif

	virtual void EnqueueReinstancingTask(UClass* OldClass, UVerseClass* NewClass) = 0;
	virtual void ProcessReinstancingQueue() = 0;

	/** Whether the roots' Verse code reaches any soft object path in the given UPackage. */
	virtual bool IsAssetPackageReachableFrom(const UE::VersePackage::FPackageSet& Roots, const FName AssetPackageName) = 0;

	/**
	 * Visits every soft object path the roots' Verse code reaches.  Each distinct path is visited once, in lexical
	 * order (if many paths come from the same UPackage they arrive consecutively).
	 */
	virtual void ForEachSoftObjectPathReachableFrom(const UE::VersePackage::FPackageSet& Roots, TFunctionRef<void(const FSoftObjectPath&)> Visitor) = 0;

	/** The `@preload` primary assets reachable from the package's code. Returns `false` if the package is unknown. */
	virtual bool GetPackagePreloadDependencies(const FName VersePackageName, TSet<FPrimaryAssetId>& OutPreloadDependencies) = 0;

	/**
	 * The asset packages a generated Verse class and all of its members (transitively) depend on.
	 * Returns `false` if the class has no usage node.
	 */
	virtual bool GetVerseClassAssetDependencies(const UClass* VerseClass, TSet<FName>& OutAssetPackages) = 0;

	/**
	 * Every verse class that, by itself or through any of its members, (transitively) reaches the given UPackage, as
	 * (Verse package name, package-relative class path) pairs: the reverse of GetVerseClassAssetDependencies.  Returns
	 * `true` if any were found.
	 */
	virtual bool GetVerseClassesReferencingAsset(const FName AssetPackageName, TArray<TPair<FName, uLang::CUTF8String>>& OutVerseClasses) = 0;

	/**
	 * The package's asset-usage graph.  Shared: the next Verse build or the V-package's release replaces the
	 * registry's, while the caller's stays valid.  Null if the package is unknown.
	 */
	AUTORTFM_OVERRIDE_MAY_DISABLE virtual TSharedPtr<const UE::VersePackage::IAssetUsageGraph> GetPackageAssetUsage(const FName VersePackageName) = 0;

	virtual void GetAllCompiledPackageNames(TArray<FName>& OutPackageNames) = 0;
	virtual bool GetPackagePluginDependencies(const FName VersePackageName, TArray<FName>& OutPluginDependencies) = 0;
	virtual bool SetPackagePluginDependencies(const FName VersePackageName, const TArray<FName>& PluginDependencies) = 0;

	/** Full VNI package names (`MountPoint/CppModule`) the package's code used in its last source build. */
	virtual bool GetPackageUsedVniPackages(const FName VersePackageName, TArray<FName>& OutVniPackageNames) = 0;
	virtual bool SetPackageUsedVniPackages(const FName VersePackageName, const TArray<FName>& VniPackageNames) = 0;

	virtual bool GetPackageExportedMetadata(const FName VersePackageName, uLang::TArray<uLang::SExportedMetadata>& OutEntries) = 0;

	/**
		* Sets the `exported_metadata` usage information in the cache. Pass an empty array to `Entries` to remove an entry from the cache entirely.
		*
		* @param VersePackageName	The package to add an entry in the cache for.
		* @param Entries 			The list of things that are referencing `exported_metadata` definitions for the given package.
		*
	 * @return 					`true` if the entry had its cache cleared successfully, `false` otherwise.
	 */
	virtual bool SetPackageExportedMetadata(const FName VersePackageName, const uLang::TArray<uLang::SExportedMetadata>& Entries) = 0;
	virtual uLang::TArray<uLang::SExportedMetadata> GetAllExportedMetadata() = 0;
	virtual int32 ClearAllPackagesExportedMetadata() = 0;

#if WITH_VERSE_COMPILER
	/** Captures the user Verse packages as the last compiles left them. */
	AUTORTFM_OVERRIDE_MAY_DISABLE virtual TSharedRef<const UE::VersePackage::FPackageStateSnapshot> CreatePackageStateSnapshot() const = 0;

	/**
	 * The user Verse packages whose Verse source, or asset manifest for an assets package, differs between the snapshot and the
	 * state the compiles since then left, including packages added or removed since.  Returns `false` if the changes cannot be
	 * determined, in which case OutPackageNames is empty.
	 */
	AUTORTFM_OVERRIDE_MAY_DISABLE virtual bool GetPackagesChangedSince(const UE::VersePackage::FPackageStateSnapshot& Snapshot, TArray<FName>& OutPackageNames) const = 0;

	/**
	 * Gets the diagnostics recorded when the package was last compiled from source. Incremental builds
	 * skip unchanged packages, so these are replayed on behalf of a package that was not recompiled.
	 *
	 * @return `true` if the package is in the cache, `false` otherwise.
	 */
	virtual bool GetPackageBuildDiagnostics(const FName VersePackageName, TArray<FSolDiagnostic>& OutDiagnostics) = 0;

	/**
	 * Records the diagnostics a package produced when compiled from source. Pass an empty array to clear
	 * them, which is how a package that no longer warns stops replaying its old warnings.
	 *
	 * @return `false` if the package is unknown, in which case nothing is stored.
	 */
	virtual bool SetPackageBuildDiagnostics(const FName VersePackageName, const TArray<FSolDiagnostic>& Diagnostics) = 0;

	/**
	 * Gets the statistics the package contributed at its last compile from source, replayed by a build
	 * that compiles nothing and so never runs semantic analysis.
	 *
	 * @return `true` if the package is in the cache, `false` otherwise.
	 */
	virtual bool GetPackageBuildStatistics(const FName VersePackageName, uLang::SBuildStatistics& OutStatistics) = 0;

	/**
	 * Records what a package contributed. Pass a default-constructed value to clear, which is how deleted
	 * definitions stop replaying their old counts.
	 *
	 * @return `false` if the package is unknown, in which case nothing is stored.
	 */
	virtual bool SetPackageBuildStatistics(const FName VersePackageName, const uLang::SBuildStatistics& Statistics) = 0;

	/**
	 * Finds recorded localization/string literal info for a package and appends it to the output arrays.
	 *
	 * @return `true` if the package is in the cache, `false` otherwise.
	 */
	virtual bool GetPackageLocalizationInfo(const FName VersePackageName, uLang::TArray<uLang::FSolLocalizationInfo>& OutLocalizationInfo, uLang::TArray<uLang::FSolLocalizationInfo>& OutStringInfo) = 0;

	/**
	 * Records the `<localizes>` definitions and string literals of a package.
	 *
	 * @return `false` if the package is unknown, in which case nothing is stored.
	 */
	virtual bool SetPackageLocalizationInfo(const FName VersePackageName, uLang::TArray<uLang::FSolLocalizationInfo>&& LocalizationInfo, uLang::TArray<uLang::FSolLocalizationInfo>&& StringInfo) = 0;
#endif // WITH_VERSE_COMPILER

	virtual bool GetPackagePersistentWeakMaps(const FName VersePackageName, TArray<FName>& OutWeakMaps, TArray<FName>& OutExternalWriteWeakMaps) = 0;

	/**
	 * Records the module-scoped persistent `var`s declared by a package. Pass empty arrays to clear a package
	 * that no longer declares any. Only packages compiled as source declare weak maps, so packages that were
	 * not rebuilt must be left alone rather than cleared - retaining their entries is what keeps the totals
	 * complete across incremental builds.
	 *
	 * @param VersePackageName			The package to record the weak maps for.
	 * @param WeakMaps					Every persistent `var` the package declares, by full Verse path.
	 * @param ExternalWriteWeakMaps		The subset of `WeakMaps` that is externally writable.
	 *
	 * @return							`true` if the entry already existed, `false` otherwise.
	 */
	virtual bool SetPackagePersistentWeakMaps(const FName VersePackageName, const TArray<FName>& WeakMaps, const TArray<FName>& ExternalWriteWeakMaps) = 0;
};
