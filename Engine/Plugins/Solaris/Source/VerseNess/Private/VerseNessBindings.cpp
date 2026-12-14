// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseNessBindings.h"
#include "VerseNessDynValueBindings.h"
#include "NessSpecify.h"
#include "NessSaveMember.h"
#include "NessLoadMember.h"
#include "NessRegisterUE.h"
#include "NessUObjectBindingsInternal.h"
#include "Containers/Map.h"
#include "Misc/StructBuilder.h"
#include "Templates/Casts.h"
#include "UObject/DynamicallyTypedValue.h"
#include "PropertyReference.h"
#include "VerseVM/VVMNativeFunction.h"

using namespace ::UE::Verse;

DEFINE_LOG_CATEGORY_STATIC(LogVerseNess, Log, All);

namespace Ness::UE
{

////////////////////////////////////////////////////////////////////////////////////////////////

static FRuntimeType* GetIrreducibleType(FRuntimeType::EKind Kind)
{
	using EKind = FRuntimeType::EKind;

	if (Kind == FVerseRuntimeTypeIds::NullKind)
	{
		return nullptr;
	}

	switch (Kind)
	{
	case EKind::Dynamic:	return &FRuntimeTypeDynamic::Get();
	case EKind::Logic:		return &FRuntimeTypeLogic::Get();
	case EKind::Float:		return &FRuntimeTypeFloat::Get();
	case EKind::Char8:		return &FRuntimeTypeChar8::Get();
	case EKind::Char32:		return &FRuntimeTypeChar32::Get();
	case EKind::Int64:		return &FRuntimeTypeInt64::Get();
	case EKind::Rational:	return &FRuntimeTypeRational::Get();
	case EKind::String:		return &FRuntimeTypeString::Get();
	case EKind::Name:		return &FRuntimeTypeName::Get();
	case EKind::Class:		return &FRuntimeTypeClass::Get();
	case EKind::Object:		return &FRuntimeTypeObject::Get();
#if WITH_VERSE_BPVM
	case EKind::Function:	return &FRuntimeTypeFunction::Get();
#endif
	default:				break;
	}

	UE_LOGF(LogVerseNess, Warning, "Cannot load Verse runtime type kind %u", static_cast<uint32>(Kind));
	return nullptr;
}

// Adds a descriptor under one of two names: an irreducible kind as an enumerator, a parametric kind
// as a dynamically typed struct member whose per-instance id conveys the kind.
static void AddTypeDescriptorMember(FMemberBuilder& Dst, FMemberId KindName, FMemberId TypeName, const FRuntimeType& Type, const FVerseRuntimeTypeIds& TypeIds, const FSaveContext& Ctx)
{
	if (FVerseRuntimeTypeIds::IsParametric(Type.Kind))
	{
		const FDualStructId Id = TypeIds.DescriptorId(Type.Kind);
		const FRuntimeType* TypePtr = &Type;
		Dst.AddStruct(TypeName, Id, SaveStruct(&TypePtr, Id, Ctx));
	}
	else
	{
		Dst.AddEnum(KindName, TypeIds.KindEnum, Type.Kind);
	}
}

// Dispatches on the type of the member, not on its name
static FRuntimeType* LoadTypeDescriptor(FMemberLoader& Members)
{
	if (Members.PeekKind() == EMemberKind::Leaf)
	{
		return GetIrreducibleType(static_cast<FRuntimeType::EKind>(Members.GrabLeaf().AsUnderlyingValue<uint8>()));
	}

	FRuntimeType* Type = nullptr;
	LoadStruct(&Type, Members.GrabStruct());
	return Type;
}

////////////////////////////////////////////////////////////////////////////////////////////////

void FRuntimeTypeKindBinding::SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline, const FSaveContext& Ctx)
{
	using EKind = FRuntimeType::EKind;

	const FRuntimeType* Type = *static_cast<const FRuntimeType* const*>(Src);
	check(Type && Type->Kind == Kind);

	switch (Kind)
	{
	case EKind::Reference:
		AddTypeDescriptorMember(Dst, TypeIds.Kind, GIds.Members.Type, static_cast<const FRuntimeTypeReference*>(Type)->GetValueType(), TypeIds, Ctx);
		break;
	case EKind::Array:
		AddTypeDescriptorMember(Dst, TypeIds.Kind, GIds.Members.Type, static_cast<const FRuntimeTypeArray*>(Type)->GetElementType(), TypeIds, Ctx);
		break;
	case EKind::Map:
	{
		const FRuntimeTypeMap* MapType = static_cast<const FRuntimeTypeMap*>(Type);
		AddTypeDescriptorMember(Dst, TypeIds.KeyKind, GIds.Members.Key, MapType->GetKeyType(), TypeIds, Ctx);
		AddTypeDescriptorMember(Dst, TypeIds.ValueKind, GIds.Members.Value, MapType->GetValueType(), TypeIds, Ctx);
		break;
	}
	default:
		checkf(false, TEXT("Cannot save Verse runtime type kind %u"), static_cast<__underlying_type(EKind)>(Kind));
		break;
	}
}

void FRuntimeTypeKindBinding::LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	using EKind = FRuntimeType::EKind;

	check(Method == ECustomLoadMethod::Assign);

	FMemberLoader Members(Src);

	FRuntimeType* Result = nullptr;
	switch (Kind)
	{
	case EKind::Reference:
		if (FRuntimeType* ValueType = LoadTypeDescriptor(Members))
		{
			Result = &FRuntimeTypeReference::Get(*ValueType);
		}
		break;
	case EKind::Array:
		if (FRuntimeType* ElementType = LoadTypeDescriptor(Members))
		{
			Result = &FRuntimeTypeArray::Get(*ElementType);
		}
		break;
	case EKind::Map:
	{
		FRuntimeType* KeyType = LoadTypeDescriptor(Members);
		FRuntimeType* ValueType = LoadTypeDescriptor(Members);
		if (KeyType && ValueType)
		{
			Result = &FRuntimeTypeMap::Get(*KeyType, *ValueType);
		}
		break;
	}

	default:
		UE_LOGF(LogVerseNess, Warning, "Cannot load Verse runtime type kind %u", static_cast<uint32>(Kind));
		break;
	}

	*static_cast<FRuntimeType**>(Dst) = Result;
}

bool FRuntimeTypeKindBinding::DiffCustom(const void* A, const void* B, const FBindContext&) const
{
	// Runtime types are interned by the Get() factories, so pointer identity is type identity.
	return *static_cast<const FRuntimeType* const*>(A) != *static_cast<const FRuntimeType* const*>(B);
}

////////////////////////////////////////////////////////////////////////////////////////////////

// Maps a type to the struct id its self-contained payload saves with: the raw struct id
// irreducible kinds are bound at, wrapper ids for composite kinds - their raw memory carries no
// type info, so they save as manually built wrapper structs - the enumerator name struct for
// enums and the on-demand bound schema id for script structs.
static FBindId PayloadStructIdForType(const FRuntimeType& Type, const FVerseValueWrapperIds& WrapperIds)
{
	using EKind = FRuntimeType::EKind;

	switch (Type.Kind)
	{
	case EKind::Dynamic:		return GIds.VersePrimitiveIds.Dynamic;
	case EKind::Logic:			return GIds.VersePrimitiveIds.Logic;
	case EKind::Float:			return GIds.VersePrimitiveIds.Float;
	case EKind::Char8:			return GIds.VersePrimitiveIds.Char8;
	case EKind::Char32:			return GIds.VersePrimitiveIds.Char32;
	case EKind::Int64:			return GIds.VersePrimitiveIds.Int64;
	case EKind::Rational:		return GIds.VersePrimitiveIds.Rational;
	case EKind::String:			return GIds.VersePrimitiveIds.String;
	case EKind::Name:			return GIds.Structs.Name;
	case EKind::Class:			return GIds.Structs.ClassPtr;
	case EKind::Object:			return GIds.Structs.ObjectPtr;
#if WITH_VERSE_BPVM
	case EKind::Function:		return GIds.VersePrimitiveIds.Function;
#endif
	// A reference holds raw in-memory pointers that can't be serialized, so it binds to the
	// existing FReferencePropertyBinding (empty save / null load), collapsing all referent
	// types to one struct.
	case EKind::Reference:		return GIds.VersePrimitiveIds.ReferencePropertyValue;
	case EKind::Array:
	case EKind::Map:			return WrapperIds.Items;
	default: break;
	}

	checkf(false, TEXT("Unhandled Verse value type kind %u"), static_cast<__underlying_type(FRuntimeType::EKind)>(Type.Kind));
	return FBindId{};
}

// A built payload struct together with the id identifying its saved schema.
struct FBuiltPayload
{
	FBindId Id;
	FBuiltStruct* Struct;
};

static FBuiltPayload SaveValuePayload(const FRuntimeType& Type, const void* Data, const FVerseValueWrapperIds& WrapperIds, const FSaveContext& Ctx);
static void LoadValuePayload(FRuntimeType& Type, void* Data, FStructLoadView Src);

static FScriptMapLayout MakeMapLayout(const FRuntimeTypeMap& Type)
{
	return FScriptMap::GetScriptLayout(
		IntCastChecked<int32>(Type.GetKeyType().GetNumBytes()), Type.GetKeyType().GetMinAlignment(),
		IntCastChecked<int32>(Type.GetValueType().GetNumBytes()), Type.GetValueType().GetMinAlignment());
}

// Saves array elements as a range whose schema id is chosen per instance from the element kind,
// repeating no type descriptor since the outermost value's descriptor determines every depth.
static FTypedRange SaveArrayElements(const FRuntimeTypeArray& Type, const void* Data, const FVerseValueWrapperIds& WrapperIds, const FSaveContext& Ctx)
{
	const FRuntimeType& ElementType = Type.GetElementType();
	const uint32 ElementSize = IntCastChecked<uint32>(ElementType.GetNumBytes());
	const FBindId ElementId = PayloadStructIdForType(ElementType, WrapperIds);

	const FScriptArray* Array = static_cast<const FScriptArray*>(Data);
	const int32 Num = Array->Num();

	const FDeepMemberType RangeMember = MakeStructRangeType(DefaultRangeMax, ElementId);
	FTypedRange Out{ RangeMember, nullptr };
	if (Num)
	{
		FStructRangeSaver Saver(Ctx.Scratch, static_cast<uint64>(Num));
		const uint8* ElementData = static_cast<const uint8*>(Array->GetData());
		for (int32 Idx = 0; Idx < Num; ++Idx)
		{
			Saver.AddItem(SaveValuePayload(ElementType, ElementData + Idx * ElementSize, WrapperIds, Ctx).Struct);
		}
		Out = Saver.Finalize(RangeMember);
	}
	return Out;
}

// Saves map pairs in iteration order as a range of { Key: <payload>, Value: <payload> } structs.
static FTypedRange SaveMapPairs(const FRuntimeTypeMap& Type, const void* Data, const FVerseValueWrapperIds& WrapperIds, const FSaveContext& Ctx)
{
	const FScriptMapLayout Layout = MakeMapLayout(Type);
	const FScriptMap* Map = static_cast<const FScriptMap*>(Data);

	const FDeepMemberType RangeMember = MakeStructRangeType(DefaultRangeMax, FBindId(WrapperIds.MapPair));
	FTypedRange Out{ RangeMember, nullptr };
	if (const int32 Num = Map->Num())
	{
		const FStructDeclaration& PairDeclaration = Ctx.GetDeclaration(WrapperIds.MapPair);
		FStructRangeSaver Saver(Ctx.Scratch, static_cast<uint64>(Num));
		FMemberBuilder Pair;
		for (int32 Idx = 0, MaxIdx = Map->GetMaxIndex(); Idx != MaxIdx; ++Idx)
		{
			if (Map->IsValidIndex(Idx))
			{
				const uint8* PairData = static_cast<const uint8*>(Map->GetData(Idx, Layout));
				FBuiltPayload Key = SaveValuePayload(Type.GetKeyType(), PairData, WrapperIds, Ctx);
				Pair.AddStruct(GIds.Members.Key, Key.Id, Key.Struct);
				FBuiltPayload Value = SaveValuePayload(Type.GetValueType(), PairData + Layout.ValueOffset, WrapperIds, Ctx);
				Pair.AddStruct(GIds.Members.Value, Value.Id, Value.Struct);
				Saver.AddItem(Pair.BuildAndReset(Ctx.Scratch, PairDeclaration, GIds.Debug));
			}
		}
		Out = Saver.Finalize(RangeMember);
	}
	return Out;
}

// Saves any value as a self-contained payload struct so composite kinds can nest each other.
static FBuiltPayload SaveValuePayload(const FRuntimeType& Type, const void* Data, const FVerseValueWrapperIds& WrapperIds, const FSaveContext& Ctx)
{
	using EKind = FRuntimeType::EKind;

	const FBindId Id = PayloadStructIdForType(Type, WrapperIds);
	switch (Type.Kind)
	{
	case EKind::Array:
	{
		FMemberBuilder Elements;
		Elements.AddRange(GIds.Members.Items, SaveArrayElements(static_cast<const FRuntimeTypeArray&>(Type), Data, WrapperIds, Ctx));
		return { Id, Elements.BuildAndReset(Ctx.Scratch, Ctx.GetDeclaration(Id), GIds.Debug) };
	}
	case EKind::Map:
	{
		FMemberBuilder Pairs;
		Pairs.AddRange(GIds.Members.Items, SaveMapPairs(static_cast<const FRuntimeTypeMap&>(Type), Data, WrapperIds, Ctx));
		return { Id, Pairs.BuildAndReset(Ctx.Scratch, Ctx.GetDeclaration(Id), GIds.Debug) };
	}
	default:
		// Irreducible kinds and script structs save through their bound struct schema.
		return { Id, SaveStruct(Data, Id, Ctx) };
	}
}

static void LoadArrayElements(const FRuntimeTypeArray& Type, void* Data, FMemberLoader& Members)
{
	FRuntimeType& ElementType = Type.GetElementType();
	const uint32 ElementSize = IntCastChecked<uint32>(ElementType.GetNumBytes());
	const uint32 ElementAlignment = ElementType.GetMinAlignment();

	FScriptArray* Array = static_cast<FScriptArray*>(Data);
	if (const int32 OldNum = Array->NumUnchecked())
	{
		uint8* OldData = static_cast<uint8*>(Array->GetData());
		for (int32 Idx = 0; Idx < OldNum; ++Idx)
		{
			ElementType.DestroyValue(OldData + Idx * ElementSize);
		}
		Array->Empty(0, ElementSize, ElementAlignment);
	}

	FRangeLoadView RangeView = Members.GrabRange();
	const int32 NewNum = IntCastChecked<int32>(RangeView.Num());
	if (NewNum == 0)
	{
		return;
	}

	Array->Add(NewNum, ElementSize, ElementAlignment);

	uint8* NewData = static_cast<uint8*>(Array->GetData());
	int32 Idx = 0;
	for (FStructLoadView ItemView : RangeView.AsStructs())
	{
		void* Slot = NewData + Idx * ElementSize;
		// Slot is uninitialized; default-construct first so the element
		// payload's assign-mode load sees a well-formed value.
		ElementType.InitializeValue(Slot);
		LoadValuePayload(ElementType, Slot, ItemView);
		++Idx;
	}
}

// Loads a payload struct saved by SaveValuePayload into a freshly initialized value. Composite
// kinds can't dispatch through LoadStruct - their raw memory carries no type info to load into -
// so their wrappers are walked directly, dispatching on the kind the loaded descriptor implies.
static void LoadValuePayload(FRuntimeType& Type, void* Data, FStructLoadView Src)
{
	using EKind = FRuntimeType::EKind;

	switch (Type.Kind)
	{
	case EKind::Array:
	{
		FMemberLoader Members(Src);
		LoadArrayElements(static_cast<FRuntimeTypeArray&>(Type), Data, Members);
		break;
	}
	case EKind::Map:
	{
		const FRuntimeTypeMap& MapType = static_cast<const FRuntimeTypeMap&>(Type);
		FRuntimeType& KeyType = MapType.GetKeyType();
		FRuntimeType& ValueType = MapType.GetValueType();
		const FScriptMapLayout Layout = MakeMapLayout(MapType);

		FScriptMap* Map = static_cast<FScriptMap*>(Data);
		if (Map->Num())
		{
			for (int32 Idx = 0, MaxIdx = Map->GetMaxIndex(); Idx != MaxIdx; ++Idx)
			{
				if (Map->IsValidIndex(Idx))
				{
					uint8* PairData = static_cast<uint8*>(Map->GetData(Idx, Layout));
					KeyType.DestroyValue(PairData);
					ValueType.DestroyValue(PairData + Layout.ValueOffset);
				}
			}
			Map->Empty(0, Layout);
		}

		FMemberLoader Members(Src);
		FRangeLoadView Pairs = Members.GrabRange();
		for (FStructLoadView PairView : Pairs.AsStructs())
		{
			const int32 Idx = Map->AddUninitialized(Layout);
			uint8* PairData = static_cast<uint8*>(Map->GetData(Idx, Layout));
			KeyType.InitializeValue(PairData);
			ValueType.InitializeValue(PairData + Layout.ValueOffset);
			FMemberLoader PairMembers(PairView);
			LoadValuePayload(KeyType, PairData, PairMembers.GrabStruct());
			LoadValuePayload(ValueType, PairData + Layout.ValueOffset, PairMembers.GrabStruct());
		}
		if (Map->Num())
		{
			Map->Rehash(Layout, [&KeyType](const void* Key) { return KeyType.GetValueHash(Key); });
		}
		break;
	}
	default:
		// Irreducible kinds and script structs dispatch on the saved struct id.
		LoadStruct(Data, Src);
		break;
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////

// The descriptor struct ids are listed in the order of the parametric kinds, which must be contiguous
#define UE_VERSENESS_PARAMETRIC_INDEX(Name) FVerseRuntimeTypeIds::ParametricIndex(FRuntimeType::EKind::Name)
static_assert(UE_VERSENESS_PARAMETRIC_INDEX(Option) == 0 && UE_VERSENESS_PARAMETRIC_INDEX(Reference) == 1 &&
			  UE_VERSENESS_PARAMETRIC_INDEX(Array) == 2 && UE_VERSENESS_PARAMETRIC_INDEX(Map) == 3 &&
			  UE_VERSENESS_PARAMETRIC_INDEX(Tuple) == 4 && UE_VERSENESS_PARAMETRIC_INDEX(Struct) == 5 &&
			  UE_VERSENESS_PARAMETRIC_INDEX(Enumeration) == 6 && FVerseRuntimeTypeIds::NumParametricKinds == 7);
#undef UE_VERSENESS_PARAMETRIC_INDEX

FVerseRuntimeTypeIds::FVerseRuntimeTypeIds(const FCommonScopeIds& Scopes, TIdIndexer<FSensitiveName>& Names)
: KindEnum(Names.IndexEnum({ Scopes.VerseNative, Names.MakeTypename("RuntimeTypeKind") }))
, Parametric
  {
	FDualStructId(Names.IndexStruct({ Scopes.VerseNative, Names.MakeTypename("TypeOption") })),
	FDualStructId(Names.IndexStruct({ Scopes.VerseNative, Names.MakeTypename("TypeReference") })),
	FDualStructId(Names.IndexStruct({ Scopes.VerseNative, Names.MakeTypename("TypeArray") })),
	FDualStructId(Names.IndexStruct({ Scopes.VerseNative, Names.MakeTypename("TypeMap") })),
	FDualStructId(Names.IndexStruct({ Scopes.VerseNative, Names.MakeTypename("TypeTuple") })),
	FDualStructId(Names.IndexStruct({ Scopes.VerseNative, Names.MakeTypename("TypeStruct") })),
	FDualStructId(Names.IndexStruct({ Scopes.VerseNative, Names.MakeTypename("TypeEnum") })),
  }
, Kind(			Names.NameMember("Kind"))
, KeyKind(		Names.NameMember("KeyKind"))
, ValueKind(	Names.NameMember("ValueKind"))
{}

FVerseValueWrapperIds::FVerseValueWrapperIds(const FCommonScopeIds& Scopes, TIdIndexer<FSensitiveName>& Names)
: Items(		Names.IndexStruct({ Scopes.VerseNative, Names.MakeTypename("Items") }))
, MapPair(		Names.IndexStruct({ Scopes.VerseNative, Names.MakeTypename("MapPair") }))
, Logic(		Names.NameMember("Logic"))
, Float(		Names.NameMember("Float"))
, Char8(		Names.NameMember("Char8"))
, Char32(		Names.NameMember("Char32"))
, Int64(		Names.NameMember("Int64"))
{}

static FEnumId DeclareKindEnum(FEnumId Id)
{
#define UE_VERSENESS_KIND_ENUMERATOR(Name) Macro::IndexEnumerator(#Name, FRuntimeType::EKind::Name),
	const FEnumerator Enumerators[] = { VERSE_ENUM_RUNTIME_TYPE_KINDS(UE_VERSENESS_KIND_ENUMERATOR)
										Macro::IndexEnumerator("Null", FVerseRuntimeTypeIds::NullKind) };
#undef UE_VERSENESS_KIND_ENUMERATOR
	return Macro::DeclareEnum(Id, EEnumMode::Flat, ELeafWidth::B8, Enumerators);
}

// Declares the saved struct shape for one parametric type kind: nested descriptors or an object
// reference for struct/enum kinds. A nested descriptor is saved under one of two names.
static FStructDeclarationPtr DeclareDescriptorStruct(FRuntimeType::EKind Kind, FDualStructId Id, const FVerseRuntimeTypeIds& TypeIds)
{
	using EKind = FRuntimeType::EKind;

	const FMemberSpec KindSpec = Specify<EKind>(TypeIds.KindEnum);
	switch (Kind)
	{
	case EKind::Option:
	case EKind::Reference:
	case EKind::Array:
		return Declare({ Id, NoId, 0, EMemberPresence::AllowSparse,
						 { TypeIds.Kind, GIds.Members.Type },
						 { KindSpec, FMemberSpec(SpecDynamicStruct) } });
	case EKind::Map:
		return Declare({ Id, NoId, 0, EMemberPresence::AllowSparse,
						 { TypeIds.KeyKind, GIds.Members.Key, TypeIds.ValueKind, GIds.Members.Value },
						 { KindSpec, FMemberSpec(SpecDynamicStruct), KindSpec, FMemberSpec(SpecDynamicStruct) } });
	case EKind::Tuple:
		return Declare(FSoleMemberSpec(Id, GIds.Members.Params, DefaultRangeOf(FMemberSpec(SpecDynamicStruct))));
	case EKind::Struct:
	case EKind::Enumeration:
		return Declare(FSoleMemberSpec(Id, GIds.Members.Object, FMemberSpec(FDeclId(GIds.Structs.ObjectPtr))));
	default:
		checkf(false, TEXT("Verse runtime type kind %u has no descriptor struct"), static_cast<__underlying_type(FRuntimeType::EKind)>(Kind));
		return FStructDeclarationPtr();
	}
}

FVerseRuntimeTypeBindingScope::FVerseRuntimeTypeBindingScope(const FVerseRuntimeTypeIds& InTypeIds, const FVerseValueWrapperIds& InWrapperIds)
: TypeIds(InTypeIds)
, WrapperIds(InWrapperIds)
{
	FCustomBindings& Customs = FDefaultRuntime::GetCustoms();

	DeclareKindEnum(TypeIds.KindEnum);

	for (uint32 Idx = 0; Idx < FVerseRuntimeTypeIds::NumParametricKinds; ++Idx)
	{
		const FRuntimeType::EKind Kind = static_cast<FRuntimeType::EKind>(static_cast<uint32>(FVerseRuntimeTypeIds::FirstParametricKind) + Idx);
		const FDualStructId Id = TypeIds.Parametric[Idx];
		Customs.BindStruct(Id, KindBindings.Emplace_GetRef(Kind, TypeIds), DeclareDescriptorStruct(Kind, Id, TypeIds), {});
	}

	// Array and map payloads share one item range wrapper, declared type-erased; each saved
	// instance's range schema carries the actual item id - the element payload id for arrays and
	// MapPair for maps. Loading never dispatches on the wrapper id, only on the descriptor's kind.
	Customs.BindStruct(WrapperIds.Items, WrapperBinding,
		Declare(FSoleMemberSpec(WrapperIds.Items, GIds.Members.Items, DefaultRangeOf(FMemberSpec(SpecDynamicStruct)))), {});

	Customs.BindStruct(WrapperIds.MapPair, WrapperBinding,
		Declare({ WrapperIds.MapPair, NoId, 0, EMemberPresence::RequireAll,
				  { GIds.Members.Key, GIds.Members.Value },
				  { FMemberSpec(SpecDynamicStruct), FMemberSpec(SpecDynamicStruct) } }), {});

	// Finally bind FDynamicallyTypedValue itself.
	const FDualStructId DynamicId = GIds.VersePrimitiveIds.Dynamic;
	Customs.BindStruct(DynamicId, DynamicallyTypedValueBinding,
		Declare({ DynamicId, NoId, 0, EMemberPresence::AllowSparse,
				  { WrapperIds.Logic, WrapperIds.Float, WrapperIds.Char8, WrapperIds.Char32, WrapperIds.Int64,
					TypeIds.Kind, GIds.Members.Type, GIds.Members.Value },
				  { Specify<bool>(), Specify<double>(), Specify<verse::char8>(), Specify<verse::char32>(), Specify<int64>(),
					Specify<FRuntimeType::EKind>(TypeIds.KindEnum),	// Descriptor of an irreducible kind, or null
					FMemberSpec(SpecDynamicStruct),					// Descriptor of a parametric kind
					FMemberSpec(SpecDynamicStruct) } }), {});		// Self-contained payload struct, see FValueWrapperBinding
}

FVerseRuntimeTypeBindingScope::~FVerseRuntimeTypeBindingScope()
{
	FCustomBindings& Customs = FDefaultRuntime::GetCustoms();

	Customs.DropStruct(GIds.VersePrimitiveIds.Dynamic);
	Customs.DropStruct(WrapperIds.MapPair);
	Customs.DropStruct(WrapperIds.Items);
	for (const FRuntimeTypeKindBinding& KindBinding : KindBindings)
	{
		Customs.DropStruct(TypeIds.DescriptorId(KindBinding.Kind));
	}
	FDefaultRuntime::GetEnums().Drop(TypeIds.KindEnum);
}

////////////////////////////////////////////////////////////////////////////////////////////////

#if WITH_VERSE_BPVM
// A function without a name is saved as a sole Null member, since a struct without members is left as it is when loaded
FVerseFunctionBinding::FVerseFunctionBinding(TPropertySpecifier<3>& Out)
: MemberIds{GIds.Indexer.NameMember("Null"), GIds.Members.Object, GIds.Members.Function}
{
	Out.Members[0] = FMemberSpec(SpecBool);
	Out.Members[1] = GIds.Structs.ObjectPtr;
	Out.Members[2] = GIds.Structs.Name;
}

void FVerseFunctionBinding::Save(FMemberBuilder& Dst, const FVerseFunction& Src, const FVerseFunction* Default, const FSaveContext& Ctx) const
{
	// Todo: There is currently an issue where the FunctionName field
	// can be either mangled or unmangled. This is because FunctionName is mutable and
	// lazily resolved by FindFunction(). We can keep this consistent by calling IsValid
	// here so that the name we save is always mangled. However, FVerseFunction::FindFunction
	// will set the name to None when Find fails.
	//Src.IsValid();

	const ::Verse::FLegacyFunction& Function = Src.GetLegacyFunction();
	if (Function.FunctionName.IsNone())
	{
		Dst.Add(MemberIds[0], true);
	}
	else
	{
		Dst.AddStruct(MemberIds[1], GIds.Structs.ObjectPtr, SaveStruct(&Function.SelfObject, GIds.Structs.ObjectPtr, Ctx));
		Dst.AddStruct(MemberIds[2], GIds.Structs.Name, SaveStruct(&Function.FunctionName, GIds.Structs.Name, Ctx));
	}
}

void FVerseFunctionBinding::Load(FVerseFunction& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	FMemberLoader Members(Src);
	if (!Members.HasMore())
	{
		// Equals what it was saved from, e.g. as a member of a dense struct.
		// Todo: Remove this branch once a struct that was saved without members is no longer loaded
		return;
	}

	::Verse::FLegacyFunction& Function = Dst.GetLegacyFunction();
	if (Members.PeekName() == ToOptional(MemberIds[0]))
	{
		Function = ::Verse::FLegacyFunction();
	}
	else
	{
		LoadStruct(&Function.SelfObject, Members.GrabStruct());
		LoadStruct(&Function.FunctionName, Members.GrabStruct());
	}
}

bool FVerseFunctionBinding::Diff(const FVerseFunction& A, const FVerseFunction& B, const FBindContext&)
{
	return !(A == B);
}
#else // Verse VM
FVerseFunctionBinding::FVerseFunctionBinding(TPropertySpecifier<1>& Spec)
: MemberIds{GIds.Members.Value}
{
	Spec.Members[0] = SpecDynamicStruct;
}

void FVerseFunctionBinding::Save(FMemberBuilder& Dst, const FVerseFunction& Src, const FVerseFunction* Default, const FSaveContext& Ctx) const
{
	unimplemented();
}

void FVerseFunctionBinding::Load(FVerseFunction& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	unimplemented();
}

bool FVerseFunctionBinding::Diff(const FVerseFunction& A, const FVerseFunction& B, const FBindContext&)
{
	unimplemented();
	return false;
}
#endif // WITH_VERSE_BPVM

////////////////////////////////////////////////////////////////////////////////////////////////

FReferencePropertyBinding::FReferencePropertyBinding(TPropertySpecifier<1>& Spec)
: MemberIds{GIds.Members.Value}
{
	Spec.Members[0] = FMemberSpec(SpecBool);
}

void FReferencePropertyBinding::Save(FMemberBuilder& Dst, const FReferencePropertyValue& Src, const FReferencePropertyValue* Default, const FSaveContext& Ctx) const
{
	// FReferencePropertyValue holds raw in-memory pointers that cannot be serialized, so nothing is saved. A task is not
	// expected to be saved while an assignment's right side is suspended, holding a reference; one that is loads with
	// the reference cleared, and the assignment raises ErrRuntime_InvalidRef when it resumes.
	//
	// A placeholder is saved since a struct without members isn't loaded, which is what clears the reference.
	Dst.Add(MemberIds[0], false);
}

void FReferencePropertyBinding::Load(FReferencePropertyValue& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	// Always initialize to null on load — we don't care about raw pointers from a previous session.
	Dst = {};
}

bool FReferencePropertyBinding::Diff(const FReferencePropertyValue& A, const FReferencePropertyValue& B, const FBindContext&)
{
	return A.Property != B.Property || A.PropertyAddress != B.PropertyAddress;
}

////////////////////////////////////////////////////////////////////////////////////////////////

FVerseRationalBinding::FVerseRationalBinding(TPropertySpecifier<2>& Spec)
: MemberIds{ GIds.Members.Numerator, GIds.Members.Denominator }
{
	Spec.Members[0] = Specify<int64>();
	Spec.Members[1] = Specify<int64>();
}

void FVerseRationalBinding::Save(FMemberBuilder& Dst, const FVerseRational& Src, const FVerseRational*, const FSaveContext&) const
{
	// Store the raw numerator/denominator - no normalization on save.
	Dst.Add(MemberIds[0], Src.Numerator);
	Dst.Add(MemberIds[1], Src.Denominator);
}

void FVerseRationalBinding::Load(FVerseRational& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	FMemberLoader Members(Src);
	Dst.Numerator = Members.GrabLeaf().As<int64>();
	Dst.Denominator = Members.GrabLeaf().As<int64>();
}

bool FVerseRationalBinding::Diff(const FVerseRational& A, const FVerseRational& B, const FBindContext&)
{
	// operator== reduces before comparing, so 1/2 and 2/4 do NOT diff.
	return A != B;
}

////////////////////////////////////////////////////////////////////////////////////////////////

template<LeafType T>
static void LoadLeafValue(::UE::FDynamicallyTypedValue& Dst, FRuntimeType& Type, FLeafView Src)
{
	Dst.InitializeAsType(Type);
	*static_cast<T*>(Dst.GetDataPointer()) = Src.As<T>();
}

void FDynamicallyTypedValueBinding::SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline, const FSaveContext& Ctx)
{
	const Type& Value = *static_cast<const Type*>(Src);
	const ::UE::FDynamicallyTypedValueType& ValueType = Value.GetType();
	if (&ValueType == &::UE::FDynamicallyTypedValue::NullType())
	{
		Dst.AddEnum(TypeIds.Kind, TypeIds.KindEnum, FVerseRuntimeTypeIds::NullKind);
		return;
	}

	// Todo: Currently, aside from the Null type, all remaining FDynamicallyTypedValueType sub-classes
	// are FRuntimeType classes. We might need to make this cast more robust in the future.
	const FRuntimeType& RuntimeType = static_cast<const FRuntimeType&>(ValueType);
	const void* Data = Value.GetDataPointer();
	switch (RuntimeType.Kind)
	{
	case FRuntimeType::EKind::Logic:	Dst.Add(WrapperIds.Logic, *static_cast<const bool*>(Data));				return;
	case FRuntimeType::EKind::Float:	Dst.Add(WrapperIds.Float, *static_cast<const double*>(Data));			return;
	case FRuntimeType::EKind::Char8:	Dst.Add(WrapperIds.Char8, *static_cast<const verse::char8*>(Data));		return;
	case FRuntimeType::EKind::Char32:	Dst.Add(WrapperIds.Char32, *static_cast<const verse::char32*>(Data));	return;
	case FRuntimeType::EKind::Int64:	Dst.Add(WrapperIds.Int64, *static_cast<const int64*>(Data));			return;
	default:							break;
	}

	AddTypeDescriptorMember(Dst, TypeIds.Kind, GIds.Members.Type, RuntimeType, TypeIds, Ctx);

	FBuiltPayload Payload = SaveValuePayload(RuntimeType, Data, WrapperIds, Ctx);
	Dst.AddStruct(GIds.Members.Value, Payload.Id, Payload.Struct);
}

void FDynamicallyTypedValueBinding::LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	check(Method == ECustomLoadMethod::Assign);

	Type& Value = *static_cast<Type*>(Dst);

	FMemberLoader Members(Src);
	if (!Members.HasMore())
	{
		// Equals what it was saved from, e.g. as a member of a dense struct.
		// Todo: Remove this branch once a struct that was saved without members is no longer loaded
		return;
	}

	if (Members.PeekKind() == EMemberKind::Leaf && Members.PeekType().AsLeaf().Type != ELeafType::Enum)
	{
		// The type of the leaf conveys the kind
		const FLeafView Leaf = Members.GrabLeaf();
		if (Leaf.Leaf == ReflectLeaf<bool>)						LoadLeafValue<bool>(Value, FRuntimeTypeLogic::Get(), Leaf);
		else if (Leaf.Leaf == ReflectLeaf<double>)				LoadLeafValue<double>(Value, FRuntimeTypeFloat::Get(), Leaf);
		else if (Leaf.Leaf == ReflectLeaf<verse::char8>)		LoadLeafValue<verse::char8>(Value, FRuntimeTypeChar8::Get(), Leaf);
		else if (Leaf.Leaf == ReflectLeaf<verse::char32>)		LoadLeafValue<verse::char32>(Value, FRuntimeTypeChar32::Get(), Leaf);
		else													LoadLeafValue<int64>(Value, FRuntimeTypeInt64::Get(), Leaf);
		return;
	}

	FRuntimeType* RuntimeType = LoadTypeDescriptor(Members);
	if (!RuntimeType)
	{
		// A null value, or a descriptor that referenced a type that no longer resolves, e.g. a deleted struct or enum.
		Value.SetToNull();
		return;
	}

	Value.InitializeAsType(*RuntimeType);
	LoadValuePayload(*RuntimeType, Value.GetDataPointer(), Members.GrabStruct());
}

bool FDynamicallyTypedValueBinding::DiffCustom(const void* A, const void* B, const FBindContext& Ctx) const
{
	return Diff(*static_cast<const Type*>(A), *static_cast<const Type*>(B), Ctx);
}

bool FDynamicallyTypedValueBinding::Diff(const ::UE::FDynamicallyTypedValue& A, const ::UE::FDynamicallyTypedValue& B, const FBindContext&)
{
	return !FRuntimeTypeDynamic::Get().AreIdentical(&A, &B);
}

} // namespace Ness::UE
