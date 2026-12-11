// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Assets/VersePropertyReflectionCache.h"

#if WITH_VERSE_COMPILER

#include "Algo/Sort.h"
#include "AssetRegistry/AssetData.h"
#include "Containers/ArrayView.h"
#include "Containers/StringConv.h"
#include "CoreGlobals.h"
#include "HAL/IConsoleManager.h"
#include "Hash/CityHash.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/Guid.h"
#include "Templates/UnrealTemplate.h"
#include "ULangUEUtils.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UObjectGlobals.h"
#include "Assets/VerseAssetReflectionDDC.h"
#include "VerseAssetReflection.h"
#include "VerseAssetReflectionPass.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseStruct.h"

#if WITH_EDITORONLY_DATA
#include "AssetRegistry/IAssetRegistry.h"
#include "Internationalization/Culture.h"
#include "Internationalization/Internationalization.h"
#include "IO/IoHash.h"
#include "Misc/CommandLine.h"
#include "Misc/EngineVersion.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "Serialization/Archive.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "UObject/NameTypes.h"
#include "UObject/Package.h"
#include "AssetRegistry/ARFilter.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogVersePropertyReflectionCache, Log, All);

#if WITH_EDITORONLY_DATA
// In the namespaces of the types they serialize, so the FArchive operators for TArray, TSet and TOptional find them.
namespace uLang
{
	static FArchive& operator<<(FArchive& Ar, CUTF8String& Value)
	{
		int32 ByteLen = Value.ByteLen();
		Ar << ByteLen;
		if (Ar.IsLoading())
		{
			if (ByteLen < 0 || ByteLen > Ar.TotalSize() - Ar.Tell())
			{
				Ar.SetError();
				return Ar;
			}
			TArray<char> Bytes;
			Bytes.SetNumUninitialized(ByteLen);
			Ar.Serialize(Bytes.GetData(), ByteLen);
			Value = CUTF8String(CUTF8StringView(Bytes.GetData(), ByteLen));
		}
		else
		{
			Ar.Serialize(const_cast<char*>(Value.AsCString()), ByteLen);
		}
		return Ar;
	}
} // namespace uLang

namespace verse::IPropertyReflection::OutputCache
{
	static FArchive& operator<<(FArchive& Ar, FDeclLookup& Value)
	{
		return Ar << Value.AccessLevel << Value.Kind << Value.ObjectPath << Value.ReferencingPath << Value.Result;
	}

	static FArchive& operator<<(FArchive& Ar, FRedirectLookup& Value)
	{
		return Ar << Value.ObjectPath << Value.ResolvedPath;
	}

	static FArchive& operator<<(FArchive& Ar, FExternalParentLookup& Value)
	{
		return Ar << Value.PackageName << Value.bResult;
	}

	static FArchive& operator<<(FArchive& Ar, FVerseTypeLookup& Value)
	{
		return Ar << Value.TypePath << Value.Names;
	}

	static FArchive& operator<<(FArchive& Ar, FTypeReferenceLookup& Value)
	{
		return Ar << Value.AssetPath << Value.TypePath << Value.TypePackage;
	}

	static FArchive& operator<<(FArchive& Ar, FParentAsset& Value)
	{
		return Ar << Value.ObjectPath << Value.DeclLookups << Value.RedirectLookups << Value.ExternalParentLookups << Value.TypeReferenceLookups;
	}

	static FArchive& operator<<(FArchive& Ar, FCachedOutput& Value)
	{
		uint8 Result = static_cast<uint8>(Value.Result);
		Ar << Result;
		Value.Result = static_cast<EReflectionResult>(Result);
		Ar << Value.ManifestText << Value.DigestNotes << Value.RedirectorsText << Value.FragmentUsingPaths << Value.FragmentDependencyPackages
			<< Value.FragmentClassImports << Value.ParentAsset;
		Ar << Value.FragmentInputHash << Value.AssetAccessLevel << Value.bHasRootModule << Value.bCanHackPublicAccess;
		return Ar << Value.DeclLookups << Value.RedirectLookups << Value.ExternalParentLookups << Value.TypeReferenceLookups << Value.VerseTypeLookups;
	}
} // namespace verse::IPropertyReflection::OutputCache
#endif // WITH_EDITORONLY_DATA

namespace verse::IPropertyReflection::OutputCache
{
namespace Private
{
	static thread_local FCachedOutput* GActiveRecording = nullptr;

	static uint32 HashConversions(TConstArrayView<FPropertyConversion> Conversions)
	{
		uint32 Hash = Conversions.Num();
		for (const FPropertyConversion& Conversion : Conversions)
		{
			Hash = HashCombine(Hash, GetTypeHash(Conversion.PropertyType));
			Hash = HashCombine(Hash, Conversion.bIsAccessible ? 1u : 0u);
		}
		return Hash;
	}

	static uLang::CUTF8String Substring(const uLang::CUTF8StringBuilder& Builder, int32 Start)
	{
		const int32 Len = Builder.ByteLen() - Start;
		return Len > 0 ? uLang::CUTF8String(uLang::CUTF8StringView(Builder.AsCString() + Start, Len)) : uLang::CUTF8String();
	}

	static uint64 HashFragmentInput(const Verse::AssetReflection::FInstancedAssetReflectionInput& Input)
	{
		uint64 Hash = HashReservedWords(Input.ReservedWords);
		Hash = CityHash64WithSeed(Input.PackageVersePath.AsCString(), Input.PackageVersePath.ByteLen(), Hash);
		Hash = CityHash64WithSeed(Input.CurrentPath.AsCString(), Input.CurrentPath.ByteLen(), Hash);
		const uint32 Flags = (Input.bIsValidModulePath ? 1u << 0 : 0u)
			| (Input.bProjectRequiresInternalAPI ? 1u << 1 : 0u)
			| (Input.bIsSceneGraphEnabled ? 1u << 2 : 0u)
			| (Input.bIsSceneGraphAnimationEnabled ? 1u << 3 : 0u)
			| (Input.bDefsInClasses ? 1u << 4 : 0u);
		const uint64 FlagsAndIndent = (static_cast<uint64>(Flags) << 32) | static_cast<uint32>(Input.Indent.Amount);
		Hash = CityHash64WithSeed(reinterpret_cast<const char*>(&FlagsAndIndent), sizeof(FlagsAndIndent), Hash);
		for (const Verse::AssetReflection::FDefinition& Definition : Input.Definitions)
		{
			const uint64 AccessAndKind = (static_cast<uint64>(Definition.AccessLevel) << 8) | static_cast<uint64>(Definition.Kind);
			Hash = CityHash64WithSeed(reinterpret_cast<const char*>(*Definition.Name), Definition.Name.Len() * sizeof(TCHAR), Hash);
			Hash = CityHash64WithSeed(reinterpret_cast<const char*>(&AccessAndKind), sizeof(AccessAndKind), Hash);
		}
		return Hash;
	}

#if WITH_EDITORONLY_DATA
	constexpr uint32 PayloadMagic = 0x56505243u; // "VPRC"
	// Change when cached entries are written or read differently: a field added, removed or reordered in FCachedOutput or
	// a lookup struct, a change to one of the FArchive operators above, or a change to what Capture records or Apply replays.
	// It's part of every cache key, so entries written with an older version are never read.
	constexpr uint32 PayloadVersion = 10u;

	// Magic, then the hash of the body, then the body.
	constexpr uint64 PayloadHeaderSize = sizeof(uint32) + sizeof(FIoHash::ByteArray);

	static FSharedBuffer SerializePayload(const FCachedOutput& Output)
	{
		TArray<uint8> Body;
		FMemoryWriter BodyWriter(Body, /*bIsPersistent*/ true);
		BodyWriter << const_cast<FCachedOutput&>(Output);

		TArray<uint8> Bytes;
		Bytes.Reserve(PayloadHeaderSize + Body.Num());
		FMemoryWriter Writer(Bytes, /*bIsPersistent*/ true);
		uint32 Magic = PayloadMagic;
		Writer << Magic;
		FIoHash BodyHash = FIoHash::HashBuffer(Body.GetData(), Body.Num());
		Writer << BodyHash;
		Writer.Serialize(Body.GetData(), Body.Num());
		return MakeSharedBufferFromArray(MoveTemp(Bytes));
	}

	static TOptional<FCachedOutput> Deserialize(const FSharedBuffer& Buffer)
	{
		if (!Buffer || Buffer.GetSize() < PayloadHeaderSize)
		{
			return {};
		}
		FMemoryReaderView Reader(Buffer, /*bIsPersistent*/ true);
		uint32 Magic = 0;
		Reader << Magic;
		FIoHash BodyHash;
		Reader << BodyHash;
		// The containers allocate for the counts they read, so a damaged body must not reach them.
		const FMemoryView Body = Buffer.GetView().RightChop(PayloadHeaderSize);
		if (Magic != PayloadMagic || BodyHash != FIoHash::HashBuffer(Body))
		{
			return {};
		}
		// The DDC is trusted: the body hash catches corruption, not crafted entries.
		FCachedOutput Cached;
		Reader << Cached;
		if (Reader.IsError())
		{
			return {};
		}
		return Cached;
	}

	class FKeyBuilder
	{
	public:
		FKeyBuilder& operator<<(const FString& Value)
		{
			const int32 Len = Value.Len();
			Builder.Update(&Len, sizeof(Len));
			Builder.Update(*Value, Len * sizeof(TCHAR));
			return *this;
		}

		FKeyBuilder& operator<<(uint32 Value)
		{
			Builder.Update(&Value, sizeof(Value));
			return *this;
		}

		FKeyBuilder& operator<<(const FGuid& Value)
		{
			Builder.Update(&Value, sizeof(Value));
			return *this;
		}

		FKeyBuilder& operator<<(const FIoHash& Value)
		{
			Builder.Update(Value.GetBytes(), sizeof(FIoHash::ByteArray));
			return *this;
		}

		[[nodiscard]] FIoHash Build() const
		{
			return Builder.Finalize();
		}

	private:
		FIoHashBuilder Builder;
	};

	// Reflection reads the loaded package, which no longer matches the registry's saved hash once edited in memory, or once
	// saved until the registry rescans the file. A zero loaded hash, as for a package created in memory or loaded from cooked
	// data, says nothing about the file; the callers block a zero registry hash themselves. An unloaded package changed on disk
	// is seen once the registry rescans it, as for Solaris's per-asset manifest DDC.
	static bool DiffersFromRegistry(FName PackageName, const FIoHash& RegistrySavedHash)
	{
		const UPackage* Package = FindObjectFast<UPackage>(nullptr, PackageName);
		if (!Package)
		{
			return false;
		}
		const FIoHash LoadedSavedHash = Package->GetSavedHash();
		return Package->IsDirty() || (!LoadedSavedHash.IsZero() && LoadedSavedHash != RegistrySavedHash);
	}

	// Matches FAssetDataGatherer. Without dependency gathering, a package another package references still has a registry node,
	// with no dependencies listed.
	static bool IsGatheringDependencies()
	{
		static const bool bIsGathering = FParse::Param(FCommandLine::Get(), TEXT("ForceDependsGathering"))
			|| (WITH_EDITOR && !FParse::Param(FCommandLine::Get(), TEXT("NoDependsGathering")));
		return bIsGathering;
	}

	static const FDependencyClosureCache::FPackage& FindOrAddPackage(FDependencyClosureCache& Cache, IAssetRegistry& AssetRegistry, FName PackageName)
	{
		if (const FDependencyClosureCache::FPackage* Found = Cache.Packages.Find(PackageName))
		{
			return *Found;
		}

		FDependencyClosureCache::FPackage Package;
		const FString Name = PackageName.ToString();
		Package.bIsScriptPackage = ::FPackageName::IsScriptPackage(Name);
		const TOptional<FAssetPackageData> PackageData = AssetRegistry.GetAssetPackageDataCopy(PackageName);
		const FIoHash SavedHash = PackageData.IsSet() ? PackageData->GetPackageSavedHash() : FIoHash();
		if (!Package.bIsScriptPackage)
		{
			// False when the registry has no dependency data for the package, as with -NoDependsGathering.
			const bool bHasDependencies = AssetRegistry.GetDependencies(PackageName, Package.Dependencies, UE::AssetRegistry::EDependencyCategory::Package, UE::AssetRegistry::EDependencyQuery::Hard);
			// Without a saved hash or the dependencies the key can't see the package change. Script packages have neither; the engine changelist covers them.
			// The registry writes a package's saved hash with its own dependencies, so a node known only as a referenced package has a zero hash.
			Package.bBlocksKey = SavedHash.IsZero() || !bHasDependencies || DiffersFromRegistry(PackageName, SavedHash);
		}
		FKeyBuilder PackageKeyBuilder;
		PackageKeyBuilder << Name;
		PackageKeyBuilder << SavedHash;
		Package.KeyHash = PackageKeyBuilder.Build();
		return Cache.Packages.Add(PackageName, MoveTemp(Package));
	}

	// False if a package in the closure blocks the key.
	[[nodiscard]] static bool AddDependencyClosure(FKeyBuilder& KeyBuilder, FName RootPackage, FDependencyClosureCache& Cache)
	{
		if (!IsGatheringDependencies())
		{
			return false;
		}
		IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();
		TSet<FName> Visited{ RootPackage };
		TArray<FName> Stack{ RootPackage };
		TArray<FName> Dependencies;
		TArray<FIoHash> PackageKeyHashes;
		while (!Stack.IsEmpty())
		{
			const FName Current = Stack.Pop(EAllowShrinking::No);
			const FDependencyClosureCache::FPackage& CurrentPackage = FindOrAddPackage(Cache, AssetRegistry, Current);
			if (CurrentPackage.bBlocksKey)
			{
				return false;
			}
			// Copied: adding packages to the cache below can reallocate it.
			Dependencies = CurrentPackage.Dependencies;
			for (FName Dependency : Dependencies)
			{
				bool bAlreadyVisited = false;
				Visited.Add(Dependency, &bAlreadyVisited);
				if (!bAlreadyVisited)
				{
					const FDependencyClosureCache::FPackage& Package = FindOrAddPackage(Cache, AssetRegistry, Dependency);
					if (Package.bBlocksKey)
					{
						return false;
					}
					PackageKeyHashes.Add(Package.KeyHash);
					if (!Package.bIsScriptPackage)
					{
						Stack.Add(Dependency);
					}
				}
			}
		}

		PackageKeyHashes.Sort();
		for (const FIoHash& PackageKeyHash : PackageKeyHashes)
		{
			KeyBuilder << PackageKeyHash;
		}
		return true;
	}

	static void HashGlobalDependencies(TConstArrayView<FTopLevelAssetPath> Classes, FDependencyClosureCache& Cache)
	{
		// An empty filter would match every asset.
		if (Classes.IsEmpty())
		{
			return;
		}
		IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();
		FARFilter Filter;
		Filter.ClassPaths.Append(Classes.GetData(), Classes.Num());
		TArray<FAssetData> Assets;
		AssetRegistry.GetAssets(Filter, Assets);
		Algo::SortBy(Assets, &FAssetData::PackageName, FNameLexicalLess());

		FKeyBuilder Builder;
		for (const FAssetData& Asset : Assets)
		{
			const TOptional<FAssetPackageData> PackageData = AssetRegistry.GetAssetPackageDataCopy(Asset.PackageName);
			// A zero hash, as for cooked content, leaves the package to the engine changelist instead of blocking keys: cooked
			// definitions ship with the build the changelist names.
			const FIoHash SavedHash = PackageData.IsSet() ? PackageData->GetPackageSavedHash() : FIoHash();
			if (DiffersFromRegistry(Asset.PackageName, SavedHash))
			{
				Cache.bGlobalDependenciesBlockKeys = true;
				return;
			}
			Builder << Asset.PackageName.ToString();
			Builder << SavedHash;
		}
		Cache.GlobalDependenciesHash = Builder.Build();
	}
#endif // WITH_EDITORONLY_DATA
} // namespace Private

TOptional<FKey> MakeKey(const FGuid& ReflectorVersion, uint32 ReflectionConfigHash, uint32 VerseUploadedAtFNVersion, const FAssetData& AssetData, FDependencyClosureCache* DependencyClosure)
{
#if WITH_EDITORONLY_DATA
	const TOptional<FAssetPackageData> PackageData = IAssetRegistry::GetChecked().GetAssetPackageDataCopy(AssetData.PackageName);
	if (!PackageData.IsSet() || PackageData->GetPackageSavedHash().IsZero() || Private::DiffersFromRegistry(AssetData.PackageName, PackageData->GetPackageSavedHash()))
	{
		return {};
	}

	Private::FKeyBuilder KeyBuilder;
	KeyBuilder << ReflectorVersion;
	KeyBuilder << Private::PayloadVersion;
	KeyBuilder << ReflectionConfigHash;
	KeyBuilder << VerseUploadedAtFNVersion;
	KeyBuilder << AssetData.GetObjectPathString();
	KeyBuilder << PackageData->GetPackageSavedHash();
	// Reflectors write localized diagnostics into the digest notes.
	KeyBuilder << FInternationalization::Get().GetCurrentLanguage()->GetName();
	if (DependencyClosure)
	{
		// The changelist stands for engine and plugin code that changes how an unchanged package loads. A build without one,
		// such as a workspace not synced through UnrealGameSync, can't tell its code apart from another's. Local code changes that
		// alter what a reflector produces must change its version GUID.
		const uint32 EngineChangelist = FEngineVersion::Current().GetChangelist();
		if (EngineChangelist == 0)
		{
			return {};
		}
		// No target platform: reflection runs before per-platform compiles, on the host's compiled or saved data.
		KeyBuilder << EngineChangelist;
		if (DependencyClosure->bGlobalDependenciesBlockKeys)
		{
			return {};
		}
		KeyBuilder << DependencyClosure->GlobalDependenciesHash;
		if (!Private::AddDependencyClosure(KeyBuilder, AssetData.PackageName, *DependencyClosure))
		{
			return {};
		}
	}
	return KeyBuilder.Build();
#else
	return {};
#endif
}

uint64 HashReservedWords(const uLang::TSet<uLang::CUTF8String>& ReservedWords)
{
	// Summed so the result doesn't depend on set order.
	uint64 Hash = ReservedWords.Num();
	for (const uLang::CUTF8String& Word : ReservedWords)
	{
		Hash += CityHash64(Word.AsCString(), Word.ByteLen());
	}
	return Hash;
}

FScopedLookupRecording::FScopedLookupRecording(FCachedOutput& Target)
	: Previous(Private::GActiveRecording)
{
	Private::GActiveRecording = &Target;
}

FScopedLookupRecording::~FScopedLookupRecording()
{
	Private::GActiveRecording = Previous;
}

void RecordDeclLookup(Verse::AssetReflection::EAccessLevel AccessLevel, Verse::AssetReflection::EAssetDeclKind Kind, const FString& ObjectPath, const FString& ReferencingPath, const uLang::CUTF8String& Result)
{
	if (FCachedOutput* Recording = Private::GActiveRecording)
	{
		Recording->DeclLookups.Add({ .AccessLevel = static_cast<uint8>(AccessLevel), .Kind = static_cast<uint8>(Kind), .ObjectPath = ObjectPath, .ReferencingPath = ReferencingPath, .Result = Result });
	}
}

void RecordRedirect(const FString& ObjectPath, const FString& ResolvedPath)
{
	if (FCachedOutput* Recording = Private::GActiveRecording)
	{
		Recording->RedirectLookups.Add({ .ObjectPath = ObjectPath, .ResolvedPath = ResolvedPath });
	}
}

void RecordTypeReference(const FTopLevelAssetPath& AssetPath, const FVerseTypeReference& Result)
{
	if (FCachedOutput* Recording = Private::GActiveRecording)
	{
		Recording->TypeReferenceLookups.Add({
			.AssetPath = AssetPath.ToString(),
			.TypePath = FULangConversionUtils::ULangStrToFString(Result.TypePath),
			.TypePackage = FULangConversionUtils::ULangStrToFString(Result.TypePackage),
		});
	}
}

void RecordExternalParentLookup(FName PackageName, bool bResult)
{
	if (FCachedOutput* Recording = Private::GActiveRecording)
	{
		Recording->ExternalParentLookups.Add({ .PackageName = PackageName.ToString(), .bResult = bResult });
	}
}

// What the type names in an interop container's fields are made from: a struct's qualified name, a class's package and path.
static FString GetVerseTypeNames(const FTopLevelAssetPath& TypePath)
{
	if (const UVerseStruct* Struct = FindObject<UVerseStruct>(TypePath))
	{
		const auto QualifiedName = StringCast<TCHAR>(*Struct->QualifiedName, Struct->QualifiedName.Len());
		return FString::ConstructFromPtrSize(QualifiedName.Get(), QualifiedName.Length());
	}
	if (const UVerseClass* Class = FindObject<UVerseClass>(TypePath))
	{
		return FString::Printf(TEXT("%s|%s"), *Class->MangledPackageVersePath.ToString(), *Class->PackageRelativeVersePath);
	}
	return FString();
}

void RecordVerseTypeLookups(TConstArrayView<FTopLevelAssetPath> TypePaths)
{
	if (FCachedOutput* Recording = Private::GActiveRecording)
	{
		for (const FTopLevelAssetPath& TypePath : TypePaths)
		{
			Recording->VerseTypeLookups.Add({ .TypePath = TypePath.ToString(), .Names = GetVerseTypeNames(TypePath) });
		}
	}
}

void CaptureContext(FCachedOutput& Cached, const Verse::AssetReflection::FRootModule* RootModule, Verse::AssetReflection::EAccessLevel AssetAccessLevel)
{
	Cached.AssetAccessLevel = static_cast<uint8>(AssetAccessLevel);
	Cached.bHasRootModule = RootModule != nullptr;
	Cached.bCanHackPublicAccess = RootModule && RootModule->CanHackPublicAccess();
}

static bool AreLookupsValid(TConstArrayView<FDeclLookup> DeclLookups, TConstArrayView<FRedirectLookup> RedirectLookups, TConstArrayView<FExternalParentLookup> ExternalParentLookups,
	TConstArrayView<FTypeReferenceLookup> TypeReferenceLookups, const Verse::AssetReflection::FRootModule* RootModule)
{
	using namespace Verse::AssetReflection;

	// Replaying a type reference resolves it again, which mustn't add to whatever entry is being recorded.
	TGuardValue<FCachedOutput*> SuspendRecording(Private::GActiveRecording, nullptr);
	for (const FTypeReferenceLookup& Lookup : TypeReferenceLookups)
	{
		const FVerseTypeReference Result{ FTopLevelAssetPath(Lookup.AssetPath) };
		if (FULangConversionUtils::ULangStrToFString(Result.TypePath) != Lookup.TypePath
			|| FULangConversionUtils::ULangStrToFString(Result.TypePackage) != Lookup.TypePackage)
		{
			return false;
		}
	}

	for (const FRedirectLookup& Lookup : RedirectLookups)
	{
		if (GetResolvedObjectPathString(FSoftObjectPath(Lookup.ObjectPath)) != Lookup.ResolvedPath)
		{
			return false;
		}
	}
	for (const FDeclLookup& Lookup : DeclLookups)
	{
		if (!RootModule)
		{
			return false;
		}
		const uLang::CUTF8String Result = RootModule->FindVerseAssetDecl(
			static_cast<EAccessLevel>(Lookup.AccessLevel), static_cast<EAssetDeclKind>(Lookup.Kind), Lookup.ObjectPath, Lookup.ReferencingPath);
		if (Result != Lookup.Result)
		{
			return false;
		}
	}
	for (const FExternalParentLookup& Lookup : ExternalParentLookups)
	{
		if (!RootModule || RootModule->IsExternalParentPackage(FName(Lookup.PackageName)) != Lookup.bResult)
		{
			return false;
		}
	}
	return true;
}

bool IsContextValid(const FCachedOutput& Cached, const Verse::AssetReflection::FRootModule* RootModule, Verse::AssetReflection::EAccessLevel AssetAccessLevel)
{
	if (Cached.AssetAccessLevel != static_cast<uint8>(AssetAccessLevel)
		|| Cached.bHasRootModule != (RootModule != nullptr)
		|| Cached.bCanHackPublicAccess != (RootModule && RootModule->CanHackPublicAccess()))
	{
		return false;
	}
	for (const FVerseTypeLookup& Lookup : Cached.VerseTypeLookups)
	{
		if (GetVerseTypeNames(FTopLevelAssetPath(Lookup.TypePath)) != Lookup.Names)
		{
			return false;
		}
	}
	return AreLookupsValid(Cached.DeclLookups, Cached.RedirectLookups, Cached.ExternalParentLookups, Cached.TypeReferenceLookups, RootModule);
}

uint64 HashClassInput(const uLang::CUTF8String& ThisType, const uLang::CUTF8String& ThisModulePath, TConstArrayView<FPropertyConversion> Conversions)
{
	uint64 Hash = CityHash64(ThisType.AsCString(), ThisType.ByteLen());
	Hash = CityHash64WithSeed(ThisModulePath.AsCString(), ThisModulePath.ByteLen(), Hash);
	const uint32 ConversionsHash = Private::HashConversions(Conversions);
	return CityHash64WithSeed(reinterpret_cast<const char*>(&ConversionsHash), sizeof(ConversionsHash), Hash);
}

static bool HasProperties(EReflectionResult Result)
{
	return Result == EReflectionResult::Properties || Result == EReflectionResult::PropertiesNotCached;
}

static bool IsStorable(EReflectionResult Result)
{
	return Result == EReflectionResult::Properties || Result == EReflectionResult::NoProperties;
}

namespace Private
{
	static bool bUseAssetReflectionCache = false;
	static FAutoConsoleVariableRef CVarUseAssetReflectionCache(
		TEXT("Verse.AssetReflection.UseReflectionCache"),
		bUseAssetReflectionCache,
		TEXT("If false, no asset reflection is cached in the derived data cache, whatever each asset type's own setting. ")
		TEXT("Read when a reflection pass begins."));

	// The reflection pass Solaris is running; the controllers only hold entries inside one.
	static uint64 GPassId = 0;
	static int32 GPassDepth = 0;
	// The assets Solaris is reflecting, valid until the pass ends.
	static TConstArrayView<FAssetData> GPassAssets;
	static bool bPassUsesCache = false;

	static FDelegateHandle GPassBeginHandle;
	static FDelegateHandle GPassEndHandle;

#if WITH_EDITORONLY_DATA
	// Bumped when any package is dirtied or saved clean. A key made in an earlier generation is checked again before use,
	// since the pass loads assets, and in the editor runs other code, between making a key and reflecting its asset.
	static uint32 GPackageStateGeneration = 0;
	static FDelegateHandle GPackageDirtyStateChangedHandle;
#endif

	static bool IsCacheActive()
	{
		return GPassDepth > 0 && bPassUsesCache;
	}
} // namespace Private

void StartTrackingReflectionPasses()
{
	check(IsInGameThread());
	// A pass started inside another is part of the outer one.
	Private::GPassBeginHandle = Verse::AssetReflection::OnReflectionPassBegin().AddLambda([](TConstArrayView<FAssetData> Assets)
		{
			if (Private::GPassDepth++ == 0)
			{
				++Private::GPassId;
				Private::GPassAssets = Assets;
				Private::bPassUsesCache = Private::bUseAssetReflectionCache;
			}
		});
	Private::GPassEndHandle = Verse::AssetReflection::OnReflectionPassEnd().AddStatic(&FReflectionCacheController::OnPassEnd);
#if WITH_EDITORONLY_DATA
	Private::GPackageDirtyStateChangedHandle = UPackage::PackageDirtyStateChangedEvent.AddLambda([](UPackage*)
		{
			++Private::GPackageStateGeneration;
		});
#endif
}

void StopTrackingReflectionPasses()
{
	Verse::AssetReflection::OnReflectionPassBegin().Remove(Private::GPassBeginHandle);
	Verse::AssetReflection::OnReflectionPassEnd().Remove(Private::GPassEndHandle);
#if WITH_EDITORONLY_DATA
	UPackage::PackageDirtyStateChangedEvent.Remove(Private::GPackageDirtyStateChangedHandle);
#endif
}

TArray<FReflectionCacheController*>& FReflectionCacheController::GetControllers()
{
	static TArray<FReflectionCacheController*> Controllers;
	return Controllers;
}

void FReflectionCacheController::OnPassEnd()
{
	Private::GPassDepth = FMath::Max(Private::GPassDepth - 1, 0);
	if (Private::GPassDepth > 0)
	{
		return;
	}
	Private::GPassAssets = {};
	// Submitted now so the cook's DDC wait, which comes before CookFinished, covers them. The editor keeps them in the background.
	if (IsRunningCommandlet())
	{
		AssetReflectionDDC::WaitForQueuedPuts();
	}
	// Frees the payloads of the entries the pass never queried.
	for (FReflectionCacheController* Controller : GetControllers())
	{
		Controller->Entries.Reset();
	}
}

FReflectionCacheController::FReflectionCacheController(const FGuid& InVersion, const FTopLevelAssetPath& InAssetClass, bool bInRecursiveClasses, const bool& bInEnabled, const TCHAR* InName, const TCHAR* InKind,
	TArray<FTopLevelAssetPath> InGlobalDependencyClasses, TFunction<TOptional<uint32>(const FAssetData&)> InGetAssetKeyState)
	: Version(InVersion)
	, AssetClass(InAssetClass)
	, bRecursiveClasses(bInRecursiveClasses)
	, bEnabled(bInEnabled)
	, Name(InName)
	, Kind(InKind)
	, GlobalDependencyClasses(MoveTemp(InGlobalDependencyClasses))
	, GetAssetKeyState(MoveTemp(InGetAssetKeyState))
{
	check(IsInGameThread());
	GetControllers().Add(this);
}

FReflectionCacheController::~FReflectionCacheController()
{
	GetControllers().RemoveSingleSwap(this);
}

static FString GetMountPoint(const FString& PackageName)
{
	int32 SecondSlash = INDEX_NONE;
	if (PackageName.Len() > 1 && PackageName.RightChop(1).FindChar(TEXT('/'), SecondSlash))
	{
		return PackageName.Left(SecondSlash + 1);
	}
	return PackageName;
}

void FReflectionCacheController::Prefetch(const Verse::AssetReflection::FInstancedAssetQueryInput& Input, uint32 ReflectionConfigHash)
{
#if WITH_EDITORONLY_DATA
	TRACE_CPUPROFILER_EVENT_SCOPE(verse::IPropertyReflection::OutputCache::Prefetch);

	const FString MountPoint = GetMountPoint(Input.Asset.Data.PackageName.ToString());

	// The pass's first query fetches the pass's assets of this class. A later one only fetches the queried asset: one outside
	// the pass's list, such as a parent asset, or one queried again, while the other entries may already have been queried.
	// A pass over one asset, such as the editor's manifest of a single asset, only fetches that asset.
	TArray<FAssetData> Assets;
	const FSoftObjectPath InputObjectPath = Input.Asset.Data.GetSoftObjectPath();
	bool bHasInputAsset = false;
	if (Entries.IsEmpty() && Private::GPassAssets.Num() > 1)
	{
		IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();
		FARFilter Filter;
		Filter.ClassPaths.Add(AssetClass);
		Filter.bRecursiveClasses = bRecursiveClasses;
		FARCompiledFilter CompiledFilter;
		AssetRegistry.CompileFilter(Filter, CompiledFilter);
		for (const FAssetData& Asset : Private::GPassAssets)
		{
			if (AssetRegistry.IsAssetIncludedByFilter(Asset, CompiledFilter))
			{
				Assets.Add(Asset);
				bHasInputAsset |= Asset.GetSoftObjectPath() == InputObjectPath;
			}
		}
	}
	if (!bHasInputAsset)
	{
		Assets.Add(Input.Asset.Data);
	}
	Entries.Reserve(Entries.Num() + Assets.Num());

	TArray<AssetReflectionDDC::FLookup> Lookups;
	TArray<TOptional<uint32>> LookupKeyStates;
	TArray<uint32> LookupKeyConfigHashes;
	Lookups.Reserve(Assets.Num());
	LookupKeyStates.Reserve(Assets.Num());
	LookupKeyConfigHashes.Reserve(Assets.Num());
	const uint32 PackageStateGeneration = Private::GPackageStateGeneration;
	FDependencyClosureCache DependencyClosure;
	Private::HashGlobalDependencies(GlobalDependencyClasses, DependencyClosure);
	for (const FAssetData& Asset : Assets)
	{
		TOptional<FKey> Key;
		TOptional<uint32> KeyState;
		if (GetAssetKeyState)
		{
			KeyState = GetAssetKeyState(Asset);
		}
		const uint32 KeyConfigHash = KeyState ? HashCombine(ReflectionConfigHash, *KeyState) : ReflectionConfigHash;
		if (!GetAssetKeyState || KeyState)
		{
			Key = MakeKey(Version, KeyConfigHash, Input.VerseUploadedAtFNVersion, Asset, &DependencyClosure);
		}
		if (Key)
		{
			Lookups.Add({ .Kind = Kind, .ObjectPath = Asset.GetObjectPathString(), .Key = *Key });
			LookupKeyStates.Add(KeyState);
			LookupKeyConfigHashes.Add(KeyConfigHash);
		}
		else
		{
			// Added so its query doesn't prefetch again.
			Entries.Add(Asset.GetObjectPathString()).bHasKey = false;
		}
	}
	const TSharedRef<AssetReflectionDDC::FPayloadBatch> Batch = AssetReflectionDDC::FindMany(Lookups);

	int32 NumHits = 0;
	for (int32 Index = 0; Index < Lookups.Num(); ++Index)
	{
		FEntry& Entry = Entries.Add(Lookups[Index].ObjectPath);
		Entry.Key = Lookups[Index].Key;
		Entry.KeyState = LookupKeyStates[Index];
		Entry.KeyConfigHash = LookupKeyConfigHashes[Index];
		Entry.VerseUploadedAtFNVersion = Input.VerseUploadedAtFNVersion;
		Entry.PackageStateGeneration = PackageStateGeneration;
		Entry.bStored = Batch->IsStored(Index);
		if (Entry.bStored)
		{
			Entry.Batch = Batch;
			Entry.BatchIndex = Index;
		}
		Entry.bHasKey = true;
		NumHits += Entry.bStored ? 1 : 0;
	}
	UE_LOGF(LogVersePropertyReflectionCache, Display, "%ls reflection cache: %d of %d assets under %ls found in the DDC.", *Name, NumHits, Lookups.Num(), *MountPoint);
#endif
}

FReflectionCacheController::FEntry* FReflectionCacheController::FindEntry(const FString& ObjectPath)
{
	return bEnabled && Private::IsCacheActive() && EntriesPass == Private::GPassId ? Entries.Find(ObjectPath) : nullptr;
}

FReflectionCacheController::FEntry* FReflectionCacheController::FindEntry(const FAssetData& AssetData)
{
	FEntry* Entry = FindEntry(AssetData.GetObjectPathString());
	if (!Entry || !Entry->bHasKey)
	{
		return nullptr;
	}
	ResolveHit(*Entry);
	return Entry;
}

// A payload that fails to decode is reflected uncached; the reflector loads the asset when it asks for it.
void FReflectionCacheController::ResolveHit(FEntry& Entry)
{
#if WITH_EDITORONLY_DATA	// Only the editor-only prefetch sets a batch.
	if (Entry.Batch)
	{
		Entry.Hit = Private::Deserialize(Entry.Batch->Get(Entry.BatchIndex));
		Entry.Batch.Reset();
	}
#endif
}

bool FReflectionCacheController::IsKeyCurrent(FEntry& Entry, const FAssetData& AssetData)
{
#if WITH_EDITORONLY_DATA
	if (Entry.PackageStateGeneration == Private::GPackageStateGeneration)
	{
		return true;
	}
	// Making the key again sees an edited or saved package as MakeKey does: the key is unset or holds another saved hash.
	if (!RevalidationGeneration || *RevalidationGeneration != Private::GPackageStateGeneration)
	{
		RevalidationClosure = {};
		Private::HashGlobalDependencies(GlobalDependencyClasses, RevalidationClosure);
		RevalidationGeneration = Private::GPackageStateGeneration;
	}
	const TOptional<FKey> Key = MakeKey(Version, Entry.KeyConfigHash, Entry.VerseUploadedAtFNVersion, AssetData, &RevalidationClosure);
	if (!Key || *Key != Entry.Key)
	{
		return false;
	}
	Entry.PackageStateGeneration = Private::GPackageStateGeneration;
#endif
	return true;
}

bool FReflectionCacheController::BeginAssetQuery(const Verse::AssetReflection::FInstancedAssetQueryInput& Input, uint32 ReflectionConfigHash, bool bDefaultPreload)
{
	check(IsInGameThread());
	if (!bEnabled || Input.bIsRedirector || !Private::IsCacheActive())
	{
		return bDefaultPreload;
	}

	// Entries from an earlier pass are dropped: their assets may have been edited or saved since.
	if (EntriesPass != Private::GPassId)
	{
		Entries.Reset();
		EntriesPass = Private::GPassId;
	}

	const FString ObjectPath = Input.Asset.Data.GetObjectPathString();
	FEntry* Entry = Entries.Find(ObjectPath);
	if (!Entry || Entry->bQueried)
	{
		Prefetch(Input, ReflectionConfigHash);
		Entry = Entries.Find(ObjectPath);
	}
	if (!Entry || Entry->bQueried)
	{
		return bDefaultPreload;
	}

	Entry->bQueried = true;
	Entry->ParentAsset.Reset();
	return Entry->bHasKey && Entry->bStored ? false : bDefaultPreload;
}

void FReflectionCacheController::ReflectFragment(const Verse::AssetReflection::FInstancedAssetReflectionInput& Input, Verse::AssetReflection::FInstancedAssetReflectionOutput& Output,
	TFunctionRef<EReflectionResult(Verse::AssetReflection::FInstancedAssetReflectionOutput&)> Uncached, uint64 ExtraInputHash)
{
	check(IsInGameThread());
	FEntry* Entry = FindEntry(Input.Asset.Data);
	if (!Entry)
	{
		Uncached(Output);
		return;
	}

	const uint64 InputHash = Private::HashFragmentInput(Input) ^ ExtraInputHash;
	// A hit skips the reflector's own checks: a reflector only lets output be stored once nothing still in progress, such
	// as a compile, can change it, and the key holds the saved hash and engine changelist.
	TOptional<FCachedOutput> Replay = MoveTemp(Entry->Hit);
	Entry->Hit.Reset();
	// The state can change between the prefetch and the reflection, which loads assets asynchronously.
	// Found again: the state callback can load assets.
	const TOptional<uint32> KeyState = Entry->KeyState;
	const bool bKeyStateChanged = GetAssetKeyState && GetAssetKeyState(Input.Asset.Data) != KeyState;
	Entry = FindEntry(Input.Asset.Data.GetObjectPathString());
	if (!Entry)
	{
		Uncached(Output);
		return;
	}
	const bool bKeyChanged = bKeyStateChanged || !IsKeyCurrent(*Entry, Input.Asset.Data);
	if (bKeyChanged || !Replay.IsSet() || Replay->FragmentInputHash != InputHash || !IsContextValid(*Replay, Input.RootModule, Input.Asset.GetAccessLevel()))
	{
		// The fragment's own output, since the module's shared sets may already hold what it adds.
		uLang::CUTF8StringBuilder Manifest;
		uLang::CUTF8StringBuilder DigestNotes;
		uLang::CUTF8StringBuilder Redirectors;
		TSet<uLang::CUTF8String> UsingPaths;
		TSet<uLang::CUTF8String> DependencyPackages;
		TSet<FSoftObjectPath> ClassImports;
		Verse::AssetReflection::FInstancedAssetReflectionOutput FragmentOutput{ Manifest, DigestNotes, Redirectors, UsingPaths, DependencyPackages, ClassImports };

		// The output is recorded outside the entry, and the entry is found again after the callback: adding entries moves them.
		const FString ObjectPath = Input.Asset.Data.GetObjectPathString();
		Entry->bReflecting = true;
		Entry->bPendingStorable = !bKeyChanged;
		FCachedOutput& Produced = Replay.Emplace();
		EReflectionResult Result;
		{
			FScopedLookupRecording Recording(Produced);
			Result = Uncached(FragmentOutput);
		}
		// Reflecting loads assets, which can change the state too.
		const bool bKeyStateChangedWhileReflecting = GetAssetKeyState && GetAssetKeyState(Input.Asset.Data) != KeyState;
		Entry = FindEntry(ObjectPath);
		if (Entry && (bKeyStateChangedWhileReflecting || !IsKeyCurrent(*Entry, Input.Asset.Data)))
		{
			Entry->bPendingStorable = false;
		}

		Produced.ManifestText = Private::Substring(Manifest, 0);
		Produced.DigestNotes = Private::Substring(DigestNotes, 0);
		Produced.RedirectorsText = Private::Substring(Redirectors, 0);
		Produced.FragmentUsingPaths = MoveTemp(UsingPaths);
		Produced.FragmentDependencyPackages = MoveTemp(DependencyPackages);
		for (const FSoftObjectPath& ClassImport : ClassImports)
		{
			Produced.FragmentClassImports.Add(ClassImport.ToString());
		}
		Produced.FragmentInputHash = InputHash;
		Produced.Result = Result;
		CaptureContext(Produced, Input.RootModule, Input.Asset.GetAccessLevel());
		if (Entry)
		{
			Entry->bReflecting = false;
			if (IsStorable(Result) && Entry->bPendingStorable)
			{
				Produced.ParentAsset = Entry->ParentAsset;
				Store(*Entry, Produced, Input.Asset.Data);
			}
		}
	}

	const FCachedOutput& Cached = *Replay;
	Output.Manifest.Append(Cached.ManifestText);
	Output.DigestNotes.Append(Cached.DigestNotes);
	Output.Redirectors.Append(Cached.RedirectorsText);
	Output.UsingPaths.Append(Cached.FragmentUsingPaths);
	Output.DependencyPackages.Append(Cached.FragmentDependencyPackages);
	for (const FString& ClassImport : Cached.FragmentClassImports)
	{
		Output.ClassImports.Add(FSoftObjectPath(ClassImport));
	}
}

bool FReflectionCacheController::GetVersePropertiesFromObjectProperties(const FPropertyGeneratorInput& Input, TFunctionRef<EReflectionResult()> Uncached)
{
	check(IsInGameThread());
	const EReflectionResult Result = Uncached();
	FEntry* Entry = FindEntry(Input.AssetData->GetObjectPathString());
	if (Entry && Entry->bReflecting && !IsStorable(Result))
	{
		Entry->bPendingStorable = false;
	}
	return HasProperties(Result);
}

FSoftObjectPath FReflectionCacheController::GetParentAsset(const FAssetData& AssetData, const Verse::AssetReflection::FRootModule& RootModule, TFunctionRef<FSoftObjectPath()> Uncached)
{
	check(IsInGameThread());
	FEntry* Entry = FindEntry(AssetData);
	if (!Entry)
	{
		return Uncached();
	}

	if (Entry->Hit.IsSet())
	{
		const TOptional<FParentAsset>& Cached = Entry->Hit->ParentAsset;
		if (Cached.IsSet()
			&& IsKeyCurrent(*Entry, AssetData)
			&& Entry->Hit->bCanHackPublicAccess == RootModule.CanHackPublicAccess()
			&& AreLookupsValid(Cached->DeclLookups, Cached->RedirectLookups, Cached->ExternalParentLookups, Cached->TypeReferenceLookups, &RootModule))
		{
			Entry->ParentAsset = Cached;
			return FSoftObjectPath(Cached->ObjectPath);
		}
		// Uncached loads the asset, whose preload the hit skipped.
		Entry->Hit.Reset();
	}

	FCachedOutput Lookups;
	FSoftObjectPath ParentAsset;
	{
		FScopedLookupRecording Recording(Lookups);
		ParentAsset = Uncached();
	}
	Entry->ParentAsset.Emplace(FParentAsset
		{
			.ObjectPath = ParentAsset.ToString(),
			.DeclLookups = MoveTemp(Lookups.DeclLookups),
			.RedirectLookups = MoveTemp(Lookups.RedirectLookups),
			.ExternalParentLookups = MoveTemp(Lookups.ExternalParentLookups),
			.TypeReferenceLookups = MoveTemp(Lookups.TypeReferenceLookups),
		});
	return ParentAsset;
}

void FReflectionCacheController::Store(const FEntry& Entry, const FCachedOutput& Output, const FAssetData& AssetData) const
{
#if WITH_EDITORONLY_DATA
	// The DDC requires one value per key. A stored value was rejected because the module's lookups changed, and the output
	// reflected for this module would differ from it, so it is not put; the asset is reflected uncached until its key changes.
	if (Entry.bStored)
	{
		return;
	}
	AssetReflectionDDC::Put(Kind, AssetData.GetObjectPathString(), Entry.Key, Private::SerializePayload(Output));
#endif
}

} // namespace verse::IPropertyReflection::OutputCache

#endif // WITH_VERSE_COMPILER
