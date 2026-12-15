// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetPathLibrary.h"

#include "AssetPathLibraryToolset.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AssetScriptingUtils.h"
#include "Containers/VersePath.h"
#include "HAL/FileManager.h"
#include "IAssetTools.h"
#include "Internationalization/Text.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Optional.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "ToolsetCore/ToolsetRegistration.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(AssetPathLibrary)

#define LOCTEXT_NAMESPACE "AssetPathLibrary"

namespace UE::AssetPathLibrary::Private
{
	/** Keeps UAssetPathLibrary in the toolset registry between RegisterToolset and UnregisterToolset */
	static TOptional<UE::Toolset::FToolsetRegistration> ToolsetRegistration;

	/** Set while RegisterToolset waits for the engine to be initialized */
	static FDelegateHandle PostEngineInitHandle;

	static void RegisterToolsetNow()
	{
		FCoreDelegates::GetOnPostEngineInit().Remove(PostEngineInitHandle);
		PostEngineInitHandle.Reset();
		ToolsetRegistration.Emplace(UAssetPathLibrary::StaticClass());
	}

	void RegisterToolset()
	{
		// The class has to be constructed, which it is not yet when the module is loaded early
		if (UObjectInitialized() && !GIsInitialLoad)
		{
			RegisterToolsetNow();
		}
		else if (!PostEngineInitHandle.IsValid())
		{
			PostEngineInitHandle = FCoreDelegates::GetOnPostEngineInit().AddStatic(&RegisterToolsetNow);
		}
	}

	void UnregisterToolset()
	{
		FCoreDelegates::GetOnPostEngineInit().Remove(PostEngineInitHandle);
		PostEngineInitHandle.Reset();
		ToolsetRegistration.Reset();
	}

	bool IsToolsetRegistered()
	{
		return ToolsetRegistration.IsSet() && ToolsetRegistration->IsRegistered();
	}

	/** Whether a name of a path, each set apart by '.' or ':', is too long for an FName, so that parsing the path is fatal */
	bool HasOverlongName(FStringView Path)
	{
		int32 NameStart = 0;
		for (int32 Index = 0; Index <= Path.Len(); ++Index)
		{
			if (Index == Path.Len() || Path[Index] == TEXT('.') || Path[Index] == SUBOBJECT_DELIMITER_CHAR)
			{
				if (Index - NameStart >= NAME_SIZE)
				{
					return true;
				}
				NameStart = Index + 1;
			}
		}
		return false;
	}

	/**
	 * The object path of the main asset of a package: the one the asset registry gives for the package, which is not
	 * always named after it, and the asset named after the package when the registry knows no asset in it.
	 */
	FString GetMainAssetPath(const FString& PackageName)
	{
		// A longer name cannot be made into the name the asset registry is asked by
		if (PackageName.Len() < NAME_SIZE)
		{
			const FName PackageFName(*PackageName);
			TMap<FName, FAssetData> PackageAssets;
			UE::AssetRegistry::GetAssetForPackages(MakeArrayView(&PackageFName, 1), PackageAssets);
			const FAssetData* MainAsset = PackageAssets.Find(PackageFName);
			if (MainAsset && MainAsset->IsTopLevelAsset())
			{
				return MainAsset->GetObjectPathString();
			}
		}
		return PackageName + TEXT(".") + FPackageName::GetLongPackageAssetName(PackageName);
	}

	/** The internal object path of an internal or virtual path, a package path naming its main asset. A null path when Path is neither. */
	FSoftObjectPath ResolveInternalOrVirtualPath(const FString& Path)
	{
		FString ObjectPath = Path;
		// Classes have virtual folders of their own, which would rewrite a class path
		if (!FPackageName::IsScriptPackage(Path) && !AssetScriptingUtils::TryConvertToInternalPath(Path, ObjectPath))
		{
			return FSoftObjectPath();
		}
		// A package path names its main asset, under a read-only root too. A class is named in full, never by its package.
		if (!FPackageName::IsScriptPackage(ObjectPath) && FPackageName::IsValidLongPackageName(ObjectPath, /*bIncludeReadOnlyRoots=*/true))
		{
			ObjectPath = GetMainAssetPath(ObjectPath);
		}
		// The package and the asset are names of their own, so the path can be longer than a name as long as each of them fits
		if (HasOverlongName(ObjectPath) || !FPackageName::IsValidObjectPath(ObjectPath))
		{
			return FSoftObjectPath();
		}
		// A parse can still come out null, as for doubled delimiters, or without an asset name, as for /Game/Foo.None
		const FSoftObjectPath SoftPath(ObjectPath);
		return SoftPath.GetAssetFName().IsNone() ? FSoftObjectPath() : SoftPath;
	}

	/** The object path of the asset a Verse path names, a null path when Path is not the Verse path of an asset */
	FSoftObjectPath ResolveVersePath(const FString& Path)
	{
		UE::Core::FVersePath VersePath;
		if (!UE::Core::FVersePath::TryMake(VersePath, Path))
		{
			return FSoftObjectPath();
		}
		return IAssetTools::Get().FindAssetByVersePath(VersePath).GetSoftObjectPath();
	}

	/**
	 * The internal object path of a non-empty path a person gave: internal, virtual or the Verse path of an asset, a package
	 * path naming its main asset. Raises InvalidPathError and returns a null path when Path is none of them.
	 */
	FSoftObjectPath ResolveToObjectPath(const FString& Path, const FText& InvalidPathError)
	{
		FSoftObjectPath SoftPath;
		// The limit is on the whole path, not on each of its names: resolving a virtual path makes an FName from the path as
		// given, and a name longer than an FName can hold is fatal. A Verse path has no such limit.
		if (Path.Len() < NAME_SIZE)
		{
			SoftPath = ResolveInternalOrVirtualPath(Path);
		}
		if (SoftPath.IsNull())
		{
			SoftPath = ResolveVersePath(Path);
		}
		if (SoftPath.IsNull())
		{
			UKismetSystemLibrary::RaiseScriptError(InvalidPathError.ToString());
		}
		return SoftPath;
	}

	/** The absolute file of a package, empty when it is not saved on disk */
	FString GetPackageFilePath(const FName PackageName)
	{
		FString Filename;
		const FString PackageNameString = PackageName.ToString();
		if (PackageName.IsNone() || FPackageName::IsScriptPackage(PackageNameString) || !FPackageName::DoesPackageExist(PackageNameString, &Filename))
		{
			return FString();
		}
		// A package can exist without a file of its own, inside a container of cooked content
		if (!IFileManager::Get().FileExists(*Filename))
		{
			return FString();
		}
		return FPaths::ConvertRelativePathToFull(Filename);
	}

	/** Whether a name inside the asset of an object path is too long for an FName, so that no such object can exist */
	bool HasOverlongSubObjectName(const FSoftObjectPath& Path)
	{
		return HasOverlongName(Path.GetSubPathString());
	}

	/**
	 * The package an object inside an asset is saved in when it is saved apart from that asset, on its own or inside another
	 * object that is. The asset registry lists the objects saved in a package of their own by their object path, so the
	 * object does not have to be loaded. None when the object is saved with its asset.
	 */
	FName FindExternalPackageName(const FSoftObjectPath& Path)
	{
		const IAssetRegistry* AssetRegistry = IAssetRegistry::Get();
		if (!AssetRegistry)
		{
			return NAME_None;
		}
		const FName AssetPackageName = Path.GetLongPackageFName();
		// From the object itself up through the objects it is inside
		FString SubPath = Path.GetSubPathString();
		while (!SubPath.IsEmpty())
		{
			// The asset registry lists an object by the path of the object it is inside, held as one name, which a longer
			// path cannot be
			const FSoftObjectPath ObjectPath(Path.GetAssetPath(), SubPath);
			if (ObjectPath.ToString().Len() < NAME_SIZE)
			{
				const FAssetData AssetData = AssetRegistry->GetAssetByObjectPath(ObjectPath);
				if (AssetData.IsValid() && AssetData.PackageName != AssetPackageName)
				{
					return AssetData.PackageName;
				}
			}
			const int32 DelimiterIndex = SubPath.FindLastCharByPredicate([](TCHAR Char)
				{
					return Char == TEXT('.') || Char == SUBOBJECT_DELIMITER_CHAR;
				});
			SubPath.LeftInline(FMath::Max(DelimiterIndex, 0));
		}
		return NAME_None;
	}
}

FTopLevelAssetPath UAssetPathLibrary::ResolveAssetPath(const FString& Path)
{
	if (Path.IsEmpty())
	{
		return FTopLevelAssetPath();
	}
	const FSoftObjectPath SoftPath = UE::AssetPathLibrary::Private::ResolveToObjectPath(Path, FText::Format(
		LOCTEXT("InvalidPath", "{0} is not the path of an asset or of a package"), FText::AsCultureInvariant(Path)));
	if (SoftPath.IsNull())
	{
		return FTopLevelAssetPath();
	}
	if (!SoftPath.GetSubPathString().IsEmpty())
	{
		UKismetSystemLibrary::RaiseScriptError(FText::Format(
			LOCTEXT("ObjectInsideAsset", "{0} is the path of an object inside the asset {1}, not of an asset"),
			FText::AsCultureInvariant(Path), FText::AsCultureInvariant(SoftPath.GetAssetPath().ToString())).ToString());
		return FTopLevelAssetPath();
	}
	return SoftPath.GetAssetPath();
}

FTopLevelAssetPath UAssetPathLibrary::GetAssetPath(const FSoftObjectPath& Path)
{
	return Path.GetAssetPath();
}

FString UAssetPathLibrary::GetUserFacingPath(const FTopLevelAssetPath& Path)
{
	return IAssetTools::Get().GetUserFacingObjectPath(FSoftObjectPath(Path));
}

FString UAssetPathLibrary::GetObjectUserFacingPath(const FSoftObjectPath& Path)
{
	return IAssetTools::Get().GetUserFacingObjectPath(Path);
}

FString UAssetPathLibrary::GetFilePath(const FTopLevelAssetPath& Path)
{
	return Path.IsNull() ? FString() : UE::AssetPathLibrary::Private::GetPackageFilePath(Path.GetPackageName());
}

FString UAssetPathLibrary::GetObjectFilePath(const FSoftObjectPath& Path)
{
	using namespace UE::AssetPathLibrary;

	if (Path.IsNull() || FPackageName::IsScriptPackage(Path.GetLongPackageName()))
	{
		return FString();
	}
	// Looking such a path up, in memory or in the asset registry, would make a name longer than an FName can hold, which is fatal
	if (Private::HasOverlongSubObjectName(Path))
	{
		return GetFilePath(Path.GetAssetPath());
	}
	// A loaded object knows its package, which is its own when it is saved apart from its asset
	if (const UObject* Object = Path.ResolveObject())
	{
		return Private::GetPackageFilePath(Object->GetPackage()->GetFName());
	}
	const FName ExternalPackageName = Private::FindExternalPackageName(Path);
	if (!ExternalPackageName.IsNone())
	{
		return Private::GetPackageFilePath(ExternalPackageName);
	}
	return GetFilePath(Path.GetAssetPath());
}

FString UAssetPathLibrary::GetUserFacingPluginName(const FString& PluginName)
{
	return IAssetTools::Get().GetUserFacingPluginName(PluginName);
}

#undef LOCTEXT_NAMESPACE
