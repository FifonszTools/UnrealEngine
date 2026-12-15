// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreGlobals.h"
#include <atomic>
#include "UObject/Interface.h"
#include "VersePersistentVarWeakMapKey.h"
#include "VerseRuntimeTests.EmptyNativeStruct.gen.h"
#include "VerseRuntimeTests.EmptyNativeStruct_vni.gen.h"
#include "VerseRuntimeTests.FunctionTestLib.gen.h"
#include "VerseRuntimeTests.NativeClassWithExtraProperties.gen.h"
#include "VerseRuntimeTests.NativeClassWithVarData.gen.h"
#include "VerseRuntimeTests.class_u.gen.h"
#include "VerseRuntimeTests.class_v.gen.h"
#include "VerseRuntimeTests.class_w.gen.h"
#include "VerseRuntimeTests.class_with_async_methods_with_defer_vni.gen.h"
#include "VerseRuntimeTests.class_with_overloaded_methods.gen.h"
#include "VerseRuntimeTests.empty_native_struct_vni.gen.h"
#include "VerseRuntimeTests.enum_x.gen.h"
#include "VerseRuntimeTests.function_wrapper.gen.h"
#include "VerseRuntimeTests.my_class_vni.gen.h"
#include "VerseRuntimeTests.my_compound_struct_vni.gen.h"
#include "VerseRuntimeTests.my_enum_class_vni.gen.h"
#include "VerseRuntimeTests.my_imported_class.gen.h"
#include "VerseRuntimeTests.my_struct_vni.gen.h"
#include "VerseRuntimeTests.my_type_class_vni.gen.h"
#include "VerseRuntimeTests.native_class_with_defaults.gen.h"
#include "VerseRuntimeTests.native_class_with_extra_properties.gen.h"
#include "VerseRuntimeTests.native_class_with_initialized_var_data.gen.h"
#include "VerseRuntimeTests.native_class_with_interface_with_var_data.gen.h"
#include "VerseRuntimeTests.native_class_with_interface_with_var_data_native_override.gen.h"
#include "VerseRuntimeTests.native_class_with_interface_with_var_data_override.gen.h"
#include "VerseRuntimeTests.native_class_with_interface_with_var_data_subclass.gen.h"
#include "VerseRuntimeTests.native_class_with_non_native_member.gen.h"
#include "VerseRuntimeTests.native_class_with_var_data.gen.h"
#include "VerseRuntimeTests.native_derived_class_with_initialized_var_data.gen.h"
#include "VerseRuntimeTests.native_dummy_class.gen.h"
#include "VerseRuntimeTests.native_tuple_layout.gen.h"
#include "VerseRuntimeTests.parametric_wrapper_struct_vni.gen.h"
// TODO(SOL-9825): restore under VerseVM when fixed.
#if WITH_VERSE_BPVM
#include "VerseRuntimeTests.native_class_with_interface_with_array_native_override_with_tuple.gen.h"
#endif
#include "VerseRuntimeTests.NativeClassWithInterfaceWithVarData.gen.h"
#include "VerseRuntimeTests.NativeFunctionWithParamNamedT.gen.h"
#include "VerseRuntimeTests.NativeImportAsStruct.gen.h"
#include "VerseRuntimeTests.NativeImportAsStruct_vni.gen.h"
#include "VerseRuntimeTests.class_with_interface_overriding_with_sub.gen.h"
#include "VerseRuntimeTests.native_base_class.gen.h"
#include "VerseRuntimeTests.native_class_with_native_struct_with_extra_properties.gen.h"
#include "VerseRuntimeTests.native_class_with_native_struct_with_extra_properties_vni.gen.h"
#include "VerseRuntimeTests.native_import_as_struct.gen.h"
#include "VerseRuntimeTests.native_import_as_struct_16.gen.h"
#include "VerseRuntimeTests.native_interface.gen.h"
#include "VerseRuntimeTests.native_interface_class.gen.h"
#include "VerseRuntimeTests.native_interface_struct_vni.gen.h"
#include "VerseRuntimeTests.native_interface_vni.gen.h"
#include "VerseRuntimeTests.native_sub_class.gen.h"
#include "VerseRuntimeTests.NativeNamed.gen.h"
#include "VerseRuntimeTests.NativeNamed_vni.gen.h"
#include "VerseRuntimeTests.ConvergesAndEffects.capsule.gen.h"
#include "VerseRuntimeTests.ConvergesAndEffects.collision_element.gen.h"
#include "VerseRuntimeTests.ConvergesAndEffects.collision_profile.gen.h"
#include "VerseRuntimeTests.ConvergesAndEffects.gen.h"
#include "VerseRuntimeTests.NativeSingleParamTuple.gen.h"
#include "VerseRuntimeTests.NativeStructWithDestructor.gen.h"
#include "VerseRuntimeTests.NativeStructWithDestructor_vni.gen.h"
#include "VerseRuntimeTests.NativeStructWithExtraProperties.gen.h"
#include "VerseRuntimeTests.NativeStructWithExtraProperties_vni.gen.h"
#include "VerseRuntimeTests.NativeStructWithString.gen.h"
#include "VerseRuntimeTests.NativeStructWithString_vni.gen.h"
#include "VerseRuntimeTests.SolarisTestEnum_vni.gen.h"
#include "VerseRuntimeTests.SuspendsLoop.gen.h"
#include "VerseRuntimeTests.TestInheritanceObject_vni.gen.h"
#include "VerseRuntimeTests.class_with_any.gen.h"
#include "VerseRuntimeTests.class_with_closure.gen.h"
#include "VerseRuntimeTests.class_with_do_clause.gen.h"
#include "VerseRuntimeTests.class_with_native_struct_with_native_struct_with_destructor.gen.h"
#include "VerseRuntimeTests.class_with_native_struct_with_native_struct_with_destructor_vni.gen.h"
#include "VerseRuntimeTests.device.gen.h"
#include "VerseRuntimeTests.game_controller.gen.h"
#include "VerseRuntimeTests.gm_balance.gen.h"
#include "VerseRuntimeTests.gm_balance_rewards.gen.h"
#include "VerseRuntimeTests.jip.gen.h"
#include "VerseRuntimeTests.native_named.gen.h"
#include "VerseRuntimeTests.native_single_param_tuple_object.gen.h"
#include "VerseRuntimeTests.native_struct_with_destructor_vni.gen.h"
#include "VerseRuntimeTests.native_struct_with_extra_properties_vni.gen.h"
#include "VerseRuntimeTests.native_struct_with_native_import_as_struct.gen.h"
#include "VerseRuntimeTests.native_struct_with_native_struct_with_destructor_vni.gen.h"
#include "VerseRuntimeTests.native_struct_with_string_vni.gen.h"
#include "VerseRuntimeTests.native_unit_test_lib.gen.h"
#include "VerseRuntimeTests.native_unit_test_lib_vni.gen.h"
#include "VerseRuntimeTests.option_test.gen.h"
#include "VerseRuntimeTests.option_test_helper.gen.h"
#include "VerseRuntimeTests.range.gen.h"
#include "VerseRuntimeTests.rank.gen.h"
#include "VerseRuntimeTests.rankings.gen.h"
#include "VerseRuntimeTests.runtime_error_test_class.gen.h"
#include "VerseRuntimeTests.script_unit_test_lib2_vni.gen.h"
#include "VerseRuntimeTests.script_unit_test_lib_vni.gen.h"
#include "VerseRuntimeTests.solaris_unused_enum.gen.h"
#include "VerseRuntimeTests.test_forward_reference_interface.gen.h"
#include "VerseRuntimeTests.test_inheritance_object_child_vni.gen.h"
#include "VerseRuntimeTests.test_inheritance_object_vni.gen.h"
#include "VerseRuntimeTests.test_interface_vni.gen.h"
#include "VerseRuntimeTests.test_native_references.gen.h"
#include "VerseRuntimeTests.test_ordering_1.gen.h"
#include "VerseRuntimeTests.test_ordering_2.gen.h"
#include "VerseRuntimeTests.test_sub_interface_impl.gen.h"
#include "VerseRuntimeTests.test_sub_interface_impl_vni.gen.h"
#include "VerseRuntimeTests.test_sub_interface_partial_impl.gen.h"
#include "VerseRuntimeTests.test_sub_interface_partial_impl_vni.gen.h"
#include "VerseRuntimeTests.test_sub_interface_vni.gen.h"
#include "VerseRuntimeTests.test_transitive_impl_forward_reference.gen.h"
#include "VerseRuntimeTests.time_converter.gen.h"
#include "VerseRuntimeTests.weapon.gen.h"
#include "VerseRuntimeTests.NativeNamed_vni.logger_vni.gen.h"
#include "VerseRuntimeTests.RuntimeErrorWithDefer.gen.h"
#include "VerseRuntimeTests.RuntimeErrorWithDefer.int_ref.gen.h"
#include "VerseRuntimeTests.WeakMap.gen.h"
#include "VerseRuntimeTests.gen.h"

#include "VerseTestNativeImportAsStruct.h"

#if WITH_VERSE_VM
#include "VerseVM/VVMRestValue.h"
#endif

#include "SolarisEmbeddedTestApi.generated.h"

USTRUCT()
struct FSolarisBob
{
	GENERATED_BODY()

	UPROPERTY()
	int32 integrity;
	UPROPERTY()
	float reality;

	bool operator==(const FSolarisBob& Other) const { return FMemory::Memcmp(this, &Other, sizeof(*this)) == 0; }
	bool operator!=(const FSolarisBob& Other) const { return !(*this == Other); }
};

USTRUCT()
struct FSolarisFrank
{
	GENERATED_BODY()

	UPROPERTY()
	int32 franks_integrity;
	UPROPERTY()
	float franks_reality;
	UPROPERTY()
	FSolarisBob franks_bob;
	UPROPERTY()
	bool franks_bool;

	bool operator==(const FSolarisFrank& Other) const { return FMemory::Memcmp(this, &Other, sizeof(*this)) == 0; }
	bool operator!=(const FSolarisFrank& Other) const { return !(*this == Other); }
};

struct FObservablyDestructed
{
	FObservablyDestructed() = default;

	~FObservablyDestructed()
	{
		Decrement();
	}

	explicit FObservablyDestructed(int* InProperty)
		: Property(InProperty)
	{
		Increment();
	}

	FObservablyDestructed(FObservablyDestructed const& Rhs)
		: Property(Rhs.Property)
	{
		Increment();
	}

	FObservablyDestructed& operator=(const FObservablyDestructed& Right)
	{
		Decrement();
		Property = Right.Property;
		Increment();
		return *this;
	}

	void Increment()
	{
		if (Property != nullptr)
		{
			++*Property;
		}
	}

	void Decrement()
	{
		if (Property != nullptr)
		{
			--*Property;
			if (!IsInGameThread())
			{
				++NumDecrementedOffGameThread;
			}
		}
	}

	// Counts decrements made off the game thread, to observe where Verse destroys native structs.
	static inline std::atomic<int32> NumDecrementedOffGameThread{0};

	int* Property = nullptr;
};

USTRUCT(Verse = (Name = "empty_native_struct", persona_constructible))
struct FVEmptyNativeStruct
{
	GENERATED_BODY()
};

USTRUCT(Verse = (Name = "native_struct_with_extra_properties", persona_constructible))
struct FVNativeStructWithExtraProperties
{
	GENERATED_BODY()

	UPROPERTY()
	int64 Property1;

	UPROPERTY()
	int64 Property2;

	// Test the ability to have not native properties.  Normally the C++ code should not access the property, but
	// we will for testing.
	UPROPERTY()
	UE_VERSE_FIELD(int64, __VerseOnly_Property3, {});

	UPROPERTY()
	int64 Property4;

	FObservablyDestructed Property5;
};

USTRUCT(Verse = (Name = "native_struct_with_destructor", persona_constructible))
struct FVNativeStructWithDestructor
{
	GENERATED_BODY()

	FObservablyDestructed Property;
};

USTRUCT(Verse = (Name = "native_struct_with_native_struct_with_destructor", persona_constructible))
struct FVNativeStructWithNativeStructWithDestructor
{
	GENERATED_BODY()

	UPROPERTY()
	FVNativeStructWithDestructor Property;
};

USTRUCT(Verse = (Name = "my_struct", persona_constructible))
struct FVMyStruct
{
	GENERATED_BODY()

	UPROPERTY()
	int64 x;

	UPROPERTY()
	int64 y;
};

USTRUCT(Verse = (Name = "my_compound_struct", persona_constructible))
struct FVMyCompoundStruct
{
	GENERATED_BODY()

	UPROPERTY()
	int64 z;

	UPROPERTY()
	FVMyStruct w;
};

USTRUCT(Verse = (Name = "native_struct_with_string", persona_constructible))
struct FVNativeStructWithString
{
	GENERATED_BODY()

	UPROPERTY()
	FVerseString Property;
};

USTRUCT(Verse = (Name = "native_interface_struct", persona_constructible))
struct FVNativeInterfaceStruct
{
	GENERATED_BODY()

	UPROPERTY()
	int64 MyVar = 42;
};

USTRUCT(Verse = (Name = "native_struct_with_properties", persona_constructible))
struct FNativeStructWithProperties
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = General, meta = (DisplayName = "R"))
	double R = 0.0;

	UPROPERTY(EditAnywhere, Category = General, meta = (DisplayName = "G"))
	double G = 0.0;

	UPROPERTY(EditAnywhere, Category = General, meta = (DisplayName = "B"))
	double B = 0.0;

	bool operator==(const FNativeStructWithProperties& Other) const { return R == Other.R && G == Other.G && B == Other.B; };
};

USTRUCT(Verse = (Name = "parametric_wrapper_struct", Parametric))
struct FVParametricWrapperStruct
{
	GENERATED_BODY()

	UPROPERTY()
	FVerseValue Value{FVerseValue::EConstruct::UninitializedValue};
};

UCLASS(Verse = (Name = "my_class"))
class UVMyClass : public UObject
{
	GENERATED_BODY()
};

UENUM(Verse = (Name = "SolarisTestEnum", keep_e_prefix))
enum class ESolarisTestEnum : uint8
{
	Stanislaw,
	Lem,
	Kris,
	Kelvin,
	// Snaut : = 61
	Gibarian,
};

UENUM(Verse = (Name = "greeting_style", keep_e_prefix))
enum class Egreeting_style : uint8
{
	Friendly,
	Hostile,
};

UCLASS(Verse = (Name = "my_enum_class"))
class UVMyEnumClass : public UObject
{
	GENERATED_BODY()
public:
	UPROPERTY()
	verse::TPtr<ESolarisTestEnum> E;
};

UCLASS(Verse = (Name = "my_type_class"))
class UVMyTypeClass : public UObject
{
	GENERATED_BODY()
public:
	// Verse API
	UPROPERTY()
	verse::TPtr<verse::subtype<UVScriptUnitTestLib>> c{verse::EDefaultConstructNativeType::UnsafeDoNotUse};

	UPROPERTY()
	verse::TPtr<verse::type> d{verse::EDefaultConstructNativeType::UnsafeDoNotUse};
};

UCLASS(Verse = (Name = "test_inheritance_object"))
class UVTestInheritanceObject : public UObject
{
	GENERATED_BODY()
public:
	UPROPERTY()
	verse::TPtr<double> readonly_float_val{0.0};

	UPROPERTY()
	verse::TPtr<int64> int_var{0};

	UPROPERTY()
	TVal<TOptional<TNonNullPtr<UVTestInheritanceObject>>> outer;
};

UCLASS(Verse = (Name = "test_inheritance_object_child"))
class UVTestInheritanceObjectChild : public UVTestInheritanceObject
{
	GENERATED_BODY()

public:
	UPROPERTY()
	TVal<double> dummy_var{0.0};
};

UINTERFACE(Verse = (Name = "test_interface"))
class UVTestInterface : public UInterface
{
	GENERATED_BODY()
};

class IVTestInterface : public IInterface
{
	GENERATED_BODY()
public:
	UFUNCTION(Verse = (native_callable))
	virtual int64 interfaceFunc1(int64 x);
};

UINTERFACE(Verse = (Name = "test_sub_interface"))
class UVTestSubInterface : public UInterface VINTERFACES(IVTestInterface)
{
	GENERATED_BODY()
};

class IVTestSubInterface : public IInterface
{
	GENERATED_BODY()
public:
	UFUNCTION(Verse = (native_callable))
	virtual double interfaceFunc2(double x);
};

UCLASS(Verse = (Name = "script_unit_test_lib"))
class UVScriptUnitTestLib : public UObject
{
	GENERATED_BODY()

public:
	// This property is referenced by Verse
	UPROPERTY()
	TVal<int64> IntMember{0xDEADBEEF};

	// These properties are not
	UPROPERTY()
	TVal<double> FloatMember{0.0};

	UPROPERTY()
	TVal<ESolarisTestEnum> EnumMember{ESolarisTestEnum::Kelvin};

	UPROPERTY()
	TVal<TArray<int64>> ArrayMember;

	UPROPERTY()
	TVal<EVerseTrue> VoidMember;

	UFUNCTION(Verse = (native_callable))
	int64 Return42Test();

	UFUNCTION(Verse = (native_callable))
	TOptional<int64> OptionTest_ReturnOptionalInt(TOptional<int64> const& maybeInt);

	UFUNCTION(Verse = (native_callable))
	TArray<TOptional<int64>> OptionTest_ReturnArrayOfOptionalInts(TArray<TOptional<int64>> const& ArrayOfOptionalInts);

	UFUNCTION(Verse = (native_callable))
	verse::string StringTest_AlwaysArmadillo(verse::string const& param);

	UFUNCTION(Verse = (native_callable))
	verse::string StringTest_ReturnParam(verse::string const& param);

	UFUNCTION(Verse = (native_callable))
	verse::char8 CharTest_ReturnParam(verse::char8 param);

	UFUNCTION(Verse = (native_callable))
	bool BoolTest_AlwaysFalse();

	UFUNCTION(Verse = (native_callable))
	bool BoolTest_AlwaysTrue();

	UFUNCTION(Verse = (native_callable))
	bool BoolTest_ReturnParam(bool x);

	UFUNCTION(Verse = (native_callable))
	int64 Call_SwapValue();

	UFUNCTION(Verse = (native_callable))
	void Call_NoReturnTest();

	UFUNCTION(Verse = (native_callable))
	ESolarisTestEnum EnumTest_ReturnKris(ESolarisTestEnum param);

	UFUNCTION(Verse = (native_callable))
	ESolarisTestEnum EnumTest_SwapEnum(ESolarisTestEnum Param, TNonNullPtr<UVMyEnumClass> Obj);

	UFUNCTION(Verse = (native_callable))
	TNonNullPtr<UVMyClass> ObjectTest_ReturnObject(TNonNullPtr<UVMyClass> Object);

	UFUNCTION(Verse = (native_callable))
	TOptional<TNonNullPtr<UVMyClass>> ObjectTest_ReturnOptionObject(TNonNullPtr<UVMyClass> Object);

	UFUNCTION(Verse = (native_callable))
	TOptional<TNonNullPtr<UVMyClass>> ObjectTest_OptionObjectArg(TOptional<TNonNullPtr<UVMyClass>> const& maybeObject);

	UFUNCTION(Verse = (native_callable))
	verse::string ObjectTest_ArchetypeInstantiation(verse::string const& passthroughVal);

	UFUNCTION(Verse = (native_callable))
	verse::type ClassTest_ReturnClass(verse::type c);

	UFUNCTION(Verse = (native_callable))
	verse::type ClassTest_ReturnMyClass(verse::type c);

	UFUNCTION(Verse = (native_callable))
	verse::subtype<UVScriptUnitTestLib> ClassTest_Identity(verse::subtype<UVScriptUnitTestLib> c);

	UFUNCTION(Verse = (native_callable))
	verse::castable_subtype<UVScriptUnitTestLib> ClassTest_Identity_Castable(verse::castable_subtype<UVScriptUnitTestLib> c);

	UFUNCTION(Verse = (native_callable))
	verse::castable_concrete_subtype<UVScriptUnitTestLib> ClassTest_Identity_Castable_Concrete(verse::castable_concrete_subtype<UVScriptUnitTestLib> c);

	UFUNCTION(Verse = (native_callable))
	verse::subtype<UVScriptUnitTestLib> ClassTest_Swap1(verse::subtype<UVScriptUnitTestLib> param, TNonNullPtr<UVMyTypeClass> Obj);

	UFUNCTION(Verse = (native_callable))
	verse::type ClassTest_Swap2(verse::type param, TNonNullPtr<UVMyTypeClass> Obj);

	UFUNCTION(Verse = (native_callable, decides))
	TOptional<int64> divide(int64 lhs, int64 rhs);

	UFUNCTION(Verse = (native_callable, decides))
	TOptional<EVerseTrue> fail_if_negative(int64 i);

	UFUNCTION(Verse = (native_callable, decides))
	TOptional<TNonNullPtr<UVTestInheritanceObject>> get_outer_or_fail(TOptional<TNonNullPtr<UVTestInheritanceObject>> const& Object);

	UFUNCTION(Verse = (verse_callable, decides))
	TOptional<TArray<int64>> TryGetArray() const;

	UFUNCTION(Verse = (native_callable, decides))
	TOptional<EVerseTrue> TestTryGetArray();

	UFUNCTION(Verse = (native_callable, decides))
	TOptional<int64> FailIfNegativeWithContext(int64 X);

	UFUNCTION(Verse = (verse_callable, decides))
	TOptional<int64> NativeDecidesWithContext(FDecidesContext DecidesContext, int64 X);

	UFUNCTION(Verse = (verse_callable, decides))
	TOptional<int64> NativeDecidesWithContextNoParams(FDecidesContext DecidesContext) const;

	UFUNCTION(Verse = (native_callable))
	int64 TestNativeDecidesWithContext(int64 X);

	UFUNCTION(Verse = (native_callable, decides))
	TOptional<int64> TestNativeDecidesWithContextNoParams();

	UFUNCTION(Verse = (native_callable))
	int64 call_interface_func1(TInterfaceInstance<VTestInterface> interfaceObject, int64 x);

	UFUNCTION(Verse = (native_callable))
	int64 native_call_interface_func1(TInterfaceInstance<VTestInterface> interfaceObject, int64 x);

	UFUNCTION(Verse = (native_callable))
	double call_interface_func2(TInterfaceInstance<VTestSubInterface> interfaceObject, double x);

	UFUNCTION(Verse = (native_callable))
	double native_call_interface_func2(TInterfaceInstance<VTestSubInterface> interfaceObject, double x);

	UFUNCTION(Verse = (native_callable, decides))
	TOptional<int64> upcast_call_interface_func1(TInterfaceInstance<VTestSubInterface> interfaceObject, int64 x);

	UFUNCTION(Verse = (native_callable, decides))
	TOptional<int64> upcast_native_call_interface_func1(TInterfaceInstance<VTestSubInterface> interfaceObject, int64 x);

	UFUNCTION(Verse = (native_callable))
	void ComprehensionTest();

	UFUNCTION(Verse = (native_callable))
	int64 ObjectTest_ReturnInteger(TOptional<TNonNullPtr<UVTestInheritanceObject>> const& Object);

	UFUNCTION(Verse = (native_callable))
	int64 ObjectTest_NestedObject(TNonNullPtr<UVTestInheritanceObject> Object);

	UFUNCTION(Verse = (native_callable, decides))
	TOptional<EVerseTrue> TestNativeClassWithDefaults0();

	UFUNCTION(Verse = (native_callable, decides))
	TOptional<EVerseTrue> TestNativeClassWithDefaults1();

	UFUNCTION(Verse = (native_callable))
	EVerseNativeCallResult TestStruct(FVMyCompoundStruct const& s, FVMyStruct& result);

	UFUNCTION(Verse = (native_callable))
	int64 TestNativeInterface_CallClass(int64 v);

	UFUNCTION(Verse = (native_callable))
	int64 TestNativeInterface_CallInterface(int64 v);

	UFUNCTION(Verse = (native_callable))
	int64 TestNativeInterface_Call(TInterfaceInstance<VInterfaceInterface> X, int64 V);

	UFUNCTION(Verse = (native_callable))
	TMap<verse::string, verse::string> TestMapNativeCallable(TMap<verse::string, verse::string> const& m);

	UFUNCTION(Verse = (Name = "SleepDuringGCCallable", native_callable))
	TVerseTask<void> AsyncSleepDuringGCCallable();

	// These exist just to test signatures
	UFUNCTION(Verse = (verse_callable))
	void SignatureTest01(verse::subtype<UVScriptUnitTestLib> c) {}

	UFUNCTION(Verse = (verse_callable))
	void SignatureTest02(TArray<verse::subtype<UVScriptUnitTestLib>> const& c) {}

	UFUNCTION(Verse = (verse_callable, name = "SignatureTest03(:[]char,:__dupe___unnamed_parameter_1 where t,__dupe___unnamed_parameter_1)"))
	void SignatureTest03(verse::string const& __0, verse::type __1) {}

	UFUNCTION(Verse = (verse_callable, name = "SignatureTest04(:[]char,:[]subtype(t) where t)"))
	void SignatureTest04(verse::string const& __0, TArray<verse::type> const& __1) {}

	UFUNCTION(Verse = (verse_callable, name = "SignatureTest05(:[]char,:[]subtype(t2),:[]subtype(t) where t2,t)"))
	void SignatureTest05(verse::string const& __0, TArray<verse::type> const& __1, TArray<verse::type> const& __2) {}

	UFUNCTION(Verse = (verse_callable))
	void SignatureTest06(verse::string const& __0, TArray<verse::type> const& __1) {}
};

UCLASS(Verse = (Name = "script_unit_test_lib2"))
class UVScriptUnitTestLib2 : public UVScriptUnitTestLib
{
	GENERATED_BODY()
};

UINTERFACE(Verse = (Name = "interface_interface"))
class UVInterfaceInterface : public UInterface
{
	GENERATED_BODY()
};

class IVInterfaceInterface : public IInterface
{
	GENERATED_BODY()
public:
	UFUNCTION(Verse = (native_callable))
	virtual int64 Method(int64 Value);
};

UCLASS(Verse = (Name = "logger", Module = "NativeNamed"))
class UVNativeNamedLogger : public UObject
{
	GENERATED_BODY()
public:
	UFUNCTION(Verse = (verse_callable))
	verse::string Print(verse::string const& Message, UPARAM(Verse = (Named, HasDefault)) TOptional<double> const& Duration)
	{
		return Message;
	}

	UPROPERTY()
	TVal<double> DefaultDuration;
};

UCLASS(Verse = (name = "class_with_async_methods_with_defer"))
class UVClassWithAsyncMethodsWithDefer : public UObject
{
	GENERATED_BODY()

private:
	UPROPERTY()
	verse::TPtr<int64> Value{0};

	UFUNCTION(Verse = (verse_callable))
	FVerseResult NativeAsyncMethodWithDefer(TVerseCall<void> Call, int64 X);

	UFUNCTION(Verse = (verse_callable))
	FVerseResult NativeAsyncMethodWithCancelledDefer(TVerseCall<void> Call, int64 X);

public:
	UFUNCTION(Verse = (native_callable))
	int64 TestNativeAsyncMethodWithDefer(int64 X);

	UFUNCTION(Verse = (native_callable))
	int64 TestNativeAsyncMethodWithCancelledDefer(int64 X);
};

VMODULE(Verse = (Name = "TestInheritanceObject"))
class UVModuleTestInheritanceObject : public UObject
{
	GENERATED_BODY()

public:
	UFUNCTION(Verse = (verse_callable))
	static int64 get_int_var(TNonNullPtr<UVTestInheritanceObject> solActor);

	UFUNCTION(Verse = (verse_callable))
	static double get_float_val(TNonNullPtr<UVTestInheritanceObject> solActor);
};

namespace verse
{

struct my_struct_vni_alt_name
{
	MY_STRUCT_VNI_ALT_NAME_BODY()
	// Verse API
	int64 x;
	int64 y;
};

struct my_compound_struct_vni
{
	MY_COMPOUND_STRUCT_VNI_BODY()
	// Verse API
	int64 z;
	verse::my_struct_vni_alt_name w;
};

class my_class_vni : public UObject
{
	MY_CLASS_VNI_BODY()
};

class my_enum_class_vni : public UObject
{
	MY_ENUM_CLASS_VNI_BODY()
public:
	// Verse API
	TPtr<ESolarisTestEnum_vni> E;
};

class my_type_class_vni_alt_name : public UObject
{
	MY_TYPE_CLASS_VNI_ALT_NAME_BODY()
public:
	// Verse API
	TPtr<verse::subtype<verse::script_unit_test_lib_vni>> c{EDefaultConstructNativeType::UnsafeDoNotUse};
	TPtr<verse::type> d{EDefaultConstructNativeType::UnsafeDoNotUse};
};

class test_inheritance_object_vni : public UObject
{
	TEST_INHERITANCE_OBJECT_VNI_BODY()
public:
	// Verse API
	TPtr<double> readonly_float_val;
	TPtr<int64> int_var;
	TVal<TOptional<TNonNullPtr<verse::test_inheritance_object_vni>>> outer;
};

namespace TestInheritanceObject_vni
{
int64 get_int_var(TNonNullPtr<test_inheritance_object_vni> solActor);
double get_float_val(TNonNullPtr<test_inheritance_object_vni> solActor);
} // namespace TestInheritanceObject_vni

class test_inheritance_object_child_vni : public test_inheritance_object_vni
{
	TEST_INHERITANCE_OBJECT_CHILD_VNI_BODY()

public:
	// Verse API
	TVal<double> dummy_var;
};

namespace native_unit_test_lib
{
// Verse API
int64 swap_out_test_value(int64 new_value);
bool is_the_answer(int64 value);
void test_function_no_return();
bool always_true();
bool always_false();
ESolarisTestEnum enum_test(ESolarisTestEnum value);
TNonNullPtr<verse::test_inheritance_object> class_instance_test(TNonNullPtr<verse::test_inheritance_object> actor);
TNonNullPtr<verse::test_inheritance_object> get_test_inst();
void set_actor_float(TNonNullPtr<test_inheritance_object> inst, double float_val);
TArray<int64> get_int_array();
void set_int_array(TArray<int64> const& array);
TOptional<int64> pass_and_return_option(TOptional<int64> const& maybeInt);
verse::subtype<script_unit_test_lib> pass_and_return_classof(verse::subtype<script_unit_test_lib> c);
verse::castable_subtype<script_unit_test_lib> pass_and_return_castable_classof(verse::castable_subtype<script_unit_test_lib> c);
verse::castable_concrete_subtype<script_unit_test_lib> pass_and_return_castable_concrete_classof(verse::castable_concrete_subtype<script_unit_test_lib> c);
TOptional<int64> divide(int64 lhs, int64 rhs);
TOptional<EVerseTrue> fail_if_negative(int64 i);
TOptional<TNonNullPtr<verse::test_inheritance_object>> get_outer_or_fail(TOptional<TNonNullPtr<verse::test_inheritance_object>> const& object);
int64 call_interface_func1(TInterfaceInstance<test_interface> interfaceObject, int64 x);
double call_interface_func2(TInterfaceInstance<test_sub_interface> interfaceObject, double x);
TOptional<TInterfaceInstance<test_interface>> upcast_interface(TInterfaceInstance<test_sub_interface> interfaceObject);
TMap<verse::string, verse::string> TestMapNative(TMap<verse::string, verse::string> const& M);
FVerseResult SleepDuringGC(TVerseCall<void> Call);

extern int64 SwapRegister;
extern bool bSwapExecuted;
extern bool bAlwaysTrueExecuted;
extern bool bAlwaysFalseExecuted;
extern bool bAlwaysTrueExists;
extern test_inheritance_object* TestInst;
extern TArray<int64> IntArray;
extern TOptional<TStrongVerseCall<void>> SleepDuringGCCall;
extern bool bSleepDuringGCTaskAlive;
}; // namespace native_unit_test_lib

namespace native_unit_test_lib_vni
{
// Verse API
int64 swap_out_test_value(int64 new_value);
bool is_the_answer(int64 value);
void test_function_no_return();
bool always_true();
bool always_false();
ESolarisTestEnum_vni enum_test(ESolarisTestEnum_vni value);
TNonNullPtr<verse::test_inheritance_object_vni> class_instance_test(TNonNullPtr<verse::test_inheritance_object_vni> actor);
TNonNullPtr<test_inheritance_object_vni> get_test_inst();
void set_actor_float(TNonNullPtr<test_inheritance_object_vni> inst, double float_val);
TArray<int64> get_int_array();
void set_int_array(TArray<int64> const& array);
TOptional<int64> pass_and_return_option(TOptional<int64> const& maybeInt);
verse::subtype<script_unit_test_lib_vni> pass_and_return_classof(verse::subtype<script_unit_test_lib_vni> c);
verse::castable_subtype<script_unit_test_lib_vni> pass_and_return_castable_classof(verse::castable_subtype<script_unit_test_lib_vni> c);
verse::castable_concrete_subtype<script_unit_test_lib> pass_and_return_castable_concrete_classof(verse::castable_concrete_subtype<script_unit_test_lib> c);
TOptional<int64> divide(int64 lhs, int64 rhs);
TOptional<EVerseTrue> fail_if_negative(int64 i);
TOptional<TNonNullPtr<verse::test_inheritance_object_vni>> get_outer_or_fail(TOptional<TNonNullPtr<verse::test_inheritance_object_vni>> const& object);
int64 call_interface_func1(TInterfaceInstance<test_interface_vni> interfaceObject, int64 x);
double call_interface_func2(TInterfaceInstance<test_sub_interface_vni> interfaceObject, double x);
TOptional<TInterfaceInstance<test_interface_vni>> upcast_interface(TInterfaceInstance<test_sub_interface_vni> interfaceObject);
TMap<verse::string, verse::string> TestMapNative(TMap<verse::string, verse::string> const& M);
FVerseResult SleepDuringGC(TVerseCall<void> Call);

extern int64 SwapRegister;
extern bool bSwapExecuted;
extern bool bAlwaysTrueExecuted;
extern bool bAlwaysFalseExecuted;
extern bool bAlwaysTrueExists;
extern test_inheritance_object_vni* TestInst;
extern TArray<int64> IntArray;
extern TOptional<TStrongVerseCall<void>> SleepDuringGCCall;
extern bool bSleepDuringGCTaskAlive;
}; // namespace native_unit_test_lib_vni

class option_test_helper : public UObject
{
	OPTION_TEST_HELPER_BODY()
};

class option_test : public UObject
{
	OPTION_TEST_BODY()

public:
	TVal<TOptional<TNonNullPtr<option_test_helper>>> MaybeHelper;
	TVal<TOptional<TOptional<TNonNullPtr<option_test_helper>>>> MaybeMaybeHelperSet;
	TVal<TOptional<TOptional<TNonNullPtr<option_test_helper>>>> MaybeMaybeHelperUnset;
};

class script_unit_test_lib_vni : public UObject
{
	SCRIPT_UNIT_TEST_LIB_VNI_BODY()

public:
	// Verse API
	TVal<int64> IntMember;
	TVal<double> FloatMember;
	TVal<ESolarisTestEnum> EnumMember;
	TVal<TArray<int64>> ArrayMember;
	TVal<EVerseTrue> VoidMember;

	TOptional<TArray<int64>> TryGetArray() const;
	TOptional<int64> NativeDecidesWithContext(FDecidesContext DecidesContext, int64 X);
	TOptional<int64> NativeDecidesWithContextNoParams(FDecidesContext DecidesContext) const;
};

class script_unit_test_lib2_vni : public script_unit_test_lib_vni
{
	SCRIPT_UNIT_TEST_LIB2_VNI_BODY()
};

class native_class_with_defaults : public UObject
{
	NATIVE_CLASS_WITH_DEFAULTS_BODY()

public:
	// Verse API
	TVal<int64> a;
	TVal<double> b;
};

class native_class_with_var_data : public UObject
{
	NATIVE_CLASS_WITH_VAR_DATA_BODY()
public:
	TPtr<int64> Property;
};

// The native layout of the tuple (verse::tuple) differs from a flat layout of its elements (see NativeTupleLayout.native.verse)
class native_tuple_layout : public UObject
{
	NATIVE_TUPLE_LAYOUT_BODY()
public:
	verse::TPtr<verse::tuple<bool, bool, int64>> Value;
};

class native_class_with_initialized_var_data : public UObject
{
	NATIVE_CLASS_WITH_INITIALIZED_VAR_DATA_BODY()
public:
	TPtr<int64> BaseProperty;
};

class native_derived_class_with_initialized_var_data : public native_class_with_initialized_var_data
{
	NATIVE_DERIVED_CLASS_WITH_INITIALIZED_VAR_DATA_BODY()
public:
	TPtr<int64> DerivedProperty;
};

class native_class_with_interface_with_var_data_subclass;

class native_class_with_interface_with_var_data : public UObject
{
	NATIVE_CLASS_WITH_INTERFACE_WITH_VAR_DATA_BODY()

	friend native_class_with_interface_with_var_data_subclass;

public:
	int64 GetInterfaceValue() const;
	void SetInterfaceValue(int64 X);
};

class native_class_with_interface_with_var_data_subclass : public native_class_with_interface_with_var_data
{
	NATIVE_CLASS_WITH_INTERFACE_WITH_VAR_DATA_SUBCLASS_BODY()

	// This class overrides an interface field which it inherits from its superclass.
	// It must reuse that superclass's definition of the interface field.
	static_assert(&native_class_with_interface_with_var_data::__VerseOnly_InterfaceValue == &native_class_with_interface_with_var_data_subclass::__VerseOnly_InterfaceValue);
};

class native_class_with_interface_with_var_data_override : public UObject
{
	NATIVE_CLASS_WITH_INTERFACE_WITH_VAR_DATA_OVERRIDE_BODY()
public:
	int64 GetInterfaceValue() const;
	void SetInterfaceValue(int64 X);
};

class native_class_with_interface_with_var_data_native_override : public UObject
{
	NATIVE_CLASS_WITH_INTERFACE_WITH_VAR_DATA_NATIVE_OVERRIDE_BODY()
public:
	TPtr<int64> InterfaceValue;
	TPtr<int64> ClassValue;

	int64 GetInterfaceValue() const;
	void SetInterfaceValue(int64 X);
};

// TODO(SOL-9825): restore under VerseVM when fixed.
#if WITH_VERSE_BPVM
class native_class_with_interface_with_array_native_override_with_tuple : public UObject
{
	NATIVE_CLASS_WITH_INTERFACE_WITH_ARRAY_NATIVE_OVERRIDE_WITH_TUPLE_BODY()
public:
	TVal<TArray<int64>> InterfaceValue;

	int64 GetInterfaceValue(int64 Index) const;
};
#endif

class native_base_class : public UObject
{
	NATIVE_BASE_CLASS_BODY()
public:
	TVal<int64> BaseValue;
};

class native_sub_class : public native_base_class
{
	NATIVE_SUB_CLASS_BODY()
public:
	TVal<int64> SubValue;
};

class class_with_interface_overriding_with_sub : public UObject
{
	CLASS_WITH_INTERFACE_OVERRIDING_WITH_SUB_BODY()
public:
	// Note, the type is from the interface not the class override
	TVal<TNonNullPtr<verse::native_base_class>> Class{EDefaultConstructNonNullPtr::UnsafeDoNotUse};
};

class native_dummy_class : public UObject
{
	NATIVE_DUMMY_CLASS_BODY()
public:
	int64 MagicNumber = 4711;
};

class test_sub_interface_partial_impl : public UObject
{
	TEST_SUB_INTERFACE_PARTIAL_IMPL_BODY()
public:
	// Verse API
	TVal<double> a;

	double CppOnlyFloat{3.0f};
};

class test_sub_interface_impl : public test_sub_interface_partial_impl
{
	TEST_SUB_INTERFACE_IMPL_BODY()
public:
	// Verse API
	TVal<int64> b;

	int64 CppOnlyInt{4};
};

class test_sub_interface_partial_impl_vni : public UObject
{
	TEST_SUB_INTERFACE_PARTIAL_IMPL_VNI_BODY()
public:
	// Verse API
	TVal<double> a;

	double CppOnlyFloat{3.0f};
};

class test_sub_interface_impl_vni : public test_sub_interface_partial_impl_vni
{
	TEST_SUB_INTERFACE_IMPL_VNI_BODY()
public:
	// Verse API
	TVal<int64> b;

	int64 CppOnlyInt{4};
};

class test_transitive_impl_forward_reference : public UObject
{
	TEST_TRANSITIVE_IMPL_FORWARD_REFERENCE_BODY()
};

using function_type = TVerseFunction<int64(int64, TOptional<int64> const&)>;
using function_type_no_args = TVerseFunction<int64()>;
using function_type_no_args_no_return = TVerseFunction<void()>;

class function_wrapper : public UObject
{
	FUNCTION_WRAPPER_BODY()

public:
	// Verse API
	TVal<function_type> the_function{EDefaultConstructVerseFunction::UnsafeDoNotUse};
};

namespace FunctionTestLib
{
// Verse API
int64 native_call(function_type function, int64 x, TOptional<int64> const& y);
inline int64 native_call_no_args(function_type_no_args function, int64 x, TOptional<int64> const& y)
{
	return 0;
}
inline int64 native_call_no_args_no_return(function_type_no_args_no_return function, int64 x, TOptional<int64> const& y)
{
	return 0;
}
int64 operator_U_Wnative__extension_U(const verse::tuple<int64, int64>& ab, int64 x);
} // namespace FunctionTestLib

class native_class_with_non_native_member : public UObject
{
	NATIVE_CLASS_WITH_NON_NATIVE_MEMBER_BODY()
};

class test_native_references : public UObject
{
	TEST_NATIVE_REFERENCES_BODY()
public:
	// UObject interface
	static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);

	// Native UObject reference
	TObjectPtr<UObject> native_reference;

	// Verse API
	TVal<int64> dummy_var;
};

class class_with_do_clause : public UObject
{
	CLASS_WITH_DO_CLAUSE_BODY()
public:
};

class native_interface_class : public UObject
{
	NATIVE_INTERFACE_CLASS_BODY()
public:
	int64 Method(int64 Value);
};

struct native_interface_struct_vni
{
	NATIVE_INTERFACE_STRUCT_VNI_BODY()

	int64 MyVar;
};

class class_w : public UObject
{
	CLASS_W_BODY()
};

class class_v : public class_w
{
	CLASS_V_BODY()
};

class class_u : public UObject
{
	CLASS_U_BODY()

	TVal<TOptional<TNonNullPtr<verse::class_v>>> V;
	TVal<TOptional<TNonNullPtr<verse::class_u>>> U;
	TVal<Eenum_x> X;
};

class class_with_overloaded_methods : public UObject
{
	CLASS_WITH_OVERLOADED_METHODS_BODY()
public:
	int64 NativeOverloadedMethod(int64 X);
	double NativeOverloadedMethod(double X);

	FVerseResult NativeOverloadedAsyncMethod(TVerseCall<int64> Call, int64 X);
	FVerseResult NativeOverloadedAsyncMethod(TVerseCall<double> Call, double X);
};

class class_with_async_methods_with_defer_vni : public UObject
{
	CLASS_WITH_ASYNC_METHODS_WITH_DEFER_VNI_BODY()
public:
	FVerseResult NativeAsyncMethodWithDefer(TVerseCall<void> Call, int64 X);
	FVerseResult NativeAsyncMethodWithCancelledDefer(TVerseCall<void> Call, int64 X);

	TPtr<int64> Value;
};

class class_with_any : public UObject
{
	CLASS_WITH_ANY_BODY()
public:
	TPtr<FVerseValue> Anything{FVerseValue::EConstruct::UninitializedValue};

	FVerseValue SetToAnyNative(FVerseValue const& Value);
};

class class_with_closure : public UObject
{
	CLASS_WITH_CLOSURE_BODY()
};

namespace VerseRuntimeTests
{
double sqrt(double X);

int64 ModuleTestFunc(enum ESolarisTestEnum);
int64 ModuleTestFunc_vni(enum ESolarisTestEnum_vni);

int64 NativeOverloadedFunction(int64 X);
double NativeOverloadedFunction(double X);

TNonNullPtr<class_with_do_clause> CreateClassWithDoClause();
} // namespace VerseRuntimeTests

struct native_struct_with_extra_properties_vni
{
	NATIVE_STRUCT_WITH_EXTRA_PROPERTIES_VNI_BODY()
	int64 Property1;
	int64 Property2;
	int64 Property3;
	int64 Property4;
	FObservablyDestructed Property5;
};

class native_class_with_native_struct_with_extra_properties : public UObject
{
	NATIVE_CLASS_WITH_NATIVE_STRUCT_WITH_EXTRA_PROPERTIES_BODY()
};

class native_class_with_native_struct_with_extra_properties_vni : public UObject
{
	NATIVE_CLASS_WITH_NATIVE_STRUCT_WITH_EXTRA_PROPERTIES_VNI_BODY()
};

struct native_struct_with_destructor_vni
{
	NATIVE_STRUCT_WITH_DESTRUCTOR_VNI_BODY()
	FObservablyDestructed Property;
};

struct native_struct_with_native_struct_with_destructor_vni
{
	NATIVE_STRUCT_WITH_NATIVE_STRUCT_WITH_DESTRUCTOR_VNI_BODY()
	native_struct_with_destructor_vni Property;
};

class class_with_native_struct_with_native_struct_with_destructor : public UObject
{
	CLASS_WITH_NATIVE_STRUCT_WITH_NATIVE_STRUCT_WITH_DESTRUCTOR_BODY()
	TVal<native_struct_with_native_struct_with_destructor> Property;
};

class class_with_native_struct_with_native_struct_with_destructor_vni : public UObject
{
	CLASS_WITH_NATIVE_STRUCT_WITH_NATIVE_STRUCT_WITH_DESTRUCTOR_VNI_BODY()
	TVal<native_struct_with_native_struct_with_destructor_vni> Property;
};

class native_single_param_tuple_object : public UObject
{
	NATIVE_SINGLE_PARAM_TUPLE_OBJECT_BODY()
};

struct empty_native_struct_vni
{
	EMPTY_NATIVE_STRUCT_VNI_BODY()
};

class native_class_with_extra_properties : public UObject
{
	NATIVE_CLASS_WITH_EXTRA_PROPERTIES_BODY()
public:
	TVal<int64> Property1;
	TVal<int64> Property2;
	TVal<int64> Property3;
};

struct native_struct_with_string_vni
{
	NATIVE_STRUCT_WITH_STRING_VNI_BODY()
	string Property;
};

struct native_struct_with_native_import_as_struct
{
	NATIVE_STRUCT_WITH_NATIVE_IMPORT_AS_STRUCT_BODY()
	FVerseTestNativeImportAsStruct Property1;
};

class runtime_error_test_class : public UObject
{
	RUNTIME_ERROR_TEST_CLASS_BODY();

public:
	TPtr<int64> TestInteger;
	int64 MixedStackRuntimeErrorTest_Native();
};

struct parametric_wrapper_struct_vni
{
	PARAMETRIC_WRAPPER_STRUCT_VNI_BODY()
	FVerseValue Value{FVerseValue::EConstruct::UninitializedValue};
};

class int_ref : public UObject
{
	INT_REF_BODY()
public:
	TPtr<int64> Contents;
};

string NativeNamed::Greeting(string const& Name, TOptional<string> const& OptionalPunctuation);
string NativeNamed_vni::Greeting(string const& Name, TOptional<string> const& OptionalPunctuation);

class native_named : public UObject
{
	NATIVE_NAMED_BODY();
};

class weapon;

class device : public UObject
{
	DEVICE_BODY()
	TVal<TArray<TNonNullPtr<weapon>>> Weapons;
};

class weapon : public UObject
{
	WEAPON_BODY()
public:
	TVal<TNonNullPtr<device>> Device{EDefaultConstructNonNullPtr::UnsafeDoNotUse};
};

class rank;

class rankings : public UObject
{
	RANKINGS_BODY()
public:
	TVal<TNonNullPtr<rank>> One{EDefaultConstructNonNullPtr::UnsafeDoNotUse};
	TVal<TNonNullPtr<rank>> Two{EDefaultConstructNonNullPtr::UnsafeDoNotUse};
};

class range;

class rank : public UObject
{
	RANK_BODY()
public:
	TVal<TNonNullPtr<range>> Range{EDefaultConstructNonNullPtr::UnsafeDoNotUse};
	TVal<int64> X;
};

class range : public UObject
{
	RANGE_BODY()
	TVal<int64> X;
	TVal<int64> Y;
};

class collision_profile : public UObject
{
	COLLISION_PROFILE_BODY()
};

class collision_element : public UObject
{
	COLLISION_ELEMENT_BODY()
public:
	TVal<TNonNullPtr<collision_profile>> Profile{EDefaultConstructNonNullPtr::UnsafeDoNotUse};
};

class capsule : public collision_element
{
	CAPSULE_BODY()
};

struct jip
{
	JIP_BODY()

	TNonNullPtr<time_converter> TimeBeforeDisabled{EDefaultConstructNonNullPtr::UnsafeDoNotUse};
};

class game_controller : public UObject
{
	GAME_CONTROLLER_BODY()
};

class time_converter : public UObject
{
	TIME_CONVERTER_BODY()
};

class test_ordering_1 : public UObject
{
	TEST_ORDERING_1_BODY()
};

class test_ordering_2 : public UObject
{
	TEST_ORDERING_2_BODY()
};

class gm_balance : public UObject
{
	GM_BALANCE_BODY()
};

class gm_balance_rewards : public UObject
{
	GM_BALANCE_REWARDS_BODY()
};

class logger_vni : public UObject
{
	LOGGER_VNI_BODY()
public:
	string Print(string const& Message, TOptional<double> const& OptionalDuration);
	TVal<double> DefaultDuration;
};

} // namespace verse
