// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetScriptingUtils.h"

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Blueprint/BlueprintSupport.h"
#include "ContentBrowserDataFilter.h"
#include "ContentBrowserDataSubsystem.h"
#include "ContentBrowserItem.h"
#include "Editor.h"
#include "Editor/AssetReferenceFilter.h"
#include "EditorScriptingHelpers.h"
#include "IAssetTools.h"
#include "IContentBrowserDataModule.h"
#include "Internationalization/Regex.h"
#include "Misc/NamePermissionList.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Subsystems/EditorAssetSubsystem.h"
#include "UObject/IsSavingPackageIgnoreScope.h"
#include "UObject/NameTypes.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UnrealType.h"

namespace AssetScriptingUtils
{
	namespace Private
	{
		/** Replaces each package path of Text by what Convert returns for it, unless that is empty. */
		FString ConvertPackagePathsInText(const FString& Text, TFunctionRef<FString(const FString& PackagePath)> Convert)
		{
			if (!Text.Contains(TEXT("/")))
			{
				return Text;
			}
			static const FRegexPattern PackagePathPattern(TEXT("(?<![A-Za-z0-9_.])/[A-Za-z0-9_\\-]+(/[A-Za-z0-9_\\-]+)+"));
			FRegexMatcher Matcher(PackagePathPattern, Text);
			FString Result;
			int32 Copied = 0;
			while (Matcher.FindNext())
			{
				const int32 Begin = Matcher.GetMatchBeginning();
				const int32 End = Matcher.GetMatchEnding();
				const FString Converted = Convert(Text.Mid(Begin, End - Begin));
				if (!Converted.IsEmpty())
				{
					Result += Text.Mid(Copied, Begin - Copied) + Converted;
					Copied = End;
				}
			}
			return Copied == 0 ? Text : Result + Text.Mid(Copied);
		}

		/**
		 * Calls Visit for each reference a value holds, at any depth of its structs and containers, until it returns false:
		 * the object of an object or interface reference, or the path of a soft reference (which may not be loaded).
		 */
		bool ForEachReference(const FProperty& Property, const void* Value, TFunctionRef<bool(const UObject* Object, const FSoftObjectPath& SoftPath)> Visit)
		{
			if (const FSoftObjectProperty* SoftObjectProperty = CastField<FSoftObjectProperty>(&Property))
			{
				return Visit(nullptr, SoftObjectProperty->GetPropertyValue(Value).ToSoftObjectPath());
			}
			if (const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(&Property))
			{
				return Visit(ObjectProperty->GetObjectPropertyValue(Value), FSoftObjectPath());
			}
			if (const FInterfaceProperty* InterfaceProperty = CastField<FInterfaceProperty>(&Property))
			{
				return Visit(InterfaceProperty->GetPropertyValue(Value).GetObject(), FSoftObjectPath());
			}
			if (const FStructProperty* StructProperty = CastField<FStructProperty>(&Property))
			{
				for (TFieldIterator<FProperty> It(StructProperty->Struct); It; ++It)
				{
					for (int32 Index = 0; Index < It->ArrayDim; ++Index)
					{
						if (!ForEachReference(**It, It->ContainerPtrToValuePtr<void>(Value, Index), Visit))
						{
							return false;
						}
					}
				}
				return true;
			}
			if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(&Property))
			{
				FScriptArrayHelper Array(ArrayProperty, Value);
				for (int32 Index = 0; Index < Array.Num(); ++Index)
				{
					if (!ForEachReference(*ArrayProperty->Inner, Array.GetRawPtr(Index), Visit))
					{
						return false;
					}
				}
				return true;
			}
			if (const FSetProperty* SetProperty = CastField<FSetProperty>(&Property))
			{
				FScriptSetHelper Set(SetProperty, Value);
				for (FScriptSetHelper::FIterator It(Set); It; ++It)
				{
					if (!ForEachReference(*SetProperty->ElementProp, Set.GetElementPtr(It), Visit))
					{
						return false;
					}
				}
				return true;
			}
			if (const FMapProperty* MapProperty = CastField<FMapProperty>(&Property))
			{
				FScriptMapHelper Map(MapProperty, Value);
				for (FScriptMapHelper::FIterator It(Map); It; ++It)
				{
					if (!ForEachReference(*MapProperty->KeyProp, Map.GetKeyPtr(It), Visit)
						|| !ForEachReference(*MapProperty->ValueProp, Map.GetValuePtr(It), Visit))
					{
						return false;
					}
				}
			}
			return true;
		}

		FAssetData FindAssetData(IAssetRegistry& AssetRegistry, const FString& RequestedPackageName, const FString& PackageName, const FString& AssetName, bool bScanUnregisteredPackage)
		{
			const FSoftObjectPath ResolvedPath(FString::Printf(TEXT("%s.%s"), *PackageName, *AssetName));
			FAssetData Asset = AssetRegistry.GetAssetByObjectPath(AssetRegistry.GetRedirectedObjectPath(ResolvedPath));
			if (!Asset.IsValid())
			{
				// The requested package may be an alias folder, which only the Content Browser item knows about.
				// An alias item is keyed by its own object path (AliasFolder/Name_Hash.Name_Hash), not by the asset it stands for.
				if (const UContentBrowserDataSubsystem* ContentBrowserData = IContentBrowserDataModule::Get().GetSubsystem())
				{
					const FString RequestedItemPath = FString::Printf(TEXT("%s.%s"), *RequestedPackageName, *AssetName);
					for (const FString& ItemPath : { RequestedItemPath, ConvertToVirtualPath(ResolvedPath.ToString()) })
					{
						FSoftObjectPath AliasedPath;
						if (ContentBrowserData->GetItemAtPath(FName(*ItemPath), EContentBrowserItemTypeFilter::IncludeFiles).GetItemAliasedPath(AliasedPath))
						{
							Asset = AssetRegistry.GetAssetByObjectPath(AliasedPath);
							break;
						}
					}
				}
			}
			// The package exists on disk but the registry has not scanned it yet.
			FString PackageFilename;
			if (bScanUnregisteredPackage && !Asset.IsValid() && FPackageName::DoesPackageExist(PackageName, &PackageFilename))
			{
				AssetRegistry.ScanFilesSynchronous({ PackageFilename });
				Asset = AssetRegistry.GetAssetByObjectPath(AssetRegistry.GetRedirectedObjectPath(ResolvedPath));
			}
			return Asset;
		}

		/** Whether a user could see the asset Asset describes, and edit it if bRequireWritable, in the content browser. */
		EAssetAccess GetAssetDataAccess(const FAssetData& Asset, bool bRequireWritable)
		{
			const IAssetTools& AssetTools = IAssetTools::Get();
			if (!AssetTools.IsAssetVisible(Asset))
			{
				return EAssetAccess::NotVisible;
			}
			if (bRequireWritable && AssetTools.IsAssetReadOnly(Asset))
			{
				return EAssetAccess::ReadOnly;
			}
			return EAssetAccess::Allowed;
		}

		/** The access to the asset found at PackageName, or to the folder PackageName names when no asset is there. */
		EAssetAccess GetAssetOrFolderAccess(const FAssetData& Asset, const FString& PackageName, bool bRequireWritable)
		{
			if (Asset.IsValid() && Asset.GetOptionalOuterPathName().IsNone())
			{
				return GetAssetDataAccess(Asset, bRequireWritable);
			}
			// A folder decides for a path with no asset, and for an external object (an OFPA actor, a data layer instance),
			// which is not an asset type and so fails the class allow list IsAssetVisible checks first when one is set (UEFN).
			IAssetTools& AssetTools = IAssetTools::Get();
			const FString Folder = Asset.IsValid() ? Asset.PackagePath.ToString() : PackageName;
			if (!AssetTools.GetFolderPermissionList()->PassesStartsWithFilter(Folder))
			{
				return EAssetAccess::NotVisible;
			}
			if (bRequireWritable && !AssetTools.AllPassWritableFolderFilter({ Folder }))
			{
				return EAssetAccess::ReadOnly;
			}
			return EAssetAccess::Allowed;
		}
	}

	EAssetAccess GetAssetAccess(const UObject& Asset, bool bRequireWritable)
	{
		// Visibility and writability only consult the class and package path, so registry tags are not needed
		const FAssetData AssetData(&Asset, FAssetData::ECreationFlags::SkipAssetRegistryTagsGathering);
		return Private::GetAssetDataAccess(AssetData, bRequireWritable);
	}

	EAssetAccess GetAssetAccess(const FSoftObjectPath& ObjectPath, bool bRequireWritable)
	{
		FAssetData AssetData;
		{
			// The registry finds loaded objects, which asserts during a save. The result is only read, never serialized into the saving package.
			UE::FIsSavingPackageIgnoreScope IsSavingPackageIgnoreScope;
			AssetData = IAssetRegistry::GetChecked().GetAssetByObjectPath(ObjectPath);
		}
		return AssetData.IsValid() ? Private::GetAssetDataAccess(AssetData, bRequireWritable) : EAssetAccess::Allowed;
	}

	EAssetAccess GetPathAccess(const FString& Path, bool bRequireWritable)
	{
		FString NormalizedPath;
		if (!TryConvertToInternalPath(Path, NormalizedPath))
		{
			return EAssetAccess::NotVisible;
		}
		const FString PackageName = FPackageName::ObjectPathToPackageName(NormalizedPath);
		if (FPackageName::IsScriptPackage(PackageName))
		{
			return bRequireWritable ? EAssetAccess::ReadOnly : EAssetAccess::Allowed;
		}
		// Path may be a package path ("/Game/Foo"), an object path ("/Game/Foo.Foo") or a folder: GetAssetsByPackageName matches
		// the package in every case, so a Blueprint class path (Foo.Foo_C) finds its Blueprint without special handling.
		TArray<FAssetData> Assets;
		IAssetRegistry::GetChecked().GetAssetsByPackageName(FName(*PackageName), Assets);
		return Private::GetAssetOrFolderAccess(Assets.IsEmpty() ? FAssetData() : Assets[0], PackageName, bRequireWritable);
	}

	bool DoesPathExist(const FString& Path)
	{
		UEditorAssetSubsystem* Assets = GEditor ? GEditor->GetEditorSubsystem<UEditorAssetSubsystem>() : nullptr;
		check(Assets);
		// A trailing slash leaves no asset name for DoesAssetExist to check, which makes it log an
		// engine error rather than just returning false.
		const bool bHasAssetName = !Path.EndsWith(TEXT("/"));
		bool bExists = Assets->DoesDirectoryExist(Path) || (bHasAssetName && Assets->DoesAssetExist(Path));
		FString InternalPath;
		if (!bExists && bHasAssetName && TryConvertToInternalPath(Path, InternalPath))
		{
			// DoesAssetExist reads only the asset registry, which may not have gathered a package written or synced since it was
			// populated. IAssetTools::FindAssetByObjectPath also finds those.
			FString FailureReason;
			bExists = IAssetTools::Get().FindAssetByObjectPath(FSoftObjectPath(EditorScriptingHelpers::ConvertAnyPathToObjectPath(InternalPath, FailureReason))).IsValid();
		}
		return bExists && GetPathAccess(Path, /* bRequireWritable */ false) != EAssetAccess::NotVisible;
	}

	EAssetAccess GetNewAssetAccess(const FString& ObjectPath)
	{
		IAssetTools& AssetTools = IAssetTools::Get();
		const FString PackageName = FPackageName::ObjectPathToPackageName(ObjectPath);
		if (!AssetTools.AllPassWritableFolderFilter({ PackageName }))
		{
			return EAssetAccess::ReadOnly;
		}
		if (!AssetTools.IsObjectPathAllowed(ObjectPath))
		{
			return EAssetAccess::PathNotAllowed;
		}
		if (!AssetTools.GetFolderPermissionList()->PassesStartsWithFilter(FPackageName::GetLongPackagePath(PackageName)))
		{
			return EAssetAccess::NotVisible;
		}
		return EAssetAccess::Allowed;
	}

	ENewAssetPath ResolveNewAssetPath(const FString& Path, FString& OutPackageName, FText* OutInvalidReason)
	{
		if (!TryConvertToInternalPath(Path, OutPackageName)
			|| !FPackageName::IsValidLongPackageName(OutPackageName, /* bIncludeReadOnlyRoots */ false, OutInvalidReason))
		{
			return ENewAssetPath::Invalid;
		}
		// A package can be in memory without an asset, e.g. after a failed load probing for a free name
		UPackage* LoadedPackage = FindPackage(nullptr, *OutPackageName);
		if ((LoadedPackage && FindObject<UObject>(LoadedPackage, *FPackageName::GetLongPackageAssetName(OutPackageName)))
			|| FPackageName::DoesPackageExist(OutPackageName))
		{
			return ENewAssetPath::AlreadyExists;
		}
		switch (GetNewAssetAccess(OutPackageName + TEXT(".") + FPackageName::GetLongPackageAssetName(OutPackageName)))
		{
		case EAssetAccess::PathNotAllowed:
			return ENewAssetPath::PathNotAllowed;
		case EAssetAccess::NotVisible:
			return ENewAssetPath::NotVisible;
		case EAssetAccess::ReadOnly:
			return ENewAssetPath::ReadOnly;
		default:
			return ENewAssetPath::Valid;
		}
	}

	UObject* LoadAccessibleObject(const FSoftObjectPath& Path, UClass* Class, EAssetAccess* OutAccess)
	{
		EAssetAccess LocalAccess = EAssetAccess::Allowed;
		EAssetAccess& Access = OutAccess ? *OutAccess : LocalAccess;
		Access = EAssetAccess::Allowed;
		auto IfOfClass = [Class](UObject* Object) -> UObject*
		{
			return Object && (!Class || Object->IsA(Class)) ? Object : nullptr;
		};

		if (Path.IsNull())
		{
			return nullptr;
		}
		const FString RequestedPackageName = Path.GetLongPackageName();
		FString PackageName;
		if (!TryConvertToInternalPath(RequestedPackageName, PackageName))
		{
			return nullptr;
		}
		// 1. Script: Always allowed
		if (FPackageName::IsScriptPackage(PackageName))
		{
			return IfOfClass(Path.TryLoad());
		}

		IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();
		const FString AssetName = Path.GetAssetName().IsEmpty() ? FPackageName::GetShortName(PackageName) : Path.GetAssetName();

		// A Blueprint class (Foo.Foo_C) is judged through its Blueprint, the only one of the two the permission lists know.
		FAssetData Asset;
		FSoftObjectPath GeneratedClassPath;
		const bool bIsClassName = AssetName.EndsWith(TEXT("_C"), ESearchCase::IgnoreCase);
		auto ResolveBlueprint = [&AssetRegistry, &RequestedPackageName, &PackageName, &AssetName, &Asset, &GeneratedClassPath]()
		{
			const FAssetData Blueprint = Private::FindAssetData(AssetRegistry, RequestedPackageName, PackageName, AssetName.LeftChop(2), /*bScanUnregisteredPackage=*/ false);
			const FSoftObjectPath TaggedClassPath(FPackageName::ExportTextPathToObjectPath(Blueprint.GetTagValueRef<FString>(FBlueprintTags::GeneratedClassPath)));
			if (Blueprint.IsValid() && !TaggedClassPath.IsNull())
			{
				Asset = Blueprint;
				GeneratedClassPath = TaggedClassPath;
			}
		};
		if (bIsClassName)
		{
			ResolveBlueprint();
		}
		if (!Asset.IsValid())
		{
			Asset = Private::FindAssetData(AssetRegistry, RequestedPackageName, PackageName, AssetName, /*bScanUnregisteredPackage=*/ true);
			// That scan registers a Blueprint package the registry had not seen, which the first probe could not find.
			if (!Asset.IsValid() && bIsClassName)
			{
				ResolveBlueprint();
			}
		}
		// 2. Missing or hidden: Refused
		if (!Asset.IsValid())
		{
			return nullptr;
		}
		if (Private::GetAssetOrFolderAccess(Asset, PackageName, /* bRequireWritable */ false) == EAssetAccess::NotVisible)
		{
			Access = EAssetAccess::NotVisible;
			return nullptr;
		}
		// 3. Visible Blueprint class, loaded from the Blueprint that passed, or visible asset
		UObject* Loaded = GeneratedClassPath.IsNull() ? Asset.GetAsset() : GeneratedClassPath.TryLoad();
		if (!Loaded || Path.GetSubPathUtf8String().IsEmpty())
		{
			return IfOfClass(Loaded);
		}
		// 4. Visible sub-object inside the class or the asset
		return IfOfClass(FSoftObjectPath(FSoftObjectPath(Loaded).GetAssetPath(), Path.GetSubPathUtf8String()).ResolveObject());
	}

	UObject* LoadAccessibleObject(const FString& Path, UClass* Class, EAssetAccess* OutAccess)
	{
		// Checked as text first: FSoftObjectPath rejects a path that still holds "..", and FName asserts on NAME_SIZE characters or more.
		FString InternalPath;
		if (!TryConvertToInternalPath(Path, InternalPath) || InternalPath.Len() >= NAME_SIZE)
		{
			if (OutAccess)
			{
				*OutAccess = EAssetAccess::Allowed;
			}
			return nullptr;
		}
		return LoadAccessibleObject(FSoftObjectPath(InternalPath), Class, OutAccess);
	}

	const UObject* GetOwningAsset(const UObject* Object)
	{
		while (Object && !Object->IsAsset())
		{
			Object = Object->GetOuter();
		}
		return Object;
	}

	bool PassesAssetReferenceFilter(const UObject* ReferencingAsset, const FAssetData& ReferencedAsset, FText* OutFailureReason)
	{
		if (!GEditor)
		{
			return true;
		}
		FAssetReferenceFilterContext FilterContext;
		FilterContext.AddReferencingAsset(ReferencingAsset);
		const TSharedPtr<IAssetReferenceFilter> Filter = GEditor->MakeAssetReferenceFilter(FilterContext);
		return !Filter || Filter->PassesFilter(ReferencedAsset, OutFailureReason);
	}

	bool PassesAssetReferenceFilter(const UObject* ReferencingAsset, const FProperty& Property, const void* Value, FText* OutFailureReason, FAssetData* OutRefusedAsset)
	{
		if (!GEditor || !Value)
		{
			return true;
		}
		FAssetReferenceFilterContext FilterContext;
		FilterContext.AddReferencingAsset(ReferencingAsset);
		const TSharedPtr<IAssetReferenceFilter> Filter = GEditor->MakeAssetReferenceFilter(FilterContext);
		if (!Filter)
		{
			return true;
		}
		const FName ReferencingPackageName = ReferencingAsset ? ReferencingAsset->GetPackage()->GetFName() : NAME_None;
		return Private::ForEachReference(Property, Value, [&Filter, ReferencingPackageName, OutFailureReason, OutRefusedAsset](const UObject* Object, const FSoftObjectPath& SoftPath)
		{
			FAssetData AssetData;
			if (const UObject* Asset = GetOwningAsset(Object))
			{
				AssetData = FAssetData(Asset);
			}
			else if (!SoftPath.IsNull())
			{
				// A soft reference to an asset the registry does not know passes, as the editor's pickers cannot refuse it either
				AssetData = IAssetRegistry::GetChecked().GetAssetByObjectPath(SoftPath.GetWithoutSubPath());
			}
			if (!AssetData.IsValid() || AssetData.PackageName == ReferencingPackageName || Filter->PassesFilter(AssetData, OutFailureReason))
			{
				return true;
			}
			if (OutRefusedAsset)
			{
				*OutRefusedAsset = AssetData;
			}
			return false;
		});
	}

	bool TryConvertToInternalPath(const FString& Path, FString& OutInternalPath)
	{
		OutInternalPath = Path;
		// A stray "//" left behind by collapsing ".." can dodge a permission list's exact-prefix match
		FPaths::RemoveDuplicateSlashes(OutInternalPath);
		// An uncollapsed ".." can hide a real mount boundary from the virtual path resolver below
		const bool bCollapsed = FPaths::CollapseRelativeDirectories(OutInternalPath);
		if (UContentBrowserDataSubsystem* ContentBrowserData = IContentBrowserDataModule::Get().GetSubsystem())
		{
			FString InternalPath;
			if (ContentBrowserData->TryConvertVirtualPath(OutInternalPath, InternalPath) == EContentBrowserPathType::Internal)
			{
				OutInternalPath = MoveTemp(InternalPath);
			}
		}
		return bCollapsed;
	}

	FString ConvertToVirtualPath(const FString& InternalPath)
	{
		if (UContentBrowserDataSubsystem* ContentBrowserData = IContentBrowserDataModule::Get().GetSubsystem())
		{
			FName VirtualPath;
			ContentBrowserData->ConvertInternalPathToVirtual(InternalPath, VirtualPath);
			if (!VirtualPath.IsNone())
			{
				return VirtualPath.ToString();
			}
		}
		return InternalPath;
	}

	FString ConvertToVirtualPath(const UObject& Asset)
	{
		return ConvertToVirtualPath(Asset.GetPackage()->GetName());
	}

	FString ConvertToVirtualPathsInText(const FString& Text)
	{
		return Private::ConvertPackagePathsInText(Text, [](const FString& PackagePath) -> FString
		{
			// Only the paths of packages: classes and transient objects have no content browser path, and text can hold any path-like word
			if (FPackageName::IsScriptPackage(PackagePath) || PackagePath.StartsWith(GetTransientPackage()->GetName())
				|| !FPackageName::IsValidLongPackageName(PackagePath) || (!FindPackage(nullptr, *PackagePath) && !FPackageName::DoesPackageExist(PackagePath)))
			{
				return FString();
			}
			const FString VirtualPath = ConvertToVirtualPath(PackagePath);
			return VirtualPath == PackagePath ? FString() : VirtualPath;
		});
	}

	FString ConvertToInternalPathsInText(const FString& Text)
	{
		return Private::ConvertPackagePathsInText(Text, [](const FString& Path) -> FString
		{
			FString InternalPath;
			TryConvertToInternalPath(Path, InternalPath);
			return InternalPath != Path && FPackageName::IsValidLongPackageName(InternalPath) ? InternalPath : FString();
		});
	}
}
