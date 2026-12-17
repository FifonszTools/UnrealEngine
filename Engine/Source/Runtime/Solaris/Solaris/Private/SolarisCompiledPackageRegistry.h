// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "ISolarisRuntime.h"
#include "Misc/Optional.h"
#include "SolBuildDiagnostic.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/CoreRedirects.h"
#include "UObject/GCObject.h"
#include "VerseAssetUsage.h"
#include "uLang/Common/Text/UTF8String.h"
#include "uLang/CompilerPasses/CompilerTypes.h"

class UPackage;
class UVerseClass;
class UVerseDigest;
class FSolarisRuntime;
struct FPreloadAssetSet;
enum class EVersePackageCompiled : uint8;

struct FCompiledPackageRegistry : FGCObject
{
	AUTORTFM_DISABLE FCompiledPackageRegistry();
	AUTORTFM_DISABLE ~FCompiledPackageRegistry();

	// The compiled package registry holds digests and types for external packages in Verse builds.
	// A compiled Verse package can come from the compiler, when uncooked, or from the loader, when cooked.
	// Cooked packages can be loaded when mounting a plugin in editor builds, or by VHR in server builds.

	// Records digests and types for cooked packages.
	AUTORTFM_DISABLE void AddEmptyPackage(FName VersePackageName);
	AUTORTFM_DISABLE void AddCompiledUPackage(UPackage* Package);

	// Records digests and types for uncooked packages.
	AUTORTFM_DISABLE void SetGeneratedTypes(FName VersePackageName, const TArray<TObjectPtr<UObject>>& Types, const TArray<FCoreRedirect>& Redirects);
	AUTORTFM_DISABLE void AddDigest(FName VersePackageName, const uLang::CUTF8String& DigestCode, const TCHAR* PackageProjectName, uint32 VerseVersion, const TArray<FName>& DigestDependencyPackageNames);

	// Records fingerprint for compiled packages
	const uLang::FSolFingerprint& GetLastBuildFingerprint(FName VersePackageName, const uLang::SBuildParams& BuildParams) const;
	AUTORTFM_DISABLE void SetLastBuildFingerprint(FName VersePackageName, const uLang::FSolFingerprint& Fingerprint, const uLang::SBuildParams& BuildParams);
	AUTORTFM_DISABLE void SetLastBuildPackageFingerprint(FName VersePackageName, const uLang::FSolFingerprint& Fingerprint);
	AUTORTFM_DISABLE TMap<FName, uLang::FSolFingerprint> GetLastBuildPackageFingerprints() const;

	// Removes all registered packages in the registry.
	AUTORTFM_DISABLE void Empty();

	//~ ASSET USAGE
	/** Null if the package is unknown.  The caller's share outlives the registry replacing or releasing the graph. */
	TSharedPtr<const UE::VersePackage::FAssetUsageGraph> GetPackageAssetUsage(FName VersePackageName) const;

	/** Stage usages from static analysis without overwriting current results, in case the compile turns out to fail. */
	AUTORTFM_DISABLE void StagePackageAssetUsage(FName VersePackageName, UE::VersePackage::FAssetUsageGraph&& AssetUsage);

	/**
	 * The `@preload` sets a digest's payload carries: the runtime registry's GetPackagePreloadableAssets for the digest's
	 * package, logging an error if that package is unknown. Resolving them finds objects, so this can't be called while a
	 * package serializes; UVerseDigest::PreSave takes them for the save.
	 */
	AUTORTFM_DISABLE SOLARIS_API static TArray<FPreloadAssetSet> GetDigestPreloads(const UVerseDigest& Digest);

#if WITH_EDITORONLY_DATA
	/**
	 * Stage the `@preload` sets a cooked digest's payload carried (GetDigestPreloads, as it was saved), for the
	 * registration of the digest's package to take; it is an error if none were staged by then.  Unlike the rest of
	 * the registry, callable from any thread: payloads load on the async loading thread.
	 */
	AUTORTFM_DISABLE static void StageDigestPreloads(const UVerseDigest& Digest, TArray<FPreloadAssetSet>&& PreloadableAssets);

	/** Takes what StageDigestPreloads staged for the digest. Returns `false` if nothing was. */
	AUTORTFM_DISABLE SOLARIS_API static bool TakeStagedDigestPreloads(const UVerseDigest& Digest, TArray<FPreloadAssetSet>& OutPreloadableAssets);
#endif // WITH_EDITORONLY_DATA

	/**
	 * Visits every soft object path the roots' Verse code reaches.  Each distinct path is visited once, in lexical
	 * order (if many paths come from the same UPackage they arrive consecutively).
	 */
	AUTORTFM_DISABLE void ForEachSoftObjectPathReachableFrom(const UE::VersePackage::FPackageSet& Roots, TFunctionRef<void(const FSoftObjectPath&)> Visitor) const;

	/** Call when build fails. */
	AUTORTFM_DISABLE void DiscardStagedAssetUsage();

	/** Call when build succeeds.  Any staged usages become source of truth. */
	AUTORTFM_DISABLE void CommitStagedAssetUsage();

	/**
	 * The package's soft object paths, filtered to those reachable from the roots (reachability is lazy + cached).
	 * Unset if package name is unknown.
	 */
	AUTORTFM_DISABLE TOptional<UE::VersePackage::FSoftObjectPathsView> GetSoftObjectPaths(FName VersePackageName,
		const UE::VersePackage::FPackageSet& Roots = UE::VersePackage::FPackageSet::All()) const;

	/** Whether the roots' Verse code reaches any soft object path in the given UPackage. */
	AUTORTFM_DISABLE bool IsAssetPackageReachableFrom(const UE::VersePackage::FPackageSet& Roots, FName AssetPackageName) const;

	/**
	 * Every verse class that, by itself or through any of its members, (transitively) reaches the given UPackage: the
	 * reverse of GetVerseClassAssetDependencies.  Returns `true` if any were found.
	 */
	AUTORTFM_DISABLE bool GetVerseClassesReferencingAsset(FName AssetPackageName, TArray<TPair<FName, uLang::CUTF8String>>& OutVerseClasses) const;

	// All compiled package names currently in the registry (diagnostics / enumeration).
	void GetAllCompiledPackageNames(TArray<FName>& OutPackageNames) const;

	/**
	 * The asset packages a generated Verse class and all of its members (transitively) depend on.
	 * Returns `false` if the class has no usage node.
	 */
	AUTORTFM_DISABLE bool GetVerseClassAssetDependencies(const UClass* VerseClass, TSet<FName>& OutAssetPackages) const;

	// Returns `true` if the entry exists, `false` otherwise.
	bool GetPackageDependencies(const FName VersePackageName, TArray<FName>& OutPackageDependencies) const;

	// Returns `true` if the entry was created, `false` otherwise.
	AUTORTFM_DISABLE bool SetPackageDependencies(const FName VersePackageName, const TArray<FName>& PackageDependencies);

	// Returns `true` if the entry exists, `false` otherwise.
	bool GetPackageUsedVniPackages(const FName VersePackageName, TArray<FName>& OutVniPackageNames) const;

	// Returns `true` if the entry was created, `false` otherwise.
	AUTORTFM_DISABLE bool SetPackageUsedVniPackages(const FName VersePackageName, const TArray<FName>& VniPackageNames);

	/**
	 * The `@preload` primary assets reachable from the package's code. Returns `false` if the package is unknown.
	 * Precondition: the AssetRegistry has processed the package's plugin and that plugin's dependencies. A preload it
	 * doesn't have is synchronously waited for, with a warning if that finds it; one it still doesn't have, or that has no
	 * primary asset id, is logged as an error and left out.
	 */
	AUTORTFM_DISABLE bool GetPackagePreloadDependencies(FName VersePackageName, TSet<FPrimaryAssetId>& OutPreloadDependencies) const;

	/**
	 * The `@preload` primary assets of each of the package's own `@preload` classes, as a digest's payload carries them.
	 * Same precondition and error handling as GetPackagePreloadDependencies. Returns `false` if the package is unknown.
	 */
	AUTORTFM_DISABLE bool GetPackagePreloadableAssets(FName VersePackageName, TArray<FPreloadAssetSet>& OutPreloadableAssets) const;

	AUTORTFM_DISABLE bool GetPackageExportedMetadata(const FName VersePackageName, uLang::TArray<uLang::SExportedMetadata>& OutEntries);
	AUTORTFM_DISABLE bool SetPackageExportedMetadata(const FName VersePackageName, const uLang::TArray<uLang::SExportedMetadata>& Entries);
	AUTORTFM_DISABLE uLang::TArray<uLang::SExportedMetadata> GetAllExportedMetadata();
	AUTORTFM_DISABLE int32 ClearAllPackagesExportedMetadata();

#if WITH_VERSE_COMPILER
	// Diagnostics from the package's last compile from source. Returns `false` if the package is unknown.
	AUTORTFM_DISABLE bool GetPackageBuildDiagnostics(FName VersePackageName, TArray<FSolDiagnostic>& OutDiagnostics) const;

	// Pass an empty array to clear a package's cached diagnostics.
	// Returns `false` if the package is unknown, in which case nothing is stored.
	AUTORTFM_DISABLE bool SetPackageBuildDiagnostics(FName VersePackageName, const TArray<FSolDiagnostic>& Diagnostics);

	// Statistics from the package's last compile from source. Returns `false` if the package is unknown.
	AUTORTFM_DISABLE bool GetPackageBuildStatistics(FName VersePackageName, uLang::SBuildStatistics& OutStatistics) const;

	// Pass a default-constructed value to clear. Returns `false` if the package is unknown.
	AUTORTFM_DISABLE bool SetPackageBuildStatistics(FName VersePackageName, const uLang::SBuildStatistics& Statistics);

	// Appends the package's `<localizes>` definitions and string literals. Returns `false` if the package is unknown.
	AUTORTFM_DISABLE bool GetPackageLocalizationInfo(FName VersePackageName, uLang::TArray<uLang::FSolLocalizationInfo>& OutLocalizationInfo, uLang::TArray<uLang::FSolLocalizationInfo>& OutStringInfo) const;

	// Returns `false` if the package is unknown, in which case nothing is stored.
	AUTORTFM_DISABLE bool SetPackageLocalizationInfo(FName VersePackageName, uLang::TArray<uLang::FSolLocalizationInfo>&& LocalizationInfo, uLang::TArray<uLang::FSolLocalizationInfo>&& StringInfo);
#endif // WITH_VERSE_COMPILER

	// Records the module-scoped persistent `var`s declared by the compiled verse package (may be empty).
	// Only packages compiled as source declare weak maps; entries for packages that were not rebuilt are
	// retained, so the totals stay complete across incremental builds.
	// Returns `true` if the entry exists, `false` otherwise.
	bool GetPackagePersistentWeakMaps(FName VersePackageName, TArray<FName>& OutWeakMaps, TArray<FName>& OutExternalWriteWeakMaps) const;

	// Returns `true` if the entry already existed, `false` otherwise.
	AUTORTFM_DISABLE bool SetPackagePersistentWeakMaps(FName VersePackageName, const TArray<FName>& WeakMaps, const TArray<FName>& ExternalWriteWeakMaps);


	// Records the redirects produced by the first build to include an external cooked package.
	void AddRedirects(FName VersePackageName, const TArray<FCoreRedirect>& Redirects);

	int32 GetNumGeneratedTypesForPackage(FName VersePackageName) const;
	Verse::EVersePackageCompiled IsCompiled(FName VersePackageName) const;
	AUTORTFM_DISABLE void ReleasePackage(FName VersePackageName);

	// DigestNotes are generated alongside an asset manifest, stored here, and retrieved to be prepended to the generated asset digest.
	AUTORTFM_DISABLE void AddDigestNotes(FName VersePackageName, const uLang::CUTF8String& DigestNotes);
	const uLang::CUTF8String* GetDigestNotes(FName VersePackageName) const;
	void ResetDigests(FName VersePackageName);

	// VHR currently relies on full (non-digest) asset manifests being saved in cooked packages, rather than regenerating them itself.
	// (This is a workaround for the server losing track of asset name casing. If that can be preserved, the server could regenerate the manifest.)
	// They are generated for uncooked packages, stored here, and retrieved to be saved in the generated UVerseDigest.
	// They are then loaded from cooked packages, stored here, and retrieved by VHR builds.
	void AddManifest(FName VersePackageName, const uLang::CUTF8String& Manifest, const TSet<uLang::CUTF8String>& InDependencyPackages, const TSet<FSoftObjectPath>& InClassImports);
	// Copies the manifest out of a cooked digest without retaining the digest or its package.
	void CacheManifestFromDigest(FName VersePackageName, const UVerseDigest* Digest);
	const uLang::CUTF8String* GetManifest(FName VersePackageName, TSet<uLang::CUTF8String>* Dependencies, TSet<FSoftObjectPath>* ClassImports);
	AUTORTFM_DISABLE void ResetManifest(FName VersePackageName);

#if WITH_VERSE_COMPILER
	UVerseDigest* FindDigestObject(FName VersePackageName) const;
#endif // WITH_VERSE_COMPILER
	void GatherAllGeneratedTypesForPackage(FName VersePackageName, TArray<UObject*>& OutGeneratedTypes) const;
#if WITH_EDITORONLY_DATA
	bool HasRedirects(FName VersePackageName) const;
#if WITH_VERSE_BPVM
	AUTORTFM_DISABLE void GatherAllModuleScopedInstances(TArray<FModuleScopedInstance>& OutInstances, UClass* SubTypeOf = nullptr, FName VersePackageNameToFilterBy = NAME_None) const;
	AUTORTFM_DISABLE void GatherAllEditableClasses(TArray<UVerseClass*>& OutClasses, UClass* SubTypeOf = nullptr, FName VersePackageNameToFilterBy = NAME_None) const;
#endif
#endif

	//~ Begin FGCObject interface
	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
	virtual FString GetReferencerName() const override;
	//~ End FGCObject interface

private:

	struct AUTORTFM_DISABLE FCompiledPackage
	{
		FCompiledPackage();
		FCompiledPackage(FCompiledPackage&&);
		FCompiledPackage& operator=(FCompiledPackage&&);
		~FCompiledPackage();

		void Register(UObject* Object);
		void ReleaseGeneratedTypes(FName VersePackageName);
#if WITH_EDITORONLY_DATA && WITH_VERSE_BPVM
		void GatherAllModuleScopedInstances(TArray<FModuleScopedInstance>& OutInstances, UClass* SubTypeOf = nullptr) const;
		void GatherAllEditableClasses(TArray<UVerseClass*>& OutClasses, UClass* SubTypeOf = nullptr) const;
#endif

		bool bWasLoaded = false;

		TArray<TObjectPtr<UObject>> RetainedObjects;

		/**
		 * What the package's last compile recorded about its asset usage. For a package loaded cooked this holds only
		 * the edge-less `@preload` nodes staged from its digest's payload (StageDigestPreloads).
		 *
		 * Shared so that a graph handed out stays where it is as Packages changes, and outlives its replacement.
		 * Never null: it starts empty, and a compile replaces it rather than changing it.
		 */
		TSharedPtr<const UE::VersePackage::FAssetUsageGraph> AssetUsage = MakeShared<UE::VersePackage::FAssetUsageGraph>();

		TArray<FCoreRedirect> Redirects;

		// We also cache the per-package dependencies here because we don't want to have to look these up and at the
		// time of the build itself, these are up-to-date.
		TArray<FName> PackageDependencies;

		// Full VNI package names used by the package; `PackageDependencies` only keeps their plugin names.
		TArray<FName> UsedVniPackages;

		/// Records package usages that reference any definitions with the `@export_metadata` attribute.
		uLang::TArray<uLang::SExportedMetadata> PackageExportedMetadataMap;

		// Optional Verse source code for the digest representing this package
		TObjectPtr<UVerseDigest> Digest = nullptr;
		uLang::CUTF8String DigestNotes;

		// Fingerprint of the package when built with SBuildParams::_bGenerateDigests=true
		uLang::FSolFingerprint DigestGenerationFingerprint;
		// Fingerprint of the package when code is generated and linked (SBuildParams::_bGenerateCode=true and SBuildParams::_bGenerateDigests=true)
		uLang::FSolFingerprint CodeGenerationFingerprint;
		// Fingerprint of the package without its dependencies, as of its last build
		uLang::FSolFingerprint PackageFingerprint;

#if WITH_VERSE_COMPILER
		/// Diagnostics emitted the last time this package was compiled from source, replayed while
		/// incremental builds skip it.
		TArray<FSolDiagnostic> BuildDiagnostics;

		/// Statistics this package contributed at its last compile from source, replayed by a build that
		/// compiles nothing.
		uLang::SBuildStatistics BuildStatistics;

		/// Records the `<localizes>` definitions and string literals for the package.
		uLang::TArray<uLang::FSolLocalizationInfo> LocalizationInfo;
		uLang::TArray<uLang::FSolLocalizationInfo> StringInfo;
#endif // WITH_VERSE_COMPILER

		// Module-scoped persistent `var`s declared by this package, by full Verse path.
		// The externally writable ones are recorded in both arrays.
		TArray<FName> PersistentWeakMaps;
		TArray<FName> PersistentExternalWriteWeakMaps;
	};

	AUTORTFM_DISABLE void Register(FName VersePackageName, FCompiledPackage& CompiledPackage, UObject* GeneratedType);

	//~ ASSET USAGE SUBROUTINES

	/** Called by CommitStagedAssetUsage. */
	AUTORTFM_DISABLE bool SetPackageAssetUsage(FName VersePackageName, UE::VersePackage::FAssetUsageGraph&& AssetUsage);

	/** Applies invalidations */
	AUTORTFM_DISABLE void OnPackageAssetUsageChanged(FName VersePackageName);

	using FReachableNodeVisitor = TFunctionRef<void(const UE::VersePackage::FAssetUsageNodeKey&, const FCompiledPackage&, const UE::VersePackage::FAssetUsageNode&)>;

	/**
	 * Returns the set of packages the traversal visited, or tried to visit but wasn't compiled (conclusions drawn by
	 * the visitor become invalid upon (re-)compilation of any VPackage in that set).
	 */
	AUTORTFM_DISABLE TSet<FName> ForEachNodeReachableFrom(TArray<UE::VersePackage::FAssetUsageNodeKey>&& Roots, FReachableNodeVisitor Visitor) const;
	AUTORTFM_DISABLE TSet<FName> ForEachNodeReachableFrom(const UE::VersePackage::FPackageSet& Roots, FReachableNodeVisitor Visitor) const;

	void CollectPackageNodes(FName VersePackageName, TArray<UE::VersePackage::FAssetUsageNodeKey>& OutNodes) const;

	/** Finds the usage node a generated class corresponds to. Null if it has none. */
	AUTORTFM_DISABLE const UE::VersePackage::FAssetUsageNode* FindClassNode(const UClass* VerseClass, UE::VersePackage::FAssetUsageNodeKey& OutKey) const;

	/** The (cached) used masks of every package the roots reach.  Roots must be finite: All() is unfiltered. */
	AUTORTFM_DISABLE const UE::VersePackage::FReachabilityCache& ResolveUsed(const UE::VersePackage::FPackageSet& Roots) const;

	/** Builds the reverse edge index on first use after invalidation. */
	AUTORTFM_DISABLE const TMap<UE::VersePackage::FAssetUsageNodeKey, TArray<UE::VersePackage::FAssetUsageNodeKey>>& GetReferencers() const;

	// FAssetsPackage encapsulates the data generated from the asset reflection process of a package. This data is stored also in UVerseDigest on cook
	struct FAssetsPackage
	{
		void SetFromDigest(const UVerseDigest* Digest);
		uLang::CUTF8String Manifest;
		TSet<uLang::CUTF8String> DependencyPackages;
		TSet<FSoftObjectPath> ClassImports;
	};

	// All known packages, indexed by AST package name
	TMap<FName, FCompiledPackage> Packages;
	// All known asset packages, indexed by AST package name
	TMap<FName, FAssetsPackage> AssetsPackages;

	//~ ASSET USAGE STATE
	/** The latest build's usage, until it is committed or discarded. */
	TMap<FName, UE::VersePackage::FAssetUsageGraph> StagedAssetUsage;

	//~ These are lazy, mutable because they are caches over the entries above.

	/**
	 * TUniquePtr so that view-held addresses are stable across unrelated addition of other entries (which keeps the
	 * const accessors free of observable side-effects).
	 */
	mutable TArray<TUniquePtr<UE::VersePackage::FReachabilityCache>> ReachabilityCache;

	mutable TOptional<TMap<UE::VersePackage::FAssetUsageNodeKey, TArray<UE::VersePackage::FAssetUsageNodeKey>>> ReferencersCache;
};
