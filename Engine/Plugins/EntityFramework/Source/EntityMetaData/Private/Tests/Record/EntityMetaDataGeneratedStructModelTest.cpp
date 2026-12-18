// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "MetaData/Record/EntityMetaDataRecordFormat.h"
#include "StructUtils/PropertyBag.h"
#include "UObject/OverriddenPropertySet.h"
#include "UObject/SoftObjectPtr.h"
#include "UObject/UnrealType.h"

#include <initializer_list>

/*
 * Five generated struct cases on the real FOverridableManager::SerializeStruct through EncodeStructDelta / DecodeStructDelta
 * (persistent, names as strings, versions recorded), on a model whose types are built by hand: nested overrides must resolve as package
 * loading resolves them -- per member, later parent changes reaching the child, a replaced material starting from its class defaults, and
 * layout changes under a stable type name handled by tagged loading.
 *
 * The running example (FHouseModel):
 *   - a mesh component class SM_House with one field per material slot: Walls (material M_Brick) and Roof (material M_Tiles), and a
 *     texture slot Windows;
 *   - one wrapper class per material: M_Brick and M_Tiles hold Roughness, a color Tint and a texture DetailTexture; M_Stucco holds
 *     Roughness, Tint and GrainScale;
 *   - levels, each saved as a delta over its parent level: the class defaults (the root level), a prefab House over the class defaults,
 *     in the three-level chain a prefab Derived that derives from House, and House_Red, an instance of House (or of Derived).
 */
namespace UE::EntityMetaData::Tests::GeneratedStructModel
{

/////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Generated structs

enum class EFieldKind : uint8
{
	Double,
	Name,
	SoftObject,
	Struct,
};

struct FFieldDesc
{
	FName Name;
	EFieldKind Kind = EFieldKind::Double;
	const UScriptStruct* Struct = nullptr;
};

enum class ETypeNaming : uint8
{
	/** Named after the class: a type rebuilt with another layout keeps its name, as a class rebuilt at editor start does */
	Stable,
	/** UPropertyBag::GetOrCreateFromDescs: named after a hash of the layout */
	LayoutHash,
};

static FProperty* MakeProperty(UScriptStruct* InOwner, const FFieldDesc& InField)
{
	switch (InField.Kind)
	{
	case EFieldKind::Double:
		return new FDoubleProperty(InOwner, InField.Name);
	case EFieldKind::Name:
		return new FNameProperty(InOwner, InField.Name);
	case EFieldKind::SoftObject:
	{
		FSoftObjectProperty* Property = new FSoftObjectProperty(InOwner, InField.Name);
		Property->SetPropertyClass(UObject::StaticClass());
		return Property;
	}
	case EFieldKind::Struct:
	{
		FStructProperty* Property = new FStructProperty(InOwner, InField.Name);
		Property->Struct = const_cast<UScriptStruct*>(InField.Struct);
		return Property;
	}
	}
	checkNoEntry();
	return nullptr;
}

/** A struct type named InName, never after its layout: the entity metadata generator's own helper, which renames a previous type of the name away. */
static const UScriptStruct* MakeStableType(FName InName, TConstArrayView<FFieldDesc> InFields)
{
	return UE::EntityMetaData::Generated::MakeGeneratedStruct(FString(TEXT("EntityMetaDataTest_")) + InName.ToString(), [InFields](UScriptStruct& InOwner, TArray<FProperty*>& OutFields)
	{
		for (const FFieldDesc& Field : InFields)
		{
			OutFields.Add(MakeProperty(&InOwner, Field));
		}
	});
}

static const UScriptStruct* MakeHashedType(FName InName, TConstArrayView<FFieldDesc> InFields)
{
	TArray<FPropertyBagPropertyDesc> Descs;
	for (const FFieldDesc& Field : InFields)
	{
		switch (Field.Kind)
		{
		case EFieldKind::Double:
			Descs.Emplace(Field.Name, EPropertyBagPropertyType::Double);
			break;
		case EFieldKind::Name:
			Descs.Emplace(Field.Name, EPropertyBagPropertyType::Name);
			break;
		case EFieldKind::SoftObject:
			Descs.Emplace(Field.Name, EPropertyBagPropertyType::SoftObject, UObject::StaticClass());
			break;
		case EFieldKind::Struct:
			Descs.Emplace(Field.Name, EPropertyBagPropertyType::Struct, Field.Struct);
			break;
		}
	}
	return UPropertyBag::GetOrCreateFromDescs(Descs, *InName.ToString());
}

static const UScriptStruct* MakeType(ETypeNaming InNaming, FName InName, TConstArrayView<FFieldDesc> InFields)
{
	return InNaming == ETypeNaming::Stable ? MakeStableType(InName, InFields) : MakeHashedType(InName, InFields);
}

/////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Values of generated structs

struct FValue
{
	explicit FValue(const UScriptStruct* InType)
		: Type(InType)
		, Memory(static_cast<uint8*>(FMemory::Malloc(FMath::Max(1, InType->GetStructureSize()), InType->GetMinAlignment())))
	{
		Type->InitializeStruct(Memory);
	}

	FValue(const FValue& InOther)
		: FValue(InOther.Type)
	{
		Type->CopyScriptStruct(Memory, InOther.Memory);
	}

	FValue(FValue&& InOther)
		: Type(InOther.Type)
		, Memory(InOther.Memory)
	{
		InOther.Memory = nullptr;
	}

	FValue& operator=(const FValue& Other)
	{
		if (this != &Other)
		{
			this->~FValue();
			new (this) FValue(Other);
		}
		return *this;
	}

	FValue& operator=(FValue&& Other)
	{
		if (this != &Other)
		{
			this->~FValue();
			new (this) FValue(MoveTemp(Other));
		}
		return *this;
	}

	~FValue()
	{
		if (Memory)
		{
			Type->DestroyStruct(Memory);
			FMemory::Free(Memory);
		}
	}

	const UScriptStruct* Type;
	uint8* Memory;
};

static const FProperty* FindPropertyPath(const UStruct* InStruct, std::initializer_list<FName> InPath, int32* OutOffset = nullptr)
{
	const FProperty* Property = nullptr;
	int32 Offset = 0;
	for (FName Name : InPath)
	{
		if (!InStruct)
		{
			return nullptr;
		}
		Property = FindFProperty<FProperty>(InStruct, Name);
		if (!Property)
		{
			return nullptr;
		}
		Offset += Property->GetOffset_ForInternal();
		const FStructProperty* StructProperty = CastField<FStructProperty>(Property);
		InStruct = StructProperty ? StructProperty->Struct.Get() : nullptr;
	}
	if (OutOffset)
	{
		*OutOffset = Offset;
	}
	return Property;
}

static bool HasField(const FValue& InValue, std::initializer_list<FName> InPath)
{
	return FindPropertyPath(InValue.Type, InPath) != nullptr;
}

template<typename T, typename PropertyType>
T& Field(const FValue& InValue, std::initializer_list<FName> InPath)
{
	int32 Offset = 0;
	const FProperty* Property = FindPropertyPath(InValue.Type, InPath, &Offset);
	checkf(Property && CastField<PropertyType>(Property), TEXT("No field of the expected type at the given path in %s"), *InValue.Type->GetName());
	return *reinterpret_cast<T*>(InValue.Memory + Offset);
}

static double& D(const FValue& InValue, std::initializer_list<FName> InPath)
{
	return Field<double, FDoubleProperty>(InValue, InPath);
}

static FName& N(const FValue& InValue, std::initializer_list<FName> InPath)
{
	return Field<FName, FNameProperty>(InValue, InPath);
}

static FSoftObjectPtr& S(const FValue& InValue, std::initializer_list<FName> InPath)
{
	return Field<FSoftObjectPtr, FSoftObjectProperty>(InValue, InPath);
}

static FSoftObjectPath AssetPath(const TCHAR* InName)
{
	return FSoftObjectPath(FString::Printf(TEXT("/Game/Proto/%s.%s"), InName, InName));
}

static FString SoftName(const FValue& InValue, std::initializer_list<FName> InPath)
{
	return S(InValue, InPath).ToSoftObjectPath().GetAssetName();
}

/** Leaves of InStruct, as dotted paths, in declaration order. */
static void CollectLeaves(const UStruct* InStruct, const FString& InPrefix, int32 InBaseOffset, TArray<TPair<FString, const FProperty*>>& OutLeaves, TArray<int32>& OutOffsets)
{
	for (TFieldIterator<FProperty> It(InStruct); It; ++It)
	{
		const FString Path = InPrefix.IsEmpty() ? It->GetName() : InPrefix + TEXT(".") + It->GetName();
		const int32 Offset = InBaseOffset + It->GetOffset_ForInternal();
		if (const FStructProperty* StructProperty = CastField<FStructProperty>(*It))
		{
			CollectLeaves(StructProperty->Struct, Path, Offset, OutLeaves, OutOffsets);
		}
		else
		{
			OutLeaves.Emplace(Path, *It);
			OutOffsets.Add(Offset);
		}
	}
}

static FString LeafToString(const FProperty* InProperty, const uint8* InData)
{
	FString Text;
	InProperty->ExportTextItem_Direct(Text, InData, nullptr, nullptr, PPF_None);
	if (CastField<FSoftObjectProperty>(InProperty))
	{
		Text = FSoftObjectPath(Text).GetAssetName();
	}
	return Text;
}

static FString Dump(const FValue& InValue)
{
	TArray<TPair<FString, const FProperty*>> Leaves;
	TArray<int32> Offsets;
	CollectLeaves(InValue.Type, FString(), 0, Leaves, Offsets);
	TStringBuilder<512> Builder;
	for (int32 Index = 0; Index < Leaves.Num(); ++Index)
	{
		Builder.Appendf(TEXT("%s%s=%s"), Index ? TEXT(", ") : TEXT(""), *Leaves[Index].Key, *LeafToString(Leaves[Index].Value, InValue.Memory + Offsets[Index]));
	}
	return FString(Builder.ToView());
}

/** Paths of the leaves whose values differ; InLeft and InRight have the same type. */
static TArray<FString> DifferingLeaves(const FValue& InLeft, const FValue& InRight)
{
	check(InLeft.Type == InRight.Type);
	TArray<TPair<FString, const FProperty*>> Leaves;
	TArray<int32> Offsets;
	CollectLeaves(InLeft.Type, FString(), 0, Leaves, Offsets);
	TArray<FString> Result;
	for (int32 Index = 0; Index < Leaves.Num(); ++Index)
	{
		if (!Leaves[Index].Value->Identical(InLeft.Memory + Offsets[Index], InRight.Memory + Offsets[Index], PPF_None))
		{
			Result.Add(Leaves[Index].Key);
		}
	}
	return Result;
}

/** A value whose every leaf differs from any value the tests author: loading bytes onto it shows which leaves the bytes hold. */
static FValue MakeSentinel(const UScriptStruct* InType)
{
	FValue Value(InType);
	TArray<TPair<FString, const FProperty*>> Leaves;
	TArray<int32> Offsets;
	CollectLeaves(InType, FString(), 0, Leaves, Offsets);
	for (int32 Index = 0; Index < Leaves.Num(); ++Index)
	{
		uint8* Data = Value.Memory + Offsets[Index];
		if (CastField<FDoubleProperty>(Leaves[Index].Value))
		{
			*reinterpret_cast<double*>(Data) = -12345.0;
		}
		else if (CastField<FNameProperty>(Leaves[Index].Value))
		{
			*reinterpret_cast<FName*>(Data) = "Sentinel";
		}
		else if (CastField<FSoftObjectProperty>(Leaves[Index].Value))
		{
			*reinterpret_cast<FSoftObjectPtr*>(Data) = AssetPath(TEXT("Sentinel"));
		}
	}
	return Value;
}

/////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Override sets

/** The node of InPath (property names from InStruct, through struct properties), created with Modified parents. */
static FOverriddenPropertyNode& FindOrAddNode(const UStruct* InStruct, std::initializer_list<FName> InPath, FOverriddenPropertySet& InOutSet)
{
	FOverriddenPropertyNode* Node = &InOutSet.GetRootOverriddenPropertyNode();
	const UStruct* Current = InStruct;
	for (FName Name : InPath)
	{
		checkf(Current, TEXT("%s is not reached through struct properties"), *Name.ToString());
		const FProperty* Property = FindFProperty<FProperty>(Current, Name);
		checkf(Property, TEXT("No property %s on %s"), *Name.ToString(), *Current->GetName());
		if (Node->GetOperation() == EOverriddenPropertyOperation::None)
		{
			Node->SetOperation(EOverriddenPropertyOperation::Modified);
		}
		const FOverriddenPropertyNodeID ID(Property);
		FOverriddenPropertyNode* Found = Node->FindNode(ID);
		if (Found == nullptr)
		{
			Found = InOutSet.RestoreSubPropertyOperation(EOverriddenPropertyOperation::None, *Node, ID);
		}
		checkf(Found, TEXT("No override node for %s"), *Name.ToString());
		Node = Found;
		const FStructProperty* StructProperty = CastField<FStructProperty>(Property);
		Current = StructProperty ? StructProperty->Struct.Get() : nullptr;
	}
	return *Node;
}

static void SetOperation(const UStruct* InStruct, std::initializer_list<FName> InPath, EOverriddenPropertyOperation InOperation, FOverriddenPropertySet& InOutSet)
{
	FindOrAddNode(InStruct, InPath, InOutSet).SetOperation(InOperation);
}

static const FOverriddenPropertyNode* FindNode(const FOverriddenPropertySet& InSet, const UStruct* InStruct, std::initializer_list<FName> InPath)
{
	const FOverriddenPropertyNode* Node = &InSet.GetRootOverriddenPropertyNode();
	const UStruct* Current = InStruct;
	for (FName Name : InPath)
	{
		if (!Node || !Current)
		{
			return nullptr;
		}
		const FProperty* Property = FindFProperty<FProperty>(Current, Name);
		if (!Property)
		{
			return nullptr;
		}
		Node = Node->FindNode(FOverriddenPropertyNodeID(Property));
		const FStructProperty* StructProperty = CastField<FStructProperty>(Property);
		Current = StructProperty ? StructProperty->Struct.Get() : nullptr;
	}
	return Node;
}

static EOverriddenPropertyOperation GetOperation(const FOverriddenPropertySet& InSet, const UStruct* InStruct, std::initializer_list<FName> InPath)
{
	const FOverriddenPropertyNode* Node = FindNode(InSet, InStruct, InPath);
	return Node ? Node->GetOperation() : EOverriddenPropertyOperation::None;
}

/** Order-independent comparison of two node trees. Leaves with no operation count as absent. */
static bool AreNodesEqual(const FOverriddenPropertyNode& InLeft, const FOverriddenPropertyNode& InRight)
{
	auto IsEmptyLeaf = [](const FOverriddenPropertyNode& Node)
	{
		return Node.GetOperation() == EOverriddenPropertyOperation::None && Node.GetSubPropertyNodes().IsEmpty();
	};
	auto Covers = [&IsEmptyLeaf](const FOverriddenPropertyNode& From, const FOverriddenPropertyNode& To)
	{
		for (const FOverriddenPropertyNode& SubNode : From.GetSubPropertyNodes())
		{
			if (IsEmptyLeaf(SubNode))
			{
				continue;
			}
			const FOverriddenPropertyNode* Other = To.FindNode(SubNode.GetNodeID());
			if (!Other || !AreNodesEqual(SubNode, *Other))
			{
				return false;
			}
		}
		return true;
	};
	return InLeft.GetOperation() == InRight.GetOperation() && Covers(InLeft, InRight) && Covers(InRight, InLeft);
}

static bool AreOperationsEqual(const FOverriddenPropertySet& InLeft, const FOverriddenPropertySet& InRight)
{
	const bool bEqual = AreNodesEqual(InLeft.GetRootOverriddenPropertyNode(), InRight.GetRootOverriddenPropertyNode());
	if (!bEqual)
	{
		UE_LOGF(LogTemp, Display, "Operations differ.\nLeft:\n%ls\nRight:\n%ls", *InLeft.ToDebugString(), *InRight.ToDebugString());
	}
	return bEqual;
}

/** Writes InData over InParent with InOutTables, the record's: every name and asset path the bytes use goes to them. */
static TArray<uint8> SaveValue(const FValue& InData, const FValue* InParent, FOverriddenPropertySet& InOutOverrides, UE::EntityMetaData::Record::FRecordTables& InOutTables)
{
	check(!InParent || InParent->Type == InData.Type);
	TArray<uint8> Bytes;
	if (!UE::EntityMetaData::Record::EncodeStructDelta(*InData.Type, InData.Memory, InParent ? InParent->Memory : nullptr, InOutOverrides, InOutTables, Bytes))
	{
		Bytes.Reset();
	}
	return Bytes;
}

static bool LoadValue(const TArray<uint8>& InBytes, const FValue* InParent, const UE::EntityMetaData::Record::FRecordTables& InTables, FValue& InOutData, FOverriddenPropertySet& OutOverrides)
{
	check(!InParent || InParent->Type == InOutData.Type);
	return UE::EntityMetaData::Record::DecodeStructDelta(*InOutData.Type, InParent ? InParent->Memory : nullptr, InBytes, InTables, InOutData.Memory, OutOverrides);
}

/** The leaves InBytes, written with InTables, holds, found by loading it onto a sentinel. */
static TArray<FString> LeavesHeldBy(const TArray<uint8>& InBytes, const UE::EntityMetaData::Record::FRecordTables& InTables, const UScriptStruct* InType)
{
	const FValue Sentinel = MakeSentinel(InType);
	FValue Loaded(InType);
	FOverriddenPropertySet Overrides;
	if (!LoadValue(InBytes, &Sentinel, InTables, Loaded, Overrides))
	{
		return { TEXT("<load failed>") };
	}
	return DifferingLeaves(Loaded, Sentinel);
}

/////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// The house example: a mesh component class with one field per material slot, one wrapper class per material

namespace Names
{
	static const FName Walls("Walls");
	static const FName Roof("Roof");
	static const FName Windows("Windows");
	static const FName Chimney("Chimney");
	static const FName Roughness("Roughness");
	static const FName Tint("Tint");
	static const FName DetailTexture("DetailTexture");
	static const FName GrainScale("GrainScale");
	static const FName Gloss("Gloss");
	static const FName ChannelR("R");
	static const FName ChannelG("G");
	static const FName ChannelB("B");
	static const FName M_Brick("M_Brick");
	static const FName M_Tiles("M_Tiles");
	static const FName M_Stucco("M_Stucco");
}

/** A material class: its parameters and their defaults, as the class default object holds them. */
struct FMaterialClass
{
	TArray<FFieldDesc> Params;
	TMap<FName, double> Scalars;
	TMap<FName, FVector3d> Colors;
	TMap<FName, FString> Textures;
};

/**
 * The classes of the example and the types generated from them. A mesh type is generated per combination of slot materials:
 * a slot whose material was replaced has the replacing material's wrapper type. The slot header (one name per slot) is
 * serialized before the payload, so the reader knows which payload struct to read the payload into.
 */
struct FHouseModel
{
	explicit FHouseModel(ETypeNaming InNaming)
		: Naming(InNaming)
	{
		using namespace Names;
		auto MaterialParams = [](bool bWithGloss, FName Last, EFieldKind LastKind)
		{
			TArray<FFieldDesc> Params;
			Params.Add({ Roughness, EFieldKind::Double });
			if (bWithGloss)
			{
				Params.Add({ Gloss, EFieldKind::Double });
			}
			Params.Add({ Tint, EFieldKind::Struct });
			Params.Add({ Last, LastKind });
			return Params;
		};
		Materials.Add(M_Brick, { MaterialParams(false, DetailTexture, EFieldKind::SoftObject), { { Roughness, 0.3 } }, { { Tint, FVector3d(0.5, 0.5, 0.5) } }, { { DetailTexture, TEXT("T_BrickDetail") } } });
		Materials.Add(M_Tiles, { MaterialParams(false, DetailTexture, EFieldKind::SoftObject), { { Roughness, 0.6 } }, { { Tint, FVector3d(0.2, 0.2, 0.2) } }, { { DetailTexture, TEXT("T_TilesDetail") } } });
		Materials.Add(M_Stucco, { MaterialParams(false, GrainScale, EFieldKind::Double), { { Roughness, 0.9 }, { GrainScale, 1.0 } }, { { Tint, FVector3d(0.9, 0.9, 0.8) } }, {} });

		MaterialSlots = { { Walls, M_Brick }, { Roof, M_Tiles } };
		TextureSlots = { { Windows, TEXT("M_Glass") } };
		Rebuild();
	}

	/** Adds Gloss to M_Brick, between Roughness and Tint. */
	void AddGlossToBrick()
	{
		using namespace Names;
		FMaterialClass& Brick = Materials[M_Brick];
		Brick.Params.Insert({ Gloss, EFieldKind::Double }, 1);
		Brick.Scalars.Add(Gloss, 0.1);
		Rebuild();
	}

	/** SM_House gains the slot Chimney (M_Brick) and loses Windows. */
	void AddChimneyRemoveWindows()
	{
		MaterialSlots.Add({ Names::Chimney, Names::M_Brick });
		TextureSlots.Reset();
		Rebuild();
	}

	/** Generated structs are rebuilt from the current classes, as at editor start. */
	void Rebuild()
	{
		ColorType = MakeType(Naming, "GenProto_Color", { { Names::ChannelR }, { Names::ChannelG }, { Names::ChannelB } });
		WrapperTypes.Reset();
		ClassDefaults.Reset();
		for (TPair<FName, FMaterialClass>& Pair : Materials)
		{
			TArray<FFieldDesc> Fields = Pair.Value.Params;
			for (FFieldDesc& Field : Fields)
			{
				if (Field.Kind == EFieldKind::Struct)
				{
					Field.Struct = ColorType;
				}
			}
			const UScriptStruct* Type = MakeType(Naming, *FString::Printf(TEXT("GenProto_%s"), *Pair.Key.ToString()), Fields);
			WrapperTypes.Add(Pair.Key, Type);

			FValue Defaults(Type);
			for (const TPair<FName, double>& Scalar : Pair.Value.Scalars)
			{
				D(Defaults, { Scalar.Key }) = Scalar.Value;
			}
			for (const TPair<FName, FVector3d>& Color : Pair.Value.Colors)
			{
				D(Defaults, { Color.Key, Names::ChannelR }) = Color.Value.X;
				D(Defaults, { Color.Key, Names::ChannelG }) = Color.Value.Y;
				D(Defaults, { Color.Key, Names::ChannelB }) = Color.Value.Z;
			}
			for (const TPair<FName, FString>& Texture : Pair.Value.Textures)
			{
				S(Defaults, { Texture.Key }) = AssetPath(*Texture.Value);
			}
			ClassDefaults.Add(Type, MoveTemp(Defaults));
		}

		TArray<FFieldDesc> HeaderFields;
		for (const TPair<FName, FName>& Slot : MaterialSlots)
		{
			HeaderFields.Add({ Slot.Key, EFieldKind::Name });
		}
		HeaderStruct = MakeType(Naming, "GenProto_SM_House_Slots", HeaderFields);
		MeshTypes.Reset();
	}

	/** The header of the class default object: each slot's default material. */
	FValue MakeHeaderDefaults() const
	{
		FValue Header(HeaderStruct);
		for (const TPair<FName, FName>& Slot : MaterialSlots)
		{
			N(Header, { Slot.Key }) = Slot.Value;
		}
		return Header;
	}

	const UScriptStruct* GetMeshType(const FValue& InHeader)
	{
		check(InHeader.Type == HeaderStruct);
		TStringBuilder<256> Key;
		TArray<FFieldDesc> Fields;
		for (const TPair<FName, FName>& Slot : MaterialSlots)
		{
			const FName Material = N(InHeader, { Slot.Key });
			Fields.Add({ Slot.Key, EFieldKind::Struct, WrapperTypes.FindChecked(Material) });
			if (Material != Slot.Value)
			{
				Key.Appendf(TEXT("__%s_%s"), *Slot.Key.ToString(), *Material.ToString());
			}
		}
		for (const TPair<FName, FString>& Slot : TextureSlots)
		{
			Fields.Add({ Slot.Key, EFieldKind::SoftObject });
		}
		const FString Name = FString::Printf(TEXT("GenProto_SM_House%s"), *Key);
		if (const UScriptStruct* const* Found = MeshTypes.Find(Name))
		{
			return *Found;
		}
		const UScriptStruct* Type = MakeType(Naming, *Name, Fields);
		MeshTypes.Add(Name, Type);
		return Type;
	}

	/** The mesh component's class default object for the materials of InHeader: each slot holds its material's class defaults. */
	FValue MakeMeshDefaults(const FValue& InHeader)
	{
		FValue Mesh(GetMeshType(InHeader));
		for (const TPair<FName, FName>& Slot : MaterialSlots)
		{
			const FValue& Defaults = ClassDefaults.FindChecked(WrapperTypes.FindChecked(N(InHeader, { Slot.Key })));
			int32 Offset = 0;
			FindPropertyPath(Mesh.Type, { Slot.Key }, &Offset);
			Defaults.Type->CopyScriptStruct(Mesh.Memory + Offset, Defaults.Memory);
		}
		for (const TPair<FName, FString>& Slot : TextureSlots)
		{
			S(Mesh, { Slot.Key }) = AssetPath(*Slot.Value);
		}
		return Mesh;
	}

	/**
	 * InValue into InHeader's mesh type: fields of the same name and type are copied, a slot whose wrapper type changed starts from
	 * the new material's class defaults, as a subobject whose class changed starts from its class default object on load.
	 */
	FValue Convert(const FValue& InValue, const FValue& InHeader)
	{
		FValue Result = MakeMeshDefaults(InHeader);
		for (TFieldIterator<FProperty> It(Result.Type); It; ++It)
		{
			const FProperty* Source = FindFProperty<FProperty>(InValue.Type, It->GetFName());
			if (!Source || Source->GetClass() != It->GetClass())
			{
				continue;
			}
			const FStructProperty* SourceStruct = CastField<FStructProperty>(Source);
			if (SourceStruct && SourceStruct->Struct != CastFieldChecked<FStructProperty>(*It)->Struct)
			{
				continue;
			}
			// Offsets differ between the two types once a slot's wrapper type changed
			It->CopyCompleteValue(It->ContainerPtrToValuePtr<void>(Result.Memory), Source->ContainerPtrToValuePtr<void>(InValue.Memory));
		}
		return Result;
	}

	ETypeNaming Naming;
	TMap<FName, FMaterialClass> Materials;
	TArray<TPair<FName, FName>> MaterialSlots;
	TArray<TPair<FName, FString>> TextureSlots;

	const UScriptStruct* ColorType = nullptr;
	const UScriptStruct* HeaderStruct = nullptr;
	TMap<FName, const UScriptStruct*> WrapperTypes;
	TMap<const UScriptStruct*, FValue> ClassDefaults;
	TMap<FString, const UScriptStruct*> MeshTypes;
};

/** One level's bytes: the slot header, then the payload in the mesh type of the resolved header, and the record tables both were written with. */
struct FLevelBytes
{
	TArray<uint8> Header;
	TArray<uint8> Payload;
	TArray<FName> Names;
	TArray<FSoftObjectPath> AssetPaths;

	/** The tables to read the bytes with. */
	UE::EntityMetaData::Record::FRecordTables ReadTables() const
	{
		return UE::EntityMetaData::Record::FRecordTables(TConstArrayView<FName>(Names), TConstArrayView<FSoftObjectPath>(AssetPaths));
	}
};

/** A level as authored or resolved: values and override sets. */
struct FLevel
{
	FLevel(FValue InHeader, FValue InPayload)
		: Header(MoveTemp(InHeader))
		, Payload(MoveTemp(InPayload))
	{
	}

	FLevel(const FLevel& InOther)
		: Header(InOther.Header)
		, Payload(InOther.Payload)
	{
		CopyOperations(InOther.HeaderOverrides, HeaderOverrides);
		CopyOperations(InOther.PayloadOverrides, PayloadOverrides);
	}

	static void CopyOperations(const FOverriddenPropertySet& InFrom, FOverriddenPropertySet& OutTo)
	{
		OutTo.Reset();
		OutTo.GetRootOverriddenPropertyNode().SetOperation(InFrom.GetRootOverriddenPropertyNode().GetOperation());
		for (const FOverriddenPropertyNode& Node : InFrom.GetRootOverriddenPropertyNode().GetSubPropertyNodes())
		{
			CopyNode(Node, OutTo.GetRootOverriddenPropertyNode(), OutTo);
		}
	}

	static void CopyNode(const FOverriddenPropertyNode& InFrom, FOverriddenPropertyNode& InOutToParent, FOverriddenPropertySet& OutToSet)
	{
		FOverriddenPropertyNode* To = OutToSet.RestoreSubPropertyOperation(InFrom.GetOperation(), InOutToParent, InFrom.GetNodeID());
		for (const FOverriddenPropertyNode& SubNode : InFrom.GetSubPropertyNodes())
		{
			CopyNode(SubNode, *To, OutToSet);
		}
	}

	FValue Header;
	FValue Payload;
	FOverriddenPropertySet HeaderOverrides;
	FOverriddenPropertySet PayloadOverrides;
};

/** The class default object level: the root of every chain. */
static FLevel MakeRootLevel(FHouseModel& InOutModel)
{
	FValue Header = InOutModel.MakeHeaderDefaults();
	FValue Payload = InOutModel.MakeMeshDefaults(Header);
	return FLevel(MoveTemp(Header), MoveTemp(Payload));
}

/** A new level over InParent, with no override yet. */
static FLevel BeginLevel(const FLevel& InParent)
{
	return FLevel(InParent.Header, InParent.Payload);
}

/**
 * Replaces InSlot's material in InOutLevel: the slot is Replace in the header, and the payload's slot starts from the new material's class defaults.
 */
static void ReplaceMaterial(FName InSlot, FName InMaterial, FHouseModel& InOutModel, FLevel& InOutLevel)
{
	N(InOutLevel.Header, { InSlot }) = InMaterial;
	SetOperation(InOutModel.HeaderStruct, { InSlot }, EOverriddenPropertyOperation::Replace, InOutLevel.HeaderOverrides);
	InOutLevel.Payload = InOutModel.Convert(InOutLevel.Payload, InOutLevel.Header);
	// The old wrapper's overrides go with it
	const FOverriddenPropertyNodeID SlotID(FindFProperty<FProperty>(InOutLevel.Payload.Type, InSlot));
	InOutLevel.PayloadOverrides.GetRootOverriddenPropertyNode().GetSubPropertyNodes().RemoveAll([&SlotID](const FOverriddenPropertyNode& Node) { return Node.GetNodeID() == SlotID; });
}

static FLevelBytes SaveLevel(const FLevel& InParent, FHouseModel& InOutModel, FLevel& InOutLevel)
{
	FLevelBytes Bytes;
	UE::EntityMetaData::Record::FRecordTables Tables = UE::EntityMetaData::Record::FRecordTables::ForWriting(Bytes.Names, Bytes.AssetPaths);
	Bytes.Header = SaveValue(InOutLevel.Header, &InParent.Header, InOutLevel.HeaderOverrides, Tables);
	const FValue PayloadParent = InOutModel.Convert(InParent.Payload, InOutLevel.Header);
	Bytes.Payload = SaveValue(InOutLevel.Payload, &PayloadParent, InOutLevel.PayloadOverrides, Tables);
	return Bytes;
}

/**
 * A level read back from InBytes over InParent; a failed read is a test failure of InTest, the level then holding what was read (the
 * parent's header when the header failed to read).
 */
static FLevel ResolveLevel(FAutomationTestBase& InTest, const FLevelBytes& InBytes, const FLevel& InParent, FHouseModel& InOutModel)
{
	FValue Header(InOutModel.HeaderStruct);
	FOverriddenPropertySet HeaderOverrides;
	const UE::EntityMetaData::Record::FRecordTables Tables = InBytes.ReadTables();
	if (!InTest.TestTrue(TEXT("The level's header bytes read back"), LoadValue(InBytes.Header, &InParent.Header, Tables, Header, HeaderOverrides)))
	{
		// A header read in part can name a material the model does not know (GetMeshType finds each slot's wrapper type checked): the
		// parent's header is kept, so the failure is reported rather than asserted
		Header = InParent.Header;
	}
	const FValue PayloadParent = InOutModel.Convert(InParent.Payload, Header);
	FValue Payload(PayloadParent.Type);
	FLevel Level(MoveTemp(Header), MoveTemp(Payload));
	FLevel::CopyOperations(HeaderOverrides, Level.HeaderOverrides);
	InTest.TestTrue(TEXT("The level's payload bytes read back"), LoadValue(InBytes.Payload, &PayloadParent, Tables, Level.Payload, Level.PayloadOverrides));
	return Level;
}

static void SetColor(FName InSlot, FName InParam, const FVector3d& InColor, FLevel& InOutLevel)
{
	D(InOutLevel.Payload, { InSlot, InParam, Names::ChannelR }) = InColor.X;
	D(InOutLevel.Payload, { InSlot, InParam, Names::ChannelG }) = InColor.Y;
	D(InOutLevel.Payload, { InSlot, InParam, Names::ChannelB }) = InColor.Z;
	SetOperation(InOutLevel.Payload.Type, { InSlot, InParam }, EOverriddenPropertyOperation::Replace, InOutLevel.PayloadOverrides);
}

static void SetScalar(std::initializer_list<FName> InPath, double InValue, FLevel& InOutLevel)
{
	D(InOutLevel.Payload, InPath) = InValue;
	SetOperation(InOutLevel.Payload.Type, InPath, EOverriddenPropertyOperation::Replace, InOutLevel.PayloadOverrides);
}

static void SetTexture(std::initializer_list<FName> InPath, const TCHAR* InTexture, FLevel& InOutLevel)
{
	S(InOutLevel.Payload, InPath) = AssetPath(InTexture);
	SetOperation(InOutLevel.Payload.Type, InPath, EOverriddenPropertyOperation::Replace, InOutLevel.PayloadOverrides);
}

static void Report(const TCHAR* InLabel, const FLevel& InLevel, const FLevelBytes* InBytes = nullptr)
{
	UE_LOGF(LogTemp, Display, "[GeneratedStructModel] %ls: type %ls, header {%ls}, payload {%ls}", InLabel, *InLevel.Payload.Type->GetName(), *Dump(InLevel.Header), *Dump(InLevel.Payload));
	if (InBytes)
	{
		UE_LOGF(LogTemp, Display, "[GeneratedStructModel] %ls: header %d bytes holds [%ls], payload %d bytes holds [%ls]", InLabel, InBytes->Header.Num(), *FString::Join(LeavesHeldBy(InBytes->Header, InBytes->ReadTables(), InLevel.Header.Type), TEXT(", ")), InBytes->Payload.Num(), *FString::Join(LeavesHeldBy(InBytes->Payload, InBytes->ReadTables(), InLevel.Payload.Type), TEXT(", ")));
	}
}

using namespace UE::EntityMetaData::Tests::GeneratedStructModel::Names;

#define GS_CHECK(Expr) InTest.TestTrue(TEXT(#Expr), (Expr))
#define GS_REQUIRE(Expr) if (!InTest.TestTrue(TEXT(#Expr), (Expr))) { return; }

static void RunBasic(FAutomationTestBase& InTest)
{
	FHouseModel Model(ETypeNaming::Stable);
	const FLevel Root = MakeRootLevel(Model);

	// Step 1: the prefab House sets Walls.Roughness and Walls.Tint over the class defaults
	FLevel House = BeginLevel(Root);
	SetScalar({ Walls, Roughness }, 0.5, House);
	SetColor(Walls, Tint, FVector3d(0.1, 0.1, 0.1), House);
	FLevelBytes HouseBytes = SaveLevel(Root, Model, House);
	GS_REQUIRE(!HouseBytes.Payload.IsEmpty());

	// Step 2: House_Red, an instance of House, overrides only Walls.Tint.R
	FLevel HouseRed = BeginLevel(House);
	SetScalar({ Walls, Tint, ChannelR }, 0.8, HouseRed);
	GS_CHECK(GetOperation(HouseRed.PayloadOverrides, HouseRed.Payload.Type, { Walls }) == EOverriddenPropertyOperation::Modified);
	GS_CHECK(GetOperation(HouseRed.PayloadOverrides, HouseRed.Payload.Type, { Walls, Tint }) == EOverriddenPropertyOperation::Modified);
	const FLevelBytes HouseRedBytes = SaveLevel(House, Model, HouseRed);
	GS_REQUIRE(!HouseRedBytes.Payload.IsEmpty());

	// Step 3: House changes again (Walls.Tint.G, Walls.Roughness, Roof.Roughness); House_Red is not re-saved, yet resolves to House's new
	// values with House_Red's own Walls.Tint.R on top (later parent changes reach the child)
	D(House.Payload, { Walls, Tint, ChannelG }) = 0.4;
	SetScalar({ Walls, Roughness }, 0.7, House);
	SetScalar({ Roof, Roughness }, 0.2, House);
	HouseBytes = SaveLevel(Root, Model, House);

	const FLevel ResolvedHouse = ResolveLevel(InTest, HouseBytes, Root, Model);
	const FLevel ResolvedRed = ResolveLevel(InTest, HouseRedBytes, ResolvedHouse, Model);
	Report(TEXT("Basic House"), ResolvedHouse, &HouseBytes);
	Report(TEXT("Basic House_Red"), ResolvedRed, &HouseRedBytes);

	GS_CHECK(D(ResolvedRed.Payload, { Walls, Tint, ChannelR }) == 0.8);
	GS_CHECK(D(ResolvedRed.Payload, { Walls, Tint, ChannelG }) == 0.4);
	GS_CHECK(D(ResolvedRed.Payload, { Walls, Tint, ChannelB }) == 0.1);
	GS_CHECK(D(ResolvedRed.Payload, { Walls, Roughness }) == 0.7);
	GS_CHECK(D(ResolvedRed.Payload, { Roof, Roughness }) == 0.2);
	GS_CHECK(SoftName(ResolvedRed.Payload, { Walls, DetailTexture }) == TEXT("T_BrickDetail"));
	GS_CHECK(D(ResolvedRed.Payload, { Roof, Tint, ChannelR }) == 0.2);
	GS_CHECK(LeavesHeldBy(HouseRedBytes.Payload, HouseRedBytes.ReadTables(), ResolvedRed.Payload.Type) == TArray<FString>({ TEXT("Walls.Tint.R") }));
	GS_CHECK(LeavesHeldBy(HouseRedBytes.Header, HouseRedBytes.ReadTables(), ResolvedRed.Header.Type).IsEmpty());
	GS_CHECK(AreOperationsEqual(ResolvedRed.PayloadOverrides, HouseRed.PayloadOverrides));
	GS_CHECK(AreOperationsEqual(ResolvedHouse.PayloadOverrides, House.PayloadOverrides));
}

static void RunMaterialReplaced(FAutomationTestBase& InTest)
{
	FHouseModel Model(ETypeNaming::Stable);
	const FLevel Root = MakeRootLevel(Model);

	FLevel House = BeginLevel(Root);
	SetScalar({ Walls, Roughness }, 0.5, House);
	SetColor(Walls, Tint, FVector3d(0.1, 0.1, 0.1), House);
	SetScalar({ Roof, Roughness }, 0.65, House);
	FLevelBytes HouseBytes = SaveLevel(Root, Model, House);

	// House_Red, an instance of the prefab House, replaces Walls' material M_Brick by M_Stucco and sets GrainScale, a parameter of M_Stucco;
	// House_Red also overrides the texture DetailTexture on Roof, whose material M_Tiles House_Red keeps
	FLevel HouseRed = BeginLevel(House);
	ReplaceMaterial(Walls, M_Stucco, Model, HouseRed);
	SetScalar({ Walls, GrainScale }, 2.0, HouseRed);
	SetTexture({ Roof, DetailTexture }, TEXT("T_Moss"), HouseRed);
	const FLevelBytes HouseRedBytes = SaveLevel(House, Model, HouseRed);
	GS_REQUIRE(!HouseRedBytes.Payload.IsEmpty());

	// House changes Walls (M_Brick, replaced on House_Red) and Roof (kept on House_Red) afterwards
	SetScalar({ Walls, Roughness }, 0.55, House);
	SetScalar({ Roof, Roughness }, 0.2, House);
	HouseBytes = SaveLevel(Root, Model, House);
	const FLevel ResolvedHouse = ResolveLevel(InTest, HouseBytes, Root, Model);

	// Without the slot header: the payload is read into the prefab's mesh type
	{
		// What a reader does when the payload struct is derived from the prefab's classes only: Walls' tag holds GenProto_M_Stucco,
		// the property is GenProto_M_Brick, and tagged loading skips the whole tag (FStructProperty::ConvertFromType)
		FValue Payload(ResolvedHouse.Payload.Type);
		FOverriddenPropertySet PayloadOverrides;
		if (GS_CHECK(LoadValue(HouseRedBytes.Payload, &ResolvedHouse.Payload, HouseRedBytes.ReadTables(), Payload, PayloadOverrides)))
		{
			UE_LOGF(LogTemp, Display, "[GeneratedStructModel] MaterialReplaced without header: type %ls, payload {%ls}", *Payload.Type->GetName(), *Dump(Payload));
			UE_LOGF(LogTemp, Display, "[GeneratedStructModel] MaterialReplaced without header: overrides\n%ls", *PayloadOverrides.ToDebugString());
			// Expected failure: House's M_Brick overrides show through, GrainScale does not exist
			GS_CHECK(D(Payload, { Walls, Roughness }) == 0.55);
			GS_CHECK(!HasField(Payload, { Walls, GrainScale }));
			GS_CHECK(SoftName(Payload, { Roof, DetailTexture }) == TEXT("T_Moss"));
		}
	}

	// With the slot header: the payload is read into the mesh type of the resolved materials
	{
		const FLevel ResolvedRed = ResolveLevel(InTest, HouseRedBytes, ResolvedHouse, Model);
		Report(TEXT("MaterialReplaced House"), ResolvedHouse, &HouseBytes);
		Report(TEXT("MaterialReplaced House_Red"), ResolvedRed, &HouseRedBytes);
		GS_REQUIRE(N(ResolvedRed.Header, { Walls }) == M_Stucco);
		GS_REQUIRE(HasField(ResolvedRed.Payload, { Walls, GrainScale }));
		GS_CHECK(D(ResolvedRed.Payload, { Walls, GrainScale }) == 2.0);
		// M_Stucco's defaults, nothing from House's M_Brick overrides
		GS_CHECK(D(ResolvedRed.Payload, { Walls, Roughness }) == 0.9);
		GS_CHECK(D(ResolvedRed.Payload, { Walls, Tint, ChannelR }) == 0.9);
		GS_CHECK(D(ResolvedRed.Payload, { Walls, Tint, ChannelB }) == 0.8);
		// Roof: own texture override, House's later Roughness change
		GS_CHECK(SoftName(ResolvedRed.Payload, { Roof, DetailTexture }) == TEXT("T_Moss"));
		GS_CHECK(D(ResolvedRed.Payload, { Roof, Roughness }) == 0.2);
		GS_CHECK(LeavesHeldBy(HouseRedBytes.Header, HouseRedBytes.ReadTables(), ResolvedRed.Header.Type) == TArray<FString>({ TEXT("Walls") }));
		GS_CHECK(LeavesHeldBy(HouseRedBytes.Payload, HouseRedBytes.ReadTables(), ResolvedRed.Payload.Type) == TArray<FString>({ TEXT("Walls.GrainScale"), TEXT("Roof.DetailTexture") }));
		GS_CHECK(AreOperationsEqual(ResolvedRed.HeaderOverrides, HouseRed.HeaderOverrides));
		GS_CHECK(AreOperationsEqual(ResolvedRed.PayloadOverrides, HouseRed.PayloadOverrides));
	}
}

static void RunSlotLayoutDrift(FAutomationTestBase& InTest)
{
	FHouseModel Model(ETypeNaming::Stable);
	const FLevel Root = MakeRootLevel(Model);

	FLevel House = BeginLevel(Root);
	SetScalar({ Walls, Roughness }, 0.5, House);
	const FLevelBytes HouseBytes = SaveLevel(Root, Model, House);

	FLevel HouseRed = BeginLevel(House);
	SetScalar({ Walls, Tint, ChannelR }, 0.8, HouseRed);
	SetTexture({ Names::Windows }, TEXT("M_GlassTinted"), HouseRed);
	const FLevelBytes HouseRedBytes = SaveLevel(House, Model, HouseRed);

	// SM_House gains Chimney and loses Windows; House is loaded into the new types and re-saved with a Chimney override
	Model.AddChimneyRemoveWindows();
	const FLevel NewRoot = MakeRootLevel(Model);
	FLevel NewHouse = ResolveLevel(InTest, HouseBytes, NewRoot, Model);
	GS_CHECK(D(NewHouse.Payload, { Walls, Roughness }) == 0.5);
	SetScalar({ Chimney, Roughness }, 0.4, NewHouse);
	const FLevelBytes NewHouseBytes = SaveLevel(NewRoot, Model, NewHouse);

	const FLevel ResolvedHouse = ResolveLevel(InTest, NewHouseBytes, NewRoot, Model);
	const FLevel ResolvedRed = ResolveLevel(InTest, HouseRedBytes, ResolvedHouse, Model);
	Report(TEXT("SlotDrift House_Red"), ResolvedRed);
	GS_CHECK(!HasField(ResolvedRed.Payload, { Names::Windows }));
	GS_CHECK(D(ResolvedRed.Payload, { Walls, Tint, ChannelR }) == 0.8);
	GS_CHECK(D(ResolvedRed.Payload, { Walls, Roughness }) == 0.5);
	GS_CHECK(D(ResolvedRed.Payload, { Chimney, Roughness }) == 0.4);
	GS_CHECK(D(ResolvedRed.Payload, { Chimney, Tint, ChannelR }) == 0.5);
	UE_LOGF(LogTemp, Display, "[GeneratedStructModel] SlotDrift House_Red overrides\n%ls", *ResolvedRed.PayloadOverrides.ToDebugString());
	GS_CHECK(GetOperation(ResolvedRed.PayloadOverrides, ResolvedRed.Payload.Type, { Walls, Tint, ChannelR }) == EOverriddenPropertyOperation::Replace);
}

static void RunNestedDrift(FAutomationTestBase& InTest, ETypeNaming InNaming)
{
	FHouseModel Model(InNaming);
	const FLevel Root = MakeRootLevel(Model);
	const FString OldBrickName = Model.WrapperTypes[M_Brick]->GetName();

	FLevel House = BeginLevel(Root);
	SetScalar({ Walls, Roughness }, 0.5, House);
	SetScalar({ Roof, Roughness }, 0.65, House);
	const FLevelBytes HouseBytes = SaveLevel(Root, Model, House);

	FLevel HouseRed = BeginLevel(House);
	SetScalar({ Walls, Roughness }, 0.8, HouseRed);
	SetScalar({ Roof, Tint, ChannelG }, 0.75, HouseRed);
	const FLevelBytes HouseRedBytes = SaveLevel(House, Model, HouseRed);

	// M_Brick gains Gloss; House is loaded into the new types and re-saved with a Gloss override
	Model.AddGlossToBrick();
	const FString NewBrickName = Model.WrapperTypes[M_Brick]->GetName();
	const FLevel NewRoot = MakeRootLevel(Model);
	FLevel NewHouse = ResolveLevel(InTest, HouseBytes, NewRoot, Model);
	SetScalar({ Walls, Gloss }, 0.25, NewHouse);
	const FLevelBytes NewHouseBytes = SaveLevel(NewRoot, Model, NewHouse);

	const FLevel ResolvedHouse = ResolveLevel(InTest, NewHouseBytes, NewRoot, Model);
	const FLevel ResolvedRed = ResolveLevel(InTest, HouseRedBytes, ResolvedHouse, Model);
	const TCHAR* Label = InNaming == ETypeNaming::Stable ? TEXT("NestedDrift(stable) House_Red") : TEXT("NestedDrift(hash) House_Red");
	UE_LOGF(LogTemp, Display, "[GeneratedStructModel] %ls: M_Brick type %ls -> %ls", Label, *OldBrickName, *NewBrickName);
	Report(Label, ResolvedRed);

	GS_CHECK(D(ResolvedRed.Payload, { Roof, Tint, ChannelG }) == 0.75);
	GS_CHECK(D(ResolvedRed.Payload, { Roof, Roughness }) == 0.65);
	if (InNaming == ETypeNaming::Stable)
	{
		GS_CHECK(OldBrickName == NewBrickName);
		GS_CHECK(D(ResolvedRed.Payload, { Walls, Roughness }) == 0.8);
		GS_CHECK(D(ResolvedRed.Payload, { Walls, Gloss }) == 0.25);
		GS_CHECK(AreOperationsEqual(ResolvedRed.PayloadOverrides, HouseRed.PayloadOverrides));
	}
	else
	{
		// The trap: the type name follows the layout, so every Walls tag saved before Gloss was added mismatches and is skipped whole, at both
		// levels: House loses Walls.Roughness 0.5 when House is loaded into the new types, and House_Red loses Walls.Roughness 0.8, so
		// Walls.Roughness is M_Brick's class default 0.3; only House's Walls.Gloss, saved after the change, arrives
		GS_CHECK(OldBrickName != NewBrickName);
		GS_CHECK(D(ResolvedRed.Payload, { Walls, Roughness }) == 0.3);
		GS_CHECK(D(ResolvedRed.Payload, { Walls, Gloss }) == 0.25);
	}
}

static void RunNestedLayoutDrift(FAutomationTestBase& InTest)
{
	// Layout-hash type names
	{
		RunNestedDrift(InTest, ETypeNaming::LayoutHash);
	}
	// Stable type names
	{
		RunNestedDrift(InTest, ETypeNaming::Stable);
	}
}

static void RunThreeLevelChain(FAutomationTestBase& InTest, int32 InSection)
{
	FHouseModel Model(ETypeNaming::Stable);
	const FLevel Root = MakeRootLevel(Model);

	FLevel House = BeginLevel(Root);
	SetScalar({ Walls, Roughness }, 0.5, House);
	SetColor(Walls, Tint, FVector3d(0.1, 0.1, 0.1), House);
	SetScalar({ Roof, Roughness }, 0.65, House);
	FLevelBytes HouseBytes = SaveLevel(Root, Model, House);

	// Per member, through a derived prefab: the prefab House, a prefab Derived that derives from House, and House_Red, an instance of Derived
	if (InSection == 0)
	{
		FLevel Derived = BeginLevel(House);
		SetScalar({ Walls, Tint, ChannelB }, 0.3, Derived);
		const FLevelBytes DerivedBytes = SaveLevel(House, Model, Derived);

		FLevel HouseRed = BeginLevel(Derived);
		SetScalar({ Walls, Tint, ChannelR }, 0.8, HouseRed);
		const FLevelBytes HouseRedBytes = SaveLevel(Derived, Model, HouseRed);

		D(House.Payload, { Walls, Tint, ChannelG }) = 0.4;
		SetScalar({ Walls, Roughness }, 0.7, House);
		HouseBytes = SaveLevel(Root, Model, House);

		const FLevel ResolvedHouse = ResolveLevel(InTest, HouseBytes, Root, Model);
		const FLevel ResolvedDerived = ResolveLevel(InTest, DerivedBytes, ResolvedHouse, Model);
		const FLevel ResolvedRed = ResolveLevel(InTest, HouseRedBytes, ResolvedDerived, Model);
		Report(TEXT("ThreeLevel House_Red"), ResolvedRed, &HouseRedBytes);
		GS_CHECK(D(ResolvedRed.Payload, { Walls, Tint, ChannelR }) == 0.8);
		GS_CHECK(D(ResolvedRed.Payload, { Walls, Tint, ChannelG }) == 0.4);
		GS_CHECK(D(ResolvedRed.Payload, { Walls, Tint, ChannelB }) == 0.3);
		GS_CHECK(D(ResolvedRed.Payload, { Walls, Roughness }) == 0.7);
		GS_CHECK(D(ResolvedRed.Payload, { Roof, Roughness }) == 0.65);
		GS_CHECK(AreOperationsEqual(ResolvedDerived.PayloadOverrides, Derived.PayloadOverrides));
		GS_CHECK(AreOperationsEqual(ResolvedRed.PayloadOverrides, HouseRed.PayloadOverrides));
	}

	// Material replaced on the derived prefab Derived (Walls: M_Brick by M_Stucco), parameter overridden on the instance House_Red
	if (InSection == 1)
	{
		FLevel Derived = BeginLevel(House);
		ReplaceMaterial(Walls, M_Stucco, Model, Derived);
		SetScalar({ Walls, GrainScale }, 2.0, Derived);
		const FLevelBytes DerivedBytes = SaveLevel(House, Model, Derived);

		FLevel HouseRed = BeginLevel(Derived);
		SetScalar({ Walls, Roughness }, 0.95, HouseRed);
		const FLevelBytes HouseRedBytes = SaveLevel(Derived, Model, HouseRed);

		// House changes M_Brick parameters (gone on Derived) and Roof
		SetScalar({ Walls, Roughness }, 0.7, House);
		SetScalar({ Roof, Roughness }, 0.2, House);
		HouseBytes = SaveLevel(Root, Model, House);

		const FLevel ResolvedHouse = ResolveLevel(InTest, HouseBytes, Root, Model);
		const FLevel ResolvedDerived = ResolveLevel(InTest, DerivedBytes, ResolvedHouse, Model);
		const FLevel ResolvedRed = ResolveLevel(InTest, HouseRedBytes, ResolvedDerived, Model);
		Report(TEXT("ThreeLevelReplaced House_Red"), ResolvedRed, &HouseRedBytes);
		GS_REQUIRE(N(ResolvedRed.Header, { Walls }) == M_Stucco);
		GS_CHECK(D(ResolvedRed.Payload, { Walls, Roughness }) == 0.95);
		GS_CHECK(D(ResolvedRed.Payload, { Walls, GrainScale }) == 2.0);
		GS_CHECK(D(ResolvedRed.Payload, { Walls, Tint, ChannelG }) == 0.9);
		GS_CHECK(D(ResolvedRed.Payload, { Roof, Roughness }) == 0.2);
		// The instance's header holds nothing: the material comes from the derived prefab
		GS_CHECK(LeavesHeldBy(HouseRedBytes.Header, HouseRedBytes.ReadTables(), ResolvedRed.Header.Type).IsEmpty());
		GS_CHECK(LeavesHeldBy(HouseRedBytes.Payload, HouseRedBytes.ReadTables(), ResolvedRed.Payload.Type) == TArray<FString>({ TEXT("Walls.Roughness") }));
		GS_CHECK(AreOperationsEqual(ResolvedRed.PayloadOverrides, HouseRed.PayloadOverrides));
	}
}

#undef GS_CHECK
#undef GS_REQUIRE

} // namespace UE::EntityMetaData::Tests::GeneratedStructModel

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructBasicTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.GeneratedStruct.Basic", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructBasicTest::RunTest(const FString& Parameters)
{
	UE::EntityMetaData::Tests::GeneratedStructModel::RunBasic(*this);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructMaterialReplacedTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.GeneratedStruct.MaterialReplaced", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructMaterialReplacedTest::RunTest(const FString& Parameters)
{
	// House_Red's payload read without its slot header: Walls' tag holds M_Stucco's type where the property is M_Brick's, and the engine logs it
	AddExpectedMessagePlain(TEXT("has a struct type mismatch"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	UE::EntityMetaData::Tests::GeneratedStructModel::RunMaterialReplaced(*this);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructSlotDriftTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.GeneratedStruct.SlotLayoutDrift", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructSlotDriftTest::RunTest(const FString& Parameters)
{
	UE::EntityMetaData::Tests::GeneratedStructModel::RunSlotLayoutDrift(*this);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructNestedDriftTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.GeneratedStruct.NestedLayoutDrift", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructNestedDriftTest::RunTest(const FString& Parameters)
{
	// Under layout-hash type names the drifted layout of Walls' material has another type name, which the engine logs as a struct type mismatch
	AddExpectedMessagePlain(TEXT("has a struct type mismatch"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
	UE::EntityMetaData::Tests::GeneratedStructModel::RunNestedLayoutDrift(*this);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructThreeLevelTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.GeneratedStruct.ThreeLevelChain", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructThreeLevelTest::RunTest(const FString& Parameters)
{
	UE::EntityMetaData::Tests::GeneratedStructModel::RunThreeLevelChain(*this, 0);
	UE::EntityMetaData::Tests::GeneratedStructModel::RunThreeLevelChain(*this, 1);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
