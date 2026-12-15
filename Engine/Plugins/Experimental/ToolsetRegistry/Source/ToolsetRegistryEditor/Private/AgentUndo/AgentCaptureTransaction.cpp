// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AgentUndo/AgentCaptureTransaction.h"

#include "Editor.h"
#include "Editor/EditorEngine.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"
#include "UObject/Package.h"
#include "UObject/UObjectHash.h"

#include "AgentUndo/AgentUndoRecords.h"

namespace UE::ToolsetRegistry
{

void FAgentCaptureTransaction::SaveObject(UObject* Object)
{
	if (const TSharedPtr<FAgentUndoRecordStore> Store = RecordStore.Pin(); Store && Object)
	{
		Store->CaptureObject(Object);
	}
	FTransaction::SaveObject(Object);
}

void FAgentCaptureTransaction::SaveArray(
	UObject* Object, FScriptArray* Array, int32 Index, int32 Count, int32 Oper,
	int32 ElementSize, uint32 ElementAlignment, STRUCT_DC DefaultConstructor,
	STRUCT_AR Serializer, STRUCT_DTOR Destructor)
{
	if (const TSharedPtr<FAgentUndoRecordStore> Store = RecordStore.Pin(); Store && Object)
	{
		Store->CaptureObject(Object);
	}
	// Deliberately record the whole object instead of delegating to
	// FTransaction::SaveArray: an array-delta record stores a raw FScriptArray*
	// computed as an offset into the live object, which dangles if the object
	// is reinstanced during the window (the reference remap cannot see it).
	FTransaction::SaveObject(Object);
}

void FAgentCaptureTransaction::StoreUndo(UObject* Object, TUniquePtr<FChange> UndoChange)
{
	if (const TSharedPtr<FAgentUndoRecordStore> Store = RecordStore.Pin(); Store && Object)
	{
		Store->CaptureObject(Object);
		Store->MarkChangedOutsideState(Object);
	}
	FTransaction::StoreUndo(Object, MoveTemp(UndoChange));
}

// Objects carrying any of these flags are never agent world edits. Checked at
// creation time to keep the tracked set small (Blueprint compiles and imports
// create large numbers of transient and loaded objects).
static constexpr EObjectFlags AgentIgnoredObjectFlags =
	RF_Transient | RF_WasLoaded | RF_ClassDefaultObject | RF_ArchetypeObject;

// An object created without these flags that has one by the flush was taken
// over by the editor during the window: a save flags what it writes as loaded,
// and an editor cache flags its scratch objects transient. The editor goes on
// using what it took over, so the rollback keeps it whole.
static constexpr EObjectFlags AgentTakenOverObjectFlags = RF_Transient | RF_WasLoaded;

// An object created inside a transient outer belongs to that outer, whose
// creator kept it out of the transaction: a level's Scene Graph actor spawns
// transient and builds its root entity before it becomes persistent. The
// rollback never destroys the outer, so it leaves what the outer holds too.
// The package is not checked; the transient package holds ordinary objects.
static bool IsInTransientOuter(const UObjectBase& Object)
{
	for (const UObject* Outer = Object.GetOuter(); Outer && !Outer->IsA<UPackage>();
		Outer = Outer->GetOuter())
	{
		if (Outer->HasAnyFlags(RF_Transient))
		{
			return true;
		}
	}
	return false;
}

FAgentCreatedObjectTracker::FAgentCreatedObjectTracker(const UTransactor* InOwningBuffer)
	: OwningBuffer(InOwningBuffer)
{
	check(IsInGameThread());
	GUObjectArray.AddUObjectCreateListener(this);
	bRegistered = true;
}

FAgentCreatedObjectTracker::~FAgentCreatedObjectTracker()
{
	Unregister();
}

void FAgentCreatedObjectTracker::NotifyUObjectCreated(const UObjectBase* Object, int32 Index)
{
	// Off-thread creation is async loading, never an agent world edit.
	if (!IsInGameThread())
	{
		return;
	}

	// Calls overlap, so every open call's tracker sees this. The creation belongs
	// to whichever one has its buffer installed. A tracker with no buffer claims
	// nothing, which a bare inequality would not give when both sides are null.
	if (!OwningBuffer || !GEditor || GEditor->Trans != OwningBuffer)
	{
		return;
	}
	const UObject* CreatedObject = static_cast<const UObject*>(Object);
	if (CreatedObject->HasAnyFlags(AgentIgnoredObjectFlags) || IsInTransientOuter(*CreatedObject))
	{
		return;
	}
	CreatedObjects.Add(FWeakObjectPtr(CreatedObject), AllocateAgentCaptureSequence());
}

void FAgentCreatedObjectTracker::OnUObjectArrayShutdown()
{
	Unregister();
}

void FAgentCreatedObjectTracker::HandleObjectsReinstanced(
	const TMap<UObject*, UObject*>& OldToNewInstances)
{
	check(IsInGameThread());
	for (const TPair<UObject*, UObject*>& OldToNew : OldToNewInstances)
	{
		if (!OldToNew.Value)
		{
			continue;
		}
		const FWeakObjectPtr OldObject(OldToNew.Key);
		const FWeakObjectPtr NewObject(OldToNew.Value);

		// The reinstancer created the replacement, so it is in the tracked set,
		// but it stands in for an object that may predate the window. A
		// replacement for a tracked object takes over its creation sequence,
		// since that is when the object it stands in for came to exist.
		CreatedObjects.Remove(NewObject);
		uint64 OldCreationSequence = 0;
		if (CreatedObjects.RemoveAndCopyValue(OldObject, OldCreationSequence))
		{
			CreatedObjects.Add(NewObject, OldCreationSequence);
		}

		// The store's record moves to the replacement, so the recheck does too.
		const int32 FlushedIndex = FlushedCreatedObjects.IndexOfByKey(OldObject);
		if (FlushedIndex != INDEX_NONE)
		{
			FlushedCreatedObjects[FlushedIndex] = NewObject;
		}
	}
}

void FAgentCreatedObjectTracker::FlushTo(FAgentUndoRecordStore& Store)
{
	check(IsInGameThread());
	// A flush can come before the window ends, when another call's rollback
	// needs to know what this call holds, and the call can still save an object
	// that flush marked created.
	FlushedCreatedObjects.RemoveAll([&Store](const FWeakObjectPtr& FlushedObject)
	{
		UObject* Object = FlushedObject.Get();
		if (Object && Object->HasAnyFlags(AgentTakenOverObjectFlags))
		{
			// A record the store has dropped since, as it does when the editor
			// resets undo, is no longer the store's to keep.
			if (Store.IsMarkedCreated(*Object))
			{
				Store.MarkKeptCreated(Object);
			}
			return true;
		}
		return Object == nullptr;
	});
	// Taken first, so an asset can be matched to its package whichever of the
	// two the map yields first.
	for (const TPair<FWeakObjectPtr, uint64>& CreatedObject : CreatedObjects)
	{
		if (const UPackage* Package = Cast<UPackage>(CreatedObject.Key.Get()))
		{
			CreatedPackages.Add(FObjectKey(Package));
		}
	}
	TMap<FWeakObjectPtr, uint64> NotYetTransactional;
	for (const TPair<FWeakObjectPtr, uint64>& CreatedObject : CreatedObjects)
	{
		UObject* Object = CreatedObject.Key.Get();
		if (!Object)
		{
			// Died during the window; there is nothing to roll back.
			continue;
		}
		if (Object->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject))
		{
			continue;
		}
		// An asset utility can create an asset without RF_Transactional while
		// the asset's constructor creates transactional objects inside it.
		// Destroying only those would leave the asset without them.
		if (!Object->HasAnyFlags(RF_Transactional) && !IsAssetInNewPackage(*Object))
		{
			// Objects are often made transactional after construction, so a
			// flush before the call closes must not forget this one.
			NotYetTransactional.Add(CreatedObject.Key, CreatedObject.Value);
			continue;
		}
		if (Object->HasAnyFlags(AgentTakenOverObjectFlags))
		{
			Store.MarkKeptCreated(Object);
			continue;
		}
		Store.MarkCreated(Object, CreatedObject.Value);
		FlushedCreatedObjects.Add(CreatedObject.Key);
	}
	CreatedObjects = MoveTemp(NotYetTransactional);
}

void FAgentCreatedObjectTracker::ForgetTrackedObjects()
{
	check(IsInGameThread());
	CreatedObjects.Reset();
}

void FAgentCreatedObjectTracker::ForgetObjectsHolding(const FAgentHeldCaptures& KeptCaptures)
{
	check(IsInGameThread());
	for (auto It = CreatedObjects.CreateIterator(); It; ++It)
	{
		const UObject* Created = It->Key.Get();
		if (!Created)
		{
			continue;
		}
		for (const TPair<const UObject*, uint64>& KeptCapture : KeptCaptures)
		{
			if (KeptCapture.Key
				&& (KeptCapture.Key == Created || KeptCapture.Key->IsIn(Created)))
			{
				It.RemoveCurrent();
				break;
			}
		}
	}
}

bool FAgentCreatedObjectTracker::IsAssetInNewPackage(const UObject& Object) const
{
	const UPackage* Package = Cast<UPackage>(Object.GetOuter());
	if (!Package || Package == GetTransientPackage() || !Object.HasAnyFlags(RF_Public))
	{
		return false;
	}
	if (CreatedPackages.Contains(FObjectKey(Package)))
	{
		return true;
	}
	// A rollback leaves alive a package it emptied, so an asset tool creating
	// the asset again finds the package rather than creating it.
	bool bHoldsOlderObject = false;
	ForEachObjectWithPackage(Package,
		[this, &Object, &bHoldsOlderObject](UObject* PackageObject)
		{
			if (PackageObject == &Object
				|| PackageObject->IsIn(&Object)
				|| PackageObject->HasAnyFlags(RF_Transient)
				|| WasCreatedInWindow(*PackageObject))
			{
				return true;
			}
			bHoldsOlderObject = true;
			return false;
		},
		EGetObjectsFlags::IncludeNestedObjects, RF_NoFlags, EInternalObjectFlags::Garbage);
	return !bHoldsOlderObject;
}

bool FAgentCreatedObjectTracker::WasCreatedInWindow(const UObject& Object) const
{
	const FWeakObjectPtr WeakObject(&Object);
	return CreatedObjects.Contains(WeakObject) || FlushedCreatedObjects.Contains(WeakObject);
}

void FAgentCreatedObjectTracker::Unregister()
{
	if (bRegistered)
	{
		GUObjectArray.RemoveUObjectCreateListener(this);
		bRegistered = false;
	}
}

} // namespace UE::ToolsetRegistry
