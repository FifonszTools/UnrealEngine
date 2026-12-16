// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/CoreMiscDefines.h" //for WITH_METADATA

#if WITH_LOW_LEVEL_TESTS && WITH_METADATA

#include "TestHarness.h"
#include "Serialization/ArchiveUObject.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "UObject/Package.h"
#include "UObject/MetaData.h"
#include "UObject/ObjectRedirector.h"

namespace UE::CoreObject::Private::Tests
{
	TEST_CASE("CoreUObject::UPackage::FMetaData", "[CoreUObject][Package][MetaData]")
	{
#if WITH_EDITORONLY_DATA
		// FMetaDataUtilities::FMoveMetadataHelperContext used to handle objects renaming with regards to metadata will only work if GIsEditor
		// is set, so we must set it here.
		TGuardValue<bool> GIsEditorGuard(GIsEditor, true);
#endif // WITH_EDITORONLY_DATA

		const TCHAR* ObjectValueKey = TEXT("ObjectValueKey");
		const TCHAR* ObjectValueValue = TEXT("ObjectValueValue");

		UPackage* NewPackage = CreatePackage(TEXT("/Temp/TestPackage"));
		TEST_NOT_NULL(TEXT("Should be able to create a new package"), NewPackage);

		UObject* NewObject = ::NewObject<UObjectRedirector>(NewPackage, MakeUniversallyUniqueObjectName(NewPackage, NAME_Object));
		TEST_NOT_NULL(TEXT("Should be able to create a new object"), NewObject);

		UObject* NewSubObject = ::NewObject<UObjectRedirector>(NewObject, MakeUniversallyUniqueObjectName(NewObject, NAME_Object));
		TEST_NOT_NULL(TEXT("Should be able to create a new sub object"), NewSubObject);

		FMetaData& NewPackageMetaData = NewPackage->GetMetaData();
		TEST_FALSE(TEXT("New object shouldn't have metadata values"), NewPackageMetaData.HasObjectValues(NewObject));
		TEST_FALSE(TEXT("New sub object shouldn't have metadata values"), NewPackageMetaData.HasObjectValues(NewSubObject));

		NewPackageMetaData.SetValue(NewObject, ObjectValueKey, ObjectValueValue);
		TEST_TRUE(TEXT("New object should have metadata values"), NewPackageMetaData.HasObjectValues(NewObject));

		NewPackageMetaData.SetValue(NewSubObject, ObjectValueKey, ObjectValueValue);
		TEST_TRUE(TEXT("New sub object should have metadata values"), NewPackageMetaData.HasObjectValues(NewObject));

		const FString* FoundObjectValue = NewPackageMetaData.FindValue(NewObject, ObjectValueKey);
		TEST_NOT_NULL(TEXT("New object should have a valid metadata value"), FoundObjectValue);
		TEST_TRUE(TEXT("New object should have valid metadata value"), FoundObjectValue && *FoundObjectValue == ObjectValueValue);

		FoundObjectValue = NewPackageMetaData.FindValue(NewSubObject, ObjectValueKey);
		TEST_NOT_NULL(TEXT("New sub object should have a valid metadata value"), FoundObjectValue);
		TEST_TRUE(TEXT("New sub object should have valid metadata value"), FoundObjectValue && *FoundObjectValue == ObjectValueValue);

		const FName NewObjectName = MakeUniversallyUniqueObjectName(NewPackage, NAME_Object);
		const FString NewObjectNameString = NewObjectName.ToString();
		TEST_TRUE(TEXT("Should be able to rename new object"), NewObject->Rename(*NewObjectNameString, nullptr));

		FoundObjectValue = NewPackageMetaData.FindValue(NewObject, ObjectValueKey);
		TEST_NOT_NULL(TEXT("New object should have a valid metadata value after rename"), FoundObjectValue);
		TEST_TRUE(TEXT("New object should have valid metadata value after rename"), FoundObjectValue && *FoundObjectValue == ObjectValueValue);

		FoundObjectValue = NewPackageMetaData.FindValue(NewSubObject, ObjectValueKey);
		TEST_NOT_NULL(TEXT("New sub object should have a valid metadata value after parent rename"), FoundObjectValue);
		TEST_TRUE(TEXT("New sub object should have valid metadata value after parent rename"), FoundObjectValue && *FoundObjectValue == ObjectValueValue);

		UPackage* NewPackage2 = CreatePackage(TEXT("/Temp/TestPackage1"));
		TEST_NOT_NULL(TEXT("Should be able to create a new package"), NewPackage2);
		TEST_TRUE(TEXT("Should be able to rename new object into another package"), NewObject->Rename(nullptr, NewPackage2));

		FoundObjectValue = NewPackageMetaData.FindValue(NewObject, ObjectValueKey);
		TEST_NULL(TEXT("New object should have an invalid metadata value after rename in original package metadata"), FoundObjectValue);

		FoundObjectValue = NewPackageMetaData.FindValue(NewSubObject, ObjectValueKey);
		TEST_NULL(TEXT("New sub object should have a valid metadata value after parent rename in original package metadata"), FoundObjectValue);

		FMetaData& NewPackage2MetaData = NewPackage2->GetMetaData();
		FoundObjectValue = NewPackage2MetaData.FindValue(NewObject, ObjectValueKey);
		TEST_NOT_NULL(TEXT("New object should have a valid metadata value in renamed package"), FoundObjectValue);
		TEST_TRUE(TEXT("New object should have valid metadata value in renamed pacjage"), FoundObjectValue && *FoundObjectValue == ObjectValueValue);

		FoundObjectValue = NewPackage2MetaData.FindValue(NewSubObject, ObjectValueKey);
		TEST_NOT_NULL(TEXT("New sub object should have a valid metadata value in renamed package"), FoundObjectValue);
		TEST_TRUE(TEXT("New sub object should have valid metadata value in renamed package"), FoundObjectValue && *FoundObjectValue == ObjectValueValue);

		TEST_TRUE(TEXT("Should be able to rename new sub object"), NewSubObject->Rename(*NewObjectNameString, nullptr));

		FoundObjectValue = NewPackage2MetaData.FindValue(NewSubObject, ObjectValueKey);
		TEST_NOT_NULL(TEXT("New sub object should have a valid metadata value after rename"), FoundObjectValue);
		TEST_TRUE(TEXT("New sub object should have valid metadata value after renamepackage"), FoundObjectValue && *FoundObjectValue == ObjectValueValue);

		TEST_TRUE(TEXT("Should be able to rename new sub object"), NewSubObject->Rename(nullptr, NewPackage2));

		FoundObjectValue = NewPackage2MetaData.FindValue(NewSubObject, ObjectValueKey);
		TEST_NOT_NULL(TEXT("New object should have a valid metadata value after removing from parent"), FoundObjectValue);
		TEST_TRUE(TEXT("New object should have valid metadata value after removing from parent"), FoundObjectValue && *FoundObjectValue == ObjectValueValue);
	}

	TEST_CASE("CoreUObject::UPackage::FMetaData::Serialize", "[CoreUObject][Package][MetaData]")
	{
		const FName ObjectKey(TEXT("ObjectKey"));
		const FString ObjectValue(TEXT("ObjectValue"));
		const FName RootKey(TEXT("RootKey"));
		const FString RootValue(TEXT("RootValue"));

		UPackage* Package = CreatePackage(TEXT("/Temp/TestMetaDataSerializePackage"));
		TEST_NOT_NULL(TEXT("Package created"), Package);

		UObject* Object = ::NewObject<UObjectRedirector>(Package, MakeUniversallyUniqueObjectName(Package, NAME_Object));
		TEST_NOT_NULL(TEXT("Object created"), Object);

		FMetaData& SourceMetaData = Package->GetMetaData();
		SourceMetaData.SetValue(Object, ObjectKey, *ObjectValue);
		SourceMetaData.RootMetaDataMap.Add(RootKey, RootValue);

		// 1. Round-trip save & load via FMetaData::operator<<.
		{
			TArray<uint8> Bytes;
			FMemoryWriter Writer(Bytes);
			FObjectAndNameAsStringProxyArchive SaveAr(Writer, /*bInLoadIfFindFails*/ false);
			SaveAr << SourceMetaData;

			FMetaData LoadedMetaData;
			FMemoryReader Reader(Bytes);
			FObjectAndNameAsStringProxyArchive LoadAr(Reader, /*bInLoadIfFindFails*/ false);
			LoadAr << LoadedMetaData;

			const FString* LoadedObjectValue = LoadedMetaData.FindValue(Object, ObjectKey);
			TEST_NOT_NULL(TEXT("Round-tripped object metadata value should exist"), LoadedObjectValue);
			TEST_TRUE(TEXT("Round-tripped object metadata value should match"), LoadedObjectValue && *LoadedObjectValue == ObjectValue);

			const FString* LoadedRootValue = LoadedMetaData.RootMetaDataMap.Find(RootKey);
			TEST_NOT_NULL(TEXT("Round-tripped root metadata value should exist"), LoadedRootValue);
			TEST_TRUE(TEXT("Round-tripped root metadata value should match"), LoadedRootValue && *LoadedRootValue == RootValue);
		}

		// 2. Saving through an archive that mutates FSoftObjectPath (e.g. FPackageHarvester + PreSavePath)
		// must not mutate ObjectMetaDataMap keys in place or corrupt the TMap hash table.
		{
			struct FRedirectingSaveArchive : public FArchiveUObject
			{
				FSoftObjectPath ExpectedOriginal;
				FSoftObjectPath RedirectTarget;
				TArray<FSoftObjectPath> ObservedPaths;

				FRedirectingSaveArchive(const FSoftObjectPath& InOriginal, const FSoftObjectPath& InTarget)
					: ExpectedOriginal(InOriginal)
					, RedirectTarget(InTarget)
				{
					SetIsSaving(true);
				}

				virtual FArchive& operator<<(FSoftObjectPath& Value) override
				{
					if (Value == ExpectedOriginal)
					{
						Value = RedirectTarget;
					}
					ObservedPaths.Add(Value);
					return *this;
				}
			};

			const FSoftObjectPath OriginalPath = FSoftObjectPath::ConstructFromObject(Object);
			const FSoftObjectPath RedirectedPath(TEXT("/Temp/RedirectedPackage.RedirectedObject"));
			FRedirectingSaveArchive RedirectAr(OriginalPath, RedirectedPath);
			RedirectAr << SourceMetaData;

			TEST_TRUE(TEXT("Saving archive observed the redirected path"), RedirectAr.ObservedPaths.Contains(RedirectedPath));
			TEST_TRUE(TEXT("Source ObjectMetaDataMap still contains the original key"), SourceMetaData.HasObjectValues(Object));
			const FString* IntactValue = SourceMetaData.FindValue(Object, ObjectKey);
			TEST_NOT_NULL(TEXT("Source ObjectMetaDataMap lookup by original key still succeeds"), IntactValue);
			TEST_TRUE(TEXT("Source ObjectMetaDataMap value remains intact"), IntactValue && *IntactValue == ObjectValue);
			TEST_FALSE(TEXT("Redirected path was not injected into source ObjectMetaDataMap"), SourceMetaData.ObjectMetaDataMap.Contains(RedirectedPath));
		}
	}
}

#endif // WITH_LOW_LEVEL_TESTS && WITH_METADATA