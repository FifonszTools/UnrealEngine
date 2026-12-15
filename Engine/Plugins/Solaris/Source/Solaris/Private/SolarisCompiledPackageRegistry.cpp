// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SolarisCompiledPackageRegistry.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Async/TransactionallySafeMutex.h"
#include "Misc/ScopeLock.h"
#include "Modules/ModuleManager.h"
#include "SolarisCVars.h"
#include "SolarisModule.h"
#include "SolarisRuntime.h"
#include "UObject/MetaData.h"
#include "UObject/ObjectKey.h"
#include "ULangUEUtils.h"
#include "uLang/Semantics/VersePathUtils.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMPackageName.h"
#include "VerseDigest.h"

DEFINE_LOG_CATEGORY_STATIC(LogSolarisCompiledPackageRegistry, Log, All);

FCompiledPackageRegistry::FCompiledPackageRegistry()
{
	Packages.Reserve(32);
}

FCompiledPackageRegistry::~FCompiledPackageRegistry() = default;

void FCompiledPackageRegistry::AddEmptyPackage(FName VersePackageName)
{
	Packages.FindOrAdd(VersePackageName);
}

void FCompiledPackageRegistry::AddCompiledUPackage(UPackage* Package)
{
	FName VersePackageName = Verse::FPackageName::GetVersePackageNameFromUPackagePath(Package->GetFName());
	FCompiledPackage& CompiledPackage = Packages.FindOrAdd(VersePackageName);
	const bool bWasLoaded = Package->HasAnyFlags(RF_WasLoaded);
	check(bWasLoaded || !CompiledPackage.bWasLoaded); // Don't allow a change of heart
	CompiledPackage.bWasLoaded = bWasLoaded;
	ForEachObjectWithOuter(Package, [this, &CompiledPackage, &VersePackageName](UObject* GeneratedType)
	{
		Register(VersePackageName, CompiledPackage, GeneratedType);
	}, EGetObjectsFlags::None);
}

#if WITH_EDITORONLY_DATA
namespace
{
	/**
	 * What loaded digests' payloads carried, keyed by digest, until their packages are registered. Not a member:
	 * payloads load on the async loading thread, possibly before the runtime has created its registry.
	 */
	FTransactionallySafeMutex StagedDigestPreloadsMutex;
	TMap<FObjectKey, TArray<FPreloadAssetSet>> StagedDigestPreloads;

	/**
	 * The prefix node paths had before they became package-relative (e.g. "Fortnite.com.Devices." for a package at
	 * "/Fortnite.com/Devices").  Empty if Package has no Verse class to read its Verse path from.
	 */
	FString GetLegacyNodePathPrefix(const UPackage& Package)
	{
		FString Prefix;
		ForEachObjectWithOuterBreakable(&Package, [&Prefix](UObject* Object)
		{
			const UVerseClass* Class = Cast<UVerseClass>(Object);
			if (!Class || Class->MangledPackageVersePath.IsNone())
			{
				return true;
			}
			Prefix = Verse::Names::Private::UnmangleCasedName(Class->MangledPackageVersePath);
			return false;
		}, EGetObjectsFlags::None);

		if (Prefix.IsEmpty())
		{
			return Prefix;
		}
		Prefix.RemoveFromStart(TEXT("/"));
		Prefix.ReplaceInline(TEXT("/"), TEXT("."));
		Prefix += TEXT('.');
		return Prefix;
	}
}
#endif // WITH_EDITORONLY_DATA

void FCompiledPackageRegistry::Register(FName VersePackageName, FCompiledPackage& CompiledPackage, UObject* GeneratedType)
{
	using namespace UE::VersePackage;

	UVerseDigest* Digest = Cast<UVerseDigest>(GeneratedType);
	// A package can be added again without having been released, re-registering digests that already contributed.
	const bool bNewDigest = Digest && CompiledPackage.Digest != Digest;
	CompiledPackage.Register(GeneratedType);

	if (Digest)
	{
		AssetsPackages.FindOrAdd(VersePackageName).SetFromDigest(Digest);

#if WITH_EDITORONLY_DATA
		// The list of preload assets is coalesced at publish-time to a JSON file, and it's expected that this will
		// include the preload assets of cooked packages as well as source ones.
		if (CompiledPackage.bWasLoaded && bNewDigest && Verse::bProcessPreloadAttributes)
		{
			TArray<FPreloadAssetSet> PreloadableAssets;
			if (TakeStagedDigestPreloads(*Digest, PreloadableAssets))
			{
				// Temporary: upgrades digests cooked before node paths became package-relative, for internal development
				// that reuses such a cook.  Shipped projects are recooked with every UEFN release.
				const FString LegacyPathPrefix = GetLegacyNodePathPrefix(*Digest->GetPackage());
				for (FPreloadAssetSet& PreloadSet : PreloadableAssets)
				{
					PreloadSet.VersePath.RemoveFromStart(LegacyPathPrefix, ESearchCase::CaseSensitive);
				}

				FAssetUsageNodeMap Nodes;
				Nodes.Reserve(PreloadableAssets.Num());
				for (FPreloadAssetSet& PreloadSet : PreloadableAssets)
				{
					Nodes.Add(FULangConversionUtils::FStringToULangStr(PreloadSet.VersePath), FAssetUsageNode(PreloadSet.PreloadAssets.Array()));
				}
				// `@preload` classes are defined at module scope, where nothing can be private.
				TIndexedBitArray<FAssetUsageNodeIndex> PackagePrivateNodes(false, Nodes.Num());
				CompiledPackage.AssetUsage = MakeShared<FAssetUsageGraph>(FSoftObjectPaths{},
					TIndexedArray<FAssetUsageImportIndex, FAssetUsageNodeKey>{}, MoveTemp(Nodes), MoveTemp(PackagePrivateNodes));
				OnPackageAssetUsageChanged(VersePackageName);
			}
			else
			{
				UE_LOGF(LogSolarisCompiledPackageRegistry, Error, "Cooked digest `%ls` staged no `@preload` sets as it loaded (was its payload loaded?); %ls contributes no preloads.",
					*Digest->GetPathName(),
					*VersePackageName.ToString());
			}
		}
#endif // WITH_EDITORONLY_DATA
	}
}

TArray<FPreloadAssetSet> FCompiledPackageRegistry::GetDigestPreloads(const UVerseDigest& Digest)
{
	const FName VersePackageName = Verse::FPackageName::GetVersePackageNameFromUPackagePath(Digest.GetPackage()->GetFName());
	TArray<FPreloadAssetSet> PreloadableAssets;
	if (VersePackageName == NAME_None)
	{
		UE_LOGF(LogSolarisCompiledPackageRegistry, Error,
			"GetDigestPreloads could not resolve VPackage name for UPackage %ls", *Digest.GetPackage()->GetName())
		return PreloadableAssets;
	}
	const FCompiledPackageRegistry& Registry = FModuleManager::GetModuleChecked<FSolarisModule>(TEXT("Solaris")).GetSolarisRuntime()->GetCompiledPackageRegistry();
	if (!Registry.GetPackagePreloadableAssets(VersePackageName, PreloadableAssets))
	{
		UE_LOGF(LogSolarisCompiledPackageRegistry, Error,
			"GetDigestPreloads for %ls: Verse package %ls is unknown to the compiled package registry.",
			*Digest.GetPathName(), *VersePackageName.ToString());
	}
	return PreloadableAssets;
}

#if WITH_EDITORONLY_DATA
void FCompiledPackageRegistry::StageDigestPreloads(const UVerseDigest& Digest, TArray<FPreloadAssetSet>&& PreloadableAssets)
{
	if (!Verse::bProcessPreloadAttributes)
	{
		return;
	}

	UE::TScopeLock Lock(StagedDigestPreloadsMutex);
	StagedDigestPreloads.Add(FObjectKey(&Digest), MoveTemp(PreloadableAssets));
}

bool FCompiledPackageRegistry::TakeStagedDigestPreloads(const UVerseDigest& Digest, TArray<FPreloadAssetSet>& OutPreloadableAssets)
{
	UE::TScopeLock Lock(StagedDigestPreloadsMutex);
	return StagedDigestPreloads.RemoveAndCopyValue(FObjectKey(&Digest), OutPreloadableAssets);
}
#endif // WITH_EDITORONLY_DATA

namespace
{
	/**
	 * The preload's primary asset id, or an invalid one (logged as an error) if it has none. An asset the AssetRegistry
	 * doesn't have is waited for, with a warning if that finds it: the preloads of QueriedPackageName were requested
	 * before the AssetRegistry had processed the plugin containing it.
	 */
	FPrimaryAssetId ResolvePreload(const FSoftObjectPath& ObjectPath, const FString& ClassVersePath, FName QueriedPackageName)
	{
		IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();
		FAssetData AssetData = AssetRegistry.GetAssetByObjectPath(ObjectPath);
		if (!AssetData.IsValid())
		{
			AssetRegistry.WaitForPackage(ObjectPath.GetLongPackageName());
			AssetData = AssetRegistry.GetAssetByObjectPath(ObjectPath);
			if (!AssetData.IsValid())
			{
				UE_LOGF(LogSolarisCompiledPackageRegistry, Error, "`@preload` asset `%ls` in `%ls` is not in the AssetRegistry, even after waiting for its package; it is missing from the preloads of %ls.",
					*ObjectPath.ToString(),
					*ClassVersePath,
					*QueriedPackageName.ToString());
				return FPrimaryAssetId();
			}
			UE_LOGF(LogSolarisCompiledPackageRegistry, Warning, "`@preload` asset `%ls` in `%ls` was only in the AssetRegistry after waiting for its package: the preloads of %ls were requested before the AssetRegistry had processed the plugin containing it.",
				*ObjectPath.ToString(),
				*ClassVersePath,
				*QueriedPackageName.ToString());
		}

		const FPrimaryAssetId PreloadId = AssetData.GetPrimaryAssetId();
		UE_CLOGF(!PreloadId.IsValid(), LogSolarisCompiledPackageRegistry, Log, "`@preload` asset `%ls` in `%ls` has no primary asset id; it is missing from the preloads of %ls.",
			*ObjectPath.ToString(),
			*ClassVersePath,
			*QueriedPackageName.ToString());
		return PreloadId;
	}

	/**
	 * Adds the preloads of the node at ClassVersePath to OutPreloads, upgrading the node to them in place if every one
	 * resolves. A node with a miss keeps its paths rather than settling into an incomplete set, so the next call
	 * resolves it again.
	 */
	void ResolvePreloads(const UE::VersePackage::FSoftObjectPaths& Paths, const uLang::CUTF8String& ClassVersePath, const UE::VersePackage::FAssetUsageNode& Node,
		FName QueriedPackageName, TSet<FPrimaryAssetId>& OutPreloads)
	{
		using namespace UE::VersePackage;

		const FAssetUsageNode::FPreloads& Preloads = Node.GetPreloads();
		if (const TArray<FPrimaryAssetId>* ResolvedPreloads = Preloads.TryGet<TArray<FPrimaryAssetId>>())
		{
			OutPreloads.Append(*ResolvedPreloads);
			return;
		}
		const TArray<FSoftObjectPathIndex>& PreloadIndices = Preloads.Get<TArray<FSoftObjectPathIndex>>();
		if (PreloadIndices.IsEmpty())
		{
			return;
		}

		const FString ClassVersePathString = FULangConversionUtils::ULangStrToFString(ClassVersePath);
		TArray<FPrimaryAssetId> ResolvedPreloads;
		bool bAnyUnresolved = false;
		Paths.ForEach(PreloadIndices, [&ClassVersePathString, QueriedPackageName, &ResolvedPreloads, &bAnyUnresolved](const FSoftObjectPath& ObjectPath)
		{
			if (const FPrimaryAssetId PreloadId = ResolvePreload(ObjectPath, ClassVersePathString, QueriedPackageName); PreloadId.IsValid())
			{
				ResolvedPreloads.Add(PreloadId);
			}
			else
			{
				bAnyUnresolved = true;
			}
		});
		OutPreloads.Append(ResolvedPreloads);
		if (!bAnyUnresolved)
		{
			Node.UpgradePreloads(MoveTemp(ResolvedPreloads));
		}
	}
}

void FCompiledPackageRegistry::SetGeneratedTypes(FName VersePackageName, const TArray<TObjectPtr<UObject>>& Types, const TArray<FCoreRedirect>& Redirects)
{
	UE_LOGF(LogSolarisCompiledPackageRegistry, Log, "FCompiledPackageRegistry::SetGeneratedTypes(%ls, %i types, %i redirects)",
		*VersePackageName.ToString(),
		Types.Num(),
		Redirects.Num());

	FCompiledPackage& CompiledPackage = Packages.FindOrAdd(VersePackageName);
	CompiledPackage.ReleaseGeneratedTypes(VersePackageName);
	for (UObject* Type : Types)
	{
		Register(VersePackageName, CompiledPackage, Type);
	}
	CompiledPackage.Redirects = Redirects;
	FCoreRedirects::AddRedirectList(CompiledPackage.Redirects, VersePackageName.ToString());
}

void FCompiledPackageRegistry::AddRedirects(FName VersePackageName, const TArray<FCoreRedirect>& Redirects)
{
	FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName);
	if (ensureMsgf(CompiledPackage != nullptr, TEXT("External Verse package %s was included in a build before being loaded"), *VersePackageName.ToString()))
	{
		if (ensureMsgf(CompiledPackage->Redirects.IsEmpty(), TEXT("Redirects for external Verse package %s have already been registered"), *VersePackageName.ToString()))
		{
			CompiledPackage->Redirects = Redirects;
			FCoreRedirects::AddRedirectList(CompiledPackage->Redirects, VersePackageName.ToString());
		}
	}
}

void FCompiledPackageRegistry::FCompiledPackage::Register(UObject* GeneratedType)
{
	// Don't add default objects.  We get these when loading packages
	if (GeneratedType->HasAllFlags(RF_ClassDefaultObject))
	{
		return;
	}

	// If it's a digest, store it in a special place
	if (UVerseDigest* NewDigest = Cast<UVerseDigest>(GeneratedType))
	{
		Digest = NewDigest;
		return;
	}

	RetainedObjects.Add(GeneratedType);
}

void FCompiledPackageRegistry::FCompiledPackage::ReleaseGeneratedTypes(FName VersePackageName)
{
	UE_LOGF(LogSolarisCompiledPackageRegistry, Log, "ReleaseGeneratedTypes(%ls) releasing %i retained objects from %ls package.",
		*VersePackageName.ToString(),
		RetainedObjects.Num(),
		bWasLoaded ? TEXT("loaded") : TEXT("non-loaded"));

	bWasLoaded = false;
	RetainedObjects.Reset();
	FCoreRedirects::RemoveRedirectList(Redirects, VersePackageName.ToString());
}

#if WITH_EDITORONLY_DATA && WITH_VERSE_BPVM
void FCompiledPackageRegistry::FCompiledPackage::GatherAllModuleScopedInstances(TArray<FModuleScopedInstance>& OutInstances, UClass* SubTypeOf /*= nullptr*/) const
{
	for (UObject* Obj : RetainedObjects)
	{
		if (UVerseClass* VerseClass = Cast<UVerseClass>(Obj))
		{
			if (VerseClass->IsVerseModule())
			{
				// Module scoped instances live on the CDO
				UObject* CDO = VerseClass->GetDefaultObject();
				check(CDO);

				for (TFieldIterator<FObjectProperty> It(VerseClass, EFieldIteratorFlags::ExcludeSuper); It; ++It)
				{
					UVerseClass* PropertyClass = Cast<UVerseClass>(It->PropertyClass);
					// Is this an interface? (interfaces use UObject as PropertyClass)
					if (It->PropertyClass == UObject::StaticClass())
					{
						static const FName NAME_ObjectMustImplement(TEXT("ObjectMustImplement"));
						FString VerseClassPath = It->GetOwnerProperty()->GetMetaData(NAME_ObjectMustImplement);
						if (!VerseClassPath.IsEmpty())
						{
							// We know that only one class path is stored in the metadata, so go ahead and look it up
							UVerseClass* InterfaceClass = FindObject<UVerseClass>(nullptr, *VerseClassPath);
							if (ensure(InterfaceClass)) // The code generator must ensure there's proper ObjectMustImplement metadata in WITH_EDITORONLY_DATA builds
							{
								PropertyClass = InterfaceClass;
							}
						}
					}

					// We are just interested in Verse classes
					if (!PropertyClass)
					{
						continue;
					}

					// Filter by desired subtype if provided
					// IMPORTANT: We filter the PropertyClass of the property, NOT the class of the instance itself
					// This is because we're looking for instances that would be compatible with the definition in a static sense, NOT that happen to be compatible with the assigned value
					if (SubTypeOf)
					{
						if (!PropertyClass->IsChildOf(SubTypeOf) && !PropertyClass->ImplementsInterface(SubTypeOf))
						{
							continue;
						}
					}

					// We found a match!
					const UE::Core::FVersePath ModuleVersePath = VerseClass->GetVersePath();
					if (ModuleVersePath.IsValid())
					{
						const FString VerseName = Verse::Names::UEPropToVerseName(It->GetFName());
						UE::Core::FVersePath InstanceVersePath;
						if (UE::Core::FVersePath::TryMake(InstanceVersePath, ModuleVersePath.ToString() / VerseName))
						{
							OutInstances.Add({ InstanceVersePath, PropertyClass, It->GetObjectPropertyValue_InContainer(CDO) });
						}
					}
				}
			}
		}
	}
}

void FCompiledPackageRegistry::FCompiledPackage::GatherAllEditableClasses(TArray<UVerseClass*>& OutClasses, UClass* SubTypeOf /* = nullptr*/) const
{
	for (UObject* Obj : RetainedObjects)
	{
		if (UVerseClass* VerseClass = Cast<UVerseClass>(Obj))
		{
			if (!VerseClass->IsVerseModule() && !VerseClass->HasAnyClassFlags(CLASS_Interface | CLASS_Abstract))
			{
				// Filter by desired subtype if provided
				if (SubTypeOf)
				{
					if (!VerseClass->IsChildOf(SubTypeOf) && !VerseClass->ImplementsInterface(SubTypeOf))
					{
						continue;
					}
				}

				// Check if this class is editable
				bool bEditable = true;
				if (!VerseClass->IsConcrete())
				{
					for (const FProperty* Property = VerseClass->PropertyLink; Property; Property = Property->PropertyLinkNext)
					{
						// If there's any property that has no default and is also not editable, we can't use it,
						// unless the class or a super class supplies a default with <override>
						if ((Property->PropertyFlags & (CPF_RequiredParm | CPF_Edit)) == CPF_RequiredParm && !VerseClass->IsPropertyWrittenByInitCDO(Property))
						{
							bEditable = false;
							break;
						}
					}
				}

				if (bEditable)
				{
					// We found a match!
					OutClasses.Add(VerseClass);
				}
			}
		}
	}
}
#endif // WITH_EDITORONLY_DATA

int32 FCompiledPackageRegistry::GetNumGeneratedTypesForPackage(FName VersePackageName) const
{
	const FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName);
	return CompiledPackage ? CompiledPackage->RetainedObjects.Num() : 0;
}

Verse::EVersePackageCompiled FCompiledPackageRegistry::IsCompiled(FName VersePackageName) const
{
	const FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName);
	if (!CompiledPackage)
	{
		return Verse::EVersePackageCompiled::None;
	}
	// A package can generate no types and still be fully built, ie a module with no reflectable assets gets an `/Assets`
	// package whose only export is its digest (SOL-7873), which should be considered compiled. Restricted to entries whose
	// UPackages were registered from cooked output, so a digest added in-process (eg a reset manifest, or the
	// compile-failure digest fallback) does not by itself make an otherwise empty entry report as compiled
	const bool bHasLoadedDigest = CompiledPackage->bWasLoaded && CompiledPackage->Digest != nullptr;
	if (CompiledPackage->RetainedObjects.IsEmpty() && !bHasLoadedDigest)
	{
		return Verse::EVersePackageCompiled::None;
	}
	return CompiledPackage->bWasLoaded ? Verse::EVersePackageCompiled::Loaded : Verse::EVersePackageCompiled::Compiled;
}

void FCompiledPackageRegistry::ReleasePackage(FName VersePackageName)
{
	FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName);
	if (CompiledPackage)
	{
		CompiledPackage->ReleaseGeneratedTypes(VersePackageName);
		Packages.Remove(VersePackageName);
		OnPackageAssetUsageChanged(VersePackageName);
	}
}

void FCompiledPackageRegistry::GatherAllGeneratedTypesForPackage(FName VersePackageName, TArray<UObject*>& OutGeneratedTypes) const
{
	const FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName);
	if (CompiledPackage)
	{
		OutGeneratedTypes.Append(CompiledPackage->RetainedObjects);
	}
}

#if WITH_EDITORONLY_DATA
bool FCompiledPackageRegistry::HasRedirects(FName VersePackageName) const
{
	const FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName);
	return CompiledPackage ? CompiledPackage->Redirects.Num() > 0 : false;
}

#if WITH_VERSE_BPVM
void FCompiledPackageRegistry::GatherAllModuleScopedInstances(TArray<FModuleScopedInstance>& OutInstances, UClass* SubTypeOf /*= nullptr*/, FName VersePackageNameToFilterBy /*= NAME_None*/) const
{
	if (VersePackageNameToFilterBy != NAME_None)
	{
		const FCompiledPackage* CompiledPackage = Packages.Find(VersePackageNameToFilterBy);
		if (CompiledPackage)
		{
			CompiledPackage->GatherAllModuleScopedInstances(OutInstances, SubTypeOf);
		}
	}
	else
	{
		for (const TPair<FName, FCompiledPackage>& CompiledPackage : Packages)
		{
			CompiledPackage.Value.GatherAllModuleScopedInstances(OutInstances, SubTypeOf);
		}
	}
}

void FCompiledPackageRegistry::GatherAllEditableClasses(TArray<UVerseClass*>& OutClasses, UClass* SubTypeOf /* = nullptr*/, FName VersePackageNameToFilterBy /*=NAME_None*/) const
{
	if (VersePackageNameToFilterBy != NAME_None)
	{
		const FCompiledPackage* CompiledPackage = Packages.Find(VersePackageNameToFilterBy);
		if (CompiledPackage)
		{
			CompiledPackage->GatherAllEditableClasses(OutClasses, SubTypeOf);
		}
	}
	else
	{
		for (const TPair<FName, FCompiledPackage>& CompiledPackage : Packages)
		{
			CompiledPackage.Value.GatherAllEditableClasses(OutClasses, SubTypeOf);
		}
	}
}
#endif // WITH_VERSE_BPVM
#endif // WITH_EDITORONLY_DATA

void FCompiledPackageRegistry::AddDigest(FName VersePackageName, const uLang::CUTF8String& DigestCode, const TCHAR* PackageProjectName, uint32 VerseVersion, const TArray<FName>& DigestDependencyPackageNames)
{
	FCompiledPackage& CompiledPackage = Packages.FindOrAdd(VersePackageName);
	TObjectPtr<UVerseDigest>& PackageDigest = CompiledPackage.Digest;
	if (!PackageDigest)
	{
		FString VersePackageNameStr = VersePackageName.ToString();
		UPackage* DigestPackage = FSolarisRuntime::FindOrCreateMetadataPackage(*VersePackageNameStr, FSolarisRuntime::DigestName);
		PackageDigest = NewObject<UVerseDigest>(DigestPackage, UVerseDigest::StaticClass(), FSolarisRuntime::DigestName, RF_Public);
	}
	PackageDigest->DigestCode.SetNumUninitialized(DigestCode.ByteLen());
	FMemory::Memcpy(PackageDigest->DigestCode.GetData(), DigestCode.AsUTF8(), DigestCode.ByteLen());
	PackageDigest->ProjectName = PackageProjectName;
	PackageDigest->VerseVersion = VerseVersion;
	PackageDigest->DigestDependencyPackageNames = DigestDependencyPackageNames;

	TSet<uLang::CUTF8String> Dependencies;
	TSet<FSoftObjectPath> ClassImports;

	if (const uLang::CUTF8String* ManifestCode = GetManifest(VersePackageName, &Dependencies, &ClassImports))
	{
		PackageDigest->ManifestCode.SetNumUninitialized(ManifestCode->ByteLen());
		FMemory::Memcpy(PackageDigest->ManifestCode.GetData(), ManifestCode->AsUTF8(), ManifestCode->ByteLen());

		for (const uLang::CUTF8String& Dep : Dependencies)
		{
			FManifestDependency& DepCopy = PackageDigest->DependencyPackages.AddDefaulted_GetRef();
			DepCopy.Dependency.SetNumUninitialized(Dep.ByteLen());
			FMemory::Memcpy(DepCopy.Dependency.GetData(), Dep.AsUTF8(), Dep.ByteLen());
		}

		PackageDigest->ClassImports = ClassImports;
	}
}

void FCompiledPackageRegistry::AddDigestNotes(FName VersePackageName, const uLang::CUTF8String& DigestNotes)
{
	FCompiledPackage& CompiledPackage = Packages.FindOrAdd(VersePackageName);
	CompiledPackage.DigestNotes = DigestNotes;
}

const uLang::CUTF8String* FCompiledPackageRegistry::GetDigestNotes(FName VersePackageName) const
{
	if (const FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName))
	{
		if (!CompiledPackage->DigestNotes.IsEmpty())
		{
			return &CompiledPackage->DigestNotes;
		}
	}

	return nullptr;
}

void FCompiledPackageRegistry::ResetDigests(FName VersePackageName)
{
	if (FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName))
	{
		CompiledPackage->Digest = nullptr;
		CompiledPackage->DigestNotes.Reset();
	}
}

const uLang::FSolFingerprint& FCompiledPackageRegistry::GetLastBuildFingerprint(FName VersePackageName, const uLang::SBuildParams& BuildParams) const
{
	if (const FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName))
	{
		// Prefer the code generation fingerprint compared to the digest since we typically generate 
		// both code and digests at the same time, but it is common to only generate digests and not code
		if (BuildParams._bGenerateCode)
		{
			return CompiledPackage->CodeGenerationFingerprint;
		}
		else if (BuildParams._bGenerateDigests)
		{
			return CompiledPackage->DigestGenerationFingerprint;
		}
	}
	return uLang::FSolFingerprint::Zero;
}

void FCompiledPackageRegistry::SetLastBuildFingerprint(FName VersePackageName, const uLang::FSolFingerprint& Fingerprint, const uLang::SBuildParams& BuildParams)
{
	if (FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName))
	{
		if (BuildParams._bGenerateDigests)
		{
			CompiledPackage->DigestGenerationFingerprint= Fingerprint;
		}
		if (BuildParams._bGenerateCode)
		{
			CompiledPackage->CodeGenerationFingerprint = Fingerprint;
		}
	}
}

void FCompiledPackageRegistry::SetLastBuildPackageFingerprint(FName VersePackageName, const uLang::FSolFingerprint& Fingerprint)
{
	if (FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName))
	{
		CompiledPackage->PackageFingerprint = Fingerprint;
	}
}

TMap<FName, uLang::FSolFingerprint> FCompiledPackageRegistry::GetLastBuildPackageFingerprints() const
{
	TMap<FName, uLang::FSolFingerprint> Fingerprints;
	for (const TPair<FName, FCompiledPackage>& Pair : Packages)
	{
		if (Pair.Value.PackageFingerprint != uLang::FSolFingerprint::Zero)
		{
			Fingerprints.Add(Pair.Key, Pair.Value.PackageFingerprint);
		}
	}
	return Fingerprints;
}

void FCompiledPackageRegistry::Empty()
{
	for (TPair<FName, FCompiledPackage>& Pair : Packages)
	{
		FName PackageName = Pair.Key;
		FCompiledPackage& CompiledPackage = Pair.Value;
		CompiledPackage.ReleaseGeneratedTypes(PackageName);
	}
	Packages.Empty();
	AssetsPackages.Empty();
	StagedAssetUsage.Empty();
	ReachabilityCache.Empty();
	ReferencersCache.Reset();
}

/* Asset usage
 *****************************************************************************/

void FCompiledPackageRegistry::StagePackageAssetUsage(FName VersePackageName, UE::VersePackage::FAssetUsageGraph&& AssetUsage)
{
	StagedAssetUsage.Add(VersePackageName, MoveTemp(AssetUsage));
}

void FCompiledPackageRegistry::DiscardStagedAssetUsage()
{
	StagedAssetUsage.Empty();
}

void FCompiledPackageRegistry::CommitStagedAssetUsage()
{
	using namespace UE::VersePackage;

	for (TPair<FName, FAssetUsageGraph>& Pair : StagedAssetUsage)
	{
		SetPackageAssetUsage(Pair.Key, MoveTemp(Pair.Value));
	}
	StagedAssetUsage.Empty();
}

bool FCompiledPackageRegistry::SetPackageAssetUsage(FName VersePackageName, UE::VersePackage::FAssetUsageGraph&& AssetUsage)
{
	bool bDidPackageExist = true;
	FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName);
	if (!CompiledPackage)
	{
		CompiledPackage = &Packages.Add(VersePackageName);
		bDidPackageExist = false;
	}
	CompiledPackage->AssetUsage = MakeShared<UE::VersePackage::FAssetUsageGraph>(MoveTemp(AssetUsage));
	OnPackageAssetUsageChanged(VersePackageName);
	return bDidPackageExist;
}

void FCompiledPackageRegistry::OnPackageAssetUsageChanged(FName VersePackageName)
{
	using namespace UE::VersePackage;

	// A root set's cached masks are only stale if the traversal that produced them passed through this package (which
	// includes every package that has a mask in it).
	ReachabilityCache.RemoveAllSwap([VersePackageName](const TUniquePtr<FReachabilityCache>& Entry)
	{
		return Entry->DependsOnPackage(VersePackageName);
	});

	// The reverse index is not worth tracking precisely; drop it wholesale. (Resolved preloads need no invalidation:
	// they live on the nodes, which were just replaced.)
	ReferencersCache.Reset();
}

TSharedPtr<const UE::VersePackage::FAssetUsageGraph> FCompiledPackageRegistry::GetPackageAssetUsage(FName VersePackageName) const
{
	const FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName);
	return CompiledPackage ? CompiledPackage->AssetUsage : nullptr;
}

TSet<FName> FCompiledPackageRegistry::ForEachNodeReachableFrom(TArray<UE::VersePackage::FAssetUsageNodeKey>&& Roots, FReachableNodeVisitor Visitor) const
{
	using namespace UE::VersePackage;

	TSet<FAssetUsageNodeKey> Visited;
	TSet<FName> TraversedPackages;
	TArray<FAssetUsageNodeKey> Frontier = MoveTemp(Roots);
	Visited.Append(Frontier);

	while (!Frontier.IsEmpty())
	{
		const FAssetUsageNodeKey Key = Frontier.Pop(EAllowShrinking::No);

		// Edges into packages that are unknown are skipped.  The target package is recorded either way: compiling it
		// may change the conclusion Visitor would have made.
		TraversedPackages.Add(Key.GetPackage());
		const FCompiledPackage* CompiledPackage = Packages.Find(Key.GetPackage());
		if (!CompiledPackage)
		{
			continue;
		}

		const FAssetUsageGraph& Graph = *CompiledPackage->AssetUsage;
		const FAssetUsageNode* Node = Graph.GetNodes().Find(Key.GetPath());
		if (!Node)
		{
			continue;
		}

		Visitor(Key, *CompiledPackage, *Node);

		auto Push = [&Visited, &Frontier](FAssetUsageNodeKey&& Next)
		{
			bool bAlreadyVisited = false;
			Visited.Add(Next, &bAlreadyVisited);
			if (!bAlreadyVisited)
			{
				Frontier.Add(MoveTemp(Next));
			}
		};
		for (const FAssetUsageNodeIndex Call : Node->GetCalls())
		{
			Push(FAssetUsageNodeKey(Key.GetPackage(), Graph.GetVersePath(Call)));
		}
		for (const FAssetUsageImportIndex Import : Node->GetImports())
		{
			Push(FAssetUsageNodeKey(Graph.GetImport(Import)));
		}
	}
	return TraversedPackages;
}

TSet<FName> FCompiledPackageRegistry::ForEachNodeReachableFrom(const UE::VersePackage::FPackageSet& Roots, FReachableNodeVisitor Visitor) const
{
	using namespace UE::VersePackage;

	TArray<FAssetUsageNodeKey> RootNodes;
	for (const FName Package : Roots.GetPackages())
	{
		CollectPackageNodes(Package, RootNodes);
	}
	TSet<FName> TraversedPackages = ForEachNodeReachableFrom(MoveTemp(RootNodes), Visitor);
	TraversedPackages.Append(Roots.GetPackages());
	return TraversedPackages;
}

void FCompiledPackageRegistry::CollectPackageNodes(FName VersePackageName, TArray<UE::VersePackage::FAssetUsageNodeKey>& OutNodes) const
{
	using namespace UE::VersePackage;

	if (const FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName))
	{
		const FAssetUsageNodeMap& Nodes = CompiledPackage->AssetUsage->GetNodes();
		OutNodes.Reserve(OutNodes.Num() + Nodes.Num());
		for (const TPair<uLang::CUTF8String, FAssetUsageNode>& Node : Nodes)
		{
			OutNodes.Emplace(VersePackageName, Node.Key);
		}
	}
}

const UE::VersePackage::FReachabilityCache& FCompiledPackageRegistry::ResolveUsed(const UE::VersePackage::FPackageSet& Roots) const
{
	using namespace UE::VersePackage;
	check(!Roots.IsAll());

	// Expected to hold < 8 entries (one per distinct finite root set that has asked) so linear search it is.
	for (const TUniquePtr<FReachabilityCache>& Entry : ReachabilityCache)
	{
		if (Entry->GetRoots() == Roots)
		{
			return *Entry;
		}
	}
	UE_CLOGF(ReachabilityCache.Num() == 8, LogSolarisCompiledPackageRegistry, Warning,
		"9 root-sets have been queried for asset usage. This is worth investigating.");

	TMap<FName, TBitArray<>> Masks;
	TSet<FName> TraversedPackages = ForEachNodeReachableFrom(Roots,
		[&Masks](const FAssetUsageNodeKey& Key, const FCompiledPackage& NodePackage, const FAssetUsageNode& Node)
		{
			if (Node.GetAssets().IsEmpty())
			{
				return;
			}
			TBitArray<>* Used = Masks.Find(Key.GetPackage());
			if (!Used)
			{
				Used = &Masks.Add(Key.GetPackage(), TBitArray<>(false, NodePackage.AssetUsage->GetSoftObjectPaths().Num()));
			}
			// The cached masks are FSoftObjectPaths' own representation (a raw bit per path index), handed back to it.
			for (const FSoftObjectPathIndex Asset : Node.GetAssets())
			{
				(*Used)[Asset.AsInteger()] = true;
			}
		});

	return *ReachabilityCache.Add_GetRef(MakeUnique<FReachabilityCache>(FPackageSet(Roots), MoveTemp(TraversedPackages), MoveTemp(Masks)));
}

TOptional<UE::VersePackage::FSoftObjectPathsView> FCompiledPackageRegistry::GetSoftObjectPaths(FName VersePackageName, const UE::VersePackage::FPackageSet& Roots) const
{
	using namespace UE::VersePackage;

	const FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName);
	if (!CompiledPackage)
	{
		return {};
	}
	const FSoftObjectPaths& Paths = CompiledPackage->AssetUsage->GetSoftObjectPaths();
	if (Roots.IsAll())
	{
		return FSoftObjectPathsView(Paths);
	}
	return FSoftObjectPathsView(Paths, ResolveUsed(Roots).FindUsed(VersePackageName));
}

bool FCompiledPackageRegistry::IsAssetPackageReachableFrom(const UE::VersePackage::FPackageSet& Roots, FName AssetPackageName) const
{
	using namespace UE::VersePackage;

	if (Roots.IsAll())
	{
		for (const TPair<FName, FCompiledPackage>& Pair : Packages)
		{
			if (Pair.Value.AssetUsage->GetSoftObjectPaths().ContainsPackage(AssetPackageName))
			{
				return true;
			}
		}
		return false;
	}

	for (const TPair<FName, FBitArrayWithNum>& Pair : ResolveUsed(Roots).GetUsesPerPackage())
	{
		const FSoftObjectPaths& Paths = Packages.FindChecked(Pair.Key).AssetUsage->GetSoftObjectPaths();
		if (Paths.ContainsPackage(AssetPackageName, &Pair.Value.GetMask()))
		{
			return true;
		}
	}
	return false;
}

void FCompiledPackageRegistry::ForEachSoftObjectPathReachableFrom(const UE::VersePackage::FPackageSet& Roots, TFunctionRef<void(const FSoftObjectPath&)> Visitor) const
{
	using namespace UE::VersePackage;

	// Each package's paths are already sorted, so a k-way merge over one cursor per contributing package yields every
	// distinct path once, in global lexical order. k is the number of packages with anything reachable: a handful for
	// a single plugin's roots, so a linear scan for the minimum beats a heap.
	struct FCursor
	{
		const FSoftObjectPaths* Paths;
		const TBitArray<>* Used; // null = unfiltered
		int32 Index;

		void Advance(int32 From)
		{
			Index = Used ? Used->FindFrom(true, From) : From;
			if (Index == INDEX_NONE)
			{
				Index = Paths->Num();
			}
		}
		bool IsDone() const { return Index >= Paths->Num(); }
		const FSoftObjectPath& Get() const { return Paths->GetPath(FSoftObjectPathIndex(Index)); }
	};

	TArray<FCursor, TInlineAllocator<8>> Cursors;
	if (Roots.IsAll())
	{
		for (const TPair<FName, FCompiledPackage>& Pair : Packages)
		{
			const FSoftObjectPaths& Paths = Pair.Value.AssetUsage->GetSoftObjectPaths();
			if (!Paths.IsEmpty())
			{
				Cursors.Add({ &Paths, nullptr, 0 });
			}
		}
	}
	else
	{
		for (const TPair<FName, FBitArrayWithNum>& Pair : ResolveUsed(Roots).GetUsesPerPackage())
		{
			Cursors.Add({ &Packages.FindChecked(Pair.Key).AssetUsage->GetSoftObjectPaths(), &Pair.Value.GetMask(), 0 });
		}
	}
	for (FCursor& Cursor : Cursors)
	{
		Cursor.Advance(0);
	}

	const FSoftObjectPath* Previous = nullptr;
	for (;;)
	{
		FCursor* Least = nullptr;
		for (FCursor& Cursor : Cursors)
		{
			if (!Cursor.IsDone() && (!Least || Cursor.Get().LexicalLess(Least->Get())))
			{
				Least = &Cursor;
			}
		}
		if (!Least)
		{
			break;
		}

		// Equal paths from different packages are adjacent in the merged order; visit the first only.
		const FSoftObjectPath& Path = Least->Get();
		if (!Previous || *Previous != Path)
		{
			Visitor(Path);
			Previous = &Path;
		}
		Least->Advance(Least->Index + 1);
	}
}

bool FCompiledPackageRegistry::GetPackagePreloadDependencies(FName VersePackageName, TSet<FPrimaryAssetId>& OutPreloadDependencies) const
{
	using namespace UE::VersePackage;

	if (!Packages.Contains(VersePackageName))
	{
		return false;
	}

	// Compiled nodes hold their preloads as paths until first asked for: resolving costs an AssetRegistry lookup per
	// path, so each node is upgraded to the ids in place rather than paying it again on the next query.
	TSet<FPrimaryAssetId> PreloadDependencies;
	ForEachNodeReachableFrom(FPackageSet(VersePackageName),
		[VersePackageName, &PreloadDependencies](const FAssetUsageNodeKey& Key, const FCompiledPackage& NodePackage, const FAssetUsageNode& Node)
		{
			ResolvePreloads(NodePackage.AssetUsage->GetSoftObjectPaths(), Key.GetPath(), Node, VersePackageName, PreloadDependencies);
		});

	OutPreloadDependencies = MoveTemp(PreloadDependencies);
	return true;
}

bool FCompiledPackageRegistry::GetPackagePreloadableAssets(FName VersePackageName, TArray<FPreloadAssetSet>& OutPreloadableAssets) const
{
	using namespace UE::VersePackage;

	const FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName);
	if (!CompiledPackage)
	{
		return false;
	}

	const FAssetUsageGraph& AssetUsage = *CompiledPackage->AssetUsage;
	OutPreloadableAssets.Reset();
	for (const TPair<uLang::CUTF8String, FAssetUsageNode>& Node : AssetUsage.GetNodes())
	{
		if (Visit([](const auto& Array) { return Array.IsEmpty(); }, Node.Value.GetPreloads()))
		{
			continue;
		}

		FPreloadAssetSet PreloadSet;
		PreloadSet.VersePath = FULangConversionUtils::ULangStrToFString(Node.Key);
		ResolvePreloads(AssetUsage.GetSoftObjectPaths(), Node.Key, Node.Value, VersePackageName, PreloadSet.PreloadAssets);
		if (!PreloadSet.PreloadAssets.IsEmpty())
		{
			OutPreloadableAssets.Emplace(MoveTemp(PreloadSet));
		}
	}
	OutPreloadableAssets.Sort([](const FPreloadAssetSet& Lhs, const FPreloadAssetSet& Rhs) { return Lhs.VersePath < Rhs.VersePath; });
	return true;
}

const UE::VersePackage::FAssetUsageNode* FCompiledPackageRegistry::FindClassNode(const UClass* VerseClass, UE::VersePackage::FAssetUsageNodeKey& OutKey) const
{
	using namespace UE::VersePackage;

	const UVerseClass* const Class = Cast<UVerseClass>(VerseClass);
	if (!Class)
	{
		return nullptr;
	}

	const FName VersePackageName = Verse::FPackageName::GetVersePackageNameFromUPackagePath(Class->GetOutermost()->GetFName());
	const FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName);
	if (!CompiledPackage)
	{
		return nullptr;
	}

	uLang::CUTF8String ClassPath = uLang::VersePathUtils::ReplaceSeparators(
		FULangConversionUtils::FStringToULangStr(Class->PackageRelativeVersePath).ToStringView(), '/', '.');
	const FAssetUsageNode* Node = CompiledPackage->AssetUsage->GetNodes().Find(ClassPath);
	if (Node)
	{
		OutKey = FAssetUsageNodeKey(VersePackageName, MoveTemp(ClassPath));
	}
	return Node;
}

bool FCompiledPackageRegistry::GetVerseClassAssetDependencies(const UClass* VerseClass, TSet<FName>& OutAssetPackages) const
{
	using namespace UE::VersePackage;

	FAssetUsageNodeKey ClassKey;
	if (!FindClassNode(VerseClass, ClassKey))
	{
		return false;
	}

	// The class encloses its members, so their dependencies are the class's whether or not anything reaches them (a
	// class links only its overriding member functions: see FAssetUsageNode::GetCalls).  The class and its members
	// share its path as their ParentClass; classes are only defined at module scope, so a member's nearest enclosing
	// class is the only one.
	TArray<FAssetUsageNodeKey> Roots;
	for (const TPair<uLang::CUTF8String, FAssetUsageNode>& Node : Packages.FindChecked(ClassKey.GetPackage()).AssetUsage->GetNodes())
	{
		if (Node.Value.GetParentClass() == ClassKey.GetPath())
		{
			Roots.Emplace(ClassKey.GetPackage(), Node.Key);
		}
	}

	ForEachNodeReachableFrom(MoveTemp(Roots),
		[&OutAssetPackages](const FAssetUsageNodeKey&, const FCompiledPackage& NodePackage, const FAssetUsageNode& Node)
		{
			NodePackage.AssetUsage->GetSoftObjectPaths().ForEach(Node.GetAssets(), [&OutAssetPackages](const FSoftObjectPath& Path)
			{
				OutAssetPackages.Add(Path.GetLongPackageFName());
			});
		});
	return true;
}

const TMap<UE::VersePackage::FAssetUsageNodeKey, TArray<UE::VersePackage::FAssetUsageNodeKey>>& FCompiledPackageRegistry::GetReferencers() const
{
	using namespace UE::VersePackage;

	if (!ReferencersCache.IsSet())
	{
		// Reverse edges span packages, so they cannot be patched per package; rebuilt from every forward edge after
		// any invalidation.
		TMap<FAssetUsageNodeKey, TArray<FAssetUsageNodeKey>>& Referencers = ReferencersCache.Emplace();
		for (const TPair<FName, FCompiledPackage>& Pair : Packages)
		{
			const FAssetUsageGraph& Graph = *Pair.Value.AssetUsage;
			for (const TPair<uLang::CUTF8String, FAssetUsageNode>& Node : Graph.GetNodes())
			{
				const FAssetUsageNodeKey Source(Pair.Key, Node.Key);
				for (const FAssetUsageNodeIndex Call : Node.Value.GetCalls())
				{
					Referencers.FindOrAdd(FAssetUsageNodeKey(Pair.Key, Graph.GetVersePath(Call))).Add(Source);
				}
				for (const FAssetUsageImportIndex Import : Node.Value.GetImports())
				{
					Referencers.FindOrAdd(Graph.GetImport(Import)).Add(Source);
				}
			}
		}
	}
	return ReferencersCache.GetValue();
}

bool FCompiledPackageRegistry::GetVerseClassesReferencingAsset(FName AssetPackageName, TArray<TPair<FName, uLang::CUTF8String>>& OutVerseClasses) const
{
	using namespace UE::VersePackage;

	OutVerseClasses.Reset();

	// Start from every definition that names a path in the asset package directly, then walk the reverse edges:
	// a definition references the asset iff the asset is in its forward closure.  Each definition found stands for its
	// ParentClass, so this agrees with GetVerseClassAssetDependencies.
	TArray<FAssetUsageNodeKey> Frontier;
	for (const TPair<FName, FCompiledPackage>& Pair : Packages)
	{
		const FSoftObjectPaths& Paths = Pair.Value.AssetUsage->GetSoftObjectPaths();
		if (!Paths.ContainsPackage(AssetPackageName))
		{
			continue;
		}
		for (const TPair<uLang::CUTF8String, FAssetUsageNode>& Node : Pair.Value.AssetUsage->GetNodes())
		{
			for (const FSoftObjectPathIndex Asset : Node.Value.GetAssets())
			{
				if (Paths.GetPath(Asset).GetLongPackageFName() == AssetPackageName)
				{
					Frontier.Emplace(Pair.Key, Node.Key);
					break;
				}
			}
		}
	}

	const TMap<FAssetUsageNodeKey, TArray<FAssetUsageNodeKey>>& Referencers = GetReferencers();
	TSet<FAssetUsageNodeKey> Visited(Frontier);
	TSet<FAssetUsageNodeKey> Classes;
	while (!Frontier.IsEmpty())
	{
		const FAssetUsageNodeKey Key = Frontier.Pop(EAllowShrinking::No);

		// Module-level functions and data are in no class; their referencers still are walked.
		const FAssetUsageNode& Node = Packages.FindChecked(Key.GetPackage()).AssetUsage->GetNodes().FindChecked(Key.GetPath());
		if (!Node.GetParentClass().IsEmpty())
		{
			bool bAlreadyFound = false;
			Classes.Add(FAssetUsageNodeKey(Key.GetPackage(), Node.GetParentClass()), &bAlreadyFound);
			if (!bAlreadyFound)
			{
				OutVerseClasses.Emplace(Key.GetPackage(), Node.GetParentClass());
			}
		}

		if (const TArray<FAssetUsageNodeKey>* Sources = Referencers.Find(Key))
		{
			for (const FAssetUsageNodeKey& Source : *Sources)
			{
				bool bAlreadyVisited = false;
				Visited.Add(Source, &bAlreadyVisited);
				if (!bAlreadyVisited)
				{
					Frontier.Add(Source);
				}
			}
		}
	}
	return !OutVerseClasses.IsEmpty();
}

void FCompiledPackageRegistry::GetAllCompiledPackageNames(TArray<FName>& OutPackageNames) const
{
	Packages.GetKeys(OutPackageNames);
}


bool FCompiledPackageRegistry::GetPackageDependencies(const FName VersePackageName, TArray<FName>& OutPackageDependencies) const
{
	if (const FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName))
	{
		OutPackageDependencies = CompiledPackage->PackageDependencies;
		return true;
	}
	else
	{
		return false;
	}
}

bool FCompiledPackageRegistry::SetPackageDependencies(const FName VersePackageName, const TArray<FName>& PackageDependencies)
{
	bool bDidPackageExist = true;
	FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName);
	if (!CompiledPackage)
	{
		CompiledPackage = &Packages.Add(VersePackageName);
		bDidPackageExist = false;
	}
	CompiledPackage->PackageDependencies = PackageDependencies;
	return bDidPackageExist;
}

bool FCompiledPackageRegistry::GetPackageUsedVniPackages(const FName VersePackageName, TArray<FName>& OutVniPackageNames) const
{
	const FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName);
	if (!CompiledPackage)
	{
		return false;
	}
	OutVniPackageNames = CompiledPackage->UsedVniPackages;
	return true;
}

bool FCompiledPackageRegistry::SetPackageUsedVniPackages(const FName VersePackageName, const TArray<FName>& VniPackageNames)
{
	bool bDidPackageExist = true;
	FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName);
	if (!CompiledPackage)
	{
		CompiledPackage = &Packages.Add(VersePackageName);
		bDidPackageExist = false;
	}
	CompiledPackage->UsedVniPackages = VniPackageNames;
	return bDidPackageExist;
}

bool FCompiledPackageRegistry::GetPackageExportedMetadata(const FName VersePackageName, uLang::TArray<uLang::SExportedMetadata>& OutEntries)
{
	if (const FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName))
	{
		OutEntries = CompiledPackage->PackageExportedMetadataMap;
		return true;
	}
	else
	{
		return false;
	}
}
bool FCompiledPackageRegistry::SetPackageExportedMetadata(const FName VersePackageName, const uLang::TArray<uLang::SExportedMetadata>& Entries)
{
	bool bDidPackageExist = true;
	FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName);
	if (!CompiledPackage)
	{
		CompiledPackage = &Packages.Add(VersePackageName);
		bDidPackageExist = false;
	}
	CompiledPackage->PackageExportedMetadataMap = Entries;

	return bDidPackageExist;
}

uLang::TArray<uLang::SExportedMetadata> FCompiledPackageRegistry::GetAllExportedMetadata()
{
	uLang::TArray<uLang::SExportedMetadata> Result;
	Result.Reserve(Packages.Num());
	for (const auto& Pair : Packages)
	{
		for (const uLang::SExportedMetadata& Entry : Pair.Value.PackageExportedMetadataMap)
		{
			Result.Add(Entry);
		}
	}
	return Result;
}

int32 FCompiledPackageRegistry::ClearAllPackagesExportedMetadata()
{
	int32 NumPackagesEmptied = 0;
	for (auto& Pair : Packages)
	{
		Pair.Value.PackageExportedMetadataMap.Empty();
		++NumPackagesEmptied;
	}
	return NumPackagesEmptied;
}

#if WITH_VERSE_COMPILER
bool FCompiledPackageRegistry::GetPackageBuildDiagnostics(const FName VersePackageName, TArray<FSolDiagnostic>& OutDiagnostics) const
{
	if (const FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName))
	{
		OutDiagnostics = CompiledPackage->BuildDiagnostics;
		return true;
	}
	else
	{
		return false;
	}
}

bool FCompiledPackageRegistry::SetPackageBuildDiagnostics(const FName VersePackageName, const TArray<FSolDiagnostic>& Diagnostics)
{
	// Deliberately does not create the package. Nothing is lost by that: both ways a package can be skipped
	// read state that only exists once it is registered here - IsCompiled needs retained objects, and an
	// unregistered package has a zero fingerprint - so a package with no entry is always recompiled, and a
	// recompiled package diagnoses itself.
	FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName);
	if (!CompiledPackage)
	{
		return false;
	}
	CompiledPackage->BuildDiagnostics = Diagnostics;

	return true;
}

bool FCompiledPackageRegistry::GetPackageBuildStatistics(const FName VersePackageName, uLang::SBuildStatistics& OutStatistics) const
{
	if (const FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName))
	{
		OutStatistics = CompiledPackage->BuildStatistics;
		return true;
	}
	else
	{
		return false;
	}
}

bool FCompiledPackageRegistry::SetPackageBuildStatistics(const FName VersePackageName, const uLang::SBuildStatistics& Statistics)
{
	// Does not create the package: one with no entry here is always recompiled.
	FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName);
	if (!CompiledPackage)
	{
		return false;
	}
	CompiledPackage->BuildStatistics = Statistics;

	return true;
}

bool FCompiledPackageRegistry::GetPackageLocalizationInfo(const FName VersePackageName, uLang::TArray<uLang::FSolLocalizationInfo>& OutLocalizationInfo, uLang::TArray<uLang::FSolLocalizationInfo>& OutStringInfo) const
{
	const FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName);
	if (!CompiledPackage)
	{
		return false;
	}
	OutLocalizationInfo.Append(CompiledPackage->LocalizationInfo);
	OutStringInfo.Append(CompiledPackage->StringInfo);

	return true;
}

bool FCompiledPackageRegistry::SetPackageLocalizationInfo(const FName VersePackageName, uLang::TArray<uLang::FSolLocalizationInfo>&& LocalizationInfo, uLang::TArray<uLang::FSolLocalizationInfo>&& StringInfo)
{
	FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName);
	if (!CompiledPackage)
	{
		return false;
	}
	CompiledPackage->LocalizationInfo = MoveTemp(LocalizationInfo);
	CompiledPackage->StringInfo = MoveTemp(StringInfo);

	return true;
}
#endif // WITH_VERSE_COMPILER

bool FCompiledPackageRegistry::GetPackagePersistentWeakMaps(FName VersePackageName, TArray<FName>& OutWeakMaps, TArray<FName>& OutExternalWriteWeakMaps) const
{
	if (const FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName))
	{
		OutWeakMaps = CompiledPackage->PersistentWeakMaps;
		OutExternalWriteWeakMaps = CompiledPackage->PersistentExternalWriteWeakMaps;

		return true;
	}
	else
	{
		return false;
	}
}

bool FCompiledPackageRegistry::SetPackagePersistentWeakMaps(FName VersePackageName, const TArray<FName>& WeakMaps, const TArray<FName>& ExternalWriteWeakMaps)
{
	bool bDidPackageExist = true;
	FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName);
	if (!CompiledPackage)
	{
		CompiledPackage = &Packages.Add(VersePackageName);
		bDidPackageExist = false;
	}
	CompiledPackage->PersistentWeakMaps = WeakMaps;
	CompiledPackage->PersistentExternalWriteWeakMaps = ExternalWriteWeakMaps;

	return bDidPackageExist;
}


void FCompiledPackageRegistry::AddManifest(FName VersePackageName, const uLang::CUTF8String& Manifest, const TSet<uLang::CUTF8String>& InDependencyPackages, const TSet<FSoftObjectPath>& InClassImports)
{
	FAssetsPackage& CompiledPackage = AssetsPackages.FindOrAdd(VersePackageName);
	CompiledPackage.Manifest = Manifest;
	CompiledPackage.DependencyPackages = InDependencyPackages;
	CompiledPackage.ClassImports = InClassImports;
}

void FCompiledPackageRegistry::CacheManifestFromDigest(FName VersePackageName, const UVerseDigest* Digest)
{
	AssetsPackages.FindOrAdd(VersePackageName).SetFromDigest(Digest);
}

const uLang::CUTF8String* FCompiledPackageRegistry::GetManifest(FName VersePackageName, TSet<uLang::CUTF8String>* Dependencies, TSet<FSoftObjectPath>* ClassImports)
{
	if (FAssetsPackage* CompiledPackage = AssetsPackages.Find(VersePackageName))
	{
		if (Dependencies)
		{
			*Dependencies = CompiledPackage->DependencyPackages;
		}

		if (ClassImports)
		{
			*ClassImports = CompiledPackage->ClassImports;
		}

		return &CompiledPackage->Manifest;
	}

	return nullptr;
}

void FCompiledPackageRegistry::ResetManifest(FName VersePackageName)
{
	if (FAssetsPackage* CompiledPackage = AssetsPackages.Find(VersePackageName))
	{
		CompiledPackage->Manifest.Reset();
	}
	// An assets package without a manifest has no assets left, so it no longer counts as a user package
	if (FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName))
	{
		CompiledPackage->PackageFingerprint = uLang::FSolFingerprint::Zero;
	}
}

#if WITH_VERSE_COMPILER
UVerseDigest* FCompiledPackageRegistry::FindDigestObject(FName VersePackageName) const
{
	const FCompiledPackage* CompiledPackage = Packages.Find(VersePackageName);
	if (!CompiledPackage)
	{
		return nullptr;
	}
	return CompiledPackage->Digest;
}
#endif // WITH_VERSE_COMPILER

void FCompiledPackageRegistry::AddReferencedObjects(FReferenceCollector& Collector)
{
	for (TPair<FName,FCompiledPackage>& Package : Packages)
	{
		Collector.AddReferencedObjects(Package.Value.RetainedObjects);
		Collector.AddReferencedObject(Package.Value.Digest);
	}
}

FString FCompiledPackageRegistry::GetReferencerName() const
{
	return TEXT("FCompiledPackageRegistry");
}

void FCompiledPackageRegistry::FAssetsPackage::SetFromDigest(const UVerseDigest* Digest)
{
	Manifest = uLang::CUTF8StringView(reinterpret_cast<const char*>(Digest->ManifestCode.GetData()), Digest->ManifestCode.Num());

	DependencyPackages.Empty();
	for (const FManifestDependency& Dep : Digest->DependencyPackages)
	{
		DependencyPackages.Add(uLang::CUTF8StringView(reinterpret_cast<const char*>(Dep.Dependency.GetData()), Dep.Dependency.Num()));
	}

	ClassImports = Digest->ClassImports;
}

FCompiledPackageRegistry::FCompiledPackage::FCompiledPackage() = default;
FCompiledPackageRegistry::FCompiledPackage::FCompiledPackage(FCompiledPackage&&) = default;
FCompiledPackageRegistry::FCompiledPackage& FCompiledPackageRegistry::FCompiledPackage::operator=(FCompiledPackage&&) = default;
FCompiledPackageRegistry::FCompiledPackage::~FCompiledPackage() = default;