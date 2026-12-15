// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ObjectToolsTests.h"

#include "HAL/FileManager.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "ObjectTools.h"
#include "PackageTools.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "ScopedTransaction.h"
#include "Tests/AutomationTestSettings.h"
#include "Tests/AutomationEditorCommon.h"
#include "Tests/AutomationCommon.h"
#include "UObject/GCObject.h"
#include "UObject/ReferencerFinder.h"
#include "UObject/WeakObjectPtrTemplates.h"


class FObjectToolsTests_GatherObjectReferencersForDeletionTestBase : public FAutomationTestBase
{
public:
	FObjectToolsTests_GatherObjectReferencersForDeletionTestBase(const FString& InName, const bool bInComplexTask)
		: FAutomationTestBase(InName, bInComplexTask)
	{
	}

protected:
	void ResetUndoBuffer()
	{
		GEditor->Trans->Reset(FText::FromString("Discard undo history during ObjectTools testing."));
	}

	void TestGatherObjectReferencersForDeletion(UObject* Object, const TCHAR* MessageForReference, bool bExpectedIsReferencedValue, const TCHAR* MessageForTransactor, bool bExpectedIsReferencedByUndoValue)
	{
		bool bIsReferenced = false;
		bool bIsReferencedByUndo = false;
		ObjectTools::GatherObjectReferencersForDeletion(Object, bIsReferenced, bIsReferencedByUndo);
		TestEqual(MessageForReference, bIsReferenced, bExpectedIsReferencedValue);
		TestEqual(MessageForTransactor, bIsReferencedByUndo, bExpectedIsReferencedByUndoValue);
	}

	void TestGatherObjectReferencersForDeletion(UObject* Object, const TCHAR* Message, bool bExpectedIsReferencedValue, bool bExpectedIsReferencedByUndoValue)
	{
		TestGatherObjectReferencersForDeletion(Object, Message, bExpectedIsReferencedValue, Message, bExpectedIsReferencedByUndoValue);
	}

	enum class EReferenceType
	{
		Weak,
		Strong
	};

	enum class EReferenceChainType
	{
		Direct,
		Indirect
	};

	const TCHAR* LexToString(EReferenceType InReferenceType)
	{
		switch (InReferenceType)
		{
		case EReferenceType::Weak:
			return TEXT("Weak");
		case EReferenceType::Strong:
			return TEXT("Strong");
		default:
			checkNoEntry();
			return TEXT("Unknown");
		}
	}

	const TCHAR* LexToString(EReferenceChainType InReferenceChainType)
	{
		switch (InReferenceChainType)
		{
		case EReferenceChainType::Direct:
			return TEXT("Direct");
		case EReferenceChainType::Indirect:
			return TEXT("Indirect");
		default:
			checkNoEntry();
			return TEXT("Unknown");
		}
	}

	void SetObjectToolsTestObjectReference(UObjectToolsTestObject* InReferencer, UObject* InReferencee, EReferenceType InRerenceType)
	{
		switch (InRerenceType)
		{
			case EReferenceType::Weak:
				InReferencer->WeakReference = InReferencee;
				break;
			case EReferenceType::Strong:
				InReferencer->StrongReference = InReferencee;
				break;
			default:
				checkNoEntry();
				break;
		}
	}

	bool GetExpectedResultFromReferenceType(EReferenceType InRerenceType)
	{
		switch (InRerenceType)
		{
		case EReferenceType::Weak:
			return false;	// Weak reference are expected to not return a valid referencer
		case EReferenceType::Strong:
			return true;    // Strong reference are expected to return a valid referencer
		default:
			checkNoEntry();
			return false;
		}
	}

	bool GetExpectedTransactorResultFromReferenceType(EReferenceType InRerenceType)
	{
		switch (InRerenceType)
		{
		case EReferenceType::Weak:
			return true;	// The current behavior of the transactor is to convert weak reference to strong ones while they are in the undo buffer. This can be made false when the transactor behavior is fixed in the future.
		case EReferenceType::Strong:
			return true;    // Strong reference are expected to return a valid referencer
		default:
			checkNoEntry();
			return false;
		}
	}

	// Same boilerplate code that can be used with different types of references
	void TestWithTransactor(UPackage* TempPackage, UObjectToolsTestObject* InReferencer, UObject* InReferencee, EReferenceChainType InReferenceChainType, EReferenceType InReferenceType)
	{
		const bool bExpectedResult = GetExpectedResultFromReferenceType(InReferenceType);
		const TCHAR* ExpectedAction = bExpectedResult ? TEXT("detect") : TEXT("ignore");
		const bool bTransactorExpectedResult = GetExpectedTransactorResultFromReferenceType(InReferenceType);
		const TCHAR* ExpectedTransactorAction = bTransactorExpectedResult ? TEXT("detect") : TEXT("ignore");
		const FString InReferenceTypeName = FString(LexToString(InReferenceType)).ToLower();
		const FString InReferenceChainTypeName = FString(LexToString(InReferenceChainType)).ToLower();
		
		// Not strictly necessary, just a precaution in case some other test forgot to clear the undo buffer
		ResetUndoBuffer();

		// The property has not been set yet, we expect no referencer to be returned
		TestGatherObjectReferencersForDeletion(TempPackage, TEXT("GatherObjectReferencersForDeletion shouldn't detect any reference on any objects inside TempPackage"), false, false);

		// Set our reference
		SetObjectToolsTestObjectReference(InReferencer, InReferencee, InReferenceType);
		
		// Test the basic case with our reference now set
		TestGatherObjectReferencersForDeletion(TempPackage, *FString::Printf(TEXT("GatherObjectReferencersForDeletion should %s %s %s references on objects inside TempPackage"), ExpectedAction, *InReferenceChainTypeName, *InReferenceTypeName), bExpectedResult, false);

		// Set the reference to null in a transaction so that the transactor now holds onto it
		{
			FScopedTransaction Transaction(FText::FromString("ObjectTools testing."));
			InReferencer->PreEditChange(nullptr);
			SetObjectToolsTestObjectReference(InReferencer, nullptr, InReferenceType);
			InReferencer->PostEditChange();
		}

		// Validate that the transactor works as expected otherwise the test would be broken
		check(GEditor->Trans->IsObjectInTransactionBuffer(InReferencer));

		// The reference has been set to nullptr, only the transactor should now have a reference
		TestGatherObjectReferencersForDeletion(
			TempPackage, 
			*FString::Printf(TEXT("GatherObjectReferencersForDeletion shouldn't detect non-transactor %s %s references at this point"), *InReferenceChainTypeName, *InReferenceTypeName), false, 
			*FString::Printf(TEXT("GatherObjectReferencersForDeletion should %s %s %s references from the transactor"), ExpectedTransactorAction , *InReferenceChainTypeName, *InReferenceTypeName), bTransactorExpectedResult
		);

		// Restore the reference so that both the transactor and normal object have valid references
		SetObjectToolsTestObjectReference(InReferencer, InReferencee, InReferenceType);

		// Both the transactor and the object should now have a reference reported
		TestGatherObjectReferencersForDeletion(TempPackage, 
			*FString::Printf(TEXT("GatherObjectReferencersForDeletion should %s %s %s references on any objects inside TempPackage"), ExpectedAction, *InReferenceChainTypeName, *InReferenceTypeName), bExpectedResult, 
			*FString::Printf(TEXT("GatherObjectReferencersForDeletion should %s %s %s references from the transactor"), ExpectedTransactorAction, *InReferenceChainTypeName, *InReferenceTypeName), bTransactorExpectedResult);

		// This should clear the undo reference
		ResetUndoBuffer();

		// Test that the transactor is not considered a referencer anymore
		TestGatherObjectReferencersForDeletion(TempPackage, *FString::Printf(TEXT("GatherObjectReferencersForDeletion should %s %s %s references on objects inside TempPackage"), ExpectedAction, *InReferenceChainTypeName, *InReferenceTypeName), bExpectedResult, false);

		// Set the reference to null so that we exit the test in the same state we came in
		SetObjectToolsTestObjectReference(InReferencer, nullptr, InReferenceType);

		// Last check to make sure there is no more referencer left
		TestGatherObjectReferencersForDeletion(TempPackage, TEXT("GatherObjectReferencersForDeletion shouldn't detect any reference on any objects inside TempPackage"), false, false);
	}
};

/**
* Automation test for validating GatherObjectReferencersForDeletion functionality
*/
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(
	FObjectToolsTests_GatherObjectReferencersForDeletion, 
	FObjectToolsTests_GatherObjectReferencersForDeletionTestBase, 
	"Editor.ObjectTools.GatherObjectReferencersForDeletion", 
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

bool FObjectToolsTests_GatherObjectReferencersForDeletion::RunTest(const FString& )
{
	UPackage* TempPackage = NewObject<UPackage>(nullptr, TEXT("/Engine/Editor/ObjectToolsTests/Transient"), RF_Transient);

	UObjectToolsTestObject* ObjectInPackage = NewObject<UObjectToolsTestObject>(TempPackage, NAME_None, RF_Transactional);

	//Make sure we do not use the legacy referencers for deletion
	static IConsoleVariable* CVarUseLegacyGetReferencersForDeletion = IConsoleManager::Get().FindConsoleVariable(TEXT("Editor.UseLegacyGetReferencersForDeletion"));
	check(CVarUseLegacyGetReferencersForDeletion);
	bool PreviousCVarUseLegacyGetReferencersForDeletionValue = CVarUseLegacyGetReferencersForDeletion->GetBool();
	CVarUseLegacyGetReferencersForDeletion->Set(0);
	//Put back the previous value when the test is done
	ON_SCOPE_EXIT
	{
		if (PreviousCVarUseLegacyGetReferencersForDeletionValue)
		{
			CVarUseLegacyGetReferencersForDeletion->Set(1);
		}
	};

	// Test direct references to ObjectInPackage
	{
		UObjectToolsTestObject* DirectRootReferencer = NewObject<UObjectToolsTestObject>(GetTransientPackage(), NAME_None, RF_Transactional);
		DirectRootReferencer->AddToRoot();

		TestWithTransactor(TempPackage, DirectRootReferencer, ObjectInPackage, EReferenceChainType::Direct, EReferenceType::Weak);
		TestWithTransactor(TempPackage, DirectRootReferencer, ObjectInPackage, EReferenceChainType::Direct, EReferenceType::Strong);

		DirectRootReferencer->RemoveFromRoot();
	}

	// Test indirect references to ObjectInPackage
	{
		UObjectToolsTestObject* Referencer = NewObject<UObjectToolsTestObject>(GetTransientPackage(), NAME_None, RF_Transactional);

		// This object itself is not rooted, so it's reference shouldn't matter
		Referencer->StrongReference = ObjectInPackage;

		UObjectToolsTestObject* IndirectRootReferencer = NewObject<UObjectToolsTestObject>(GetTransientPackage(), NAME_None, RF_Transactional);
		IndirectRootReferencer->AddToRoot();

		TestWithTransactor(TempPackage, IndirectRootReferencer, Referencer, EReferenceChainType::Indirect, EReferenceType::Weak);
		TestWithTransactor(TempPackage, IndirectRootReferencer, Referencer, EReferenceChainType::Indirect, EReferenceType::Strong);

		IndirectRootReferencer->RemoveFromRoot();
	}

	// Test when the transaction buffer has a direct reference to one of the objects we're trying to destroy
	{
		UObjectToolsTestObject* DummyObject = NewObject<UObjectToolsTestObject>(GetTransientPackage(), NAME_None, RF_Transactional);

		TestGatherObjectReferencersForDeletion(TempPackage, TEXT("GatherObjectReferencersForDeletion shouldn't detect any reference on any objects inside TempPackage"), false, false);

		{
			FScopedTransaction Transaction(FText::FromString("ObjectTools testing."));
			ObjectInPackage->PreEditChange(nullptr);
			ObjectInPackage->StrongReference = DummyObject;
			ObjectInPackage->PostEditChange();
		}

		TestGatherObjectReferencersForDeletion(
			TempPackage,
			TEXT("GatherObjectReferencersForDeletion shouldn't detect non-transactor references at this point"), false,
			TEXT("GatherObjectReferencersForDeletion should detect a transactor reference"), true
		);

		// Restore the property as it was before the test in case we add more test in the future
		ObjectInPackage->StrongReference = nullptr;

		// This should clear the undo reference
		ResetUndoBuffer();

		// Make sure we're back to initial state
		TestGatherObjectReferencersForDeletion(TempPackage, TEXT("GatherObjectReferencersForDeletion shouldn't detect any reference on any objects inside TempPackage"), false, false);
	}

	// Test object inside the package with RF_Standalone flag
	{
		UObjectToolsTestObject* StandaloneObject = NewObject<UObjectToolsTestObject>(TempPackage, NAME_None, RF_Transactional | RF_Standalone);

		TestGatherObjectReferencersForDeletion(TempPackage, TEXT("GatherObjectReferencersForDeletion should detect internal reference inside TempPackage"), true, false);

		StandaloneObject->ClearFlags(RF_Standalone);

		TestGatherObjectReferencersForDeletion(TempPackage, TEXT("GatherObjectReferencersForDeletion shouldn't detect any reference on any objects inside TempPackage"), false, false);
	}

	// Test object inside the package still pinned by the loader once its load is complete
	{
		UObjectToolsTestObject* PinnedObject = NewObject<UObjectToolsTestObject>(TempPackage, NAME_None, RF_Transactional);
		PinnedObject->SetInternalFlags(EInternalObjectFlags::LoaderImport);
		ON_SCOPE_EXIT
		{
			PinnedObject->AtomicallyClearInternalFlags(EInternalObjectFlags::LoaderImport);
		};

		TestGatherObjectReferencersForDeletion(TempPackage, TEXT("GatherObjectReferencersForDeletion shouldn't detect a LoaderImport pin as an internal reference inside TempPackage"), false, false);
	}

	return true;
}

/**
* Automation test for validating ForceDeleteObjects functionality
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectToolsTests_ForceDeleteObjects,
	"Editor.ObjectTools.ForceDeleteObjects",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

bool FObjectToolsTests_ForceDeleteObjects::RunTest(const FString&)
{
	// Simple test for now to repro an existing issue highlighting standalone usage on assets.
	// If we try to delete a group of objects having reference between each other with some of them
	// being stand-alone, the function doing the delete should ignore standalone referencers if 
	// the referencers are also part of the group of objects being deleted.

	UPackage* TempPackageA = NewObject<UPackage>(nullptr, TEXT("/Engine/Editor/ObjectToolsTests/Transient"), RF_Transient);
	UPackage* TempPackageB = NewObject<UPackage>(nullptr, TEXT("/Engine/Editor/ObjectToolsTests/Transient"), RF_Transient);

	UObjectToolsTestObject* ObjectInPackageA = NewObject<UObjectToolsTestObject>(TempPackageA, NAME_None, RF_Transactional | RF_Standalone);
	UObjectToolsTestObject* ObjectInPackageB = NewObject<UObjectToolsTestObject>(TempPackageB, NAME_None, RF_Transactional | RF_Standalone);

	ObjectInPackageA->StrongReference = ObjectInPackageB;
	ObjectInPackageB->StrongReference = ObjectInPackageA;

	TestEqual(
		TEXT("ForceDeleteObjects should be able to force delete both objects without warnings or errors"), 
		ObjectTools::ForceDeleteObjects({ ObjectInPackageA, ObjectInPackageB }),
		2
	);

	return true;
}

/**
* Automation test for validating that ForceDeleteObjects deletes the package file of an asset loaded since the last GC.
* The loader keeps such packages pinned until it lazily releases them, which must not prevent the deletion.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectToolsTests_ForceDeleteRecentlyLoadedAsset,
	"Editor.ObjectTools.ForceDeleteRecentlyLoadedAsset",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

bool FObjectToolsTests_ForceDeleteRecentlyLoadedAsset::RunTest(const FString&)
{
	// The legacy referencers gathering never counted the loader pin as a reference
	static IConsoleVariable* CVarUseLegacyGetReferencersForDeletion = IConsoleManager::Get().FindConsoleVariable(TEXT("Editor.UseLegacyGetReferencersForDeletion"));
	check(CVarUseLegacyGetReferencersForDeletion);
	if (CVarUseLegacyGetReferencersForDeletion->GetBool())
	{
		AddInfo(TEXT("Editor.UseLegacyGetReferencersForDeletion is enabled, the referencers gathering being tested is not used"));
		return true;
	}

	// Save the asset under a mount point unique to the test, then unload it so that it has to come back through the loader
	const FString RootPath = FString::Printf(TEXT("/ObjectToolsTests%s/"), *FGuid::NewGuid().ToString());
	const FString ContentPath = FPaths::ConvertRelativePathToFull(FPaths::AutomationTransientDir() / RootPath.Mid(1));
	FPackageName::RegisterMountPoint(RootPath, ContentPath);
	ON_SCOPE_EXIT
	{
		FPackageName::UnRegisterMountPoint(RootPath, ContentPath);
		IFileManager::Get().DeleteDirectory(*ContentPath, /*RequireExists*/ false, /*Tree*/ true);
	};

	const TCHAR* AssetName = TEXT("RecentlyLoadedAsset");
	const FString PackageName = RootPath + AssetName;
	const FString PackageFilename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());

	const auto UnloadPackage = [](UPackage* Package)
	{
		UPackageTools::FUnloadPackageParams UnloadParams({ Package });
		UnloadParams.bUnloadDirtyPackages = true;
		UnloadParams.bResetTransBuffer = false;
		UPackageTools::UnloadPackages(UnloadParams);
	};

	{
		UPackage* Package = CreatePackage(*PackageName);
		UObjectToolsTestObject* Asset = NewObject<UObjectToolsTestObject>(Package, AssetName, RF_Public | RF_Standalone);

		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		const bool bIsSaved = UPackage::SavePackage(Package, Asset, *PackageFilename, SaveArgs);
		UnloadPackage(Package);
		if (!TestTrue(TEXT("The test asset should be saved"), bIsSaved) ||
			!TestNull(TEXT("The test package should be unloaded"), FindPackage(nullptr, *PackageName)))
		{
			return false;
		}
	}

	UPackage* LoadedPackage = LoadPackage(nullptr, *PackageName, LOAD_None);
	UObjectToolsTestObject* LoadedAsset = LoadedPackage ? FindObject<UObjectToolsTestObject>(LoadedPackage, AssetName) : nullptr;
	if (!TestNotNull(TEXT("The test asset should be loaded"), LoadedAsset))
	{
		return false;
	}

	// The loader may already have released the package, e.g. from the async loading thread
	if (!LoadedAsset->HasAnyInternalFlags(EInternalObjectFlags::LoaderImport))
	{
		AddInfo(TEXT("The loader released the test package before the deletion, a pinned package is not being exercised"));
		UnloadPackage(LoadedPackage);
		return true;
	}

	TestEqual(TEXT("ForceDeleteObjects should delete the test asset"), ObjectTools::ForceDeleteObjects({ LoadedAsset }, /*ShowConfirmation*/ false), 1);
	TestFalse(TEXT("ForceDeleteObjects should delete the package file of an asset loaded since the last GC"), IFileManager::Get().FileExists(*PackageFilename));

	return true;
}

namespace UE::Editor::ObjectToolsTests::Private
{
	struct FTestObjectReferenceHolder : public FGCObject
	{
		TObjectPtr<UObject> Object;

		virtual void AddReferencedObjects(FReferenceCollector& Collector) override
		{
			Collector.AddReferencedObject(Object);
		}

		virtual FString GetReferencerName() const override
		{
			return TEXT("FTestObjectReferenceHolder");
		}
	};

	struct FAssetWithSubobject
	{
		UObjectToolsTestObject* Asset = nullptr;
		UObjectToolsTestObject* Subobject = nullptr;
	};

	FAssetWithSubobject CreateAssetWithSubobject()
	{
		const FName PackageName = MakeUniqueObjectName(nullptr, UPackage::StaticClass(), TEXT("/Engine/Editor/ObjectToolsTests/ForceDeleteObjects"));
		UPackage* const Package = NewObject<UPackage>(nullptr, PackageName, RF_Transient);

		FAssetWithSubobject Result;
		Result.Asset = NewObject<UObjectToolsTestObject>(Package, NAME_None, RF_Transactional | RF_Standalone);
		Result.Subobject = NewObject<UObjectToolsTestObject>(Result.Asset);
		Result.Asset->StrongReference = Result.Subobject;
		return Result;
	}

	constexpr bool bShowDeleteConfirmation = false;
	constexpr int32 ExpectedNumDeletedObjects = 1;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectToolsTests_ForceDeleteExternalReferences_SubobjectReferencedByObject,
	"Editor.ObjectTools.ForceDeleteExternalReferences.SubobjectReferencedByObject",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

bool FObjectToolsTests_ForceDeleteExternalReferences_SubobjectReferencedByObject::RunTest(const FString&)
{
	using namespace UE::Editor::ObjectToolsTests::Private;

	const FAssetWithSubobject AssetWithSubobject = CreateAssetWithSubobject();
	const TWeakObjectPtr<UObjectToolsTestObject> WeakAsset = AssetWithSubobject.Asset;

	UObjectToolsTestObject* const Referencer = NewObject<UObjectToolsTestObject>(GetTransientPackage());
	Referencer->AddToRoot();
	ON_SCOPE_EXIT
	{
		Referencer->RemoveFromRoot();
	};
	Referencer->StrongReference = AssetWithSubobject.Subobject;

	TestEqual(
		TEXT("ForceDeleteObjects should delete an asset whose subobject is referenced by an object in another package"),
		ObjectTools::ForceDeleteObjects({ AssetWithSubobject.Asset }, bShowDeleteConfirmation),
		ExpectedNumDeletedObjects);
	TestFalse(TEXT("The deleted asset should be gone"), WeakAsset.IsValid());
	TestTrue(TEXT("The referencer should survive the delete"), IsValid(Referencer));
	TestNull(TEXT("The referencer's reference to the subobject should be nulled"), Referencer->StrongReference.Get());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectToolsTests_ForceDeleteExternalReferences_SubobjectReferencedByGCObject,
	"Editor.ObjectTools.ForceDeleteExternalReferences.SubobjectReferencedByGCObject",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

bool FObjectToolsTests_ForceDeleteExternalReferences_SubobjectReferencedByGCObject::RunTest(const FString&)
{
	using namespace UE::Editor::ObjectToolsTests::Private;

	const FAssetWithSubobject AssetWithSubobject = CreateAssetWithSubobject();

	FTestObjectReferenceHolder ReferenceHolder;
	ReferenceHolder.Object = AssetWithSubobject.Subobject;

	TestEqual(
		TEXT("ForceDeleteObjects should delete an asset whose subobject is referenced by an FGCObject"),
		ObjectTools::ForceDeleteObjects({ AssetWithSubobject.Asset }, bShowDeleteConfirmation),
		ExpectedNumDeletedObjects);
	TestNull(TEXT("The FGCObject reference to the subobject should be nulled"), ReferenceHolder.Object.Get());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectToolsTests_ForceDeleteExternalReferences_AssetReferencedByGCObject,
	"Editor.ObjectTools.ForceDeleteExternalReferences.AssetReferencedByGCObject",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

bool FObjectToolsTests_ForceDeleteExternalReferences_AssetReferencedByGCObject::RunTest(const FString&)
{
	using namespace UE::Editor::ObjectToolsTests::Private;

	const FAssetWithSubobject AssetWithSubobject = CreateAssetWithSubobject();

	FTestObjectReferenceHolder ReferenceHolder;
	ReferenceHolder.Object = AssetWithSubobject.Asset;

	TestEqual(
		TEXT("ForceDeleteObjects should delete an asset referenced by an FGCObject"),
		ObjectTools::ForceDeleteObjects({ AssetWithSubobject.Asset }, bShowDeleteConfirmation),
		ExpectedNumDeletedObjects);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectToolsTests_ForceDeleteExternalReferences_NoExternalReference,
	"Editor.ObjectTools.ForceDeleteExternalReferences.NoExternalReference",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

bool FObjectToolsTests_ForceDeleteExternalReferences_NoExternalReference::RunTest(const FString&)
{
	using namespace UE::Editor::ObjectToolsTests::Private;

	const FAssetWithSubobject AssetWithSubobject = CreateAssetWithSubobject();

	TestEqual(
		TEXT("ForceDeleteObjects should delete an unreferenced asset"),
		ObjectTools::ForceDeleteObjects({ AssetWithSubobject.Asset }, bShowDeleteConfirmation),
		ExpectedNumDeletedObjects);

	return true;
}

namespace UE::Editor::ObjectToolsTests::Private
{
	// Records the OnAssetsCanDelete queries made while it is alive
	struct FCanDeleteQueryRecorder
	{
		int32 NumQueries = 0;
		int32 NumObjectsQueried = 0;

		// When bInRejectBatches is set, queries for more than one object are rejected starting from the InRejectFromQuery-th query
		explicit FCanDeleteQueryRecorder(bool bInRejectBatches = false, int32 InRejectFromQuery = 1)
		{
			Handle = FEditorDelegates::OnAssetsCanDelete.AddLambda([this, bInRejectBatches, InRejectFromQuery](const TArray<UObject*>& Objects, FCanDeleteAssetResult& Result)
			{
				++NumQueries;
				NumObjectsQueried += Objects.Num();
				if (bInRejectBatches && NumQueries >= InRejectFromQuery && Objects.Num() > 1)
				{
					Result.Set(false);
				}
			});
		}

		~FCanDeleteQueryRecorder()
		{
			FEditorDelegates::OnAssetsCanDelete.Remove(Handle);
		}

	private:
		FDelegateHandle Handle;
	};

	TArray<UObject*> CreateAssets(int32 Num, TArray<TWeakObjectPtr<UObject>>* OutWeakAssets = nullptr)
	{
		TArray<UObject*> Assets;
		for (int32 Index = 0; Index < Num; ++Index)
		{
			UObject* const Asset = CreateAssetWithSubobject().Asset;
			Assets.Add(Asset);
			if (OutWeakAssets)
			{
				OutWeakAssets->Add(Asset);
			}
		}
		return Assets;
	}

	bool AnyValid(const TArray<TWeakObjectPtr<UObject>>& WeakObjects)
	{
		return WeakObjects.ContainsByPredicate([](const TWeakObjectPtr<UObject>& WeakObject) { return WeakObject.IsValid(); });
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectToolsTests_ForceDeleteObjects_Batch,
	"Editor.ObjectTools.BatchedDelete.ForceDeleteObjects.Unreferenced",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

bool FObjectToolsTests_ForceDeleteObjects_Batch::RunTest(const FString&)
{
	using namespace UE::Editor::ObjectToolsTests::Private;

	constexpr int32 NumAssets = 20;
	TArray<TWeakObjectPtr<UObject>> WeakAssets;
	const TArray<UObject*> Assets = CreateAssets(NumAssets, &WeakAssets);

	FCanDeleteQueryRecorder Recorder;
	TestEqual(TEXT("ForceDeleteObjects should delete all of the unreferenced assets"), ObjectTools::ForceDeleteObjects(Assets, bShowDeleteConfirmation), NumAssets);
	TestFalse(TEXT("The deleted assets should be gone"), AnyValid(WeakAssets));
	TestEqual(TEXT("ForceDeleteObjects should ask OnAssetsCanDelete for the whole batch before and again just before deleting, not for each object"), Recorder.NumQueries, 2);
	TestEqual(TEXT("Each OnAssetsCanDelete query should cover every asset"), Recorder.NumObjectsQueried, 2 * NumAssets);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectToolsTests_ForceDeleteObjects_BatchRevalidationRejected,
	"Editor.ObjectTools.BatchedDelete.ForceDeleteObjects.RevalidationRejected",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

bool FObjectToolsTests_ForceDeleteObjects_BatchRevalidationRejected::RunTest(const FString&)
{
	using namespace UE::Editor::ObjectToolsTests::Private;

	constexpr int32 NumAssets = 5;
	TArray<TWeakObjectPtr<UObject>> WeakAssets;
	const TArray<UObject*> Assets = CreateAssets(NumAssets, &WeakAssets);

	// The first batch query is accepted and the second, made just before deleting, is rejected, so each asset has to be queried on its own
	FCanDeleteQueryRecorder Recorder(/*bInRejectBatches=*/true, /*InRejectFromQuery=*/2);
	TestEqual(TEXT("ForceDeleteObjects should still delete the assets that can be deleted"), ObjectTools::ForceDeleteObjects(Assets, bShowDeleteConfirmation), NumAssets);
	TestFalse(TEXT("The deleted assets should be gone"), AnyValid(WeakAssets));
	TestEqual(TEXT("ForceDeleteObjects should query each asset on its own after the second batch query is rejected"), Recorder.NumQueries, 2 + NumAssets);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectToolsTests_GatherObjectReferencersForDeletion_Batch,
	"Editor.ObjectTools.BatchedDelete.GatherObjectReferencersForDeletion",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

bool FObjectToolsTests_GatherObjectReferencersForDeletion_Batch::RunTest(const FString&)
{
	using namespace UE::Editor::ObjectToolsTests::Private;

	// Only the asset that is referenced from outside of the batch is reported as referenced
	const TArray<UObject*> Assets = CreateAssets(5);

	UObjectToolsTestObject* const Referencer = NewObject<UObjectToolsTestObject>(GetTransientPackage());
	Referencer->AddToRoot();
	ON_SCOPE_EXIT
	{
		Referencer->RemoveFromRoot();
	};
	Referencer->StrongReference = Assets[3];

	TArray<ObjectTools::FObjectDeletionReferencers> Referencers;
	ObjectTools::GatherObjectReferencersForDeletion(Assets, Referencers);

	if (TestEqual(TEXT("There should be a result for each asset"), Referencers.Num(), Assets.Num()))
	{
		for (int32 Index = 0; Index < Assets.Num(); ++Index)
		{
			TestEqual(*FString::Printf(TEXT("Only the asset with an external referencer should be referenced (asset %d)"), Index), Referencers[Index].bIsReferenced, Index == 3);
		}

		const bool bFoundReferencer = Referencers[3].MemoryReferences.ExternalReferences.ContainsByPredicate([Referencer](const FReferencerInformation& Info) { return Info.Referencer == Referencer; });
		TestTrue(TEXT("The external referencer should be reported for the referenced asset"), bFoundReferencer);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectToolsTests_ForceDeleteObjects_BatchWithExternalReferencer,
	"Editor.ObjectTools.BatchedDelete.ForceDeleteObjects.ExternalReferencer",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

bool FObjectToolsTests_ForceDeleteObjects_BatchWithExternalReferencer::RunTest(const FString&)
{
	using namespace UE::Editor::ObjectToolsTests::Private;

	// One asset of the batch is referenced from outside of it, it still has to be found among the unreferenced ones
	TArray<TWeakObjectPtr<UObject>> WeakAssets;
	const TArray<UObject*> Assets = CreateAssets(5, &WeakAssets);

	UObjectToolsTestObject* const Referencer = NewObject<UObjectToolsTestObject>(GetTransientPackage());
	Referencer->AddToRoot();
	ON_SCOPE_EXIT
	{
		Referencer->RemoveFromRoot();
	};
	Referencer->StrongReference = Assets[3];

	TestEqual(TEXT("ForceDeleteObjects should delete every asset of the batch"), ObjectTools::ForceDeleteObjects(Assets, bShowDeleteConfirmation), Assets.Num());
	TestFalse(TEXT("The deleted assets should be gone"), AnyValid(WeakAssets));
	TestTrue(TEXT("The referencer should survive the delete"), IsValid(Referencer));
	TestNull(TEXT("The referencer's reference to the deleted asset should be nulled"), Referencer->StrongReference.Get());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectToolsTests_ForceDeleteObjects_BatchReferencedByUndo,
	"Editor.ObjectTools.BatchedDelete.ForceDeleteObjects.ReferencedByUndo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

bool FObjectToolsTests_ForceDeleteObjects_BatchReferencedByUndo::RunTest(const FString&)
{
	using namespace UE::Editor::ObjectToolsTests::Private;

	const FText ResetReason = FText::FromString("Discard undo history during ObjectTools testing.");
	GEditor->Trans->Reset(ResetReason);

	TArray<TWeakObjectPtr<UObject>> WeakAssets;
	const TArray<UObject*> Assets = CreateAssets(5, &WeakAssets);

	// The only reference left to the asset is the one in the undo buffer
	UObjectToolsTestObject* const Referencer = NewObject<UObjectToolsTestObject>(GetTransientPackage(), NAME_None, RF_Transactional);
	Referencer->StrongReference = Assets[2];
	{
		FScopedTransaction Transaction(FText::FromString("ObjectTools testing."));
		Referencer->PreEditChange(nullptr);
		Referencer->StrongReference = nullptr;
		Referencer->PostEditChange();
	}
	check(GEditor->Trans->IsObjectInTransactionBuffer(Referencer));
	bool bIsReferenced = false;
	bool bIsReferencedByUndo = false;
	ObjectTools::GatherObjectReferencersForDeletion(Assets[2], bIsReferenced, bIsReferencedByUndo);
	check(!bIsReferenced && bIsReferencedByUndo);

	TestEqual(TEXT("ForceDeleteObjects should delete every asset of the batch when the undo buffer is the only referencer"), ObjectTools::ForceDeleteObjects(Assets, bShowDeleteConfirmation), Assets.Num());
	TestFalse(TEXT("The deleted assets should be gone"), AnyValid(WeakAssets));
	TestNull(TEXT("The referencer should not keep a reference to the deleted asset"), Referencer->StrongReference.Get());

	GEditor->Trans->Reset(ResetReason);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectToolsTests_DeleteObjectsUnchecked_Batch,
	"Editor.ObjectTools.BatchedDelete.DeleteObjectsUnchecked.Accepted",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

bool FObjectToolsTests_DeleteObjectsUnchecked_Batch::RunTest(const FString&)
{
	using namespace UE::Editor::ObjectToolsTests::Private;

	constexpr int32 NumAssets = 10;
	TArray<TWeakObjectPtr<UObject>> WeakAssets;
	const TArray<UObject*> Assets = CreateAssets(NumAssets, &WeakAssets);

	FCanDeleteQueryRecorder Recorder;
	TestEqual(TEXT("DeleteObjectsUnchecked should delete all of the assets"), ObjectTools::DeleteObjectsUnchecked(Assets), NumAssets);
	TestEqual(TEXT("DeleteObjectsUnchecked should ask OnAssetsCanDelete once for the whole batch, not again for each object"), Recorder.NumQueries, 1);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectToolsTests_DeleteObjectsUnchecked_RejectedBatch,
	"Editor.ObjectTools.BatchedDelete.DeleteObjectsUnchecked.RejectedBatch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

bool FObjectToolsTests_DeleteObjectsUnchecked_RejectedBatch::RunTest(const FString&)
{
	using namespace UE::Editor::ObjectToolsTests::Private;

	// When the batch is rejected each object is asked about on its own, so objects that can be deleted still are
	constexpr int32 NumAssets = 4;
	TArray<TWeakObjectPtr<UObject>> WeakAssets;
	const TArray<UObject*> Assets = CreateAssets(NumAssets, &WeakAssets);

	constexpr bool bRejectBatches = true;
	FCanDeleteQueryRecorder Recorder(bRejectBatches);
	TestEqual(TEXT("DeleteObjectsUnchecked should still delete the objects that are individually allowed to be deleted"), ObjectTools::DeleteObjectsUnchecked(Assets), NumAssets);
	TestFalse(TEXT("The deleted assets should be gone"), AnyValid(WeakAssets));
	TestEqual(TEXT("DeleteObjectsUnchecked should ask about the batch, then about each object"), Recorder.NumQueries, 1 + NumAssets);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FObjectToolsTests_DeleteEmptyFolderFromDisk,
	"Editor.ObjectTools.DeleteEmptyFolderFromDisk",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

bool FObjectToolsTests_DeleteEmptyFolderFromDisk::RunTest(const FString&)
{
	// A transient mount keeps the test's files out of the project's content
	const FString MountRoot = TEXT("/ObjectToolsTests/");
	const FString MountOnDisk = FPaths::AutomationTransientDir() / FString::Printf(TEXT("ObjectToolsTests_%s/"), *FGuid::NewGuid().ToString());
	IFileManager& FileManager = IFileManager::Get();
	FPackageName::RegisterMountPoint(MountRoot, MountOnDisk);
	ON_SCOPE_EXIT
	{
		FPackageName::UnRegisterMountPoint(MountRoot, MountOnDisk);
		FileManager.DeleteDirectory(*MountOnDisk, /** RequireExists */false, /** Tree */true);
	};

	const FString FolderPath = MountRoot + TEXT("Folder");
	FString FolderOnDisk;
	if (!TestTrue(TEXT("The folder should map to a directory on disk"), FPackageName::TryConvertLongPackageNameToFilename(FolderPath, FolderOnDisk)))
	{
		return false;
	}

	const FString FilePath = FolderOnDisk / TEXT("Subfolder/Notes.txt");
	if (!TestTrue(TEXT("The file that isn't an asset should be written"), FFileHelper::SaveStringToFile(TEXT("Not an asset"), *FilePath)))
	{
		return false;
	}

	TestFalse(TEXT("DeleteEmptyFolderFromDisk should not delete a folder holding a file that isn't an asset"), ObjectTools::DeleteEmptyFolderFromDisk(FolderPath));

	ObjectTools::FDeleteItemsParameters Parameters;
	Parameters.FoldersToDelete = { FolderPath };
	Parameters.bShowConfirmation = false;
	TestEqual(TEXT("DeleteItems should not delete a folder holding a file that isn't an asset"), ObjectTools::DeleteItems(Parameters).FoldersDeleted, 0);
	TestTrue(TEXT("The file should still be on disk"), FileManager.FileExists(*FilePath));

	FileManager.Delete(*FilePath);
	TestEqual(TEXT("DeleteItems should delete a folder holding only empty subfolders"), ObjectTools::DeleteItems(Parameters).FoldersDeleted, 1);
	TestFalse(TEXT("The folder should be gone from disk"), FileManager.DirectoryExists(*FolderOnDisk));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FReferencerFinderTests_GetReferencersByReferencee,
	"Editor.ObjectTools.ReferencerFinder.GetReferencersByReferencee",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

bool FReferencerFinderTests_GetReferencersByReferencee::RunTest(const FString&)
{
	const auto NewTestObject = [](UObject* Outer = GetTransientPackage())
	{
		return NewObject<UObjectToolsTestObject>(Outer);
	};

	UObjectToolsTestObject* const ReferencedByTwo = NewTestObject();
	UObjectToolsTestObject* const ReferencedByOne = NewTestObject();
	UObjectToolsTestObject* const ReferencedWeakly = NewTestObject();
	UObjectToolsTestObject* const Unreferenced = NewTestObject();

	UObjectToolsTestObject* const ReferencerA = NewTestObject();
	UObjectToolsTestObject* const ReferencerB = NewTestObject();
	UObjectToolsTestObject* const ReferencerC = NewTestObject();
	UObjectToolsTestObject* const WeakReferencer = NewTestObject();
	ReferencerA->StrongReference = ReferencedByTwo;
	ReferencerB->StrongReference = ReferencedByTwo;
	ReferencerC->StrongReference = ReferencedByOne;
	WeakReferencer->WeakReference = ReferencedWeakly;

	const TArray<UObject*> Referencees = { ReferencedByTwo, ReferencedByOne, ReferencedWeakly, Unreferenced };
	const TMap<UObject*, TArray<UObject*>> Result = FReferencerFinder::GetReferencersByReferencee(Referencees, nullptr);

	const TArray<UObject*>* const ReferencersOfTwo = Result.Find(ReferencedByTwo);
	if (TestNotNull(TEXT("A referenced object should be in the result"), ReferencersOfTwo))
	{
		TestEqual(TEXT("An object referenced twice should have two referencers"), ReferencersOfTwo->Num(), 2);
		TestTrue(TEXT("The first referencer should be found"), ReferencersOfTwo->Contains(ReferencerA));
		TestTrue(TEXT("The second referencer should be found"), ReferencersOfTwo->Contains(ReferencerB));
	}

	const TArray<UObject*>* const ReferencersOfOne = Result.Find(ReferencedByOne);
	if (TestNotNull(TEXT("A second referenced object should be in the result"), ReferencersOfOne))
	{
		TestEqual(TEXT("The referencers should be reported for the object they reference only"), ReferencersOfOne->Num(), 1);
		TestTrue(TEXT("The referencer should be found"), ReferencersOfOne->Contains(ReferencerC));
	}

	TestFalse(TEXT("A weak reference should not be reported"), Result.Contains(ReferencedWeakly));
	TestFalse(TEXT("An unreferenced object should not be in the result"), Result.Contains(Unreferenced));

	TestTrue(TEXT("No referencees should give an empty result"), FReferencerFinder::GetReferencersByReferencee({}, nullptr).IsEmpty());

	// Objects in the referencees are not searched for references to the other referencees
	UObjectToolsTestObject* const ReferencerInReferencees = NewTestObject();
	ReferencerInReferencees->StrongReference = ReferencedByOne;
	const TMap<UObject*, TArray<UObject*>> ResultWithReferencerInReferencees = FReferencerFinder::GetReferencersByReferencee({ ReferencedByOne, ReferencerInReferencees }, nullptr);
	const TArray<UObject*>* const ReferencersWithReferencerInReferencees = ResultWithReferencerInReferencees.Find(ReferencedByOne);
	if (TestNotNull(TEXT("The referenced object should be in the result"), ReferencersWithReferencerInReferencees))
	{
		TestFalse(TEXT("An object that is one of the referencees should not be reported as a referencer"), ReferencersWithReferencerInReferencees->Contains(ReferencerInReferencees));
	}

	// Inner objects only referencing their outer
	UObjectToolsTestObject* const Inner = NewTestObject(ReferencedByOne);
	Inner->StrongReference = ReferencedByOne;
	const TMap<UObject*, TArray<UObject*>> ResultWithInner = FReferencerFinder::GetReferencersByReferencee({ ReferencedByOne }, nullptr);
	const TArray<UObject*>* const ReferencersWithInner = ResultWithInner.Find(ReferencedByOne);
	if (TestNotNull(TEXT("The referenced object should be in the result"), ReferencersWithInner))
	{
		TestTrue(TEXT("An inner object referencing its outer should be reported by default"), ReferencersWithInner->Contains(Inner));
	}
	const TMap<UObject*, TArray<UObject*>> ResultSkippingInner = FReferencerFinder::GetReferencersByReferencee({ ReferencedByOne }, nullptr, EReferencerFinderFlags::SkipInnerReferences);
	const TArray<UObject*>* const ReferencersSkippingInner = ResultSkippingInner.Find(ReferencedByOne);
	if (TestNotNull(TEXT("The referenced object should still be in the result"), ReferencersSkippingInner))
	{
		TestFalse(TEXT("An inner object referencing its outer should not be reported with SkipInnerReferences"), ReferencersSkippingInner->Contains(Inner));
	}

	// Objects to ignore
	const TSet<UObject*> ObjectsToIgnore = { ReferencerA };
	const TMap<UObject*, TArray<UObject*>> ResultWithIgnored = FReferencerFinder::GetReferencersByReferencee({ ReferencedByTwo }, &ObjectsToIgnore);
	const TArray<UObject*>* const ReferencersWithIgnored = ResultWithIgnored.Find(ReferencedByTwo);
	if (TestNotNull(TEXT("The referenced object should still be in the result with an ignored referencer"), ReferencersWithIgnored))
	{
		TestFalse(TEXT("An ignored object should not be reported as a referencer"), ReferencersWithIgnored->Contains(ReferencerA));
		TestTrue(TEXT("The other referencer should still be reported"), ReferencersWithIgnored->Contains(ReferencerB));
	}

	return true;
}
