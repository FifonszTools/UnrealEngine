// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "UObject/ObjectTraceReferences.h"

#if WITH_DEV_AUTOMATION_TESTS && UE_UOBJECT_TRACE_REFERENCES_ENABLED

#include "Algo/Count.h"
#include "Containers/Map.h"
#include "Misc/ScopeExit.h"
#include "UObject/GarbageCollectionTesting.h"
#include "UObject/GCObject.h"
#include "UObject/GCScopeLock.h"
#include "UObject/Package.h"
#include "UObject/UObjectArray.h"
#include "UObject/UObjectGlobals.h"

namespace UE::Trace::ObjectTracePrivate::ObjectTraceReferencesTest
{

class FRecordingSink final : public IObjectReferenceSink
{
public:
	struct FReference
	{
		uint32 ReferencerId;
		uint32 ObjectId;
		uint16 LabelId;
	};

	virtual void OnLabel(uint16 LabelId, FName Name) override
	{
		Labels.Add(LabelId, Name);
	}

	virtual void OnExternalReferencer(uint32 Id, const FString& Name) override
	{
		ExternalReferencers.Add(Id, Name);
	}

	virtual void OnReferences(uint32 ReferencerId, TConstArrayView<uint32> ObjectIds, TConstArrayView<uint16> LabelIds) override
	{
		for (int32 Index = 0; Index < ObjectIds.Num(); ++Index)
		{
			References.Add(FReference{ ReferencerId, ObjectIds[Index], LabelIds[Index] });
		}
	}

	virtual void OnGCInfo(uint32 ObjectId, EObjectGCInfoFlags Flags, int32 RefCount, uint32 ClusterRootId) override
	{
		GCInfoFlags.Add(ObjectId, Flags);
	}

	/** The label of the reference from ReferencerId to ObjectId, NAME_None for none, or an empty optional if there is no such reference. */
	TOptional<FName> FindReference(uint32 ReferencerId, uint32 ObjectId) const
	{
		for (const FReference& Reference : References)
		{
			if (Reference.ReferencerId == ReferencerId && Reference.ObjectId == ObjectId)
			{
				const FName* Label = Labels.Find(Reference.LabelId);
				return Label ? *Label : FName();
			}
		}
		return {};
	}

	int32 CountReferencesFrom(uint32 ReferencerId) const
	{
		return int32(Algo::CountIf(References, [ReferencerId](const FReference& Reference) { return Reference.ReferencerId == ReferencerId; }));
	}

	TMap<uint16, FName> Labels;
	TMap<uint32, FString> ExternalReferencers;
	TArray<FReference> References;
	TMap<uint32, EObjectGCInfoFlags> GCInfoFlags;
};

class FTestGCObject final : public FGCObject
{
public:
	explicit FTestGCObject(UObject* InHeld)
		: Held(InHeld)
	{
	}

	virtual void AddReferencedObjects(FReferenceCollector& Collector) override
	{
		Collector.AddReferencedObject(Held);
	}

	virtual FString GetReferencerName() const override
	{
		return TEXT("ObjectTraceReferencesTestGCObject");
	}

	TObjectPtr<UObject> Held;
};

} // namespace UE::Trace::ObjectTracePrivate::ObjectTraceReferencesTest

////////////////////////////////////////////////////////////////////////////////////////////////////
// The references a snapshot traces: A -> B, A -> C and B -> C through the Children array, and an FGCObject holding C.
// The editor has no permanent pool or clusters, so those parts are covered on a cooked client only.
////////////////////////////////////////////////////////////////////////////////////////////////////

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FObjectTraceReferencesTest,
	"System.CoreUObject.ObjectTrace.References",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FObjectTraceReferencesTest::RunTest(const FString& Parameters)
{
	using namespace UE::Trace::ObjectTracePrivate;
	using namespace UE::Trace::ObjectTracePrivate::ObjectTraceReferencesTest;

	UObjectReachabilityStressData* A = NewObject<UObjectReachabilityStressData>(GetTransientPackage(), NAME_None, RF_Transient);
	UObjectReachabilityStressData* B = NewObject<UObjectReachabilityStressData>(GetTransientPackage(), NAME_None, RF_Transient);
	UObjectReachabilityStressData* C = NewObject<UObjectReachabilityStressData>(GetTransientPackage(), NAME_None, RF_Transient);
	A->Children = { B, C };
	B->Children = { C };
	A->AddToRoot();
	FTestGCObject GCObject(C);
	ON_SCOPE_EXIT
	{
		A->RemoveFromRoot();
	};

	const uint32 IdA = A->GetUniqueID();
	const uint32 IdB = B->GetUniqueID();
	const uint32 IdC = C->GetUniqueID();
	const FName ChildrenName(TEXT("Children"));

	TArray<UObject*> Referencers = { A, B, C, FGCObject::GGCObjectReferencer };
	FRecordingSink Sink;
	FGCCSyncObject::Get().GCLock();
	const FObjectReferenceStats Stats = CollectObjectReferences(Referencers, Sink);
	FGCCSyncObject::Get().GCUnlock();

	TestEqual(TEXT("A references B through Children"), Sink.FindReference(IdA, IdB).Get(NAME_None).ToString(), ChildrenName.ToString());
	TestEqual(TEXT("A references C through Children"), Sink.FindReference(IdA, IdC).Get(NAME_None).ToString(), ChildrenName.ToString());
	TestEqual(TEXT("B references C through Children"), Sink.FindReference(IdB, IdC).Get(NAME_None).ToString(), ChildrenName.ToString());
	TestEqual(TEXT("A's references, its outer and class left out"), Sink.CountReferencesFrom(IdA), 2);
	TestEqual(TEXT("C references nothing"), Sink.CountReferencesFrom(IdC), 0);

	const uint32* GCObjectId = Sink.ExternalReferencers.FindKey(TEXT("ObjectTraceReferencesTestGCObject"));
	if (TestNotNull(TEXT("The FGCObject is an external referencer"), GCObjectId))
	{
		TestTrue(TEXT("Its id is marked as external"), (*GCObjectId & ExternalReferencerIdBit) != 0);
		TestEqual(TEXT("The FGCObject references C"), Sink.FindReference(*GCObjectId, IdC).Get(NAME_None).ToString(), FString(TEXT("AddReferencedObjects")));
	}

	const EObjectGCInfoFlags* AFlags = Sink.GCInfoFlags.Find(IdA);
	TestTrue(TEXT("A is a root, through the root set"), AFlags && EnumHasAllFlags(*AFlags, EObjectGCInfoFlags::Root | EObjectGCInfoFlags::RootSet));
	TestFalse(TEXT("B has no GC info"), Sink.GCInfoFlags.Contains(IdB));
	// Without a permanent pool (the editor) the GC object referencer is a snapshot object, so its root flag must be traced.
	const int32 GCObjectReferencerIndex = GUObjectArray.ObjectToIndex(FGCObject::GGCObjectReferencer);
	if (GCObjectReferencerIndex >= GUObjectArray.GetObjectArrayNumPermanent())
	{
		const EObjectGCInfoFlags* ReferencerFlags = Sink.GCInfoFlags.Find(uint32(GCObjectReferencerIndex));
		TestTrue(TEXT("The GC object referencer is a root"), ReferencerFlags && EnumHasAnyFlags(*ReferencerFlags, EObjectGCInfoFlags::Root));
	}
	TestEqual(TEXT("Stats count the external referencers"), int32(Stats.NumExternalReferencers), Sink.ExternalReferencers.Num());
	TestEqual(TEXT("Stats count the labels"), int32(Stats.NumLabels), Sink.Labels.Num());

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && UE_UOBJECT_TRACE_REFERENCES_ENABLED
