// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_TESTS && !defined(PLATFORM_COMPILER_IWYU)

#include "VerseNessBindings.h"
#include "NessBuildSchema.h"
#include "NessLoad.h"
#include "NessMount.h"
#include "NessSave.h"
#include "NessWrite.h"
#include "Containers/Map.h"
#include "Containers/ScriptArray.h"
#include "UObject/Class.h"
#include "UObject/DynamicallyTypedValue.h"
#include "VerseRuntimeType.h"
#include "VerseVM/VVMNativeRational.h"
#include "Tests/TestHarnessAdapter.h"

using namespace ::UE::Verse;
using FDynamicallyTypedValue = ::UE::FDynamicallyTypedValue;

namespace Ness::UE::Test
{

struct FObjectHandleBinding final : ICustomBinding
{
	virtual void SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline, const FSaveContext& Ctx) const override
	{
		static_assert(sizeof(FObjectHandle) == sizeof(uint64));
		uint64 Bits;
		FMemory::Memcpy(&Bits, Src, sizeof(Bits));
		Dst.Add(GIds.Members.Id, Bits);
	}
	virtual void LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod) const override
	{
		static_assert(sizeof(FObjectHandle) == sizeof(uint64));
		FMemberLoader Members(Src);
		uint64 Bits = Members.GrabLeaf().As<uint64>();
		FMemory::Memcpy(Dst, &Bits, sizeof(FObjectHandle));
	}
	virtual bool DiffCustom(const void* A, const void* B, const FBindContext&) const override
	{
		return *static_cast<const FObjectHandle*>(A) != *static_cast<const FObjectHandle*>(B);
	}
	virtual void PlanCustom(FMemcpyLoadPlan& Out) const override
	{
		Out.Size = sizeof(FObjectHandle);
	}
};

struct FObjectPtrBindings
{
	FObjectPtrBindings(const FCustomBindings& Underlay) : Overlay(Underlay)
	{
		Bind(GIds.Structs.ClassPtr);
		Bind(GIds.Structs.ObjectPtr);
	}

	void Bind(FDualStructId Id)
	{
		FSoleMemberSpec Spec{ Id, GIds.Members.Id, Specify<uint64>() };
		Overlay.BindStruct(Id, ObjectPtr, Declare(Spec), {});
	}

	FCustomBindingsOverlay  Overlay;
	FObjectHandleBinding    ObjectPtr;
};

static FDynamicallyTypedValue MakeTypedValue(FRuntimeType& Type)
{
	FDynamicallyTypedValue Value;
	Value.InitializeAsType(Type);
	return Value;
}

static FDynamicallyTypedValue MakeRationalValue(int64 Numerator, int64 Denominator)
{
	FDynamicallyTypedValue V = MakeTypedValue(FRuntimeTypeRational::Get());
	FVerseRational* R = reinterpret_cast<FVerseRational*>(V.GetDataPointer());
	R->Numerator = Numerator;
	R->Denominator = Denominator;
	return V;
}

static FDynamicallyTypedValue MakeStringValue(verse::string Str)
{
	FDynamicallyTypedValue V = MakeTypedValue(FRuntimeTypeString::Get());
	*reinterpret_cast <verse::string*>(V.GetDataPointer()) = MoveTemp(Str);
	return V;
}

// Allocate an empty FScriptArray for the given element type, wrapped in an
// FDynamicallyTypedValue so destruction properly tears down the elements.
static FDynamicallyTypedValue MakeArrayValue(FRuntimeType& ElemType)
{
	return MakeTypedValue(FRuntimeTypeArray::Get(ElemType));
}

// Default-construct a new slot at the end of the array, returning its address
// so the caller can assign to it.
static void* AppendArrayElement(FDynamicallyTypedValue& V)
{
	FRuntimeTypeArray& ArrayType = static_cast<FRuntimeTypeArray&>(V.GetType());
	FRuntimeType& ElemType = ArrayType.GetElementType();
	FScriptArray* Array = static_cast<FScriptArray*>(V.GetDataPointer());
	const SIZE_T ElemSize = ElemType.GetNumBytes();
	const int32 Idx = Array->Add(1, IntCastChecked<int32>(ElemSize), ElemType.GetMinAlignment());
	void* Slot = static_cast<uint8*>(Array->GetData()) + Idx * ElemSize;
	ElemType.InitializeValue(Slot);
	return Slot;
}

static FScriptMapLayout MakeMapLayout(const FRuntimeTypeMap& Type)
{
	return FScriptMap::GetScriptLayout(
		IntCastChecked<int32>(Type.GetKeyType().GetNumBytes()), Type.GetKeyType().GetMinAlignment(),
		IntCastChecked<int32>(Type.GetValueType().GetNumBytes()), Type.GetValueType().GetMinAlignment());
}

static FDynamicallyTypedValue MakeMapValue(FRuntimeType& KeyType, FRuntimeType& ValueType)
{
	return MakeTypedValue(FRuntimeTypeMap::Get(KeyType, ValueType));
}

struct FMapPair
{
	void* Key;
	void* Value;
};

// Default-construct a new pair, returning its key/value addresses so the caller can assign
// them. RehashMap must run after the keys are assigned.
static FMapPair AddMapPair(FDynamicallyTypedValue& V)
{
	FRuntimeTypeMap& MapType = static_cast<FRuntimeTypeMap&>(V.GetType());
	const FScriptMapLayout Layout = MakeMapLayout(MapType);
	FScriptMap* Map = static_cast<FScriptMap*>(V.GetDataPointer());
	const int32 Idx = Map->AddUninitialized(Layout);
	uint8* PairData = static_cast<uint8*>(Map->GetData(Idx, Layout));
	MapType.GetKeyType().InitializeValue(PairData);
	MapType.GetValueType().InitializeValue(PairData + Layout.ValueOffset);
	return { PairData, PairData + Layout.ValueOffset };
}

static void RehashMap(FDynamicallyTypedValue& V)
{
	FRuntimeTypeMap& MapType = static_cast<FRuntimeTypeMap&>(V.GetType());
	FRuntimeType& KeyType = MapType.GetKeyType();
	FScriptMap* Map = static_cast<FScriptMap*>(V.GetDataPointer());
	Map->Rehash(MakeMapLayout(MapType), [&KeyType](const void* Key) { return KeyType.GetValueHash(Key); });
}

// Performs a full Save -> WriteSchemas/Members -> ValidateSchemas -> CreateLoadPlans -> LoadStruct
static bool RoundtripDynValue(const FDynamicallyTypedValue& Src)
{
	FObjectPtrBindings PtrBindings(FDefaultRuntime::GetCustoms());

	FDualStructId Id = GIds.VersePrimitiveIds.Dynamic;
	FScratchAllocator Scratch;
	FBindings Bindings{FDefaultRuntime::GetSchemas(), PtrBindings.Overlay};
	FSaveContext SaveCtx{{Bindings, GNoDynamicIds}, Scratch};
	FBuiltStruct* Built = SaveStruct(&Src, Id, SaveCtx);

	FBindDeclarations Decls(FDefaultRuntime::GetEnums(), Bindings);
	FSchemasBuilder SchemaBuilders(GIds.Indexer, Decls, Scratch, ESchemaFormat::InMemoryNames);
	SchemaBuilders.NoteStructAndMembers(Id, *Built);
	FBuiltSchemas BuiltSchemas = SchemaBuilders.Build();
	TArray<FStructId> RuntimeIds = ExtractRuntimeIds(BuiltSchemas);

	// Write schema and member bytes to separate buffers.
	FWriter Writer(GIds.Indexer, Decls, BuiltSchemas, ESchemaFormat::InMemoryNames);
	TArray64<uint8> SchemaBytes;
	Writer.WriteSchemas(SchemaBytes);
	TArray64<uint8> MemberBytes;
	FStructSchemaId WriteId = Writer.WriteMembers(MemberBytes, Id, *Built);

	// Mount the saved schemas and build load plans that map to runtime IDs.
	const FSchemaBatch* SavedSchemas = ValidateSchemas(FMemoryView(SchemaBytes.GetData(), (uint64)SchemaBytes.Num()));
	check(SavedSchemas);

	FSchemaBatchId Batch = MountReadSchemas(SavedSchemas);
	FLoadBatchPtr Plans = CreateLoadPlans(Batch, Bindings, RuntimeIds, ESchemaFormat::InMemoryNames);

	// Loaded on top of another value, which every saved value must replace
	FDynamicallyTypedValue Dst = MakeTypedValue(FRuntimeTypeInt64::Get());
	*static_cast<int64*>(Dst.GetDataPointer()) = 7;
	LoadStruct(&Dst, FStructView::MakeValues(FMemoryView(MemberBytes.GetData(), (uint64)MemberBytes.Num())), WriteId, *Plans);

	Plans.Reset();
	UnmountReadSchemas(Batch);

	return !FDynamicallyTypedValueBinding::Diff(Src, Dst, SaveCtx);
}

static FBindContext MakeTestDiffContext()
{
	return {{FDefaultRuntime::GetSchemas(), FDefaultRuntime::GetCustoms()}, GNoDynamicIds};
}

TEST_CASE_NAMED(FVerseNessDynamicTypeTest,
	"System::Core::Serialization::Ness::UE::DynamicallyTypedValue",
	"[Core][Ness][SmokeFilter]")
{
	SECTION("Diff_Null_vs_Null")
	{
		FDynamicallyTypedValue A;
		A.SetToNull();
		FDynamicallyTypedValue B;
		B.SetToNull();
		CHECK_FALSE(FDynamicallyTypedValueBinding::Diff(A, B, MakeTestDiffContext()));
	}

	SECTION("Diff_Null_vs_Int64")
	{
		FDynamicallyTypedValue Null;
		Null.SetToNull();
		FDynamicallyTypedValue Int = MakeTypedValue(FRuntimeTypeInt64::Get());
		*static_cast<int64*>(Int.GetDataPointer()) = 42;
		CHECK(FDynamicallyTypedValueBinding::Diff(Null, Int, MakeTestDiffContext()));
		CHECK(FDynamicallyTypedValueBinding::Diff(Int, Null, MakeTestDiffContext()));
	}

	SECTION("Diff_Same_Type_Same_Value")
	{
		FDynamicallyTypedValue A = MakeTypedValue(FRuntimeTypeInt64::Get());
		*static_cast<int64*>(A.GetDataPointer()) = 42;
		FDynamicallyTypedValue B = MakeTypedValue(FRuntimeTypeInt64::Get());
		*static_cast<int64*>(B.GetDataPointer()) = 42;
		CHECK_FALSE(FDynamicallyTypedValueBinding::Diff(A, B, MakeTestDiffContext()));
	}

	SECTION("Diff_Same_Type_Different_Value")
	{
		FDynamicallyTypedValue A = MakeTypedValue(FRuntimeTypeInt64::Get());
		*static_cast<int64*>(A.GetDataPointer()) = 42;
		FDynamicallyTypedValue B = MakeTypedValue(FRuntimeTypeInt64::Get());
		*static_cast<int64*>(B.GetDataPointer()) = 99;
		CHECK(FDynamicallyTypedValueBinding::Diff(A, B, MakeTestDiffContext()));
	}

	SECTION("Diff_Different_Primitive_Types")
	{
		FDynamicallyTypedValue Int = MakeTypedValue(FRuntimeTypeInt64::Get());
		*static_cast<int64*>(Int.GetDataPointer()) = 0;
		FDynamicallyTypedValue Flt = MakeTypedValue(FRuntimeTypeFloat::Get());
		*static_cast<double*>(Flt.GetDataPointer()) = 0.0;
		CHECK(FDynamicallyTypedValueBinding::Diff(Int, Flt, MakeTestDiffContext()));
	}

	SECTION("Diff_Logic")
	{
		FDynamicallyTypedValue A = MakeTypedValue(FRuntimeTypeLogic::Get());
		*static_cast<bool*>(A.GetDataPointer()) = true;
		FDynamicallyTypedValue B = MakeTypedValue(FRuntimeTypeLogic::Get());
		*static_cast<bool*>(B.GetDataPointer()) = true;
		CHECK_FALSE(FDynamicallyTypedValueBinding::Diff(A, B, MakeTestDiffContext()));

		*static_cast<bool*>(B.GetDataPointer()) = false;
		CHECK(FDynamicallyTypedValueBinding::Diff(A, B, MakeTestDiffContext()));
	}

	SECTION("Diff_Float")
	{
		FDynamicallyTypedValue A = MakeTypedValue(FRuntimeTypeFloat::Get());
		*static_cast<double*>(A.GetDataPointer()) = 3.14;
		FDynamicallyTypedValue B = MakeTypedValue(FRuntimeTypeFloat::Get());
		*static_cast<double*>(B.GetDataPointer()) = 3.14;
		CHECK_FALSE(FDynamicallyTypedValueBinding::Diff(A, B, MakeTestDiffContext()));

		*static_cast<double*>(B.GetDataPointer()) = 2.71;
		CHECK(FDynamicallyTypedValueBinding::Diff(A, B, MakeTestDiffContext()));
	}

	SECTION("Diff_Default_Initialized_Same_Type")
	{
		// Two values initialized to the same type without writing data should be identical.
		FDynamicallyTypedValue A = MakeTypedValue(FRuntimeTypeInt64::Get());
		FDynamicallyTypedValue B = MakeTypedValue(FRuntimeTypeInt64::Get());
		CHECK_FALSE(FDynamicallyTypedValueBinding::Diff(A, B, MakeTestDiffContext()));
	}

	// Save/Load roundtrip tests — exercise FDynamicallyTypedValueBinding::Save and Load.

	SECTION("Roundtrip_Null")
	{
		FDynamicallyTypedValue V;
		V.SetToNull();
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Int64")
	{
		FDynamicallyTypedValue V = MakeTypedValue(FRuntimeTypeInt64::Get());
		*static_cast<int64*>(V.GetDataPointer()) = 42;
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Float")
	{
		FDynamicallyTypedValue V = MakeTypedValue(FRuntimeTypeFloat::Get());
		*static_cast<double*>(V.GetDataPointer()) = 3.14;
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Logic")
	{
		FDynamicallyTypedValue V = MakeTypedValue(FRuntimeTypeLogic::Get());
		*static_cast<bool*>(V.GetDataPointer()) = true;
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Logic_False")
	{
		FDynamicallyTypedValue V = MakeTypedValue(FRuntimeTypeLogic::Get());
		*static_cast<bool*>(V.GetDataPointer()) = false;
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Dynamic")
	{
		// A dynamic value that holds a float
		FDynamicallyTypedValue V = MakeTypedValue(FRuntimeTypeDynamic::Get());
		FDynamicallyTypedValue* Inner = static_cast<FDynamicallyTypedValue*>(V.GetDataPointer());
		Inner->InitializeAsType(FRuntimeTypeFloat::Get());
		*static_cast<double*>(Inner->GetDataPointer()) = 2.5;
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Char8")
	{
		FDynamicallyTypedValue V = MakeTypedValue(FRuntimeTypeChar8::Get());
		*static_cast<verse::char8*>(V.GetDataPointer()) = u8'A';
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Char32")
	{
		FDynamicallyTypedValue V = MakeTypedValue(FRuntimeTypeChar32::Get());
		*static_cast<verse::char32*>(V.GetDataPointer()) = U'A';
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Int64_Negative")
	{
		FDynamicallyTypedValue V = MakeTypedValue(FRuntimeTypeInt64::Get());
		*static_cast<int64*>(V.GetDataPointer()) = -1;
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Float_Zero")
	{
		FDynamicallyTypedValue V = MakeTypedValue(FRuntimeTypeFloat::Get());
		*static_cast<double*>(V.GetDataPointer()) = 0.0;
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Rational_Negative")
	{
		CHECK(RoundtripDynValue(MakeRationalValue(-3, 4)));
	}

	SECTION("Roundtrip_Rational_Zero")
	{
		CHECK(RoundtripDynValue(MakeRationalValue(0, 1)));
	}

	SECTION("Roundtrip_String_Empty")
	{
		CHECK(RoundtripDynValue(MakeStringValue("")));
	}

	SECTION("Roundtrip_String")
	{
		CHECK(RoundtripDynValue(MakeStringValue("hello world")));
	}

	SECTION("Roundtrip_Class_Null")
	{
		FDynamicallyTypedValue V = MakeTypedValue(FRuntimeTypeClass::Get());
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Object_Null")
	{
		FDynamicallyTypedValue V = MakeTypedValue(FRuntimeTypeObject::Get());
		CHECK(RoundtripDynValue(V));
	}

#if WITH_VERSE_BPVM
	SECTION("Roundtrip_Function_Null")
	{
		FDynamicallyTypedValue V = MakeTypedValue(FRuntimeTypeFunction::Get());
		CHECK(RoundtripDynValue(V));
	}
#endif // WITH_VERSE_BPVM

	SECTION("Roundtrip_Array_Int64_Empty")
	{
		FDynamicallyTypedValue V = MakeArrayValue(FRuntimeTypeInt64::Get());
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Array_Int64")
	{
		FDynamicallyTypedValue V = MakeArrayValue(FRuntimeTypeInt64::Get());
		*static_cast<int64*>(AppendArrayElement(V)) = 1;
		*static_cast<int64*>(AppendArrayElement(V)) = -2;
		*static_cast<int64*>(AppendArrayElement(V)) = 3;
		*static_cast<int64*>(AppendArrayElement(V)) = std::numeric_limits<int64>::min();
		*static_cast<int64*>(AppendArrayElement(V)) = std::numeric_limits<int64>::max();
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Array_Logic")
	{
		FDynamicallyTypedValue V = MakeArrayValue(FRuntimeTypeLogic::Get());
		*static_cast<bool*>(AppendArrayElement(V)) = true;
		*static_cast<bool*>(AppendArrayElement(V)) = false;
		*static_cast<bool*>(AppendArrayElement(V)) = true;
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Array_Float")
	{
		FDynamicallyTypedValue V = MakeArrayValue(FRuntimeTypeFloat::Get());
		*static_cast<double*>(AppendArrayElement(V)) = 0.0;
		*static_cast<double*>(AppendArrayElement(V)) = 3.14;
		*static_cast<double*>(AppendArrayElement(V)) = -2.71828;
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Array_Char8")
	{
		FDynamicallyTypedValue V = MakeArrayValue(FRuntimeTypeChar8::Get());
		*static_cast<verse::char8*>(AppendArrayElement(V)) = u8'H';
		*static_cast<verse::char8*>(AppendArrayElement(V)) = u8'i';
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Array_Char32")
	{
		FDynamicallyTypedValue V = MakeArrayValue(FRuntimeTypeChar32::Get());
		*static_cast<verse::char32*>(AppendArrayElement(V)) = U'A';
		*static_cast<verse::char32*>(AppendArrayElement(V)) = U'Z';
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Array_Rational")
	{
		FDynamicallyTypedValue V = MakeArrayValue(FRuntimeTypeRational::Get());
		*static_cast<FVerseRational*>(AppendArrayElement(V)) = FVerseRational{ 1, 2 };
		*static_cast<FVerseRational*>(AppendArrayElement(V)) = FVerseRational{ -3, 4 };
		*static_cast<FVerseRational*>(AppendArrayElement(V)) = FVerseRational{ 0, 1 };
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Array_Nested")
	{
		// array(array(int))
		FRuntimeTypeArray& InnerType = FRuntimeTypeArray::Get(FRuntimeTypeInt64::Get());
		FDynamicallyTypedValue V = MakeArrayValue(InnerType);

		// Append two inner arrays and populate them.
		auto AppendInner = [&V]() -> FScriptArray*
		{
			void* Slot = AppendArrayElement(V);
			return static_cast<FScriptArray*>(Slot);
		};

		FScriptArray* Inner0 = AppendInner();
		Inner0->Add(2, IntCastChecked<int32>(sizeof(int64)), alignof(int64));
		int64* I0 = static_cast<int64*>(Inner0->GetData());
		I0[0] = 10; 
		I0[1] = 20;

		FScriptArray* Inner1 = AppendInner();
		Inner1->Add(1, IntCastChecked<int32>(sizeof(int64)), alignof(int64));
		*static_cast<int64*>(Inner1->GetData()) = -7;

		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Array_String")
	{
		FDynamicallyTypedValue V = MakeArrayValue(FRuntimeTypeString::Get());
		*static_cast<verse::string*>(AppendArrayElement(V)) = "alpha";
		*static_cast<verse::string*>(AppendArrayElement(V)) = "";
		*static_cast<verse::string*>(AppendArrayElement(V)) = "gamma";
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Map_Empty")
	{
		FDynamicallyTypedValue V = MakeMapValue(FRuntimeTypeInt64::Get(), FRuntimeTypeFloat::Get());
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Map_Int64_To_Float")
	{
		FDynamicallyTypedValue V = MakeMapValue(FRuntimeTypeInt64::Get(), FRuntimeTypeFloat::Get());
		FMapPair Pair0 = AddMapPair(V);
		*static_cast<int64*>(Pair0.Key) = 1;
		*static_cast<double*>(Pair0.Value) = 3.14;
		FMapPair Pair1 = AddMapPair(V);
		*static_cast<int64*>(Pair1.Key) = -2;
		*static_cast<double*>(Pair1.Value) = 0.0;
		RehashMap(V);
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Map_String_Keys")
	{
		FDynamicallyTypedValue V = MakeMapValue(FRuntimeTypeString::Get(), FRuntimeTypeInt64::Get());
		FMapPair Pair0 = AddMapPair(V);
		*static_cast<verse::string*>(Pair0.Key) = "one";
		*static_cast<int64*>(Pair0.Value) = 1;
		FMapPair Pair1 = AddMapPair(V);
		*static_cast<verse::string*>(Pair1.Key) = "two";
		*static_cast<int64*>(Pair1.Value) = 2;
		RehashMap(V);
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Map_Array_Keys")
	{
		// map(array(int), int), the descriptor of the key is a struct
		FDynamicallyTypedValue V = MakeMapValue(FRuntimeTypeArray::Get(FRuntimeTypeInt64::Get()), FRuntimeTypeInt64::Get());
		FMapPair Pair = AddMapPair(V);
		FScriptArray* Key = static_cast<FScriptArray*>(Pair.Key);
		Key->Add(1, IntCastChecked<int32>(sizeof(int64)), alignof(int64));
		*static_cast<int64*>(Key->GetData()) = 3;
		*static_cast<int64*>(Pair.Value) = 4;
		RehashMap(V);
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Reference")
	{
		// The descriptor of a reference holds its value type, the reference itself is saved as a placeholder
		FDynamicallyTypedValue V = MakeTypedValue(FRuntimeTypeReference::Get(FRuntimeTypeInt64::Get()));
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Map_Nested_Map_Value")
	{
		// map(string, map(int, logic)), an empty inner map only has its descriptor to go by
		FDynamicallyTypedValue V = MakeMapValue(FRuntimeTypeString::Get(), FRuntimeTypeMap::Get(FRuntimeTypeInt64::Get(), FRuntimeTypeLogic::Get()));
		FMapPair Pair = AddMapPair(V);
		*static_cast<verse::string*>(Pair.Key) = "empty";
		RehashMap(V);
		CHECK(RoundtripDynValue(V));
	}

	SECTION("Roundtrip_Map_Nested_Array_Value")
	{
		// map(int, array(int))
		FDynamicallyTypedValue V = MakeMapValue(FRuntimeTypeInt64::Get(), FRuntimeTypeArray::Get(FRuntimeTypeInt64::Get()));
		FMapPair Pair = AddMapPair(V);
		*static_cast<int64*>(Pair.Key) = 7;
		FScriptArray* Values = static_cast<FScriptArray*>(Pair.Value);
		Values->Add(2, IntCastChecked<int32>(sizeof(int64)), alignof(int64));
		int64* ValueData = static_cast<int64*>(Values->GetData());
		ValueData[0] = 10;
		ValueData[1] = 20;
		RehashMap(V);
		CHECK(RoundtripDynValue(V));
	}
}

} // namespace Ness::UE::Test

#endif // WITH_TESTS && !defined(PLATFORM_COMPILER_IWYU)
