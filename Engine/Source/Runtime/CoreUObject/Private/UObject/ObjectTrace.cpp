// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UObject/ObjectTrace.h"

#if UE_UOBJECT_TRACE_ENABLED

#include "Containers/VersePath.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "HAL/ThreadHeartBeat.h"
#include "Logging/LogCategory.h"
#include "Misc/AssertionMacros.h"
#include "Misc/DelayedAutoRegister.h"
#include "ProfilingDebugging/MetricsTrace.h"
#include "ProfilingDebugging/StringsTrace.h"
#include "ProfilingDebugging/TraceAuxiliary.h"
#include "Serialization/AsyncPackageLoader.h"
#include "Trace/Config.h"
#include "Trace/Trace.inl"
#include "Templates/Casts.h"
#include "Templates/UniquePtr.h"
#include "UObject/Class.h"
#include "UObject/GarbageCollection.h"
#include "UObject/NameTypes.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"
#include "UObject/Package.h"
#include "UObject/UObjectArray.h"
#include "UObject/UObjectBaseUtility.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"

#if UE_UOBJECT_TRACE_REFERENCES_ENABLED
#include "Algo/BinarySearch.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Misc/StringBuilder.h"
#include "UObject/FastReferenceCollector.h"
#include "UObject/GarbageCollectionSchema.h"
#include "UObject/GCObject.h"
#include "UObject/GCScopeLock.h"
#include "UObject/ObjectTraceReferences.h"
#include "UObject/PropertyOptional.h"
#include "UObject/UnrealType.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogUObjectTrace, Log, All);

UE_TRACE_MINIMAL_CHANNEL_DEFINE(CoreUObjectChannel,
	"Information about the currently loaded UObjects. Used by Object Profiler and Memory Snapshot to explore memory usage.",
	false)

#if UE_TRACE_METRICS_ENABLED
// Defined in AsyncPackageLoader.cpp; not declared in a header. Null after ShutdownAsyncThread.
extern TUniquePtr<IAsyncPackageLoader> GPackageLoader;
#endif

namespace UE::Trace
{

////////////////////////////////////////////////////////////////////////////////////////////////////

UE_TRACE_MINIMAL_EVENT_BEGIN(CoreUObject, BeginSnapshot, NoSync)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint64, Cycle)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, SizeOfUObject)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, SizeOfUField)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, SizeOfUStruct)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, SizeOfUClass)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, SizeOfUFunction)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, SizeOfUPackage)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, ObjectArrayNum)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, ObjectArrayNumMinusAvailable)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, ObjectArrayNumPermanent)
UE_TRACE_MINIMAL_EVENT_END()

UE_TRACE_MINIMAL_EVENT_BEGIN(CoreUObject, EndSnapshot, NoSync)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint64, Cycle)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, MetricsCollectionId)
UE_TRACE_MINIMAL_EVENT_END()

UE_TRACE_MINIMAL_EVENT_BEGIN(CoreUObject, ObjectSpec, NoSync)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, Id)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, ClassId)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, OuterId)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, Flags)
	UE_TRACE_MINIMAL_EVENT_FIELD(UE::Trace::AnsiString, NameAnsi)
	UE_TRACE_MINIMAL_EVENT_FIELD(UE::Trace::WideString, NameWide)
UE_TRACE_MINIMAL_EVENT_END()

UE_TRACE_MINIMAL_EVENT_BEGIN(CoreUObject, VerseExtraSpec, NoSync)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, Id)
	UE_TRACE_MINIMAL_EVENT_FIELD(UE::Trace::WideString, Path)
UE_TRACE_MINIMAL_EVENT_END()

UE_TRACE_MINIMAL_EVENT_BEGIN(CoreUObject, ResourceSizeExtraSpec, NoSync)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, Id)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint64, SystemMemoryBytes) // exclusive estimated system memory
	UE_TRACE_MINIMAL_EVENT_FIELD(uint64, VideoMemoryBytes) // exclusive estimated video memory
UE_TRACE_MINIMAL_EVENT_END()

UE_TRACE_MINIMAL_EVENT_BEGIN(CoreUObject, TotalResourceSizeExtraSpec, NoSync)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, Id)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint64, SystemMemoryBytes) // total estimated system memory
	UE_TRACE_MINIMAL_EVENT_FIELD(uint64, VideoMemoryBytes) // total estimated video memory
UE_TRACE_MINIMAL_EVENT_END()

UE_TRACE_MINIMAL_EVENT_BEGIN(CoreUObject, FieldExtraSpec, NoSync)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, Id)
UE_TRACE_MINIMAL_EVENT_END()

UE_TRACE_MINIMAL_EVENT_BEGIN(CoreUObject, StructExtraSpec, NoSync)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, Id)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, SuperId)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, InheritanceSuperId)
	UE_TRACE_MINIMAL_EVENT_FIELD(int32, StructureSize)
UE_TRACE_MINIMAL_EVENT_END()

UE_TRACE_MINIMAL_EVENT_BEGIN(CoreUObject, ClassExtraSpec, NoSync)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, Id)
UE_TRACE_MINIMAL_EVENT_END()

UE_TRACE_MINIMAL_EVENT_BEGIN(CoreUObject, FunctionExtraSpec, NoSync)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, Id)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, Flags)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint8, NumParms)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint16, ParmsSize)
UE_TRACE_MINIMAL_EVENT_END()

UE_TRACE_MINIMAL_EVENT_BEGIN(CoreUObject, PackageExtraSpec, NoSync)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, Id)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint64, PackageId)
	UE_TRACE_MINIMAL_EVENT_FIELD(UE::Trace::WideString, LocalFullPath)
	UE_TRACE_MINIMAL_EVENT_FIELD(UE::Trace::WideString, SourcePackageName)
UE_TRACE_MINIMAL_EVENT_END()

UE_TRACE_MINIMAL_EVENT_BEGIN(CoreUObject, ObjectRef, NoSync)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, ReferencerId)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, ObjectId)
UE_TRACE_MINIMAL_EVENT_END()

#if UE_UOBJECT_TRACE_REFERENCES_ENABLED
// The strong references of one referencer. A referencer with many references is split over several events.
// ReferencerId is an object id, or an ObjectRefExternalReferencer id (high bit set) for an FGCObject.
UE_TRACE_MINIMAL_EVENT_BEGIN(CoreUObject, ObjectRefs, NoSync)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, ReferencerId)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32[], ObjectIds)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint16[], LabelIds)
UE_TRACE_MINIMAL_EVENT_END()

UE_TRACE_MINIMAL_EVENT_BEGIN(CoreUObject, ObjectRefLabel, NoSync)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint16, LabelId)
	UE_TRACE_MINIMAL_EVENT_FIELD(UE::Trace::AnsiString, Name)
UE_TRACE_MINIMAL_EVENT_END()

UE_TRACE_MINIMAL_EVENT_BEGIN(CoreUObject, ObjectRefExternalReferencer, NoSync)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, Id)
	UE_TRACE_MINIMAL_EVENT_FIELD(UE::Trace::WideString, Name)
UE_TRACE_MINIMAL_EVENT_END()

// Only for objects with a root flag, a refcount or a cluster. GCFlags are EObjectGCInfoFlags. ClusterRootId is the
// cluster root's id, the object's own id for a root, or -1.
UE_TRACE_MINIMAL_EVENT_BEGIN(CoreUObject, ObjectGCInfo, NoSync)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, Id)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, GCFlags)
	UE_TRACE_MINIMAL_EVENT_FIELD(int32, RefCount)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, ClusterRootId)
UE_TRACE_MINIMAL_EVENT_END()

UE_TRACE_MINIMAL_EVENT_BEGIN(CoreUObject, ObjectRefsSummary, NoSync)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint64, Cycles)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, NumReferencers)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, NumReferences)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, NumReferencesToPermanentObjects)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, NumReferencersSkipped)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, NumExternalReferencers)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, NumGCInfos)
	UE_TRACE_MINIMAL_EVENT_FIELD(uint32, NumLabels)
UE_TRACE_MINIMAL_EVENT_END()

#endif // UE_UOBJECT_TRACE_REFERENCES_ENABLED

static TAutoConsoleVariable<bool> CVarTraceSnapshotAllowReferencesAndGC(
	TEXT("obj.TraceSnapshot.AllowReferencesAndGC"),
	true,
	TEXT("Lets UObject Trace Snapshots trace object references and collect garbage first when asked (IncludeReferences, ")
	TEXT("CollectGarbageFirst). Turn it off to take every snapshot without both, for example if they stall a target."));

////////////////////////////////////////////////////////////////////////////////////////////////////

static FAutoConsoleCommand CVarStartCapturingUObjectTraceSnapshot(
	TEXT("obj.TraceSnapshot"),
	TEXT("Capture a UObject Trace Snapshot (minimal tracing). Optional args: totals, packages, skipped, garbage, refs, gc."),
	FConsoleCommandWithArgsDelegate::CreateLambda([](const TArray<FString>& Args)
		{
			EUObjectTraceFlags Options = EUObjectTraceFlags::None;
			for (const FString& Arg : Args)
			{
				if (Arg == TEXT("totals"))
				{
					Options = EUObjectTraceFlags(uint32(Options) | uint32(EUObjectTraceFlags::IncludeTotalResourceSizes));
				}
				else if (Arg == TEXT("packages"))
				{
					Options = EUObjectTraceFlags(uint32(Options) | uint32(EUObjectTraceFlags::IncludePackageTotalResourceSizes));
				}
				else if (Arg == TEXT("skipped"))
				{
					Options = EUObjectTraceFlags(uint32(Options) | uint32(EUObjectTraceFlags::IncludeSkipped));
				}
				else if (Arg == TEXT("garbage"))
				{
					Options = EUObjectTraceFlags(uint32(Options) | uint32(EUObjectTraceFlags::IncludeGarbage));
				}
				else if (Arg == TEXT("refs"))
				{
					Options = EUObjectTraceFlags(uint32(Options) | uint32(EUObjectTraceFlags::IncludeReferences));
				}
				else if (Arg == TEXT("gc"))
				{
					Options = EUObjectTraceFlags(uint32(Options) | uint32(EUObjectTraceFlags::CollectGarbageFirst));
				}
			}
			FUObjectTrace::StartCapturingSnapshot(Options);
		})
);

#if UE_UOBJECT_TRACE_REFERENCES_ENABLED
namespace ObjectTracePrivate
{

static FName GetMemberlessLabel(UE::GC::EMemberlessId Memberless)
{
	static const FName AddReferencedObjectsName(TEXT("AddReferencedObjects"));
	static const FName InitialReferenceName(TEXT("InitialReference"));
	static const FName ClassOuterName(TEXT("ClassOuter"));
	switch (Memberless)
	{
	case UE::GC::EMemberlessId::Collector: return AddReferencedObjectsName;
	case UE::GC::EMemberlessId::InitialReference: return InitialReferenceName;
	case UE::GC::EMemberlessId::ClassOuter: return ClassOuterName;
	default: return NAME_None;
	}
}

/**
 * Names the member that holds a reference, from the reference's address and the referencing class's reflected layout,
 * the same way in every build. Object and interface members are found by their offset, including those of inline
 * structs, static arrays and partials; inline struct members are named "Struct.Member". A reference anywhere in the
 * elements of an array, map or set, or in an optional's value, gets that member's name. Containers inside container
 * elements stay unlabelled.
 */
class FSlotLabelResolver
{
public:
	FName FindLabel(const UObject* Object, const void* Slot)
	{
		// A referencer's references arrive together, so the class rarely changes from one call to the next.
		const UClass* Class = Object->GetClass();
		if (Class != LastClass)
		{
			LastClass = Class;
			LastLayout = &GetLayout(Class);
		}
		const FStructLayout& Layout = *LastLayout;

		const uint8* ObjectBase = reinterpret_cast<const uint8*>(Object);
		const PTRINT Offset = static_cast<const uint8*>(Slot) - ObjectBase;
		// Partial members sit at negative offsets. Bounding by the slots also keeps the int32 cast exact.
		if (!Layout.Slots.IsEmpty() && Offset >= Layout.Slots[0].Offset && Offset <= Layout.Slots.Last().Offset)
		{
			const int32 Index = Algo::LowerBoundBy(Layout.Slots, int32(Offset), &FSlot::Offset);
			if (Layout.Slots[Index].Offset == int32(Offset))
			{
				return Layout.Slots[Index].Label;
			}
		}

		for (const FContainerMember& Container : Layout.Containers)
		{
			if (IsInContainer(Container, ObjectBase + Container.Offset, Slot))
			{
				return Container.Label;
			}
		}
		return NAME_None;
	}

private:
	struct FSlot
	{
		int32 Offset;
		FName Label;
	};

	enum class EContainerKind : uint8
	{
		Array,
		Map,
		Set,
		Optional,
	};

	struct FContainerMember
	{
		int32 Offset;
		EContainerKind Kind;
		const FProperty* Property;
		FName Label;
	};

	/** A class's or struct's reference-holding members, with offsets relative to it; inline structs are flattened in. */
	struct FStructLayout
	{
		TArray<FSlot> Slots; // sorted by offset
		TArray<FContainerMember> Containers;
	};

	static bool IsInContainer(const FContainerMember& Container, const uint8* ContainerPtr, const void* Slot)
	{
		const uint8* Begin = nullptr;
		int64 Size = 0;
		switch (Container.Kind)
		{
		case EContainerKind::Array:
		{
			const FScriptArray* Array = reinterpret_cast<const FScriptArray*>(ContainerPtr);
			Begin = static_cast<const uint8*>(Array->GetData());
			Size = int64(Array->Num()) * static_cast<const FArrayProperty*>(Container.Property)->Inner->GetElementSize();
			break;
		}
		case EContainerKind::Map:
		{
			// Map pairs and set elements are in one sparse array of GetMaxIndex() slots.
			const FMapProperty* MapProperty = static_cast<const FMapProperty*>(Container.Property);
			const FScriptMapHelper Helper(MapProperty, ContainerPtr);
			Begin = static_cast<const uint8*>(Helper.Map->GetData(0, Helper.MapLayout));
			Size = int64(Helper.GetMaxIndex()) * MapProperty->GetPairStride();
			break;
		}
		case EContainerKind::Set:
		{
			const FSetProperty* SetProperty = static_cast<const FSetProperty*>(Container.Property);
			const FScriptSetHelper Helper(SetProperty, ContainerPtr);
			Begin = static_cast<const uint8*>(Helper.Set->GetData(0, Helper.SetLayout));
			Size = int64(Helper.GetMaxIndex()) * SetProperty->GetStride();
			break;
		}
		case EContainerKind::Optional:
			Begin = ContainerPtr;
			Size = Container.Property->GetElementSize();
			break;
		}
		const uint8* Address = static_cast<const uint8*>(Slot);
		return Size > 0 && Address >= Begin && Address < Begin + Size;
	}

	const FStructLayout& GetLayout(const UStruct* Struct)
	{
		if (const TUniquePtr<FStructLayout>* Found = Layouts.Find(Struct))
		{
			return **Found;
		}

		// Starting from the super's layout makes each member's names once, where it is declared.
		const UStruct* SuperStruct = Struct->GetSuperStruct();
		TUniquePtr<FStructLayout> Layout = SuperStruct ? MakeUnique<FStructLayout>(GetLayout(SuperStruct)) : MakeUnique<FStructLayout>();
		// RefLink lists only the properties that hold references, inherited ones included.
		for (const FProperty* Property = Struct->RefLink; Property; Property = Property->NextRef)
		{
			if (Property->GetOwnerStruct() == Struct)
			{
				AddMember(*Layout, *Property);
			}
		}
		Layout->Slots.Sort([](const FSlot& A, const FSlot& B) { return A.Offset < B.Offset; });
		return *Layouts.Add(Struct, MoveTemp(Layout));
	}

	void AddMember(FStructLayout& Layout, const FProperty& Property)
	{
		const FName Name = Property.GetFName();
		for (int32 Index = 0; Index < Property.ArrayDim; ++Index)
		{
			const int32 Offset = Property.GetOffset_ForInternal() + Index * Property.GetElementSize();
			if (CastField<FObjectProperty>(&Property) || CastField<FInterfaceProperty>(&Property))
			{
				Layout.Slots.Add(FSlot{ Offset, Name });
			}
			else if (const FStructProperty* StructProperty = CastField<FStructProperty>(&Property))
			{
				const FStructLayout& Inner = GetLayout(StructProperty->Struct);
				for (const FSlot& InnerSlot : Inner.Slots)
				{
					Layout.Slots.Add(FSlot{ Offset + InnerSlot.Offset, MakeMemberPath(Name, InnerSlot.Label) });
				}
				for (const FContainerMember& InnerContainer : Inner.Containers)
				{
					Layout.Containers.Add(FContainerMember{ Offset + InnerContainer.Offset, InnerContainer.Kind, InnerContainer.Property, MakeMemberPath(Name, InnerContainer.Label) });
				}
			}
			else if (CastField<FArrayProperty>(&Property))
			{
				Layout.Containers.Add(FContainerMember{ Offset, EContainerKind::Array, &Property, Name });
			}
			else if (CastField<FMapProperty>(&Property))
			{
				Layout.Containers.Add(FContainerMember{ Offset, EContainerKind::Map, &Property, Name });
			}
			else if (CastField<FSetProperty>(&Property))
			{
				Layout.Containers.Add(FContainerMember{ Offset, EContainerKind::Set, &Property, Name });
			}
			else if (CastField<FOptionalProperty>(&Property))
			{
				Layout.Containers.Add(FContainerMember{ Offset, EContainerKind::Optional, &Property, Name });
			}
		}
	}

	static FName MakeMemberPath(FName StructMember, FName InnerMember)
	{
		TStringBuilder<256> Path;
		Path << StructMember << TEXT('.') << InnerMember;
		return FName(Path.ToView());
	}

	TMap<const UStruct*, TUniquePtr<FStructLayout>> Layouts;
	const UClass* LastClass = nullptr;
	const FStructLayout* LastLayout = nullptr;
};

class FObjectReferenceTracer;

struct FObjectReferenceTraceProcessor
{
	static constexpr EGCOptions Options = EGCOptions::None;

	FObjectReferenceTracer& Tracer;

	void BeginTimingObject(UObject* CurrentObject) {}
	void UpdateDetailedStats(UObject* CurrentObject) {}
	void LogDetailedStatsSummary() {}
	FORCEINLINE bool IsTimeLimitExceeded() const { return false; }
	void HandleTokenStreamObjectReference(UE::GC::FWorkerContext& Context, UObject* ReferencingObject, UObject*& Object, UE::GC::FMemberId MemberId, UE::GC::EOrigin Origin, bool bAllowReferenceElimination);
};

/** Treats weak references as weak, as garbage collection does, so they are not traced as strong ones. */
class FObjectReferenceTraceCollector final : public UE::GC::TDefaultCollector<FObjectReferenceTraceProcessor>
{
public:
	using UE::GC::TDefaultCollector<FObjectReferenceTraceProcessor>::TDefaultCollector;

	virtual bool MarkWeakObjectReferenceForClearing(UObject** WeakReference, UObject* ReferenceOwner) override
	{
		return true;
	}
};

class FObjectReferenceTracer
{
public:
	explicit FObjectReferenceTracer(IObjectReferenceSink& InSink)
		: Sink(InSink)
		, NumPermanentObjects(GUObjectArray.GetObjectArrayNumPermanent())
	{
	}

	FObjectReferenceStats Collect(TArray<UObject*>& Referencers)
	{
		// The permanent ones, only ever the GC object referencer, aren't in the analysis' object range.
		for (UObject* Referencer : Referencers)
		{
			if (GUObjectArray.ObjectToIndex(Referencer) >= NumPermanentObjects)
			{
				OutputGCInfo(Referencer);
			}
		}

		FObjectReferenceTraceProcessor Processor{ *this };
		UE::GC::FWorkerContext Context;
		Context.SetInitialObjectsUnpadded(Referencers);
		CollectReferences<FObjectReferenceTraceCollector>(Processor, Context);
		EndReferencer();

		Stats.NumExternalReferencers = uint32(ExternalReferencerIds.Num());
		Stats.NumLabels = uint32(LabelIdsByName.Num());
		return Stats;
	}

	void HandleReference(UE::GC::FWorkerContext& Context, UObject** Slot, UE::GC::FMemberId MemberId)
	{
		if (MemberId.IsMemberless())
		{
			const UE::GC::EMemberlessId Memberless = MemberId.AsMemberless();
			if (Memberless == UE::GC::EMemberlessId::Class ||
				Memberless == UE::GC::EMemberlessId::Outer ||
				Memberless == UE::GC::EMemberlessId::ExternalPackage)
			{
				return;
			}
		}

		UObject* ReferencingObject = Context.GetReferencingObject();
		const uint32 ReferencerId = GetReferencerId(ReferencingObject);
		if (ReferencerId != CurrentReferencerId)
		{
			EndReferencer();
			CurrentReferencerId = ReferencerId;
		}

		UObject* Object = *Slot;
		const int32 ObjectIndex = GUObjectArray.ObjectToIndex(Object);
		if (ObjectIndex < NumPermanentObjects)
		{
			++Stats.NumReferencesToPermanentObjects;
			return;
		}
		if (Object == ReferencingObject)
		{
			return;
		}

		// Keyed by member too, so a later member holding the same object (Owner after AttachmentReplication) keeps its label.
		const uint16 LabelId = GetLabelId(ReferencingObject, Slot, MemberId);
		bool bIsAlreadyInSet = false;
		CurrentReferences.Add((uint64(ObjectIndex) << 16) | LabelId, &bIsAlreadyInSet);
		if (bIsAlreadyInSet)
		{
			return;
		}

		PendingObjectIds.Add(uint32(ObjectIndex));
		PendingLabelIds.Add(LabelId);
		++Stats.NumReferences;
		if (PendingObjectIds.Num() >= MaxReferencesPerEvent)
		{
			OutputPendingReferences();
		}
	}

private:
	static constexpr uint32 InvalidId = uint32(-1);
	// Keeps each event well under the trace's auxiliary data limit.
	static constexpr int32 MaxReferencesPerEvent = 8192;
	// The analysis reserves the label ids from 0xFFF0 for edges of its own (Class, Outer, cluster).
	static constexpr int32 MaxLabelId = 0xFFEF;

	uint32 GetReferencerId(UObject* ReferencingObject)
	{
		if (ReferencingObject && ReferencingObject != FGCObject::GGCObjectReferencer)
		{
			return ReferencingObject->GetUniqueID();
		}

		FGCObject* SerializingObject = FGCObject::GGCObjectReferencer ? FGCObject::GGCObjectReferencer->GetCurrentlySerializingObject() : nullptr;
		if (uint32* FoundId = ExternalReferencerIds.Find(SerializingObject))
		{
			return *FoundId;
		}

		const uint32 Id = ExternalReferencerIdBit | uint32(ExternalReferencerIds.Num());
		ExternalReferencerIds.Add(SerializingObject, Id);
		Sink.OnExternalReferencer(Id, SerializingObject ? SerializingObject->GetReferencerName() : FString(TEXT("FGCObjectReferencer")));
		return Id;
	}

	uint16 GetLabelId(UObject* ReferencingObject, UObject** Slot, UE::GC::FMemberId MemberId)
	{
		if (MemberId.IsMemberless())
		{
			return GetLabelId(GetMemberlessLabel(MemberId.AsMemberless()));
		}
		if (!ReferencingObject || ReferencingObject == FGCObject::GGCObjectReferencer)
		{
			return 0;
		}
		return GetLabelId(SlotLabels.FindLabel(ReferencingObject, Slot));
	}

	uint16 GetLabelId(FName LabelName)
	{
		if (LabelName.IsNone())
		{
			return 0;
		}
		if (const uint16* FoundLabelId = LabelIdsByName.Find(LabelName))
		{
			return *FoundLabelId;
		}
		if (LabelIdsByName.Num() >= MaxLabelId)
		{
			return 0;
		}
		const uint16 LabelId = uint16(LabelIdsByName.Num() + 1);
		LabelIdsByName.Add(LabelName, LabelId);
		Sink.OnLabel(LabelId, LabelName);
		return LabelId;
	}

	void OutputGCInfo(UObject* Object)
	{
		const int32 ObjectIndex = GUObjectArray.ObjectToIndex(Object);
		const FUObjectItem& ObjectItem = *GUObjectArray.IndexToObject(ObjectIndex);
		const EObjectGCInfoFlags Flags = GetGCInfoFlags(ObjectItem);
		const int32 RefCount = ObjectItem.GetRefCount();
		const int32 OwnerIndex = ObjectItem.GetOwnerIndex();
		if (Flags == EObjectGCInfoFlags::None && RefCount == 0 && OwnerIndex == 0)
		{
			return;
		}

		// A cluster member holds its root's index; a root holds a negative cluster index.
		const uint32 ClusterRootId = OwnerIndex > 0 ? uint32(OwnerIndex) : (OwnerIndex < 0 ? uint32(ObjectIndex) : InvalidId);
		Sink.OnGCInfo(uint32(ObjectIndex), Flags, RefCount, ClusterRootId);
		++Stats.NumGCInfos;
	}

	static EObjectGCInfoFlags GetGCInfoFlags(const FUObjectItem& ObjectItem)
	{
		EObjectGCInfoFlags Flags = EObjectGCInfoFlags::None;
		const auto MapFlag = [&ObjectItem, &Flags](EInternalObjectFlags InternalFlags, EObjectGCInfoFlags TracedFlag)
		{
			if (ObjectItem.HasAnyFlags(InternalFlags))
			{
				Flags |= TracedFlag;
			}
		};
		MapFlag(EInternalObjectFlags_RootFlags, EObjectGCInfoFlags::Root);
		MapFlag(EInternalObjectFlags::RootSet, EObjectGCInfoFlags::RootSet);
		MapFlag(EInternalObjectFlags::Native, EObjectGCInfoFlags::Native);
		MapFlag(EInternalObjectFlags::Async | EInternalObjectFlags_AsyncLoading, EObjectGCInfoFlags::Async);
		MapFlag(EInternalObjectFlags::LoaderImport, EObjectGCInfoFlags::LoaderImport);
		MapFlag(EInternalObjectFlags::Borrowed, EObjectGCInfoFlags::Borrowed);
		MapFlag(EInternalObjectFlags::ClusterRoot, EObjectGCInfoFlags::ClusterRoot);
		return Flags;
	}

	void OutputPendingReferences()
	{
		if (PendingObjectIds.IsEmpty())
		{
			return;
		}
		Sink.OnReferences(CurrentReferencerId, PendingObjectIds, PendingLabelIds);
		PendingObjectIds.Reset();
		PendingLabelIds.Reset();
	}

	void EndReferencer()
	{
		if (CurrentReferencerId != InvalidId && !CurrentReferences.IsEmpty())
		{
			++Stats.NumReferencers;
		}
		OutputPendingReferences();
		CurrentReferences.Reset();
		CurrentReferencerId = InvalidId;
	}

	IObjectReferenceSink& Sink;
	int32 NumPermanentObjects;
	FObjectReferenceStats Stats;

	uint32 CurrentReferencerId = InvalidId;
	TSet<uint64> CurrentReferences; // (object index << 16) | label id
	TArray<uint32> PendingObjectIds;
	TArray<uint16> PendingLabelIds;

	TMap<FGCObject*, uint32> ExternalReferencerIds;
	TMap<FName, uint16> LabelIdsByName;
	FSlotLabelResolver SlotLabels;
};

void FObjectReferenceTraceProcessor::HandleTokenStreamObjectReference(UE::GC::FWorkerContext& Context, UObject* ReferencingObject, UObject*& Object, UE::GC::FMemberId MemberId, UE::GC::EOrigin Origin, bool bAllowReferenceElimination)
{
	if (Object)
	{
		Tracer.HandleReference(Context, &Object, MemberId);
	}
}

FObjectReferenceStats CollectObjectReferences(TArray<UObject*>& Referencers, IObjectReferenceSink& Sink)
{
	check(IsInGameThread());
	FObjectReferenceTracer Tracer(Sink);
	return Tracer.Collect(Referencers);
}

/** Sends what the tracer finds as CoreUObject trace events. */
class FObjectReferenceTraceSink final : public IObjectReferenceSink
{
public:
	virtual void OnLabel(uint16 LabelId, FName Name) override
	{
		TAnsiStringBuilder<128> NameBuilder;
		Name.TryAppendAnsiString(NameBuilder);
		UE_TRACE_MINIMAL_LOG(CoreUObject, ObjectRefLabel, CoreUObjectChannel)
			<< ObjectRefLabel.LabelId(LabelId)
			<< ObjectRefLabel.Name(NameBuilder.GetData(), NameBuilder.Len());
	}

	virtual void OnExternalReferencer(uint32 Id, const FString& Name) override
	{
		UE_TRACE_MINIMAL_LOG(CoreUObject, ObjectRefExternalReferencer, CoreUObjectChannel)
			<< ObjectRefExternalReferencer.Id(Id)
			<< ObjectRefExternalReferencer.Name(*Name, Name.Len());
	}

	virtual void OnReferences(uint32 ReferencerId, TConstArrayView<uint32> ObjectIds, TConstArrayView<uint16> LabelIds) override
	{
		UE_TRACE_MINIMAL_LOG(CoreUObject, ObjectRefs, CoreUObjectChannel)
			<< ObjectRefs.ReferencerId(ReferencerId)
			<< ObjectRefs.ObjectIds(ObjectIds.GetData(), ObjectIds.Num())
			<< ObjectRefs.LabelIds(LabelIds.GetData(), LabelIds.Num());
	}

	virtual void OnGCInfo(uint32 ObjectId, EObjectGCInfoFlags Flags, int32 RefCount, uint32 ClusterRootId) override
	{
		UE_TRACE_MINIMAL_LOG(CoreUObject, ObjectGCInfo, CoreUObjectChannel)
			<< ObjectGCInfo.Id(ObjectId)
			<< ObjectGCInfo.GCFlags(uint32(Flags))
			<< ObjectGCInfo.RefCount(RefCount)
			<< ObjectGCInfo.ClusterRootId(ClusterRootId);
	}
};

/**
 * Traces the references garbage collection would follow from every non-permanent object the snapshot traced, and from
 * the FGCObjects. Permanent objects are never collected and never traversed by garbage collection, so references from
 * and to them are left out, as are the Class and Outer references the ObjectSpec events already carry.
 */
static void TraceObjectReferences(EInternalObjectFlags SkippedObjectFlags)
{
	const uint64 StartCycles = FPlatformTime::Cycles64();

	TArray<UObject*> Referencers;
	uint32 NumReferencersSkipped = 0;
	const int32 NumPermanentObjects = GUObjectArray.GetObjectArrayNumPermanent();
	const int32 ObjectArrayNum = GUObjectArray.GetObjectArrayNum();
	Referencers.Reserve(ObjectArrayNum - NumPermanentObjects + 1);
	for (int32 ObjectIndex = NumPermanentObjects; ObjectIndex < ObjectArrayNum; ++ObjectIndex)
	{
		FUObjectItem* ObjectItem = GUObjectArray.IndexToObject(ObjectIndex);
		UObject* Object = ObjectItem ? static_cast<UObject*>(ObjectItem->GetObject()) : nullptr;
		if (!Object)
		{
			continue;
		}
		if (ObjectItem->HasAnyFlags(SkippedObjectFlags))
		{
			++NumReferencersSkipped;
			continue;
		}
		Referencers.Add(Object);
	}
	// In cooked builds the GC object referencer is in the permanent pool, which the loop skips, but it is how garbage
	// collection reaches FGCObjects. In the editor, where there is no permanent pool, the loop already added it.
	if (FGCObject::GGCObjectReferencer && GUObjectArray.ObjectToIndex(FGCObject::GGCObjectReferencer) < NumPermanentObjects)
	{
		Referencers.Add(FGCObject::GGCObjectReferencer);
	}

	FObjectReferenceTraceSink Sink;
	const FObjectReferenceStats Stats = CollectObjectReferences(Referencers, Sink);
	const uint64 Cycles = FPlatformTime::Cycles64() - StartCycles;

	UE_TRACE_MINIMAL_LOG(CoreUObject, ObjectRefsSummary, CoreUObjectChannel)
		<< ObjectRefsSummary.Cycles(Cycles)
		<< ObjectRefsSummary.NumReferencers(Stats.NumReferencers)
		<< ObjectRefsSummary.NumReferences(Stats.NumReferences)
		<< ObjectRefsSummary.NumReferencesToPermanentObjects(Stats.NumReferencesToPermanentObjects)
		<< ObjectRefsSummary.NumReferencersSkipped(NumReferencersSkipped)
		<< ObjectRefsSummary.NumExternalReferencers(Stats.NumExternalReferencers)
		<< ObjectRefsSummary.NumGCInfos(Stats.NumGCInfos)
		<< ObjectRefsSummary.NumLabels(Stats.NumLabels);

	UE_LOGF(LogUObjectTrace, Log, "UObject Trace Snapshot references traced in %.3f seconds (%u references from %u referencers, %u FGCObjects, %u to permanent objects left out).",
		(double)Cycles * FPlatformTime::GetSecondsPerCycle64(), Stats.NumReferences, Stats.NumReferencers, Stats.NumExternalReferencers, Stats.NumReferencesToPermanentObjects);
}

} // namespace ObjectTracePrivate
#endif // UE_UOBJECT_TRACE_REFERENCES_ENABLED

////////////////////////////////////////////////////////////////////////////////////////////////////
// FUObjectTrace
////////////////////////////////////////////////////////////////////////////////////////////////////

std::atomic<bool> FUObjectTrace::bIsCapturingSnapshot = false;
EInternalObjectFlags FUObjectTrace::UnsafeObjectFlags = EInternalObjectFlags::None;

FName FUObjectTrace::GetSnapshotMetricsReason()
{
	static const FName Reason(TEXT("MemorySnapshot"));
	return Reason;
}

void FUObjectTrace::StartCapturingSnapshot(EUObjectTraceFlags Options)
{
	check(IsInGameThread());

	if (bIsCapturingSnapshot)
	{
		UE_LOGF(LogUObjectTrace, Warning, "Already capturing a UObject Trace Snapshot.");
		return;
	}

	const uint32 ReferencesAndGCFlags = uint32(EUObjectTraceFlags::IncludeReferences) | uint32(EUObjectTraceFlags::CollectGarbageFirst);
	if ((uint32(Options) & ReferencesAndGCFlags) != 0 && !CVarTraceSnapshotAllowReferencesAndGC.GetValueOnGameThread())
	{
		UE_LOGF(LogUObjectTrace, Log, "obj.TraceSnapshot.AllowReferencesAndGC is off: the snapshot traces no references and collects no garbage first.");
		Options = EUObjectTraceFlags(uint32(Options) & ~ReferencesAndGCFlags);
	}

	if ((uint32(Options) & uint32(EUObjectTraceFlags::CollectGarbageFirst)) != 0)
	{
		const double CollectGarbageStartTime = FPlatformTime::Seconds();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);
		UE_LOGF(LogUObjectTrace, Log, "Collected garbage before the UObject Trace Snapshot in %.3f seconds.", FPlatformTime::Seconds() - CollectGarbageStartTime);
	}

	const bool bShouldToggleChannel = !CoreUObjectChannel.IsEnabled();
	if (bShouldToggleChannel)
	{
		const TCHAR* FailReason = nullptr;
		if (!CoreUObjectChannel.Toggle(true, &FailReason))
		{
			UE_LOGF(LogUObjectTrace, Error, "Failed to enable the CoreUObject trace channel.");
			return;
		}
	}

	// Walking every live object can take seconds on large worlds; that is expected, not a hang.
	FSlowHeartBeatScope SuspendHeartBeat;
	FDisableHitchDetectorScope SuspendGameThreadHitch;

	const uint64 StartTime = FPlatformTime::Cycles64();
	bIsCapturingSnapshot = true;
	OutputBeginSnapshot(Options);

	uint32 MetricsCollectionId = 0;
#if UE_TRACE_METRICS_ENABLED
	// Collected before the walk, which allocates while measuring and would otherwise inflate the process figures.
	MetricsCollectionId = FMetricsTrace::Collect(GetSnapshotMetricsReason(), EMetricsCollectFlags::EnableChannel);
#endif

	// Objects the engine's iterators hide are not fully constructed, are being written by the loading thread,
	// or are already dead. They are skipped unless IncludeSkipped asks for them; OutputObjectSpec then limits
	// them to the base event. Garbage objects are included if IncludeGarbage asks for them.
	const bool bIncludeSkipped = (uint32(Options) & uint32(EUObjectTraceFlags::IncludeSkipped)) != 0;
	const bool bIncludeGarbage = (uint32(Options) & uint32(EUObjectTraceFlags::IncludeGarbage)) != 0;
	UnsafeObjectFlags = GetObjectIteratorDefaultInternalExclusionFlags(EInternalObjectFlags::None);
	EInternalObjectFlags SkippedObjectFlags = bIncludeSkipped ? EInternalObjectFlags::None : UnsafeObjectFlags;
	if (!bIncludeGarbage)
	{
		SkippedObjectFlags |= EInternalObjectFlags::Garbage;
	}

	uint32 ObjectsTraced = 0;
	uint32 ObjectsSkipped = 0;
	const int32 ObjectArrayNum = GUObjectArray.GetObjectArrayNum();
	for (int32 ObjectIndex = 0; ObjectIndex < ObjectArrayNum; ++ObjectIndex)
	{
		const FUObjectItem* ObjectItem = GUObjectArray.IndexToObject(ObjectIndex);
		UObjectBase* Object = ObjectItem ? ObjectItem->GetObject() : nullptr;
		if (!Object)
		{
			continue;
		}

		if (ObjectItem->HasAnyFlags(SkippedObjectFlags))
		{
			++ObjectsSkipped;
			continue;
		}

		if (OutputObjectSpec(Object, Options))
		{
			++ObjectsTraced;
		}
	}

#if UE_UOBJECT_TRACE_REFERENCES_ENABLED
	if ((uint32(Options) & uint32(EUObjectTraceFlags::IncludeReferences)) != 0)
	{
		// Only the reference pass holds the GC lock: it runs the same code garbage collection runs under it, while the
		// object walk calls virtuals that can wait on async work, which may itself need the lock.
		FGCCSyncObject& GCSyncObject = FGCCSyncObject::Get();
		if (ensureMsgf(!IsGarbageCollecting() && !GCSyncObject.IsGCLocked(), TEXT("A UObject Trace Snapshot can't trace references during garbage collection; they are left out.")))
		{
			// The objects the walk includes with IncludeSkipped stay out: visiting their references calls AddReferencedObjects,
			// which isn't safe while they're unreachable, under construction or being loaded. Garbage stays out unless
			// IncludeGarbage is set, although with gc.GarbageEliminationEnabled off, garbage collection keeps garbage that a
			// non-Blueprint reference holds, and what that garbage holds.
			const EInternalObjectFlags UnsafeReferencerFlags = UnsafeObjectFlags | (bIncludeGarbage ? EInternalObjectFlags::None : EInternalObjectFlags::Garbage);
			GCSyncObject.GCLock();
			ObjectTracePrivate::TraceObjectReferences(UnsafeReferencerFlags);
			GCSyncObject.GCUnlock();
		}
	}
#endif

	OutputEndSnapshot(Options, MetricsCollectionId);
	bIsCapturingSnapshot = false;
	const uint64 EndTime = FPlatformTime::Cycles64();

	UE_LOGF(LogUObjectTrace, Log, "UObject Trace Snapshot captured in %.3f seconds (%u objects, %u skipped).",
		(double)(EndTime - StartTime) * FPlatformTime::GetSecondsPerCycle64(), ObjectsTraced, ObjectsSkipped);

	if (bShouldToggleChannel)
	{
		const TCHAR* FailReason = nullptr;
		if (CoreUObjectChannel.Toggle(false, &FailReason))
		{
			UE_LOGF(LogUObjectTrace, Error, "Failed to disable the CoreUObject trace channel.");
		}
	}
}

void FUObjectTrace::OutputBeginSnapshot(EUObjectTraceFlags Options)
{
	int32 ObjectArrayNum = GUObjectArray.GetObjectArrayNum();
	int32 ObjectArrayNumMinusAvailable = GUObjectArray.GetObjectArrayNumMinusAvailable();
	int32 ObjectArrayNumPermanent = GUObjectArray.GetObjectArrayNumPermanent();

	UE_TRACE_MINIMAL_LOG(CoreUObject, BeginSnapshot, CoreUObjectChannel)
		<< BeginSnapshot.Cycle(FPlatformTime::Cycles64())
		<< BeginSnapshot.SizeOfUObject(static_cast<uint32>(sizeof(UObject)))
		<< BeginSnapshot.SizeOfUField(static_cast<uint32>(sizeof(UField)))
		<< BeginSnapshot.SizeOfUStruct(static_cast<uint32>(sizeof(UStruct)))
		<< BeginSnapshot.SizeOfUClass(static_cast<uint32>(sizeof(UClass)))
		<< BeginSnapshot.SizeOfUFunction(static_cast<uint32>(sizeof(UFunction)))
		<< BeginSnapshot.SizeOfUPackage(static_cast<uint32>(sizeof(UPackage)))
		<< BeginSnapshot.ObjectArrayNum(ObjectArrayNum)
		<< BeginSnapshot.ObjectArrayNumMinusAvailable(ObjectArrayNumMinusAvailable)
		<< BeginSnapshot.ObjectArrayNumPermanent(ObjectArrayNumPermanent)
	;
}

void FUObjectTrace::OutputEndSnapshot(EUObjectTraceFlags Options, uint32 MetricsCollectionId)
{
	UE_TRACE_MINIMAL_LOG(CoreUObject, EndSnapshot, CoreUObjectChannel)
		<< EndSnapshot.Cycle(FPlatformTime::Cycles64())
		<< EndSnapshot.MetricsCollectionId(MetricsCollectionId);
}

#if UE_TRACE_METRICS_ENABLED
static void OutputUObjectMetrics(const FMetricsCollectionContext& Context)
{
	Context.OutputMetric("UObject.ArrayCapacity", int64(GUObjectArray.GetObjectArrayCapacity()), EMetricUnit::Count);
	Context.OutputMetric("UObject.ArrayAllocatedBytes", int64(GUObjectArray.GetAllocatedSize()), EMetricUnit::Bytes);
	Context.OutputMetric("UObject.NumClusters", int64(GUObjectClusters.GetNumAllocatedClusters()), EMetricUnit::Count);
	// Includes queued requests, which GetNumAsyncPackages leaves out.
	if (GPackageLoader)
	{
		Context.OutputMetric("Loading.AsyncPackages", int64(GPackageLoader->GetNumQueuedPackages()) + GPackageLoader->GetNumAsyncPackages(), EMetricUnit::Count);
	}
}

static FDelayedAutoRegisterHelper GRegisterUObjectMetrics(EDelayedRegisterRunPhase::ObjectSystemReady, []()
	{
		FMetricsTrace::AddContributor(NAME_None, FMetricsContributor::CreateStatic(&OutputUObjectMetrics));
	});
#endif // UE_TRACE_METRICS_ENABLED

bool FUObjectTrace::OutputObjectSpec(UObjectBase* Object, EUObjectTraceFlags Options)
{
	if (!bool(CoreUObjectChannel))
	{
		return false;
	}

	if (!Object)
	{
		return false;
	}

	constexpr uint32 InvalidObjectId = uint32(-1);

	const uint32 Id = Object->GetUniqueID();
	if (Id == InvalidObjectId)
	{
		return false;
	}

	UObject* Obj = Cast<UObject>(Object);
	check(Obj);

	UClass* ObjectClass = Object->GetClass();
	UObject* OuterObject = Object->GetOuter();
	const EObjectFlags Flags = Object->GetFlags();

	FString ObjectName;
	FWideStringView ObjectNameWide;
	TAnsiStringBuilder<1024> ObjectNameAnsiBuilder;
	if (!Object->GetFName().TryAppendAnsiString(ObjectNameAnsiBuilder))
	{
		Object->GetFName().ToString(ObjectName);
		ObjectNameWide = ObjectName;
	}
	FAnsiStringView ObjectNameAnsi = ObjectNameAnsiBuilder.ToView();

	UE_TRACE_MINIMAL_LOG(CoreUObject, ObjectSpec, CoreUObjectChannel)
		<< ObjectSpec.Id(Id)
		<< ObjectSpec.ClassId(ObjectClass ? ObjectClass->GetUniqueID() : InvalidObjectId)
		<< ObjectSpec.OuterId(OuterObject ? OuterObject->GetUniqueID() : InvalidObjectId)
		<< ObjectSpec.Flags(uint32(Flags))
		<< ObjectSpec.NameAnsi(ObjectNameAnsi.GetData(), ObjectNameAnsi.Len())
		<< ObjectSpec.NameWide(ObjectNameWide.GetData(), ObjectNameWide.Len());

	// The fields above are set before an object becomes visible and survive until its index is freed, so they are
	// safe for every object in the array. Everything below calls virtuals (GetVersePath, GetResourceSizeEx and
	// through it Serialize) or reads members such as the super struct and the package path, which is not safe on
	// an object that is still constructing, being written by the loading thread, or already being destroyed.
	const EInternalObjectFlags ExclusionFlags = bIsCapturingSnapshot
		? UnsafeObjectFlags
		: GetObjectIteratorDefaultInternalExclusionFlags(EInternalObjectFlags::None);
	if (Obj->HasAnyInternalFlags(ExclusionFlags))
	{
		return true;
	}

	constexpr bool bTraceVerseExtraSpec = true;
	if (bTraceVerseExtraSpec)
	{
		UE::Core::FVersePath VersePath = Obj->GetVersePath();
		if (VersePath.IsValid())
		{
			FStringView VersePathView = VersePath.AsStringView();
			UE_TRACE_MINIMAL_LOG(CoreUObject, VerseExtraSpec, CoreUObjectChannel)
				<< VerseExtraSpec.Id(Id)
				<< VerseExtraSpec.Path(VersePathView.GetData(), VersePathView.Len());
		}
	}

	constexpr bool bTraceResourceSize = true;
	if (bTraceResourceSize)
	{
		// Exclusive Estimated (System/Video) Memory Size, as well as UObject serialized memory
		FResourceSizeEx ResourceSize(EResourceSizeMode::EstimatedObject);
		Obj->GetResourceSizeEx(ResourceSize);
		SIZE_T SystemMemoryBytes = ResourceSize.GetDedicatedSystemMemoryBytes() + ResourceSize.GetUnknownMemoryBytes();
		SIZE_T VideoMemoryBytes = ResourceSize.GetDedicatedVideoMemoryBytes();

		if (SystemMemoryBytes != 0 || VideoMemoryBytes != 0)
		{
			UE_TRACE_MINIMAL_LOG(CoreUObject, ResourceSizeExtraSpec, CoreUObjectChannel)
				<< ResourceSizeExtraSpec.Id(Id)
				<< ResourceSizeExtraSpec.SystemMemoryBytes(SystemMemoryBytes)
				<< ResourceSizeExtraSpec.VideoMemoryBytes(VideoMemoryBytes);
		}
	}

	bool bTraceTotalResourceSize = ((uint32(Options) & uint32(EUObjectTraceFlags::IncludeTotalResourceSizes)) != 0);
	if (bTraceTotalResourceSize)
	{
		const bool bIncludePackageTotalResourceSizes = ((uint32(Options) & uint32(EUObjectTraceFlags::IncludePackageTotalResourceSizes)) != 0);
		if (!bIncludePackageTotalResourceSizes && (Cast<UPackage>(Object) != nullptr))
		{
			bTraceTotalResourceSize = false;
		}
	}

	if (bTraceTotalResourceSize)
	{
		// Total Estimated (System/Video) Memory Size, including nested subobjects
		FResourceSizeEx TotalResourceSize(EResourceSizeMode::EstimatedTotal);
		Obj->GetResourceSizeEx(TotalResourceSize);
		SIZE_T SystemMemoryBytes = TotalResourceSize.GetDedicatedSystemMemoryBytes() + TotalResourceSize.GetUnknownMemoryBytes();
		SIZE_T VideoMemoryBytes = TotalResourceSize.GetDedicatedVideoMemoryBytes();

		if (SystemMemoryBytes != 0 || VideoMemoryBytes != 0)
		{
			UE_TRACE_MINIMAL_LOG(CoreUObject, TotalResourceSizeExtraSpec, CoreUObjectChannel)
				<< TotalResourceSizeExtraSpec.Id(Id)
				<< TotalResourceSizeExtraSpec.SystemMemoryBytes(SystemMemoryBytes)
				<< TotalResourceSizeExtraSpec.VideoMemoryBytes(VideoMemoryBytes);
		}
	}

	constexpr bool bTraceExtraSpecs = true;
	if (bTraceExtraSpecs)
	{
		// UField -> UObject
		if (UField* ObjAsField = Cast<UField>(Object))
		{
			UE_TRACE_MINIMAL_LOG(CoreUObject, FieldExtraSpec, CoreUObjectChannel)
				<< FieldExtraSpec.Id(Id);
		}

		// UStruct -> UField -> UObject
		if (UStruct* ObjAsStruct = Cast<UStruct>(Object))
		{
			UStruct* ObjSuper = ObjAsStruct->GetSuperStruct();
			UStruct* ObjInheritanceSuper = ObjAsStruct->GetInheritanceSuper();
			const int32 StructureSize = ObjAsStruct->GetStructureSize();
			UE_TRACE_MINIMAL_LOG(CoreUObject, StructExtraSpec, CoreUObjectChannel)
				<< StructExtraSpec.Id(Id)
				<< StructExtraSpec.SuperId(ObjSuper ? ObjSuper->GetUniqueID() : InvalidObjectId)
				<< StructExtraSpec.InheritanceSuperId(ObjInheritanceSuper ? ObjInheritanceSuper->GetUniqueID() : InvalidObjectId)
				<< StructExtraSpec.StructureSize(StructureSize);
		}

		// UClass -> UStruct -> UField -> UObject
		if (UClass* ObjAsClass = Cast<UClass>(Object))
		{
			UE_TRACE_MINIMAL_LOG(CoreUObject, ClassExtraSpec, CoreUObjectChannel)
				<< ClassExtraSpec.Id(Id);
		}

		// UFunction -> UStruct -> UField -> UObject
		if (UFunction* ObjAsFunction = Cast<UFunction>(Object))
		{
			UE_TRACE_MINIMAL_LOG(CoreUObject, FunctionExtraSpec, CoreUObjectChannel)
				<< FunctionExtraSpec.Id(Id)
				<< FunctionExtraSpec.Flags(uint32(ObjAsFunction->FunctionFlags))
				<< FunctionExtraSpec.NumParms(ObjAsFunction->NumParms)
				<< FunctionExtraSpec.ParmsSize(ObjAsFunction->ParmsSize);
		}

		// UPackage -> UObject
		if (UPackage* ObjAsPackage = Cast<UPackage>(Object))
		{
			const uint64 PackageId = ObjAsPackage->GetPackageId().Value();
			const FPackagePath& PackagePath = ObjAsPackage->GetLoadedPath();
			FString LocalFullPath = PackagePath.GetLocalFullPath();
			FWideStringView LocalFullPathView = LocalFullPath;

			// Emit the editor source package name when it differs from the runtime name (e.g. for streamed/instanced level packages).
			FString SourcePkgNameStr;
			const FName SourcePkgFName = PackagePath.GetPackageFName();
			if (!SourcePkgFName.IsNone() && SourcePkgFName != ObjAsPackage->GetFName())
			{
				SourcePkgFName.ToString(SourcePkgNameStr);
			}
			FWideStringView SourcePkgNameView = SourcePkgNameStr;

			UE_TRACE_MINIMAL_LOG(CoreUObject, PackageExtraSpec, CoreUObjectChannel)
				<< PackageExtraSpec.Id(Id)
				<< PackageExtraSpec.PackageId(PackageId)
				<< PackageExtraSpec.LocalFullPath(LocalFullPathView.GetData(), LocalFullPathView.Len())
				<< PackageExtraSpec.SourcePackageName(SourcePkgNameView.GetData(), SourcePkgNameView.Len());
		}

		// UWorld -> UObject
		// ULevel -> UObject
		// UTexture -> UStreamableRenderAsset -> UObject
		// UMaterial -> UObject
		// UStaticMesh -> UStreamableRenderAsset -> UObject
		// USkeletalMesh -> USkinnedAsset -> UStreamableRenderAsset -> UObject
		// AActor -> UObject
		//TODO: Object->TraceExtraSpec();
	}

	return true;
}

void FUObjectTrace::OutputObjectRef(UObjectBase* Referencer, UObjectBase* Object)
{
	if (!bool(CoreUObjectChannel))
	{
		return;
	}

	check(Referencer);
	check(Object);

	constexpr uint32 InvalidObjectId = uint32(-1);

	uint32 ReferencerId = Referencer->GetUniqueID();
	if (ReferencerId == InvalidObjectId)
	{
		return;
	}

	uint32 ObjectId = Object->GetUniqueID();
	if (ObjectId == InvalidObjectId)
	{
		return;
	}

	UE_TRACE_MINIMAL_LOG(CoreUObject, ObjectRef, CoreUObjectChannel)
		<< ObjectRef.ReferencerId(ReferencerId)
		<< ObjectRef.ObjectId(ObjectId);
}

} // namespace UE::Trace

#endif // UE_UOBJECT_TRACE_ENABLED
