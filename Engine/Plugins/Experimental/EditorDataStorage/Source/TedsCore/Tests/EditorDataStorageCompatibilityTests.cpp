// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_TESTS

#include "Async/Mutex.h"
#include "Async/UniqueLock.h"
#include "Containers/Set.h"
#include "DataStorage/Features.h"
#include "Elements/Columns/TypedElementCompatibilityColumns.h"
#include "Elements/Columns/TypedElementMiscColumns.h"
#include "Elements/Columns/TypedElementTypeInfoColumns.h"
#include "Elements/Framework/TypedElementQueryBuilder.h"
#include "Elements/Framework/TypedElementTestColumns.h"
#include "Elements/Interfaces/TypedElementDataStorageCompatibilityInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Misc/AutomationTest.h"
#include "TickableEditorObject.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"

namespace UE::Editor::DataStorage::Tests
{
	static void RequestModify(UObject* Object)
	{
		// Broadcast directly, since BroadcastOnObjectModified only reports an object once per frame.
		FCoreUObjectDelegates::OnObjectModified.Broadcast(Object);
	}

	static void RequestPreEdit(UObject* Object)
	{
		// Listeners dereference the active nodes, so the chain has to point at a real property like an editor edit would.
		FProperty* Property = FindFProperty<FProperty>(UTedsTestObject::StaticClass(), GET_MEMBER_NAME_CHECKED(UTedsTestObject, TestInt));
		FEditPropertyChain PropertyChain;
		PropertyChain.AddHead(Property);
		PropertyChain.SetActiveMemberPropertyNode(Property);
		PropertyChain.SetActivePropertyNode(Property);
		FCoreUObjectDelegates::OnPreObjectPropertyChanged.Broadcast(Object, PropertyChain);
	}

	static void RequestPostEdit(UObject* Object)
	{
		FPropertyChangedEvent Event(nullptr);
		FCoreUObjectDelegates::OnObjectPropertyChanged.Broadcast(Object, Event);
	}

	BEGIN_DEFINE_SPEC(EditorDataStorageCompatibilityFixture, "Editor.DataStorage.Compatibility",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
		ICoreProvider* TedsInterface = nullptr;
		ICompatibilityProvider* Compatibility = nullptr;
		TArray<TStrongObjectPtr<UObject>> CreatedObjects;
		FTestColumnInt ExternalObject;
		bool bExternalObjectRegistered = false;

		UObject* CreateObject()
		{
			UObject* Object = NewObject<UTedsTestObject>(GetTransientPackage());
			CreatedObjects.Emplace(Object);
			return Object;
		}

		RowHandle FindRow(const UObject* Object) const
		{
			return Compatibility->FindRowWithCompatibleObject(Object);
		}

		RowHandle RegisterImmediately(UObject* Object)
		{
			{
				FObjectCompatibilityImmediateScope Scope(*Compatibility);
				Compatibility->AddCompatibleObject(Object);
			}
			return FindRow(Object);
		}

		// The sync tag registration adds is removed, so a sync tag seen after a tick can only come from a sync request.
		UObject* CreateSyncReadyObject()
		{
			UObject* Object = CreateObject();
			TedsInterface->ChangeColumns(RegisterImmediately(Object)).Remove<FTypedElementSyncFromWorldTag>().Commit();
			return Object;
		}

		bool HasInteractiveTag(RowHandle Row) const
		{
			return TedsInterface->HasColumns<FTypedElementSyncFromWorldInteractiveTag>(Row);
		}

		bool CanTestSyncRequests()
		{
			const bool bUsesCommandBuffer = Compatibility->SupportsExtension(FName("CompatiblityUsesCommandBuffer"));
			if (bUsesCommandBuffer)
			{
				AddWarning(TEXT("TEDS.Feature.UseCommandBufferInCompat is enabled, so sync requests don't go through TickObjectSync."));
			}
			return !bUsesCommandBuffer;
		}

		// With the command buffer a registration waits in the command buffer, not in the list of pending registrations.
		bool CanTestPendingRegistration()
		{
			const bool bUsesCommandBuffer = Compatibility->SupportsExtension(FName("CompatiblityUsesCommandBuffer"));
			if (bUsesCommandBuffer)
			{
				AddWarning(TEXT("TEDS.Feature.UseCommandBufferInCompat is enabled, so registrations don't go through the list of pending registrations."));
			}
			return !bUsesCommandBuffer;
		}

		// The sync tag is removed again at the end of the frame, so it's collected by a processor that runs before that.
		TSet<RowHandle> TickAndCollectSyncedRows()
		{
			using namespace Queries;

			TSet<RowHandle> SyncedRows;
			UE::FMutex SyncedRowsMutex;
			const QueryHandle Query = TedsInterface->RegisterQuery(
				Select(
					TEXT("Compatibility test: collect rows with the sync tag"),
					FProcessor(EQueryTickPhase::DuringPhysics, TedsInterface->GetQueryTickGroupName(EQueryTickGroups::Update)),
					[&SyncedRows, &SyncedRowsMutex](IQueryContext& Context, const RowHandle* Rows)
					{
						UE::TUniqueLock Lock(SyncedRowsMutex);
						for (const RowHandle Row : TConstArrayView<RowHandle>(Rows, Context.GetRowCount()))
						{
							SyncedRows.Add(Row);
						}
					})
				.Where()
					.All<FTypedElementSyncFromWorldTag>()
				.Compile());

			FTickableEditorObject::TickObjects(-1.f);
			TedsInterface->UnregisterQuery(Query);
			return SyncedRows;
		}
	END_DEFINE_SPEC(EditorDataStorageCompatibilityFixture)

	void EditorDataStorageCompatibilityFixture::Define()
	{
		BeforeEach([this]()
		{
			TedsInterface = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
			Compatibility = GetMutableDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
			TestNotNull(TEXT("Test requires a valid TEDS interface"), TedsInterface);
			TestNotNull(TEXT("Test requires a valid TEDS Compatibility interface"), Compatibility);
		});

		AfterEach([this]()
		{
			for (const TStrongObjectPtr<UObject>& Object : CreatedObjects)
			{
				if (!IsValid(Object.Get()))
				{
					Object->ClearGarbage();
				}
				Compatibility->RemoveCompatibleObject(Object.Get());
			}
			CreatedObjects.Empty();

			if (bExternalObjectRegistered)
			{
				Compatibility->RemoveCompatibleObject(&ExternalObject);
				bExternalObjectRegistered = false;
			}
		});

		Describe("Registering an object", [this]()
		{
			It("fills in a UObject's columns and tags its row for sync", [this]()
			{
				UObject* Object = CreateObject();
				TestEqual(TEXT("The new object should have no serial number yet"), GUObjectArray.GetSerialNumber(Object->GetUniqueID()), 0);
				const RowHandle Row = RegisterImmediately(Object);
				if (TestTrue(TEXT("The object should have an assigned row"), TedsInterface->IsRowAssigned(Row)))
				{
					const FTypedElementUObjectColumn* ObjectColumn = TedsInterface->GetColumn<FTypedElementUObjectColumn>(Row);
					if (TestNotNull(TEXT("The row should have an object column"), ObjectColumn))
					{
						TestTrue(TEXT("The object column should point to the object"), ObjectColumn->Object.Get() == Object);
					}

					const FTypedElementUObjectIdColumn* IdColumn = TedsInterface->GetColumn<FTypedElementUObjectIdColumn>(Row);
					if (TestNotNull(TEXT("The row should have an object id column"), IdColumn))
					{
						TestEqual(TEXT("The id column should hold the object's unique id"),
							static_cast<int64>(IdColumn->Id), static_cast<int64>(Object->GetUniqueID()));
						TestNotEqual(TEXT("The id column should hold an allocated serial number"), IdColumn->SerialNumber, 0);
						TestEqual(TEXT("The id column should hold the object's serial number"),
							IdColumn->SerialNumber, GUObjectArray.GetSerialNumber(Object->GetUniqueID()));
					}

					const FTypedElementClassTypeInfoColumn* TypeInfoColumn = TedsInterface->GetColumn<FTypedElementClassTypeInfoColumn>(Row);
					if (TestNotNull(TEXT("The row should have a class type info column"), TypeInfoColumn))
					{
						TestTrue(TEXT("The type info column should hold the object's class"), TypeInfoColumn->TypeInfo.Get() == Object->GetClass());
					}

					TestTrue(TEXT("The row should be tagged for sync"), TedsInterface->HasColumns<FTypedElementSyncFromWorldTag>(Row));
					TestFalse(TEXT("The row should not be tagged as a class default object"),
						TedsInterface->HasColumns<FTypedElementClassDefaultObjectTag>(Row));
				}
			});

			It("tags the row of a class default object", [this]()
			{
				UTedsTestObject* DefaultObject = GetMutableDefault<UTedsTestObject>();
				// A row left behind by an aborted run would skip the setup this test checks.
				Compatibility->RemoveCompatibleObject(DefaultObject);
				CreatedObjects.Emplace(DefaultObject);
				const RowHandle Row = RegisterImmediately(DefaultObject);
				TestTrue(TEXT("The row should be tagged as a class default object"),
					TedsInterface->HasColumns<FTypedElementClassDefaultObjectTag>(Row));
				TestTrue(TEXT("The row should be tagged for sync"), TedsInterface->HasColumns<FTypedElementSyncFromWorldTag>(Row));
			});

			It("fills in a UObject's columns when the registration is processed by the tick", [this]()
			{
				UObject* Object = CreateObject();
				Compatibility->AddCompatibleObject(Object);
				const TSet<RowHandle> SyncedRows = TickAndCollectSyncedRows();

				const RowHandle Row = FindRow(Object);
				if (TestTrue(TEXT("The object should have an assigned row"), TedsInterface->IsRowAssigned(Row)))
				{
					const FTypedElementUObjectColumn* ObjectColumn = TedsInterface->GetColumn<FTypedElementUObjectColumn>(Row);
					if (TestNotNull(TEXT("The row should have an object column"), ObjectColumn))
					{
						TestTrue(TEXT("The object column should point to the object"), ObjectColumn->Object.Get() == Object);
					}
					TestTrue(TEXT("The row should have been tagged for sync"), SyncedRows.Contains(Row));
				}
			});

			It("releases the row reserved for an object that is collected before the tick", [this]()
			{
				if (CanTestPendingRegistration())
				{
					// Nothing references these objects, so the collection destroys them while their registration is still pending.
					TArray<const UObject*> CollectedAddresses;
					TArray<RowHandle> CollectedRows;
					for (int32 Index = 0; Index < 64; ++Index)
					{
						UObject* Object = NewObject<UTedsTestObject>(GetTransientPackage());
						CollectedAddresses.Add(Object);
						CollectedRows.Add(Compatibility->AddCompatibleObject(Object));
					}
					TestTrue(TEXT("An object should have a reserved row before the tick"), TedsInterface->IsRowAvailable(CollectedRows[0]) && !TedsInterface->IsRowAssigned(CollectedRows[0]));

					CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

					int32 NumRowsLeft = 0;
					for (const RowHandle Row : CollectedRows)
					{
						NumRowsLeft += TedsInterface->IsRowAvailable(Row) ? 1 : 0;
					}
					TestEqual(TEXT("No row reserved for a collected object should be left"), NumRowsLeft, 0);

					// The allocator can give the address of a collected object to a new object. That object is registered before the tick.
					UObject* ObjectAtCollectedAddress = nullptr;
					for (int32 Index = 0; Index < 4096 && !ObjectAtCollectedAddress; ++Index)
					{
						// Every object is kept, so the allocator does not give the same address twice.
						UObject* Candidate = CreateObject();
						ObjectAtCollectedAddress = CollectedAddresses.Contains(Candidate) ? Candidate : nullptr;
					}
					if (ObjectAtCollectedAddress)
					{
						Compatibility->AddCompatibleObject(ObjectAtCollectedAddress);
						TickAndCollectSyncedRows();
						TestTrue(TEXT("An object created at the address of a collected object should have an assigned row"), TedsInterface->IsRowAssigned(FindRow(ObjectAtCollectedAddress)));
					}
					else
					{
						AddInfo(TEXT("No object was created at the address of a collected object, so its registration was not checked."));
					}
				}
			});

			It("releases the row reserved for an object that is marked as garbage before the tick", [this]()
			{
				if (CanTestPendingRegistration())
				{
					UObject* Object = CreateObject();
					const RowHandle Row = Compatibility->AddCompatibleObject(Object);
					TestTrue(TEXT("The object should have a reserved row before the tick"), TedsInterface->IsRowAvailable(Row) && !TedsInterface->IsRowAssigned(Row));
					Object->MarkAsGarbage();
					TickAndCollectSyncedRows();

					TestFalse(TEXT("The row reserved for the garbage object should be released"), TedsInterface->IsRowAvailable(Row));
				}
			});

			It("fills in an external object's columns and tags its row for sync", [this]()
			{
				{
					FObjectCompatibilityImmediateScope Scope(*Compatibility);
					Compatibility->AddCompatibleObject(&ExternalObject);
				}
				bExternalObjectRegistered = true;

				const RowHandle Row = Compatibility->FindRowWithCompatibleObject(&ExternalObject);
				if (TestTrue(TEXT("The external object should have an assigned row"), TedsInterface->IsRowAssigned(Row)))
				{
					const FTypedElementExternalObjectColumn* ObjectColumn = TedsInterface->GetColumn<FTypedElementExternalObjectColumn>(Row);
					if (TestNotNull(TEXT("The row should have an external object column"), ObjectColumn))
					{
						TestTrue(TEXT("The external object column should point to the object"), ObjectColumn->Object == &ExternalObject);
					}

					const FTypedElementScriptStructTypeInfoColumn* TypeInfoColumn =
						TedsInterface->GetColumn<FTypedElementScriptStructTypeInfoColumn>(Row);
					if (TestNotNull(TEXT("The row should have a struct type info column"), TypeInfoColumn))
					{
						TestTrue(TEXT("The type info column should hold the object's struct"),
							TypeInfoColumn->TypeInfo.Get() == FTestColumnInt::StaticStruct());
					}

					TestTrue(TEXT("The row should be tagged for sync"), TedsInterface->HasColumns<FTypedElementSyncFromWorldTag>(Row));
				}
			});
		});

		Describe("Sync tag requests", [this]()
		{
			It("add the sync tag to a modified object", [this]()
			{
				if (CanTestSyncRequests())
				{
					UObject* Object = CreateSyncReadyObject();
					RequestModify(Object);
					const TSet<RowHandle> SyncedRows = TickAndCollectSyncedRows();

					const RowHandle Row = FindRow(Object);
					TestTrue(TEXT("The row should get the sync tag"), SyncedRows.Contains(Row));
					TestFalse(TEXT("The row should not get the interactive tag"), HasInteractiveTag(Row));
				}
			});

			It("add only the interactive tag when an edit starts", [this]()
			{
				if (CanTestSyncRequests())
				{
					UObject* Object = CreateSyncReadyObject();
					RequestPreEdit(Object);
					const TSet<RowHandle> SyncedRows = TickAndCollectSyncedRows();

					const RowHandle Row = FindRow(Object);
					TestFalse(TEXT("The row should not get the sync tag"), SyncedRows.Contains(Row));
					TestTrue(TEXT("The row should get the interactive tag"), HasInteractiveTag(Row));
				}
			});

			It("add both tags when an object is modified and an edit starts", [this]()
			{
				if (CanTestSyncRequests())
				{
					UObject* Object = CreateSyncReadyObject();
					RequestModify(Object);
					RequestPreEdit(Object);
					const TSet<RowHandle> SyncedRows = TickAndCollectSyncedRows();

					const RowHandle Row = FindRow(Object);
					TestTrue(TEXT("The row should get the sync tag"), SyncedRows.Contains(Row));
					TestTrue(TEXT("The row should get the interactive tag"), HasInteractiveTag(Row));
				}
			});

			It("swap the interactive tag for the sync tag when an edit finishes in a later tick", [this]()
			{
				if (CanTestSyncRequests())
				{
					UObject* Object = CreateSyncReadyObject();
					const RowHandle Row = FindRow(Object);
					RequestPreEdit(Object);
					TickAndCollectSyncedRows();
					TestTrue(TEXT("The row should have the interactive tag while the edit is in progress"), HasInteractiveTag(Row));

					RequestPostEdit(Object);
					const TSet<RowHandle> SyncedRows = TickAndCollectSyncedRows();
					TestTrue(TEXT("The row should get the sync tag"), SyncedRows.Contains(Row));
					TestFalse(TEXT("The row should lose the interactive tag"), HasInteractiveTag(Row));
				}
			});

			It("leave no interactive tag when an edit starts and finishes before the tick", [this]()
			{
				if (CanTestSyncRequests())
				{
					UObject* Object = CreateSyncReadyObject();
					RequestPreEdit(Object);
					RequestPostEdit(Object);
					const TSet<RowHandle> SyncedRows = TickAndCollectSyncedRows();

					const RowHandle Row = FindRow(Object);
					TestTrue(TEXT("The row should get the sync tag"), SyncedRows.Contains(Row));
					TestFalse(TEXT("The row should not get the interactive tag"), HasInteractiveTag(Row));
				}
			});

			// Pins that request order doesn't matter, which today holds because the requests are flags.
			It("leave no interactive tag when an edit finishes before another starts in the same tick", [this]()
			{
				if (CanTestSyncRequests())
				{
					UObject* Object = CreateSyncReadyObject();
					RequestPostEdit(Object);
					RequestPreEdit(Object);
					const TSet<RowHandle> SyncedRows = TickAndCollectSyncedRows();

					const RowHandle Row = FindRow(Object);
					TestTrue(TEXT("The row should get the sync tag"), SyncedRows.Contains(Row));
					TestFalse(TEXT("Removing the interactive tag should win regardless of order"), HasInteractiveTag(Row));
				}
			});

			It("apply each object's own requests when several objects are processed in one tick", [this]()
			{
				if (CanTestSyncRequests())
				{
					UObject* FirstModified = CreateSyncReadyObject();
					UObject* SecondModified = CreateSyncReadyObject();
					UObject* Edited = CreateSyncReadyObject();
					RequestModify(FirstModified);
					RequestPreEdit(Edited);
					RequestModify(SecondModified);
					const TSet<RowHandle> SyncedRows = TickAndCollectSyncedRows();

					const RowHandle FirstModifiedRow = FindRow(FirstModified);
					const RowHandle SecondModifiedRow = FindRow(SecondModified);
					const RowHandle EditedRow = FindRow(Edited);
					TestTrue(TEXT("The first modified row should get the sync tag"), SyncedRows.Contains(FirstModifiedRow));
					TestTrue(TEXT("The second modified row should get the sync tag"), SyncedRows.Contains(SecondModifiedRow));
					TestFalse(TEXT("The edited row should not get the sync tag"), SyncedRows.Contains(EditedRow));
					TestFalse(TEXT("The first modified row should not get the interactive tag"), HasInteractiveTag(FirstModifiedRow));
					TestFalse(TEXT("The second modified row should not get the interactive tag"), HasInteractiveTag(SecondModifiedRow));
					TestTrue(TEXT("The edited row should get the interactive tag"), HasInteractiveTag(EditedRow));
				}
			});

			It("skip an object without a row and still apply the requests of the others", [this]()
			{
				if (CanTestSyncRequests())
				{
					UObject* Unregistered = CreateObject();
					UObject* Registered = CreateSyncReadyObject();
					TestFalse(TEXT("The unregistered object should have no row"), TedsInterface->IsRowAvailable(FindRow(Unregistered)));
					RequestModify(Unregistered);
					RequestModify(Registered);
					const TSet<RowHandle> SyncedRows = TickAndCollectSyncedRows();

					TestTrue(TEXT("The registered object's row should get the sync tag"), SyncedRows.Contains(FindRow(Registered)));
				}
			});

			It("skip an object that was marked as garbage before the tick", [this]()
			{
				if (CanTestSyncRequests())
				{
					UObject* Object = CreateSyncReadyObject();
					UObject* Control = CreateSyncReadyObject();
					const RowHandle Row = FindRow(Object);
					TestTrue(TEXT("The object should have a row before it's marked as garbage"), TedsInterface->IsRowAvailable(Row));
					RequestModify(Object);
					RequestModify(Control);
					Object->MarkAsGarbage();
					const TSet<RowHandle> SyncedRows = TickAndCollectSyncedRows();

					TestFalse(TEXT("The garbage object's row should not get the sync tag"), SyncedRows.Contains(Row));
					TestTrue(TEXT("The control object's row should get the sync tag"), SyncedRows.Contains(FindRow(Control)));
				}
			});

			It("carry requests raised by observers during the tick over to the next tick", [this]()
			{
				if (CanTestSyncRequests())
				{
					using namespace Queries;

					UObject* Object = CreateSyncReadyObject();
					UObject* ObjectModifiedByObserver = CreateSyncReadyObject();
					const RowHandle Row = FindRow(Object);
					const RowHandle RowModifiedByObserver = FindRow(ObjectModifiedByObserver);
					const QueryHandle Observer = TedsInterface->RegisterQuery(
						Select(
							TEXT("Compatibility test: modify an object when another is tagged for sync"),
							FObserver(FObserver::EEvent::Add, FTypedElementSyncFromWorldTag::StaticStruct()),
							[Row, ObjectModifiedByObserver](IQueryContext& Context, RowHandle AddedRow)
							{
								if (AddedRow == Row)
								{
									RequestModify(ObjectModifiedByObserver);
								}
							})
						.Compile());

					RequestModify(Object);
					const TSet<RowHandle> FirstSyncedRows = TickAndCollectSyncedRows();
					const TSet<RowHandle> SecondSyncedRows = TickAndCollectSyncedRows();
					TedsInterface->UnregisterQuery(Observer);

					TestTrue(TEXT("The modified object's row should get the sync tag in the first tick"), FirstSyncedRows.Contains(Row));
					TestFalse(TEXT("The object modified by the observer should not sync in the same tick"),
						FirstSyncedRows.Contains(RowModifiedByObserver));
					TestTrue(TEXT("The object modified by the observer should sync in the next tick"),
						SecondSyncedRows.Contains(RowModifiedByObserver));
				}
			});
		});
	}
} // namespace UE::Editor::DataStorage::Tests

#endif // WITH_TESTS
