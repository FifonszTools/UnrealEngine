// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AssetRegistry/AssetRegistryModule.h"
#include "Containers/Array.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "CoreGlobals.h"
#include "EditorAssetLibrary.h"
#include "IAssetTools.h"
#include "Logging/LogMacros.h"
#include "Misc/AutomationTest.h"
#include "Misc/Guid.h"
#include "Misc/NamePermissionList.h"
#include "ObjectTools.h"
#include "UObject/Class.h"
#include "UObject/EnumProperty.h"
#include "UObject/FieldIterator.h"
#include "UObject/Object.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/WeakObjectPtrTemplates.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::EditorToolset::Testing
{
	/**
	 * Makes a scratch folder under the project root read-only for its lifetime. Test sandboxes are always
	 * writable, so read-only cases create their assets here. Assets stay in memory and are force-deleted on destruction.
	 */
	class FScopedReadOnlyAssetFolder
	{
	public:
		FScopedReadOnlyAssetFolder()
			: Folder(FString::Printf(TEXT("/%s/EditorToolsetReadOnlyTest_%s"),
				*UEditorAssetLibrary::GetProjectRootAssetDirectory(),
				*FGuid::NewGuid().ToString(EGuidFormats::Digits)))
			, Owner(*Folder)
		{
			IAssetTools::Get().GetWritableFolderPermissionList()->AddDenyListItem(Owner, Folder);
		}

		~FScopedReadOnlyAssetFolder()
		{
			IAssetTools::Get().GetWritableFolderPermissionList()->UnregisterOwner(Owner);

			// Force delete reinstances a deleted struct, so properties typed by it elsewhere, such as in the
			// transient copies a struct recompile leaves, are repointed instead of left dangling.
			TArray<UObject*> LiveAssets;
			TSet<const UField*> DiscardedTypes;
			for (const TWeakObjectPtr<UObject>& WeakAsset : Assets)
			{
				if (UObject* Asset = WeakAsset.Get())
				{
					LiveAssets.Add(Asset);
					if (Asset->IsA<UScriptStruct>() || Asset->IsA<UEnum>())
					{
						DiscardedTypes.Add(CastChecked<UField>(Asset));
					}
				}
			}
			if (!LiveAssets.IsEmpty())
			{
				UE::FUnattendedScriptScope UnattendedScriptGuard;
				::ObjectTools::ForceDeleteObjects(LiveAssets, /*ShowConfirmation=*/false);
			}

			// Anything force delete refused is still discarded, without that repointing.
			for (const TWeakObjectPtr<UObject>& WeakAsset : Assets)
			{
				if (UObject* Asset = WeakAsset.Get())
				{
					FAssetRegistryModule::AssetDeleted(Asset);
					Asset->ClearFlags(RF_Public | RF_Standalone);
					Asset->MarkAsGarbage();
					Asset->GetPackage()->MarkAsGarbage();
				}
			}
			FAssetRegistryModule::GetRegistry().RemovePath(Folder);

			ReportDanglingTypeReferences(DiscardedTypes);
		}

		FScopedReadOnlyAssetFolder(const FScopedReadOnlyAssetFolder&) = delete;
		FScopedReadOnlyAssetFolder& operator=(const FScopedReadOnlyAssetFolder&) = delete;

		template <typename T>
		T* CreateAsset(const TCHAR* Name)
		{
			UPackage* Package = CreatePackage(*(Folder / Name));
			T* Asset = NewObject<T>(Package, Name, RF_Public | RF_Standalone | RF_Transactional);
			FAssetRegistryModule::AssetCreated(Asset);
			Assets.Add(Asset);
			return Asset;
		}

		/** Copies Source (e.g. an asset built in a writable sandbox) into the read-only folder. */
		template <typename T>
		T* Duplicate(const T* Source, const TCHAR* Name)
		{
			UPackage* Package = CreatePackage(*(Folder / Name));
			T* Asset = DuplicateObject<T>(Source, Package, Name);
			Asset->SetFlags(RF_Public | RF_Standalone | RF_Transactional);
			FAssetRegistryModule::AssetCreated(Asset);
			Assets.Add(Asset);
			return Asset;
		}

	private:
		/**
		 * Reports properties still typed by a discarded struct or enum. Force delete repoints these for structs but not
		 * for enums, so an enum hit needs a fix in the test. Type pointers are only compared, never followed.
		 */
		static void ReportDanglingTypeReferences(const TSet<const UField*>& DiscardedTypes)
		{
			if (DiscardedTypes.IsEmpty())
			{
				return;
			}

			for (TAllFieldsIterator<FProperty> It(RF_NoFlags); It; ++It)
			{
				const UField* Type = nullptr;
				if (const FStructProperty* StructProperty = CastField<FStructProperty>(*It))
				{
					Type = StructProperty->Struct;
				}
				else if (const FEnumProperty* EnumProperty = CastField<FEnumProperty>(*It))
				{
					Type = EnumProperty->GetEnum();
				}
				else if (const FByteProperty* ByteProperty = CastField<FByteProperty>(*It))
				{
					Type = ByteProperty->Enum;
				}
				if (!Type || !DiscardedTypes.Contains(Type))
				{
					continue;
				}

				const FString Message = FString::Printf(TEXT("%s still points at a discarded read-only type"), *It->GetFullName());
				if (FAutomationTestBase* Test = FAutomationTestFramework::Get().GetCurrentTest())
				{
					Test->AddError(Message);
				}
				else
				{
					UE_LOGF(LogTemp, Error, "%ls", *Message);
				}
			}
		}

		const FString Folder;
		const FName Owner;
		TArray<TWeakObjectPtr<UObject>> Assets;
	};
}

#endif // WITH_DEV_AUTOMATION_TESTS
