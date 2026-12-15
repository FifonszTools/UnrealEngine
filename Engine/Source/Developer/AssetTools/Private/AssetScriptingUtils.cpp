// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetScriptingUtils.h"

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "ContentBrowserDataSubsystem.h"
#include "Editor.h"
#include "Editor/AssetReferenceFilter.h"
#include "IAssetTools.h"
#include "IContentBrowserDataModule.h"
#include "Internationalization/Regex.h"
#include "Misc/NamePermissionList.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "UObject/IsSavingPackageIgnoreScope.h"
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
	}

	EAssetAccess GetAssetAccess(const UObject& Asset, bool bRequireWritable)
	{
		const IAssetTools& AssetTools = IAssetTools::Get();
		// Visibility and writability only consult the class and package path, so registry tags are not needed
		const FAssetData AssetData(&Asset, FAssetData::ECreationFlags::SkipAssetRegistryTagsGathering);
		if (!AssetTools.IsAssetVisible(AssetData))
		{
			return EAssetAccess::NotVisible;
		}
		if (bRequireWritable && AssetTools.IsAssetReadOnly(AssetData))
		{
			return EAssetAccess::ReadOnly;
		}
		return EAssetAccess::Allowed;
	}

	EAssetAccess GetAssetAccess(const FSoftObjectPath& ObjectPath, bool bRequireWritable)
	{
		const IAssetTools& AssetTools = IAssetTools::Get();
		FAssetData AssetData;
		{
			// The registry finds loaded objects, which asserts during a save. The result is only read, never serialized into the saving package.
			UE::FIsSavingPackageIgnoreScope IsSavingPackageIgnoreScope;
			AssetData = IAssetRegistry::GetChecked().GetAssetByObjectPath(ObjectPath);
		}
		if (AssetData.IsValid() && !AssetTools.IsAssetVisible(AssetData))
		{
			return EAssetAccess::NotVisible;
		}
		if (AssetData.IsValid() && bRequireWritable && AssetTools.IsAssetReadOnly(AssetData))
		{
			return EAssetAccess::ReadOnly;
		}
		return EAssetAccess::Allowed;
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

	UObject* LoadAccessibleObject(const FString& Path, UClass* Class, EAssetAccess* OutAccess)
	{
		if (OutAccess)
		{
			*OutAccess = EAssetAccess::Allowed;
		}
		FString ObjectPath;
		TryConvertToInternalPath(Path, ObjectPath);
		if (!ObjectPath.Contains(TEXT(".")))
		{
			ObjectPath += TEXT(".") + FPackageName::GetLongPackageAssetName(ObjectPath);
		}
		if (!FPackageName::IsValidObjectPath(ObjectPath))
		{
			return nullptr;
		}
		UObject* Object = StaticLoadObject(Class, nullptr, *ObjectPath);
		const UObject* Asset = GetOwningAsset(Object);
		const EAssetAccess Access = Asset ? GetAssetAccess(*Asset, /* bRequireWritable */ false) : EAssetAccess::Allowed;
		if (OutAccess)
		{
			*OutAccess = Access;
		}
		return Access == EAssetAccess::Allowed ? Object : nullptr;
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
