// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AgentUndo/AgentUndoRecords.h"

#include "Algo/Compare.h"
#include "Algo/StableSort.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Components/ActorComponent.h"
#include "EdGraph/EdGraphPin.h"
#include "Editor.h"
#include "Editor/IEditorTransactionProvider.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/ITransactionObjectAnnotation.h"
#include "Model.h"
#include "Selection.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "ToolsetRegistry/UndoCaptureParticipant.h"
#include "UObject/Class.h"
#include "UObject/Object.h"
#include "UObject/Package.h"

#include "ToolsetRegistryEditor/Module.h"

namespace UE::ToolsetRegistry
{
	namespace AgentUndoRecords
	{
		// Tagged-only serialization mirrors FTransaction::FObjectRecord::FWriter /
		// FReader, minus the binary mode: property data is written name-keyed so a
		// restore tolerates class-layout changes from Blueprint reinstancing.
		class FAgentTaggedWriter final : public UE::Transaction::FSerializedObjectDataWriter
		{
		public:
			explicit FAgentTaggedWriter(UE::Transaction::FSerializedObject& InSerializedObject)
				: UE::Transaction::FSerializedObjectDataWriter(InSerializedObject)
			{
				SetWantBinaryPropertySerialization(false);
				SetIsTransacting(true);
				for (int32 NameIndex = 0;
					NameIndex < SerializedObject.ReferencedNames.Num();
					++NameIndex)
				{
					NameIndices.Add(
						MakeNameKey(SerializedObject.ReferencedNames[NameIndex]), NameIndex);
				}
			}

		protected:
			using UE::Transaction::FSerializedObjectDataWriter::operator<<;

			// The base writer shares one entry between names that differ only in case,
			// as FName compares them, so the later name would be written as the earlier
			// one. The editor shows the case, and a capture is compared with its object
			// by what was written.
			virtual FArchive& operator<<(FName& Name) override
			{
				const TPair<FNameEntryId, int32> Key = MakeNameKey(Name);
				int32 NameIndex = INDEX_NONE;
				if (const int32* FoundIndex = NameIndices.Find(Key))
				{
					NameIndex = *FoundIndex;
				}
				else
				{
					NameIndex = SerializedObject.ReferencedNames.Add(Name);
					NameIndices.Add(Key, NameIndex);
				}
				return *this << NameIndex;
			}

		private:
			// The display entry differs between names that differ only in case.
			static TPair<FNameEntryId, int32> MakeNameKey(const FName& Name)
			{
				return TPair<FNameEntryId, int32>(Name.GetDisplayIndex(), Name.GetNumber());
			}

			TMap<TPair<FNameEntryId, int32>, int32> NameIndices;
		};

		class FAgentTaggedReader final : public UE::Transaction::FSerializedObjectDataReader
		{
		public:
			explicit FAgentTaggedReader(
				const UE::Transaction::FSerializedObject& InSerializedObject)
				: UE::Transaction::FSerializedObjectDataReader(InSerializedObject)
			{
				SetWantBinaryPropertySerialization(false);
				SetIsTransacting(true);
			}
		};

		// Serialize the object into or out of a record, mirroring
		// FTransaction::FObjectRecord::SerializeObject's outer-ref handling for
		// sub-object references.
		static void SerializeRecordObject(
			FArchive& Ar, UObject& Object, const UE::Transaction::FPersistentObjectRef& ObjectRef)
		{
			const bool bWasArIgnoreOuterRef = Ar.ArIgnoreOuterRef;
			if (ObjectRef.IsSubObjectReference())
			{
				Ar.ArIgnoreOuterRef = true;
			}
			Object.Serialize(Ar);
			Ar.ArIgnoreOuterRef = bWasArIgnoreOuterRef;
		}

		// The state an object keeps in a transaction annotation rather than in its
		// own serialization, or unset when it keeps none.
		static TOptional<UE::Transaction::FSerializedObject> SerializeTransactionAnnotation(
			const UObject& Object)
		{
			const TSharedPtr<ITransactionObjectAnnotation> Annotation =
				Object.FindOrCreateTransactionAnnotation();
			if (!Annotation)
			{
				return TOptional<UE::Transaction::FSerializedObject>();
			}
			UE::Transaction::FSerializedObject SerializedAnnotation;
			{
				FAgentTaggedWriter Writer(SerializedAnnotation);
				Annotation->Serialize(Writer);
			}
			return SerializedAnnotation;
		}

		// Whether two snapshots written by FAgentTaggedWriter hold the same state.
		static bool SerializedStatesMatch(
			const UE::Transaction::FSerializedObject& Current,
			const UE::Transaction::FSerializedObject& Captured)
		{
			// FName equality ignores case, which the editor preserves and shows.
			const auto NamesMatchExactly = [](const FName& CurrentName, const FName& CapturedName)
			{
				return CurrentName.IsEqual(CapturedName, ENameCase::CaseSensitive);
			};
			return Current.SerializedData == Captured.SerializedData
				&& Current.ReferencedObjects == Captured.ReferencedObjects
				&& Algo::Compare(
					Current.ReferencedNames, Captured.ReferencedNames, NamesMatchExactly);
		}

		static TArray<TObjectPtr<const UClass>> GetDefaultExcludedClasses()
		{
			// World-structure objects are unsafe to restore from snapshots
			// regardless of reinstancing: ULevel/UModel restores have crashed on
			// render-resource state. Identity-only records let the rollback report
			// the gap instead of applying a stale snapshot.
			return {UWorld::StaticClass(), ULevel::StaticClass(), UModel::StaticClass()};
		}

		// Owning long package name for pending-file reporting; empty for objects
		// whose package is not user content (transient, script).
		static FString GetReportablePackageName(const UObject& Object)
		{
			const UPackage* Package = Object.GetPackage();
			if (!Package || Package == GetTransientPackage())
			{
				return FString();
			}
			FString PackageName = Package->GetPathName();
			if (PackageName.StartsWith(TEXT("/Script/")))
			{
				return FString();
			}
			return PackageName;
		}

		// Withdraw an asset from the editor as deleting one does: deselected, its
		// editors closed, the asset registry told, and no longer flagged as an
		// asset, so neither the registry nor GC keeps treating it as one.
		static void UnregisterAssetForRollback(UObject& Asset)
		{
			if (GEditor)
			{
				GEditor->GetSelectedObjects()->Deselect(&Asset);
				if (UAssetEditorSubsystem* AssetEditors =
						GEditor->GetEditorSubsystem<UAssetEditorSubsystem>())
				{
					AssetEditors->CloseAllEditorsForAsset(&Asset);
				}
			}
			// Before the flags change: the registry ignores a non-asset's deletion.
			FAssetRegistryModule::AssetDeleted(&Asset);
			Asset.ClearFlags(RF_Public | RF_Standalone);
		}

		// A package made to hold an asset the rollback destroyed holds none now,
		// and saving it would write an empty package file under the asset's name.
		static void ClearDirtyIfEmptiedNewPackage(UPackage& Package)
		{
			if (Package.HasAnyPackageFlags(PKG_NewlyCreated) && !Package.FindAssetInPackage())
			{
				Package.SetDirtyFlag(false);
			}
		}

		// Destroy an object to roll back its existence. Actors and components
		// need lifecycle-aware teardown - a bare MarkAsGarbage leaves them in
		// the level and registered with the render/physics scenes (a live
		// zombie until the next GC); route them through the editor teardown
		// that unregisters and removes them.
		//
		// A package is left alive; the objects the call created in it are rolled
		// back by their own records. A package is top-level, so marked garbage it
		// would keep its name until GC all the same, and an asset tool creating
		// the asset again finds a package by that name and builds the new asset in
		// it, where it could never be saved.
		//
		// Any other object is left to the restore to destroy between its undo
		// notifications, as an undo of its creation does, and is then moved into
		// the transient package by FinishDestroyForRollback. Told of the undo
		// before it is garbage, an object that something lists, such as a Scene
		// Graph entity in its parent's owned entities, takes itself off the list;
		// destroyed without being told, it stays on the list as a garbage entry.
		//
		// Returns true when a new object can take the name at once: false for
		// actors and components, which keep it until GC.
		static bool DestroyObjectForRollback(
			UObject& Object,
			TArray<FAgentCreatedObjectToDestroy>& OutObjectsToDestroy)
		{
			if (!IsValid(&Object))
			{
				return false;
			}
			if (AActor* Actor = Cast<AActor>(&Object))
			{
				if (UWorld* World = Actor->GetWorld())
				{
					World->EditorDestroyActor(Actor, /*bShouldModifyLevel=*/false);
				}
				else
				{
					Actor->MarkAsGarbage();
				}
				return false;
			}
			if (UActorComponent* Component = Cast<UActorComponent>(&Object))
			{
				Component->DestroyComponent();
				return false;
			}
			if (UPackage* CreatedPackage = Cast<UPackage>(&Object))
			{
				ClearDirtyIfEmptiedNewPackage(*CreatedPackage);
				return true;
			}

			// Withdrawn while it is still valid: the registry ignores the
			// deletion of an object that is no longer an asset.
			const bool bWasAsset = Object.IsAsset();
			if (bWasAsset)
			{
				UnregisterAssetForRollback(Object);
			}
			OutObjectsToDestroy.Add({&Object, bWasAsset});
			return true;
		}

		// Move a created object the restore has marked garbage into the transient
		// package. Marked garbage alone, it keeps its name in its outer until GC
		// frees it, which anything still referencing it can put off
		// indefinitely; meanwhile FindObject still finds it, and an object made
		// with that name for the agent's next attempt, such as a new asset or a
		// widget in the same tree, fails or collides with it.
		static void FinishDestroyForRollback(
			const FAgentCreatedObjectToDestroy& ObjectToDestroy)
		{
			UObject& Object = *ObjectToDestroy.Object;
			UPackage* Package = Object.GetPackage();
			Object.Rename(nullptr, GetTransientPackage(),
				REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);
			if (ObjectToDestroy.bWasAsset && Package)
			{
				ClearDirtyIfEmptiedNewPackage(*Package);
			}
		}

		// True when one of the objects lives inside Outer, and so would be torn
		// down along with it.
		static bool HoldsAnyInnerOf(const FAgentHeldCaptures& HeldCaptures, const UObject& Outer)
		{
			for (const TPair<const UObject*, uint64>& HeldCapture : HeldCaptures)
			{
				if (HeldCapture.Key && HeldCapture.Key->IsIn(&Outer))
				{
					return true;
				}
			}
			return false;
		}

		// The object a recorded object goes with when it is created and kept or
		// destroyed: the object it is inside, or for a class a Blueprint
		// generated, that Blueprint, which sits beside the class in its package
		// rather than around it. Null past the top-level object.
		static const UObject* GetOwningObject(const UObject& Object)
		{
			if (const UClass* Class = Cast<UClass>(&Object))
			{
				if (const UObject* GeneratedBy = Class->ClassGeneratedBy)
				{
					return GeneratedBy;
				}
			}
			const UObject* Outer = Object.GetOuter();
			return Outer && !Outer->IsA<UPackage>() ? Outer : nullptr;
		}

		// True when the object is one of the kept objects or belongs to one.
		static bool IsWithinAnyOf(const TSet<FObjectKey>& KeptCreated, const UObject& Object)
		{
			if (KeptCreated.IsEmpty())
			{
				return false;
			}
			for (const UObject* Owner = &Object; Owner; Owner = GetOwningObject(*Owner))
			{
				if (KeptCreated.Contains(FObjectKey(Owner)))
				{
					return true;
				}
			}
			return false;
		}

		// True when an object the object belongs to is, or belongs to, one of the
		// kept objects.
		static bool IsOwnedByAnyOf(const TSet<FObjectKey>& KeptCreated, const UObject& Object)
		{
			const UObject* Owner = GetOwningObject(Object);
			return Owner && IsWithinAnyOf(KeptCreated, *Owner);
		}

		// Answers which objects a restore is reading pre-states back into, for the
		// length of the restore, as the editor's transaction buffer does for the
		// objects of an undo it is applying. Graph pins ask while they are read
		// back, to tell a link whose other end is being restored too, which they
		// resolve once that end is read, from one they must keep as it is. With
		// no transaction being applied the buffer has no answer to give.
		class FAgentRestoreTransactionScope final : public IEditorTransactionProvider
		{
		public:
			explicit FAgentRestoreTransactionScope(TSet<const UObject*> InRestoringObjects)
				: PreviousProvider(GetEditorTransactionProvider())
				, RestoringObjects(MoveTemp(InRestoringObjects))
			{
				SetEditorTransactionProvider(this);
			}

			virtual ~FAgentRestoreTransactionScope() override
			{
				SetEditorTransactionProvider(PreviousProvider);
			}

			FAgentRestoreTransactionScope(const FAgentRestoreTransactionScope&) = delete;
			FAgentRestoreTransactionScope& operator=(const FAgentRestoreTransactionScope&) = delete;

			//~ Begin IEditorTransactionProvider Interface.
			virtual int32 BeginTransaction(const FText& Description) override
			{
				return PreviousProvider
					? PreviousProvider->BeginTransaction(Description)
					: INDEX_NONE;
			}

			virtual int32 EndTransaction() override
			{
				return PreviousProvider ? PreviousProvider->EndTransaction() : INDEX_NONE;
			}

			virtual void ResetTransaction(const FText& Reason) override
			{
				if (PreviousProvider)
				{
					PreviousProvider->ResetTransaction(Reason);
				}
			}

			virtual bool IsObjectTransacting(const UObject* Object) const override
			{
				return RestoringObjects.Contains(Object);
			}
			//~ End IEditorTransactionProvider Interface.

		private:
			IEditorTransactionProvider* PreviousProvider = nullptr;
			TSet<const UObject*> RestoringObjects;
		};

		// Rewrites references at replaced instances, mirroring the collector
		// UTransBuffer::OnObjectsReinstanced runs over its own records.
		class FAgentReinstanceRemapCollector final : public FReferenceCollector
		{
		public:
			explicit FAgentReinstanceRemapCollector(
				const TMap<UObject*, UObject*>& InOldToNewInstances)
				: OldToNewInstances(InOldToNewInstances)
			{
			}

			virtual bool IsIgnoringArchetypeRef() const override
			{
				return false;
			}

			virtual bool IsIgnoringTransient() const override
			{
				return false;
			}

			virtual void HandleObjectReference(
				UObject*& Object, const UObject* ReferencingObject,
				const FProperty* ReferencingProperty) override
			{
				if (UObject* const* Replacement = OldToNewInstances.Find(Object))
				{
					Object = *Replacement;
					++NumRemapped;
				}
			}

			int32 NumRemapped = 0;

		private:
			const TMap<UObject*, UObject*>& OldToNewInstances;
		};

		// Watches what a store reports to the garbage collector for an object
		// that is Outer or lives inside it.
		class FAgentObjectWithinCollector final : public FReferenceCollector
		{
		public:
			explicit FAgentObjectWithinCollector(const UObject& InOuter)
				: Outer(InOuter)
			{
			}

			virtual bool IsIgnoringArchetypeRef() const override
			{
				return false;
			}

			virtual bool IsIgnoringTransient() const override
			{
				return false;
			}

			virtual void HandleObjectReference(
				UObject*& Object, const UObject* ReferencingObject,
				const FProperty* ReferencingProperty) override
			{
				if (Object && (Object == &Outer || Object->IsIn(&Outer)))
				{
					bFoundObjectWithin = true;
				}
			}

			bool bFoundObjectWithin = false;

		private:
			const UObject& Outer;
		};
	}

	uint64 AllocateAgentCaptureSequence()
	{
		check(IsInGameThread());
		static uint64 LastCaptureSequence = 0;
		return ++LastCaptureSequence;
	}

	FAgentUndoRecordStore::FAgentUndoRecordStore()
		: ExcludedClasses(AgentUndoRecords::GetDefaultExcludedClasses())
	{
	}

	FAgentUndoRecordStore::FAgentUndoRecordStore(TArray<const UClass*> InExtraExcludedClasses)
		: ExcludedClasses(AgentUndoRecords::GetDefaultExcludedClasses())
	{
		ExcludedClasses.Append(InExtraExcludedClasses);
	}

	bool FAgentUndoRecordStore::CaptureObject(UObject* Object)
	{
		check(IsInGameThread());
		if (!Object || UE::ToolsetRegistry::IsDerivedEditorState(*Object))
		{
			return false;
		}
		if (FAgentObjectRecord* Existing = FindRecord(Object))
		{
			Existing->LastTouchSequence = AllocateAgentCaptureSequence();
			return false;
		}

		FAgentObjectRecord& Record = AddRecord(*Object, AllocateAgentCaptureSequence());
		if (!Record.bExcluded)
		{
			{
				AgentUndoRecords::FAgentTaggedWriter Writer(Record.PreState);
				AgentUndoRecords::SerializeRecordObject(Writer, *Object, Record.ObjectRef);
			}
			Record.AnnotationAtCapture =
				AgentUndoRecords::SerializeTransactionAnnotation(*Object);
		}
		return true;
	}

	void FAgentUndoRecordStore::MarkCreated(UObject* Object, uint64 CreationSequence)
	{
		check(IsInGameThread());
		if (!Object || UE::ToolsetRegistry::IsDerivedEditorState(*Object))
		{
			return;
		}

		if (FAgentObjectRecord* Existing = FindRecord(Object))
		{
			Existing->bCreatedInWindow = true;
			Existing->CaptureSequence = FMath::Min(Existing->CaptureSequence, CreationSequence);
			Existing->LastTouchSequence =
				FMath::Max(Existing->LastTouchSequence, CreationSequence);
			return;
		}

		AddRecord(*Object, CreationSequence).bCreatedInWindow = true;
	}

	void FAgentUndoRecordStore::MarkKeptCreated(UObject* Object)
	{
		check(IsInGameThread());
		if (!Object || UE::ToolsetRegistry::IsDerivedEditorState(*Object))
		{
			return;
		}
		KeptCreatedObjects.Add(FObjectKey(Object));
		// The agent names an asset, so the rollback has to name it too. Records
		// for objects inside it are skipped, so the asset's own record is what
		// names it.
		if (Object->IsAsset() && !FindRecord(Object))
		{
			AddRecord(*Object, AllocateAgentCaptureSequence());
		}
	}

	bool FAgentUndoRecordStore::IsMarkedCreated(const UObject& Object) const
	{
		check(IsInGameThread());
		const int32* Index = RecordIndexByObject.Find(FObjectKey(&Object));
		return Index && Records[*Index]->bCreatedInWindow;
	}

	void FAgentUndoRecordStore::MarkChangedOutsideState(const UObject* Object)
	{
		check(IsInGameThread());
		if (FAgentObjectRecord* Existing = FindRecord(Object))
		{
			Existing->bChangedOutsideState = true;
		}
	}

	void FAgentUndoRecordStore::DropUnchangedRecords(const FAgentHeldCaptures& HeldCaptures)
	{
		check(IsInGameThread());
		TSet<const FAgentObjectRecord*> UnchangedRecords;
		TSet<const UPackage*> PackagesOfUnchangedObjects;
		for (const TUniquePtr<FAgentObjectRecord>& Record : Records)
		{
			// Another store that touched the object after this capture may have
			// put it back, and that store's pre-state is this record's edit.
			const UObject* Object = Record->ObjectRef.Get();
			const uint64* HeldSequence = HeldCaptures.Find(Object);
			if ((HeldSequence && *HeldSequence > Record->CaptureSequence)
				|| !MatchesCapture(*Record))
			{
				continue;
			}
			UnchangedRecords.Add(Record.Get());
			if (!Object->IsA<UPackage>())
			{
				PackagesOfUnchangedObjects.Add(Object->GetPackage());
			}
		}

		const int32 NumRemoved = Records.RemoveAll(
			[&UnchangedRecords, &PackagesOfUnchangedObjects](
				const TUniquePtr<FAgentObjectRecord>& Record)
			{
				if (!UnchangedRecords.Contains(Record.Get()))
				{
					return false;
				}
				// Modify() on an unchanged object dirties its clean package too.
				return !PackageDirtyFlagChanged(*Record)
					|| PackagesOfUnchangedObjects.Contains(
						Cast<UPackage>(Record->ObjectRef.Get()));
			});
		if (NumRemoved > 0)
		{
			RebuildRecordIndex();
		}
	}

	bool FAgentUndoRecordStore::MatchesCapture(const FAgentObjectRecord& Record)
	{
		// None of these records has a pre-state that shows its change.
		if (Record.bCreatedInWindow || Record.bExcluded || Record.bChangedOutsideState)
		{
			return false;
		}
		UObject* Object = Record.ObjectRef.Get();
		if (!Object)
		{
			return false;
		}

		// Compared with case: a subobject serializes without its name and outer,
		// and its reference still resolves after a rename that changes only case.
		if (!Object->GetPathName().Equals(Record.ObjectPathAtCapture, ESearchCase::CaseSensitive))
		{
			return false;
		}
		if (!IsValid(Object) != Record.Info.bIsPendingKill)
		{
			return false;
		}
		const TOptional<UE::Transaction::FSerializedObject> CurrentAnnotation =
			AgentUndoRecords::SerializeTransactionAnnotation(*Object);
		if (CurrentAnnotation.IsSet() != Record.AnnotationAtCapture.IsSet()
			|| (CurrentAnnotation.IsSet()
				&& !AgentUndoRecords::SerializedStatesMatch(
					*CurrentAnnotation, *Record.AnnotationAtCapture)))
		{
			return false;
		}

		UE::Transaction::FSerializedObject CurrentState;
		{
			AgentUndoRecords::FAgentTaggedWriter Writer(CurrentState);
			AgentUndoRecords::SerializeRecordObject(Writer, *Object, Record.ObjectRef);
		}
		return AgentUndoRecords::SerializedStatesMatch(CurrentState, Record.PreState);
	}

	bool FAgentUndoRecordStore::PackageDirtyFlagChanged(const FAgentObjectRecord& Record)
	{
		const UPackage* Package = Cast<UPackage>(Record.ObjectRef.Get());
		return Package && Package->IsDirty() != Record.bPackageDirtyAtCapture;
	}

	FAgentUndoRecordStore::FAgentObjectRecord& FAgentUndoRecordStore::AddRecord(
		UObject& Object, uint64 CaptureSequence)
	{
		TUniquePtr<FAgentObjectRecord> Record = MakeUnique<FAgentObjectRecord>();
		Record->CaptureSequence = CaptureSequence;
		Record->LastTouchSequence = CaptureSequence;
		Record->ObjectRef = UE::Transaction::FPersistentObjectRef(&Object);
		Record->Info.SetObject(&Object);
		Record->ObjectPathAtCapture = Object.GetPathName();
		Record->PackageNameAtCapture = AgentUndoRecords::GetReportablePackageName(Object);
		Record->bExcluded = IsClassExcluded(Object.GetClass());
		if (const UPackage* Package = Cast<UPackage>(&Object))
		{
			Record->bPackageDirtyAtCapture = Package->IsDirty();
		}
		RecordIndexByObject.Add(FObjectKey(&Object), Records.Num());
		return *Records.Add_GetRef(MoveTemp(Record));
	}

	TArray<FAgentRecordRestoreReport> FAgentUndoRecordStore::RestoreAll()
	{
		return RestoreAllNewestFirst({this});
	}

	TArray<FAgentRecordRestoreReport> FAgentUndoRecordStore::RestoreAllNewestFirst(
		TConstArrayView<FAgentUndoRecordStore*> Stores)
	{
		check(IsInGameThread());
		struct FPendingRestore
		{
			FAgentUndoRecordStore* Store = nullptr;
			FAgentObjectRecord* Record = nullptr;
		};
		TArray<FPendingRestore> PendingRestores;
		for (FAgentUndoRecordStore* Store : Stores)
		{
			if (!Store)
			{
				continue;
			}
			for (const TUniquePtr<FAgentObjectRecord>& Record : Store->Records)
			{
				PendingRestores.Add({Store, Record.Get()});
			}
		}
		// Sequence order interleaves the stores' records. It also places each
		// created record at its creation: those are marked when their tracker
		// flushes, so they sit at the end of their store.
		PendingRestores.StableSort(
			[](const FPendingRestore& Left, const FPendingRestore& Right)
			{
				return Left.Record->CaptureSequence > Right.Record->CaptureSequence;
			});

		const TSet<FObjectKey> KeptCreated = CollectKeptCreated(Stores);
		TSet<const UObject*> RestoringObjects;
		for (const FPendingRestore& PendingRestore : PendingRestores)
		{
			if (GetRestoreDisposition(*PendingRestore.Record, KeptCreated)
				== ERestoreDisposition::ApplyPreState)
			{
				RestoringObjects.Add(PendingRestore.Record->ObjectRef.Get());
			}
		}

		TArray<FAgentRecordRestoreReport> Reports;
		Reports.Reserve(PendingRestores.Num());
		{
			const AgentUndoRecords::FAgentRestoreTransactionScope TransactionScope(
				MoveTemp(RestoringObjects));
			TArray<FRecordToReadBack> RecordsToReadBack;
			TArray<FAgentCreatedObjectToDestroy> ObjectsToDestroy;
			for (const FPendingRestore& PendingRestore : PendingRestores)
			{
				Reports.Add(PendingRestore.Store->RestoreRecord(
					*PendingRestore.Record, KeptCreated, RecordsToReadBack, ObjectsToDestroy));
			}

			// Every pre-state is read back before the first PostEditUndo, as
			// FTransaction::Apply does: a graph node's PostEditUndo resolves the
			// pin links waiting to be resolved and drops the rest, so a link to a
			// pin a later record puts back would be lost. Several stores can hold
			// records of one object, which is notified once, as an undo does.
			TArray<UObject*> ObjectsToNotify;
			TSet<const UObject*> NotifiedObjects;
			for (const FRecordToReadBack& RecordToReadBack : RecordsToReadBack)
			{
				bool bAlreadyNotified = false;
				NotifiedObjects.Add(RecordToReadBack.Object, &bAlreadyNotified);
				if (!bAlreadyNotified)
				{
					ObjectsToNotify.Add(RecordToReadBack.Object);
				}
			}
			for (const FAgentCreatedObjectToDestroy& ObjectToDestroy : ObjectsToDestroy)
			{
				bool bAlreadyNotified = false;
				NotifiedObjects.Add(ObjectToDestroy.Object, &bAlreadyNotified);
				if (!bAlreadyNotified)
				{
					ObjectsToNotify.Add(ObjectToDestroy.Object);
				}
			}
			for (UObject* Object : ObjectsToNotify)
			{
				Object->PreEditUndo();
			}
			for (const FAgentCreatedObjectToDestroy& ObjectToDestroy : ObjectsToDestroy)
			{
				ObjectToDestroy.Object->MarkAsGarbage();
			}
			for (const FRecordToReadBack& RecordToReadBack : RecordsToReadBack)
			{
				FAgentObjectRecord& Record = *RecordToReadBack.Record;
				AgentUndoRecords::FAgentTaggedReader Reader(Record.PreState);
				AgentUndoRecords::SerializeRecordObject(
					Reader, *RecordToReadBack.Object, Record.ObjectRef);
			}
			// An actor's components get PostEditUndo before the actor, as in
			// FTransaction::Apply.
			Algo::StableSortBy(ObjectsToNotify, [](const UObject* Object)
			{
				return !Object->IsA<UActorComponent>();
			});
			for (UObject* Object : ObjectsToNotify)
			{
				Object->PostEditUndo();
			}
			for (const FAgentCreatedObjectToDestroy& ObjectToDestroy : ObjectsToDestroy)
			{
				AgentUndoRecords::FinishDestroyForRollback(ObjectToDestroy);
			}
		}
		// What the editor does once it has applied an undo. A link whose other end
		// was never read back, because that object's record was skipped, is
		// resolved against the object as it is, and links a pin read back on one
		// side only are dropped.
		UEdGraphPin::ResolveAllPinReferences();
		UEdGraphPin::SanitizePinsPostUndoRedo();
		return Reports;
	}

	FAgentUndoRecordStore::ERestoreDisposition FAgentUndoRecordStore::GetRestoreDisposition(
		const FAgentObjectRecord& Record, const TSet<FObjectKey>& KeptCreated)
	{
		const UObject* Object = Record.ObjectRef.Get();
		if (!Object)
		{
			return ERestoreDisposition::Unresolved;
		}
		// Exclusion wins over every other disposition - including creation in
		// the window. Destroying a live world-structure object (e.g. a level a
		// tool created) without its proper teardown is exactly the unsafety
		// the exclusion exists to prevent.
		if (Record.bExcluded)
		{
			return ERestoreDisposition::Excluded;
		}
		// The editor took over an object the call created, so it goes on using
		// the object whole. Destroying or restoring only some of what belongs to
		// it would leave it broken, as destroying a saved mesh's description
		// objects or rewinding a saved Blueprint's nodes does.
		if (AgentUndoRecords::IsWithinAnyOf(KeptCreated, *Object))
		{
			return ERestoreDisposition::KeptCreated;
		}
		// A capture made after this one still holds the object, so its pre-state
		// is the state this one would overwrite: putting this record back would
		// resurrect a value that capture still has to undo.
		if (Record.bSupersededElsewhere)
		{
			return ERestoreDisposition::Superseded;
		}
		// The state a created object is returned to is not existing, so it goes
		// whatever has happened to it since.
		if (Record.bCreatedInWindow)
		{
			return ERestoreDisposition::DestroyCreated;
		}
		// A class left behind by reinstancing (REINST_/SKEL_) must never be
		// deserialized into; the replacement instance has its own record via the
		// reinstance remap.
		if (Object->GetClass()->HasAnyClassFlags(CLASS_NewerVersionExists))
		{
			return ERestoreDisposition::ReinstancedClass;
		}
		// A record captured while its object was garbage is never deserialized.
		// A still-garbage object already matches the snapshot, and one alive at
		// restore must be left alone: garbage-at-capture does not mean the
		// object should be garbage after rollback (Blueprint reinstancing
		// transiently marks replacement objects garbage while they are
		// captured), so the snapshot cannot be applied or acted on safely.
		if (Record.Info.bIsPendingKill)
		{
			return IsValid(Object)
				? ERestoreDisposition::AliveSinceGarbageCapture
				: ERestoreDisposition::StillGarbage;
		}
		// Reviving a plain object deleted during the window is just clearing the
		// garbage flag. An actor or component would also need re-adding to its
		// level and re-running registration/construction, which this store
		// cannot do (the level is on the excluded world-structure classes).
		if (!IsValid(Object) && (Object->IsA<AActor>() || Object->IsA<UActorComponent>()))
		{
			return ERestoreDisposition::DeletedWorldObject;
		}
		return ERestoreDisposition::ApplyPreState;
	}

	FAgentRecordRestoreReport FAgentUndoRecordStore::RestoreRecord(
		FAgentObjectRecord& Record, const TSet<FObjectKey>& KeptCreated,
		TArray<FRecordToReadBack>& OutRecordsToReadBack,
		TArray<FAgentCreatedObjectToDestroy>& OutObjectsToDestroy)
	{
		FAgentRecordRestoreReport Report;
		Report.ObjectPath = Record.ObjectPathAtCapture;

		UObject* Object = Record.ObjectRef.Get();
		if (!Object)
		{
			UE_LOGF(LogToolsetRegistryEditor, Warning,
				"Agent undo: could not resolve '%ls'; skipping restore",
				*Record.ObjectPathAtCapture);
			Report.Outcome = EAgentRecordRestoreOutcome::SkippedInvalid;
			return Report;
		}
		// The object may have been renamed or moved since its capture; the
		// agent knows it by where the call left it.
		Report.ObjectPath = Object->GetPathName();
		Report.bAddressableByAgent = IsAddressableByAgent(*Object);

		switch (GetRestoreDisposition(Record, KeptCreated))
		{
		case ERestoreDisposition::Unresolved:
			// Only reported for an object that does not resolve, handled above.
			checkNoEntry();
			return Report;

		case ERestoreDisposition::Excluded:
			UE_LOGF(LogToolsetRegistryEditor, Warning,
				"Agent undo: '%ls' has an excluded class (%ls); its changes were not rolled back",
				*Record.ObjectPathAtCapture, *Object->GetClass()->GetName());
			Report.Outcome = EAgentRecordRestoreOutcome::SkippedExcluded;
			return Report;

		case ERestoreDisposition::KeptCreated:
			UE_LOGF(LogToolsetRegistryEditor, Log,
				"Agent undo: '%ls' belongs to an object the tool call created and the editor "
				"kept; leaving it as the call left it",
				*Report.ObjectPath);
			// Named by the outermost kept object, which stands for everything
			// inside it, as a saved asset does for the graphs and nodes the save
			// flagged too.
			Report.bAddressableByAgent = Report.bAddressableByAgent
				&& KeptCreated.Contains(FObjectKey(Object))
				&& !AgentUndoRecords::IsOwnedByAnyOf(KeptCreated, *Object);
			Report.Outcome = EAgentRecordRestoreOutcome::SkippedKeptCreated;
			return Report;

		case ERestoreDisposition::Superseded:
			UE_LOGF(LogToolsetRegistryEditor, Log,
				"Agent undo: '%ls' is still held by a later capture; skipping restore",
				*Record.ObjectPathAtCapture);
			Report.Outcome = EAgentRecordRestoreOutcome::SkippedSuperseded;
			return Report;

		case ERestoreDisposition::DestroyCreated:
			// Logged because the teardown does not go through the transaction
			// buffer: anything built on the object goes with it, and the editor's
			// own undo cannot bring it back.
			UE_LOGF(LogToolsetRegistryEditor, Log,
				"Agent undo: destroying '%ls', created during the tool call",
				*Record.ObjectPathAtCapture);
			// A package the call created is named by its asset.
			Report.bAddressableByAgent =
				Report.bAddressableByAgent && !Object->IsA<UPackage>();
			{
				const int32 NumObjectsToDestroy = OutObjectsToDestroy.Num();
				Report.bNameReleased =
					AgentUndoRecords::DestroyObjectForRollback(*Object, OutObjectsToDestroy);
				// The engine saves an object created inside a transaction marked garbage,
				// and an editor undo of its creation reads that state back before
				// PostEditUndo. An object destroyed between the notifications gets it back
				// the same way, so its PostEditUndo sees the object as it was constructed.
				const bool bDestroyedBetweenNotifications =
					OutObjectsToDestroy.Num() > NumObjectsToDestroy;
				const bool bSavedAtConstruction =
					Record.Info.bIsPendingKill && Record.PreState.SerializedData.Num() > 0;
				if (bDestroyedBetweenNotifications && bSavedAtConstruction)
				{
					OutRecordsToReadBack.Add({&Record, Object});
				}
			}
			Report.Outcome = EAgentRecordRestoreOutcome::DestroyedCreated;
			return Report;

		case ERestoreDisposition::ReinstancedClass:
			UE_LOGF(LogToolsetRegistryEditor, Warning,
				"Agent undo: '%ls' has a superseded class (%ls); skipping restore",
				*Record.ObjectPathAtCapture, *Object->GetClass()->GetName());
			Report.Outcome = EAgentRecordRestoreOutcome::SkippedInvalid;
			return Report;

		case ERestoreDisposition::AliveSinceGarbageCapture:
			UE_LOGF(LogToolsetRegistryEditor, Log,
				"Agent undo: '%ls' was garbage when captured but is alive now; "
				"skipping restore",
				*Record.ObjectPathAtCapture);
			Report.Outcome = EAgentRecordRestoreOutcome::SkippedInvalid;
			return Report;

		case ERestoreDisposition::StillGarbage:
			Report.Outcome = EAgentRecordRestoreOutcome::Restored;
			return Report;

		case ERestoreDisposition::DeletedWorldObject:
			// Reported rather than leaving a live object that is absent from the world.
			UE_LOGF(LogToolsetRegistryEditor, Warning,
				"Agent undo: '%ls' is a deleted %ls; reviving world objects is not "
				"supported, leaving it removed",
				*Record.ObjectPathAtCapture, *Object->GetClass()->GetName());
			Report.Outcome = EAgentRecordRestoreOutcome::SkippedDeletedWorldObject;
			return Report;

		case ERestoreDisposition::ApplyPreState:
			break;
		}

		// An object deleted during the window is still alive here (this store
		// holds a hard reference); bring it back before applying state.
		if (!IsValid(Object))
		{
			Object->ClearGarbage();
		}

		OutRecordsToReadBack.Add({&Record, Object});

		Report.Outcome = EAgentRecordRestoreOutcome::Restored;
		return Report;
	}

	void FAgentUndoRecordStore::AppendHeldCaptures(FAgentHeldCaptures& OutHeldCaptures) const
	{
		check(IsInGameThread());
		for (const TUniquePtr<FAgentObjectRecord>& Record : Records)
		{
			// An excluded record is identity-only and never restored, so it holds
			// no state another store's restore could overwrite, and blocking one
			// on its account would spare a record for nothing.
			if (Record->bExcluded)
			{
				continue;
			}
			if (const UObject* Object = Record->ObjectRef.Get())
			{
				uint64& HeldSequence = OutHeldCaptures.FindOrAdd(Object, 0);
				HeldSequence = FMath::Max(HeldSequence, Record->LastTouchSequence);
			}
		}
	}

	void FAgentUndoRecordStore::BlockSupersededRestores(const FAgentHeldCaptures& HeldCaptures)
	{
		check(IsInGameThread());
		for (const TUniquePtr<FAgentObjectRecord>& Record : Records)
		{
			const UObject* Object = Record->ObjectRef.Get();
			if (!Object)
			{
				continue;
			}
			const uint64* HeldSequence = HeldCaptures.Find(Object);
			// A created object's restore is a teardown, and it takes everything
			// inside the object with it, so a capture holding one of its inners -
			// a component of an actor the agent made - is holding state this
			// record would destroy just as surely as the object itself, whenever
			// that capture was taken.
			//
			// TODO: the reverse is not covered. A created inner whose outer this
			// store is sparing survives its outer's rescue only by chance, so a
			// spared actor can lose a component the same window created.
			if ((HeldSequence && *HeldSequence > Record->CaptureSequence)
				|| (Record->bCreatedInWindow
					&& AgentUndoRecords::HoldsAnyInnerOf(HeldCaptures, *Object)))
			{
				Record->bSupersededElsewhere = true;
			}
		}
	}

	int32 FAgentUndoRecordStore::Num() const
	{
		return Records.Num();
	}

	bool FAgentUndoRecordStore::IsEmpty() const
	{
		return Records.IsEmpty();
	}

	void FAgentUndoRecordStore::Reset()
	{
		check(IsInGameThread());
		Records.Reset();
		RecordIndexByObject.Reset();
		KeptCreatedObjects.Reset();
	}

	TArray<FAgentUnrestoredRecord> FAgentUndoRecordStore::CollectUnrestoredRecords() const
	{
		TArray<FAgentUnrestoredRecord> Unrestored;
		Unrestored.Reserve(Records.Num());
		for (const TUniquePtr<FAgentObjectRecord>& Record : Records)
		{
			FAgentUnrestoredRecord& Entry = Unrestored.AddDefaulted_GetRef();
			UObject* Object = Record->ObjectRef.Get();
			Entry.Object = Object;
			Entry.ObjectPathWhenDropped =
				Object ? Object->GetPathName() : Record->ObjectPathAtCapture;
		}
		return Unrestored;
	}

	bool FAgentUndoRecordStore::IsClassExcluded(const UClass* Class) const
	{
		if (!Class)
		{
			return false;
		}
		for (const UClass* ExcludedClass : ExcludedClasses)
		{
			if (Class->IsChildOf(ExcludedClass))
			{
				return true;
			}
		}
		return false;
	}

	TSet<FString> FAgentUndoRecordStore::GetTouchedPackageNames() const
	{
		TSet<FString> PackageNames;
		for (const TUniquePtr<FAgentObjectRecord>& Record : Records)
		{
			if (!Record->PackageNameAtCapture.IsEmpty())
			{
				PackageNames.Add(Record->PackageNameAtCapture);
			}
		}
		return PackageNames;
	}

	TArray<UObject*> FAgentUndoRecordStore::GetTouchedAssets(
		TConstArrayView<FAgentUndoRecordStore*> Stores)
	{
		check(IsInGameThread());
		// A record in one store can be inside an object another store's call kept.
		const TSet<FObjectKey> KeptCreated = CollectKeptCreated(Stores);
		TArray<UObject*> Assets;
		for (const FAgentUndoRecordStore* Store : Stores)
		{
			if (!Store)
			{
				continue;
			}
			for (const TUniquePtr<FAgentObjectRecord>& Record : Store->Records)
			{
				const UObject* Object = Record->ObjectRef.Get();
				// A kept object is left as the call left it, so nothing of it was restored.
				if (!Object || AgentUndoRecords::IsWithinAnyOf(KeptCreated, *Object))
				{
					continue;
				}
				UObject* TopLevelObject = Object->GetOutermostObject();
				if (TopLevelObject && TopLevelObject->IsAsset())
				{
					Assets.AddUnique(TopLevelObject);
				}
			}
		}
		return Assets;
	}

	TUniquePtr<FAgentUndoRecordStore> FAgentUndoRecordStore::ExtractRecordsInPackages(
		const TSet<FString>& LongPackageNames)
	{
		check(IsInGameThread());
		TUniquePtr<FAgentUndoRecordStore> Extracted = MakeUnique<FAgentUndoRecordStore>();
		Extracted->ExcludedClasses = ExcludedClasses;
		if (LongPackageNames.IsEmpty())
		{
			return Extracted;
		}

		// Keyed by record, so a record whose object no longer resolves keeps
		// its first-touch entry.
		TMap<const FAgentObjectRecord*, FObjectKey> KeyByRecord;
		for (const TPair<FObjectKey, int32>& Pair : RecordIndexByObject)
		{
			KeyByRecord.Add(Records[Pair.Value].Get(), Pair.Key);
		}

		TArray<TUniquePtr<FAgentObjectRecord>> KeptRecords;
		for (TUniquePtr<FAgentObjectRecord>& Record : Records)
		{
			if (LongPackageNames.Contains(Record->PackageNameAtCapture))
			{
				Extracted->Records.Add(MoveTemp(Record));
			}
			else
			{
				KeptRecords.Add(MoveTemp(Record));
			}
		}
		Records = MoveTemp(KeptRecords);

		const auto ReindexRecords = [&KeyByRecord](FAgentUndoRecordStore& Store)
		{
			Store.RecordIndexByObject.Reset();
			for (int32 RecordIndex = 0; RecordIndex < Store.Records.Num(); ++RecordIndex)
			{
				if (const FObjectKey* Key = KeyByRecord.Find(Store.Records[RecordIndex].Get()))
				{
					Store.RecordIndexByObject.Add(*Key, RecordIndex);
				}
			}
		};
		ReindexRecords(*this);
		ReindexRecords(*Extracted);
		return Extracted;
	}

	int32 FAgentUndoRecordStore::RemapReinstancedObjects(
		const TMap<UObject*, UObject*>& OldToNewInstances)
	{
		check(IsInGameThread());
		if (OldToNewInstances.IsEmpty() || Records.IsEmpty())
		{
			return 0;
		}

		int32 NumRemappedRecords = 0;
		for (const TUniquePtr<FAgentObjectRecord>& Record : Records)
		{
			AgentUndoRecords::FAgentReinstanceRemapCollector Collector(OldToNewInstances);
			Record->ObjectRef.AddReferencedObjects(Collector);
			const bool bRecordObjectRemapped = Collector.NumRemapped > 0;
			for (UE::Transaction::FPersistentObjectRef& ReferencedObject :
				Record->PreState.ReferencedObjects)
			{
				ReferencedObject.AddReferencedObjects(Collector);
			}
			if (bRecordObjectRemapped)
			{
				++NumRemappedRecords;
			}
		}

		// A replacement stands in for the kept object it replaced.
		for (const TPair<UObject*, UObject*>& OldToNew : OldToNewInstances)
		{
			if (OldToNew.Value && KeptCreatedObjects.Remove(FObjectKey(OldToNew.Key)) > 0)
			{
				KeptCreatedObjects.Add(FObjectKey(OldToNew.Value));
			}
		}

		// Remapped records now resolve to the replacement instances.
		RebuildRecordIndex();
		return NumRemappedRecords;
	}

	void FAgentUndoRecordStore::RebuildRecordIndex()
	{
		RecordIndexByObject.Reset();
		for (int32 RecordIndex = 0; RecordIndex < Records.Num(); ++RecordIndex)
		{
			if (const UObject* Object = Records[RecordIndex]->ObjectRef.Get())
			{
				RecordIndexByObject.Add(FObjectKey(Object), RecordIndex);
			}
		}
	}

	SIZE_T FAgentUndoRecordStore::GetApproximateSizeBytes() const
	{
		SIZE_T TotalBytes = 0;
		for (const TUniquePtr<FAgentObjectRecord>& Record : Records)
		{
			TotalBytes += static_cast<SIZE_T>(Record->PreState.SerializedData.Num());
			if (Record->AnnotationAtCapture.IsSet())
			{
				TotalBytes +=
					static_cast<SIZE_T>(Record->AnnotationAtCapture->SerializedData.Num());
			}
		}
		return TotalBytes;
	}

	void FAgentUndoRecordStore::AddReferencedObjects(FReferenceCollector& Collector)
	{
		// Extra excluded classes may be Blueprint-generated; keep them alive so
		// IsClassExcluded never compares against a collected class.
		Collector.AddReferencedObjects(ExcludedClasses);
		for (const TUniquePtr<FAgentObjectRecord>& Record : Records)
		{
			Record->ObjectRef.AddReferencedObjects(Collector);
			for (UE::Transaction::FPersistentObjectRef& ReferencedObject :
				Record->PreState.ReferencedObjects)
			{
				ReferencedObject.AddReferencedObjects(Collector);
			}
		}
	}

	bool FAgentUndoRecordStore::HoldsAnyObjectWithin(const UObject& Outer)
	{
		check(IsInGameThread());
		AgentUndoRecords::FAgentObjectWithinCollector Collector(Outer);
		AddReferencedObjects(Collector);
		return Collector.bFoundObjectWithin;
	}

	FString FAgentUndoRecordStore::GetReferencerName() const
	{
		return TEXT("UE::ToolsetRegistry::FAgentUndoRecordStore");
	}

	FAgentUndoRecordStore::FAgentObjectRecord* FAgentUndoRecordStore::FindRecord(
		const UObject* Object)
	{
		const int32* Index = RecordIndexByObject.Find(FObjectKey(Object));
		return Index ? Records[*Index].Get() : nullptr;
	}

	bool FAgentUndoRecordStore::IsAddressableByAgent(const UObject& Object) const
	{
		if (Object.IsIn(GetTransientPackage()))
		{
			return false;
		}
		// Stops at the package: a package the call created holds its asset
		// without hiding it, since the asset is what the agent names.
		for (const UObject* Outer = Object.GetOuter();
			Outer && !Outer->IsA<UPackage>();
			Outer = Outer->GetOuter())
		{
			const int32* Index = RecordIndexByObject.Find(FObjectKey(Outer));
			if (Index && Records[*Index]->bCreatedInWindow)
			{
				return false;
			}
		}
		return true;
	}

	TSet<FObjectKey> FAgentUndoRecordStore::CollectKeptCreated(
		TConstArrayView<FAgentUndoRecordStore*> Stores)
	{
		TSet<FObjectKey> KeptCreated;
		for (const FAgentUndoRecordStore* Store : Stores)
		{
			if (Store)
			{
				KeptCreated.Append(Store->KeptCreatedObjects);
			}
		}
		return KeptCreated;
	}

} // namespace UE::ToolsetRegistry
