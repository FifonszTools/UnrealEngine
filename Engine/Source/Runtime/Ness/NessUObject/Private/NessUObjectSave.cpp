// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessUObjectSave.h"

#include "NessBindStruct.h"
#include "NessBuildSchema.h"
#include "NessDeepMemberType.h"
#include "NessLinker.h"
#include "NessLog.h"
#include "NessThreadCheck.h"
#include "NessUObjectDynamicIdsInternal.h"
#include "NessUObjectGlobals.h"
#include "NessUObjectMetaBindingsInternal.h"
#include "NessUObjectPacketInternal.h"
#include "NessUObjectStatsInternal.h"
#include "NessBindUECore.h"
#include "NessVisitDeclaration.h"
#include "NessWrite.h"
#include "Algo/AnyOf.h"
#include "Logging/StructuredLog.h"
#include "Serialization/BufferWriter.h"
#include "StructUtils/PropertyBag.h"
#include "UObject/LinkerSave.h"
#include "UObject/NameBatchSerialization.h"
#include "UObject/OverridableManager.h"

namespace Ness::UE
{

FBuiltStruct* SaveStructOverrides(const FOverriddenPropertySet&, FBaseline, FBindId, const FSaveContext&);

struct FLinkerBatchSaver::FSavedObject
{
	FBindId			Id;
	FBuiltStruct*	Built;
};

struct FLinkerBatchSaver::FSavedDefault
{
	uint32			ObjectIndex;
	FBindId			Id;
	FBuiltStruct*	Built;
};

const TSet<FBindId>& FExportClassifier::GetUnsupportedStructs(FBindId Id)
{
	if (const TSet<FBindId>* Found = Unsupported.Find(Id))
	{
		return *Found;
	}

	TSet<FBindId> Out;
	TSet<FBindId> Visited;
	Collect(Id, Out, Visited);
	return Unsupported.Add(Id, MoveTemp(Out));
}

void FExportClassifier::Collect(FBindId Id, TSet<FBindId>& Out, TSet<FBindId>& Visited)
{
	bool bAlreadyVisited = false;
	Visited.Add(Id, &bAlreadyVisited);
	if (bAlreadyVisited)
	{
		return;
	}

	if (const TSet<FBindId>* Found = Unsupported.Find(Id))
	{
		Out.Append(*Found);
		return;
	}

	if (UnsupportedStructs.Contains(Id))
	{
		Out.Add(Id);
	}

	TConstArrayView<FInnerStruct> LoweredInners;
	const FStructDeclaration* Declaration;
	if (!Bindings.FindStruct(Id, /* out */ Declaration, /* out */ LoweredInners))
	{
		return;
	}

	// Declared struct ids are bound under the same index, except lowered ids that custom bindings list in LoweredInners
	FDeclarationVisitor It(*Declaration);
	if (FOptionalDeclId Super = It.GetSuper())
	{
		Collect(UpCast(Super.Get()), Out, Visited);
	}
	while (It.HasMore())
	{
		const FDeepMemberType Member = It.GrabMember();
		if (Member.InnermostId && Member.GetInnermostType().IsStruct())
		{
			Collect(Member.InnermostId.Get().AsStructBindId(), Out, Visited);
		}
	}
	for (const FInnerStruct& Inner : LoweredInners)
	{
		Collect(Inner.Id, Out, Visited);
	}
}

const TCHAR* LexToString(ESerializeMethod Method)
{
	switch (Method)
	{
	case ESerializeMethod::Schema:		return TEXT("Schema");
	case ESerializeMethod::Binding:		return TEXT("Binding");
	case ESerializeMethod::Serialize:	return TEXT("Serialize");
	}
	return TEXT("Unknown");
}

const FSerializeMethod& FExportClassifier::GetSerializeMethod(const UClass* Class)
{
	const FBindId Id = GIds.Indexer.IndexBindId(IndexType(Class));
	if (const FSerializeMethod* Found = SerializeMethods.Find(Id))
	{
		return *Found;
	}

	// Defaults to ESerializeMethod::Schema, kept when no class in the super chain picks another method
	FSerializeMethod Method;
	// Meta types load through their meta binding whatever Serialize overrides their classes declare
	if (Class->IsChildOf<UStruct>() || Class->IsChildOf<UEnum>() || Customs.FindStruct(Id))
	{
		Method = { ESerializeMethod::Binding, Class };
	}
	else if (HasSerializer(Class) && !HasNessCompatibleSerializer(Class))
	{
		Method = { ESerializeMethod::Serialize, Class };
	}
	else if (const UClass* Super = Class->GetSuperClass())
	{
		Method = GetSerializeMethod(Super);
	}
	return SerializeMethods.Add(Id, Method);
}

FLinkerBatchSaver::~FLinkerBatchSaver() = default;

FLinkerBatchSaver::FLinkerBatchSaver(const FLinkerSave& InLinkerSave, const FCustomBindings& InCustoms, const IDynamicIds& InDynamicIds)
: SaveState{InLinkerSave}
, Customs(GetPackageBatchKind(InLinkerSave), InCustoms, SaveState)
, Bindings(GUE.Schemas, Customs.GetOverlay())
, DeltaCtx{FBindContext{Bindings, InDynamicIds}, Scratch, &GUE.Defaults}
{
	NESS_ASSERT_READING();
	const int32 NumReserve = InLinkerSave.ExportMap.Num();
	SavedObjects.Reserve(NumReserve);
	ObjectMap.Reserve(NumReserve);
	ObjectPayloadTypes.Reserve(NumReserve);
}

FBuiltStruct* SaveObject(const UObject* Object, const UObject* Arch, FBindId Id, const FSaveContext& Ctx)
{
	const UClass* Class = Object->GetClass();
	const UClass* ArchClass = nullptr;
	if (Arch)
	{
		Class = FindEffectiveClass(Class);
		ArchClass = FindEffectiveClass(Arch->GetClass());
		Arch = ArchClass ? Arch : nullptr;
		check(Class);
	}

	// Normal objects delta serialize with or without a baseline of the same class
	if (ArchClass == nullptr || Class == ArchClass)
	{
		return SaveStructDelta(Object, FBaseline(Arch), Id, Ctx);
	}

	// Blueprint CDOs should be the only objects delta-serializing against a super class
	check(Object->HasAllFlags(RF_ClassDefaultObject));
	check(!Object->GetClass()->HasAllClassFlags(CLASS_Native));

	// Archetype is some super class, save derived part(s) with null archetype,
	// and delta-serialize the matching part of the object inheritance chain
	check(Class->IsChildOf(ArchClass));
	TArray<FDefaultLink, TInlineAllocator<4>> Chain;
	const UClass* SuperIt = Class;
	while ((SuperIt = FindEffectiveClass(SuperIt->GetSuperClass())))
	{
		Chain.Emplace(nullptr);
		if (SuperIt == ArchClass)
		{
			Chain.Emplace(Arch);
			break;
		}
	}

	checkf(SuperIt == ArchClass, TEXT("The super walk was expected to find the passed in archetype class"));
	return SaveStructDelta(Object, FBaseline(Chain.GetData(), Chain.Num()), Id, Ctx);
}

int32 FLinkerBatchSaver::AddObject(uint32 Index, EObjectPayloadType PayloadType)
{
	check(ObjectMap.Num() == ObjectPayloadTypes.Num());

	ObjectMap.Add(Index);
	return ObjectPayloadTypes.Add(PayloadType);
}

int32 FLinkerBatchSaver::Save(FBindId Id, const UObject* Object, const UObject* Arch, EObjectPayloadType PayloadType)
{
	FBuiltStruct* Built = SaveObject(Object, Arch, Id, DeltaCtx);
	const int32 ExportIndex = AddObject(SavedObjects.Num(), PayloadType);
	SavedObjects.Emplace(Id, Built);
	return ExportIndex;
}

void FLinkerBatchSaver::SaveStructMeta(FBindId Id, const UStruct* Struct)
{
	const int32 ObjectIndex = SavedObjects.Num();
	Save(Id, Struct, Struct->GetClass()->GetDefaultObject(), EObjectPayloadType::Full);
	check(ObjectIndex == SavedObjects.Num() - 1);

	if (FOptionalBindId DefaultId = GetStructDefaultInstanceId(Struct))
	{
		FBuiltStruct* BuiltDefault = SaveStruct(Struct, DefaultId.Get(), DeltaCtx);
		SavedDefaults.Emplace(ObjectIndex, DefaultId.Get(), BuiltDefault);
	}
}

void FLinkerBatchSaver::SaveEnumMeta(FBindId Id, const UEnum* Enum)
{
	Save(Id, Enum, Enum->GetClass()->GetDefaultObject(), EObjectPayloadType::Full);
}

int32 FLinkerBatchSaver::SaveObjectWithOverrides(FBindId Id, const UObject* Object, const FOverriddenPropertySet& Overrides, const UObject* Arch)
{
	FBuiltStruct* Built = SaveStructOverrides(Overrides, FBaseline(Arch), Id, DeltaCtx);

	const int32 ExportIndex = AddObject(SavedObjects.Num(), EObjectPayloadType::Properties);
	SavedObjects.Emplace(Id, Built);
	return ExportIndex;
}

void FLinkerBatchSaver::Skip(FBindId Id, const UObject* Object)
{
	AddObject(~0u, EObjectPayloadType::None);
}

void FLinkerBatchSaver::MarkIncomplete(int32 ExportIndex)
{
	ObjectPayloadTypes[ExportIndex] |= EObjectPayloadType::Incomplete;
}

void FLinkerBatchSaver::FinalizeSave()
{
	SavePropertyBags();
}

void FLinkerBatchSaver::SavePropertyBags()
{
	const TSet<const UPropertyBag*>& PropertyBags = SaveState.PropertyBags.GetValues();
	SavedPropertyBags.Reserve(PropertyBags.Num());
	for (const UPropertyBag* Bag : PropertyBags)
	{
		FPropertyBagMeta Meta(Bag);
		FBindId Id(GIds.Structs.PropertyBagMeta);
		SavedPropertyBags.Emplace(Id, SaveStruct(&Meta, Id, DeltaCtx));
	}
}

void FLinkerBatchSaver::WriteStableNames(TArray64<uint8>& Out, TConstArrayView<FNameId> UsedNames) const
{
	// Use existing SaveNameBatch() API for now, can be optimized later

	TArray<FDisplayNameEntryId> Entries;
	TArray<int32> Numbers;
	Entries.Reserve(UsedNames.Num());
	Numbers.Reserve(UsedNames.Num());
	for (FNameId NameId : UsedNames)
	{
		FSensitiveName SensitiveName = GIds.Indexer.ResolveName(NameId);
		FName Name = SensitiveName.ToName();
		Entries.Add(FDisplayNameEntryId(Name));
		Numbers.Add(Name.GetNumber());
	}

	FBufferWriter NameMapArchive(nullptr, 0, EBufferWriterFlags::AllowResize | EBufferWriterFlags::TakeOwnership);
	SaveNameBatch(Entries, NameMapArchive);

	WriteNumAndArray(Out, TArrayView<uint8>(static_cast<uint8*>(NameMapArchive.GetWriterData()), static_cast<int32>(NameMapArchive.Tell())));
	WriteNumAndArray(Out, Numbers);
}

FUObjectPacket FLinkerBatchSaver::Write() const
{
	NESS_ASSERT_READING();
	if (SavedObjects.Num() == 0)
	{
		return {};
	}

	// Build partial schemas
	const FBindDeclarations Types(GUE.Enums, Bindings);
	FSchemasBuilder SchemaBuilders(GIds.Indexer, Types, Scratch, ESchemaFormat::StableNames);
	for (const FSavedObject& Object : SavedObjects)
	{
		SchemaBuilders.NoteStructAndMembers(Object.Id, *Object.Built);
	}
	for (const FSavedDefault& Default : SavedDefaults)
	{
		SchemaBuilders.NoteStructAndMembers(Default.Id, *Default.Built);
	}
	for (const FSavedObject& Object : SavedPropertyBags)
	{
		SchemaBuilders.NoteStructAndMembers(Object.Id, *Object.Built);
	}
	FBuiltSchemas Schemas = SchemaBuilders.Build();

	FWriter Writer(GIds.Indexer, Types, Schemas, ESchemaFormat::StableNames);
	return Write(Writer);
}

TArray64<uint8> FLinkerBatchSaver::Write(const FWriter& Writer) const
{
	TArray64<uint8> Dest;
	FUObjectPacketBuilder Builder(Dest);
	Write(Writer, Builder);
	Builder.Finish();
	return Dest;
}

void FLinkerBatchSaver::Write(const FWriter& Writer, FUObjectPacketBuilder& Builder) const
{
	TArray64<uint8> Tmp;
	FUObjectPacketBuilder::FSection Out;

	// Write out FNames
	Out = Builder.Enter(FMagics::Names);
	WriteStableNames(Out, Writer.GetUsedNames());

	// Write schemas
	Out = Builder.Enter(FMagics::Schemas);
	Writer.WriteSchemas(Tmp);
	WriteNumAndArray(Out, TArrayView<const uint8, int64>(Tmp));
	Tmp.Reset();

	// Write objects
	Out = Builder.Enter(FMagics::Values);
	for (const FSavedObject& Object : SavedObjects)
	{
		WriteInt(Tmp, FMagics::SliceMarker);
		WriteInt(Tmp, Writer.GetWriteId(Object.Id).Get().Idx);
		Writer.WriteMembers(Tmp, Object.Id, *Object.Built);
		WriteSkippableSlice(Out, Tmp);
		Tmp.Reset();
	}

	// Write object terminator
	WriteSkippableSlice(Out, TConstArrayView64<uint8>());

	// Write object map that allows for empty objects/(indices) without built data, and what the load
	// should do with each of the exports they map
	Out = Builder.Enter(FMagics::ObjectMap);
	WriteNumAndArray(Out, ObjectMap);
	WriteNumAndArray(Out, ObjectPayloadTypes);

	// Write default instances on the side, keyed by object index (only objects that have one)
	Out = Builder.Enter(FMagics::Defaults);
	for (int32 DefaultIndex = 0; DefaultIndex < SavedDefaults.Num(); ++DefaultIndex)
	{
		const FSavedDefault& Default = SavedDefaults[DefaultIndex];
		WriteInt(Tmp, Default.ObjectIndex);
		WriteInt(Tmp, Writer.GetWriteId(Default.Id).Get().Idx);
		Writer.WriteMembers(Tmp, Default.Id, *Default.Built);
		WriteSkippableSlice(Out, Tmp);
		Tmp.Reset();
	}

	// Write default instance terminator
	WriteSkippableSlice(Out, TConstArrayView64<uint8>());

	// Write property bags
	Out = Builder.Enter(FMagics::PropBags);
	for (const FSavedObject& Object : SavedPropertyBags)
	{
		WriteInt(Tmp, Writer.GetWriteId(Object.Id).Get().Idx);
		Writer.WriteMembers(Tmp, Object.Id, *Object.Built);
		WriteSkippableSlice(Out, Tmp);
		Tmp.Reset();
	}

	// Write property bag terminator
	WriteSkippableSlice(Out, TConstArrayView64<uint8>());
}

// Wraps the runtime's dynamic ids and records the runtime typed structs resolved while saving an export
class FRecordingDynamicIds final : public IDynamicIds
{
public:
	explicit FRecordingDynamicIds(const IDynamicIds& InInner) : Inner(InInner) {}

	virtual FDualStructId GetStruct(const void* Struct) const override
	{
		const FDualStructId Id = Inner.GetStruct(Struct);
		Structs.Add(FBindId(Id));
		return Id;
	}

	virtual FEnumId GetEnum(const void* Enum) const override
	{
		return Inner.GetEnum(Enum);
	}

	void Reset()
	{
		Structs.Reset();
	}

	const TSet<FBindId>& GetStructs() const
	{
		return Structs;
	}

private:
	const IDynamicIds&		Inner;
	mutable TSet<FBindId>	Structs;
};

static bool IsIncomplete(FBindId Id, FExportClassifier& Classifier, const TSet<FBindId>& DynamicStructs)
{
	return Classifier.IsUnsupported(Id) || Algo::AnyOf(DynamicStructs, [&Classifier](FBindId Struct) { return Classifier.IsUnsupported(Struct); });
}

static TSet<FBindId> CollectUnsupportedStructs(FBindId Id, FExportClassifier& Classifier, const TSet<FBindId>& DynamicStructs)
{
	TSet<FBindId> UnsupportedStructs = Classifier.GetUnsupportedStructs(Id);
	for (FBindId DynamicStruct : DynamicStructs)
	{
		UnsupportedStructs.Append(Classifier.GetUnsupportedStructs(DynamicStruct));
	}
	return UnsupportedStructs;
}

static TArray<FExportClass, TInlineAllocator<8>> IndexExportClasses(const FLinkerSave& LinkerSave)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(IndexExportClasses);

	TArray<FExportClass, TInlineAllocator<8>> Out;
	Out.Reserve(LinkerSave.ExportMap.Num());
	for (const FObjectExport& Export : LinkerSave.ExportMap)
	{
		const UClass* Class = FindEffectiveClass(Export.Object->GetClass());
		Out.Add({ Export.Object, Class, GIds.Indexer.IndexBindId(IndexType(Class ? Class : Export.Object->GetClass())) });
	}
	return Out;
}

static void BindExportClasses(TConstArrayView<FExportClass> Exports)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(BindExportClasses);

	SchemaBindPendingDataDefinedTypes();

	for (const FExportClass& Export : Exports)
	{
		if (const UStruct* Struct = Cast<UStruct>(Export.Object))
		{
			CacheParametricProperties(Struct);
		}
	}
}

static void SaveExports(FLinkerBatchSaver& BatchSaver, FRecordingDynamicIds& DynamicIds, TConstArrayView<FExportClass> Exports, FUObjectPacketReport* OutReport)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(SaveExports);

	FExportClassifier Classifier(GUE.UnsupportedStructs, BatchSaver.GetBindings(), BatchSaver.GetCustoms());

	for (const FExportClass& Export : Exports)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(SaveExport);

		const UClass* Class = Export.Class;
		const FBindId Id = Export.Id;
		DynamicIds.Reset();

		if (UField* Field = Cast<UField>(Export.Object))
		{
			check(!FOverridableManager::Get().GetOverriddenProperties(Export.Object));
			checkf(Class, TEXT("UStruct and UEnum are custom bound so every field class has an effective class"));
			if (UStruct* Struct = Cast<UStruct>(Field))
			{
				BatchSaver.SaveStructMeta(Id, Struct);
			}
			else
			{
				BatchSaver.SaveEnumMeta(Id, CastChecked<UEnum>(Field));
			}

			// There are no known cases of incomplete meta types so consider it as an error
			const TSet<FBindId>& DynamicStructs = DynamicIds.GetStructs();
			check(!IsIncomplete(Id, Classifier, DynamicStructs));
			if (OutReport)
			{
				OutReport->AddSaved(Export, Classifier.GetSerializeMethod(Export.Object->GetClass()), EObjectPayloadType::Full);
			}
			continue;
		}

		if (!Class)
		{
			BatchSaver.Skip(Id, Export.Object);
			if (OutReport)
			{
				OutReport->AddPropertyLessSkip(Id);
			}
			continue;
		}
		checkf(GUE.Schemas.FindStruct(Id), TEXT("'%s' has no schema for its class '%s'"), *Export.Object->GetPathName(), *Class->GetPathName());
		const FOverriddenPropertySet* Overrides = FOverridableManager::Get().GetOverriddenProperties(Export.Object);
		const FSerializeMethod Method = Classifier.GetSerializeMethod(Export.Object->GetClass());
		// Overrides, unsupported structs, Serialize overrides and the defaults bookkeeping of UClass::SerializeDefaultObject keep the legacy serializer running on the property block
		const bool bProperties = Overrides || Classifier.IsUnsupported(Id) || Method.Method == ESerializeMethod::Serialize || Export.Object->HasAnyFlags(RF_ClassDefaultObject);
		const EObjectPayloadType PayloadType = bProperties ? EObjectPayloadType::Properties : EObjectPayloadType::Full;
		const int32 ExportIndex = Overrides
			? BatchSaver.SaveObjectWithOverrides(Id, Export.Object, *Overrides, Export.Object->GetArchetype())
			: BatchSaver.Save(Id, Export.Object, Export.Object->GetArchetype(), PayloadType);

		const TSet<FBindId>& DynamicStructs = DynamicIds.GetStructs();
		if (IsIncomplete(Id, Classifier, DynamicStructs))
		{
			BatchSaver.MarkIncomplete(ExportIndex);
			if (OutReport)
			{
				OutReport->AddIncomplete(CollectUnsupportedStructs(Id, Classifier, DynamicStructs), Export.Object);
			}
		}
		if (OutReport)
		{
			OutReport->AddSaved(Export, Method, PayloadType);
		}
	}

	BatchSaver.FinalizeSave();
}

FUObjectPacket SaveUObjectPacket(const FLinkerSave& LinkerSave, FUObjectPacketReport* OutReport)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(SaveUObjectPacket);

	TArray<FExportClass, TInlineAllocator<8>> Exports;
	{
		NESS_WRITE_LOCK(SaveUObjectPacket);
		Exports = IndexExportClasses(LinkerSave);
		BindExportClasses(Exports);
	}
	DispatchDefaultBinds();
	if (!IsInGameThread() && HasPendingDefaultBinds())
	{
		static std::atomic<bool> bLogged{false};
		UE_CLOGFMT(!bLogged.exchange(true), LogNessUObject, Warning,
			"Saving {Package} off the game thread while struct defaults are still queued for the game thread: values of those structs save every member. Logged once.",
			LinkerSave.LinkerRoot ? LinkerSave.LinkerRoot->GetName() : FString(TEXT("<unknown>")));
	}

	NESS_READ_LOCK(SaveUObjectPacket);
	FRecordingDynamicIds DynamicIds(GetUEDynamicIds());
	FLinkerBatchSaver BatchSaver(LinkerSave, GUE.Customs, DynamicIds);
	SaveExports(BatchSaver, DynamicIds, Exports, OutReport);

	TRACE_CPUPROFILER_EVENT_SCOPE(BatchWrite);
	return BatchSaver.Write();
}

} // namespace Ness::UE
