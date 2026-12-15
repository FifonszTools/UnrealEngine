// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SolarisEmbeddedTestApi.h"
#include "Async/TransactionallySafeMutex.h"
#include "TestUtils/CoroUtils.h"
#include "TestUtils/WaitingTaskArray.h"
#include "VerseTaskGroup.h"
#include "VerseTestNativeImportAsStruct.h"
#include "VerseVM/Inline/VVMMarkStackVisitorInline.h"
#include "VerseVM/VVMExecutionContext.h"
#include "VerseVM/VVMRuntimeError.h"
#include "VerseVM/VVMTaskGroup.h"
#include "VerseRuntimeTests.greeting_style_vni.gen.h"
#include "VerseRuntimeTests.greeting_style_vni.gen.ipp"
#include "VerseRuntimeTests.NativeImportAsStruct.gen.h"
#include "VerseRuntimeTests.NativeImportAsStruct.gen.ipp"
#include "VerseRuntimeTests.NativeImportAsStruct_vni.gen.h"
#include "VerseRuntimeTests.NativeImportAsStruct_vni.gen.ipp"
#include "VerseRuntimeTests.NativeNamed_vni.logger_vni.gen.h"
#include "VerseRuntimeTests.NativeNamed_vni.logger_vni.gen.ipp"
#include "VerseRuntimeTests.EmptyNativeStruct.gen.ipp"
#include "VerseRuntimeTests.EmptyNativeStruct_vni.gen.ipp"
#include "VerseRuntimeTests.FunctionTestLib.NestedLib.gen.ipp"
#include "VerseRuntimeTests.FunctionTestLib.gen.ipp"
#include "VerseRuntimeTests.NativeClassWithExtraProperties.gen.ipp"
#include "VerseRuntimeTests.NativeClassWithVarData.gen.ipp"
#include "VerseRuntimeTests.class_u.gen.ipp"
#include "VerseRuntimeTests.class_v.gen.ipp"
#include "VerseRuntimeTests.class_w.gen.ipp"
#include "VerseRuntimeTests.class_with_async_methods_with_defer_vni.gen.ipp"
#include "VerseRuntimeTests.class_with_overloaded_methods.gen.ipp"
#include "VerseRuntimeTests.empty_native_struct_vni.gen.ipp"
#include "VerseRuntimeTests.enum_x.gen.ipp"
#include "VerseRuntimeTests.function_wrapper.gen.ipp"
#include "VerseRuntimeTests.my_class_vni.gen.ipp"
#include "VerseRuntimeTests.my_compound_struct_vni.gen.ipp"
#include "VerseRuntimeTests.my_enum_class_vni.gen.ipp"
#include "VerseRuntimeTests.my_imported_class.gen.ipp"
#include "VerseRuntimeTests.my_struct_vni.gen.ipp"
#include "VerseRuntimeTests.my_type_class_vni.gen.ipp"
#include "VerseRuntimeTests.native_class_with_defaults.gen.ipp"
#include "VerseRuntimeTests.native_class_with_extra_properties.gen.ipp"
#include "VerseRuntimeTests.native_class_with_initialized_var_data.gen.ipp"
#include "VerseRuntimeTests.native_class_with_interface_with_var_data.gen.ipp"
#include "VerseRuntimeTests.native_class_with_interface_with_var_data_native_override.gen.ipp"
#include "VerseRuntimeTests.native_class_with_interface_with_var_data_override.gen.ipp"
#include "VerseRuntimeTests.native_class_with_interface_with_var_data_subclass.gen.ipp"
#include "VerseRuntimeTests.native_class_with_non_native_member.gen.ipp"
#include "VerseRuntimeTests.native_class_with_var_data.gen.ipp"
#include "VerseRuntimeTests.native_derived_class_with_initialized_var_data.gen.ipp"
#include "VerseRuntimeTests.native_dummy_class.gen.ipp"
#include "VerseRuntimeTests.native_tuple_layout.gen.ipp"
#include "VerseRuntimeTests.parametric_wrapper_struct_vni.gen.ipp"
// TODO(SOL-9825): restore under VerseVM when fixed.
#if WITH_VERSE_BPVM
#include "VerseRuntimeTests.native_class_with_interface_with_array_native_override_with_tuple.gen.ipp"
#endif
#include "VerseRuntimeTests.NativeClassWithInterfaceWithVarData.gen.ipp"
#include "VerseRuntimeTests.NativeFunctionWithParamNamedT.gen.ipp"
#include "VerseRuntimeTests.class_with_interface_overriding_with_sub.gen.ipp"
#include "VerseRuntimeTests.native_base_class.gen.ipp"
#include "VerseRuntimeTests.native_class_with_native_struct_with_extra_properties.gen.ipp"
#include "VerseRuntimeTests.native_class_with_native_struct_with_extra_properties_vni.gen.ipp"
#include "VerseRuntimeTests.native_import_as_struct.gen.ipp"
#include "VerseRuntimeTests.native_import_as_struct_16.gen.ipp"
#include "VerseRuntimeTests.native_interface.gen.ipp"
#include "VerseRuntimeTests.native_interface_class.gen.ipp"
#include "VerseRuntimeTests.native_interface_struct_vni.gen.ipp"
#include "VerseRuntimeTests.native_interface_vni.gen.ipp"
#include "VerseRuntimeTests.native_sub_class.gen.ipp"
#include "VerseRuntimeTests.NativeNamed.gen.ipp"
#include "VerseRuntimeTests.NativeNamed_vni.gen.ipp"
#include "VerseRuntimeTests.ConvergesAndEffects.capsule.gen.ipp"
#include "VerseRuntimeTests.ConvergesAndEffects.collision_element.gen.ipp"
#include "VerseRuntimeTests.ConvergesAndEffects.collision_profile.gen.ipp"
#include "VerseRuntimeTests.ConvergesAndEffects.gen.ipp"
#include "VerseRuntimeTests.NativeSingleParamTuple.gen.ipp"
#include "VerseRuntimeTests.NativeStructWithDestructor.gen.ipp"
#include "VerseRuntimeTests.NativeStructWithDestructor_vni.gen.ipp"
#include "VerseRuntimeTests.NativeStructWithExtraProperties.gen.ipp"
#include "VerseRuntimeTests.NativeStructWithExtraProperties_vni.gen.ipp"
#include "VerseRuntimeTests.NativeStructWithString.gen.ipp"
#include "VerseRuntimeTests.NativeStructWithString_vni.gen.ipp"
#include "VerseRuntimeTests.SolarisTestEnum_vni.gen.ipp"
#include "VerseRuntimeTests.SuspendsLoop.gen.ipp"
#include "VerseRuntimeTests.TestInheritanceObject_vni.gen.ipp"
#include "VerseRuntimeTests.class_with_any.gen.ipp"
#include "VerseRuntimeTests.class_with_closure.gen.ipp"
#include "VerseRuntimeTests.class_with_do_clause.gen.ipp"
#include "VerseRuntimeTests.class_with_native_struct_with_native_struct_with_destructor.gen.ipp"
#include "VerseRuntimeTests.class_with_native_struct_with_native_struct_with_destructor_vni.gen.ipp"
#include "VerseRuntimeTests.device.gen.ipp"
#include "VerseRuntimeTests.game_controller.gen.ipp"
#include "VerseRuntimeTests.gm_balance.gen.ipp"
#include "VerseRuntimeTests.gm_balance_rewards.gen.ipp"
#include "VerseRuntimeTests.jip.gen.ipp"
#include "VerseRuntimeTests.native_named.gen.ipp"
#include "VerseRuntimeTests.native_single_param_tuple_object.gen.ipp"
#include "VerseRuntimeTests.native_struct_with_destructor_vni.gen.ipp"
#include "VerseRuntimeTests.native_struct_with_extra_properties_vni.gen.ipp"
#include "VerseRuntimeTests.native_struct_with_native_import_as_struct.gen.ipp"
#include "VerseRuntimeTests.native_struct_with_native_struct_with_destructor_vni.gen.ipp"
#include "VerseRuntimeTests.native_struct_with_string_vni.gen.ipp"
#include "VerseRuntimeTests.native_unit_test_lib.gen.ipp"
#include "VerseRuntimeTests.native_unit_test_lib_vni.gen.ipp"
#include "VerseRuntimeTests.option_test.gen.ipp"
#include "VerseRuntimeTests.option_test_helper.gen.ipp"
#include "VerseRuntimeTests.range.gen.ipp"
#include "VerseRuntimeTests.rank.gen.ipp"
#include "VerseRuntimeTests.rankings.gen.ipp"
#include "VerseRuntimeTests.runtime_error_test_class.gen.ipp"
#include "VerseRuntimeTests.script_unit_test_lib2_vni.gen.ipp"
#include "VerseRuntimeTests.script_unit_test_lib_vni.gen.ipp"
#include "VerseRuntimeTests.solaris_unused_enum.gen.ipp"
#include "VerseRuntimeTests.test_forward_reference_interface.gen.ipp"
#include "VerseRuntimeTests.test_inheritance_object_child_vni.gen.ipp"
#include "VerseRuntimeTests.test_inheritance_object_vni.gen.ipp"
#include "VerseRuntimeTests.test_interface_vni.gen.ipp"
#include "VerseRuntimeTests.test_native_references.gen.ipp"
#include "VerseRuntimeTests.test_ordering_1.gen.ipp"
#include "VerseRuntimeTests.test_ordering_2.gen.ipp"
#include "VerseRuntimeTests.test_sub_interface_impl.gen.ipp"
#include "VerseRuntimeTests.test_sub_interface_impl_vni.gen.ipp"
#include "VerseRuntimeTests.test_sub_interface_partial_impl.gen.ipp"
#include "VerseRuntimeTests.test_sub_interface_partial_impl_vni.gen.ipp"
#include "VerseRuntimeTests.test_sub_interface_vni.gen.ipp"
#include "VerseRuntimeTests.test_transitive_impl_forward_reference.gen.ipp"
#include "VerseRuntimeTests.time_converter.gen.ipp"
#include "VerseRuntimeTests.weapon.gen.ipp"
#include "VerseRuntimeTests.RuntimeErrorWithDefer.gen.ipp"
#include "VerseRuntimeTests.CoroUtils.gen.ipp"
#include "VerseRuntimeTests.RuntimeErrorWithDefer.int_ref.gen.ipp"
#include "VerseRuntimeTests.WeakMap.gen.ipp"
#include "VerseRuntimeTests.gen.ipp"

class AActor;

TOptional<TArray<int64>> UVScriptUnitTestLib::TryGetArray() const
{
	return TOptional<TArray<int64>>(TArray<int64>{3, 5, 8});
}

TOptional<int64> UVScriptUnitTestLib::NativeDecidesWithContext(FDecidesContext DecidesContext, int64 X)
{
	TIfNoRuntimeError<TOptional<int64>> Result = FailIfNegativeWithContext(verse::FExecutionContext::GetActiveContext(), DecidesContext, X);
	return Result ? *Result : TOptional<int64>{};
}

TOptional<int64> UVScriptUnitTestLib::NativeDecidesWithContextNoParams(FDecidesContext DecidesContext) const
{
	return TOptional<int64>(21);
}

FVerseResult UVClassWithAsyncMethodsWithDefer::NativeAsyncMethodWithDefer(TVerseCall<void> Call, int64 X)
{
	verse::FExecutionContext ExecContext = verse::FExecutionContext::GetActiveContext();
	Call.Defer(ExecContext,
		[this, X] { Value.Set(X, this); });
	return Call.Return(ExecContext);
}

FVerseResult UVClassWithAsyncMethodsWithDefer::NativeAsyncMethodWithCancelledDefer(TVerseCall<void> Call, int64 X)
{
	verse::FExecutionContext ExecContext = verse::FExecutionContext::GetActiveContext();
	Call.Defer(ExecContext,
		[this, X] { Value.Set(X, this); });
	Call.ClearDefer();
	return Call.Return(ExecContext);
}

int64 UVModuleTestInheritanceObject::get_int_var(TNonNullPtr<UVTestInheritanceObject> verseObject)
{
	return verseObject->int_var.Get();
}

double UVModuleTestInheritanceObject::get_float_val(TNonNullPtr<UVTestInheritanceObject> verseObject)
{
	return verseObject->readonly_float_val.Get();
}

namespace verse
{
int64 TestInheritanceObject_vni::get_int_var(TNonNullPtr<test_inheritance_object_vni> verseObject)
{
	return verseObject->int_var.Get();
}

double TestInheritanceObject_vni::get_float_val(TNonNullPtr<test_inheritance_object_vni> verseObject)
{
	return verseObject->readonly_float_val.Get();
}

// Note: Memory of these variables is zeroed per ANSI C standard
int64 native_unit_test_lib::SwapRegister;
bool native_unit_test_lib::bSwapExecuted;
bool native_unit_test_lib::bAlwaysTrueExecuted;
bool native_unit_test_lib::bAlwaysFalseExecuted;
bool native_unit_test_lib::bAlwaysTrueExists;
test_inheritance_object* native_unit_test_lib::TestInst = nullptr;
TArray<int64> native_unit_test_lib::IntArray;
TOptional<TStrongVerseCall<void>> native_unit_test_lib::SleepDuringGCCall;
bool native_unit_test_lib::bSleepDuringGCTaskAlive = false;

int64 native_unit_test_lib::swap_out_test_value(int64 new_value)
{
	int64 OldValue = SwapRegister;
	SwapRegister = new_value;

	bSwapExecuted = true;

	return OldValue;
}

bool native_unit_test_lib::is_the_answer(int64 value)
{
	return value == 42;
}

void native_unit_test_lib::test_function_no_return()
{
	SwapRegister = 4711;
	bSwapExecuted = true;
}

bool native_unit_test_lib::always_true()
{
	bAlwaysTrueExecuted = true;
	return true;
}

bool native_unit_test_lib::always_false()
{
	bAlwaysFalseExecuted = true;
	return false;
}

ESolarisTestEnum native_unit_test_lib::enum_test(ESolarisTestEnum value)
{
	return value;
}

TNonNullPtr<verse::test_inheritance_object> native_unit_test_lib::class_instance_test(TNonNullPtr<verse::test_inheritance_object> o)
{
	return o;
}

// @todo:  Dependent on SOL-1034
// FSolarisBob USolarisEmbeddedTestLib::frank_bob_test(FSolarisFrank frank)
// {
// 	return frank.franks_bob;
// }

TNonNullPtr<test_inheritance_object> native_unit_test_lib::get_test_inst()
{
	return TestInst;
}

void native_unit_test_lib::set_actor_float(TNonNullPtr<test_inheritance_object> inst, double float_val)
{
	inst->readonly_float_val = float_val;
}

// @todo:  Dependent on SOL-1033
// void USolarisEmbeddedTestLib::set_actor_vec(AMeshActorSubType* inst, float vec_x, float vec_y, float vec_z)
// {
// 	if (inst)
// 	{
// 		inst->vec_val = FVector(vec_x, vec_y, vec_z);
// 	}
// }

TArray<int64> native_unit_test_lib::get_int_array()
{
	// Trivial rollback.
	return IntArray;
}

void native_unit_test_lib::set_int_array(TArray<int64> const& array)
{
	IntArray = array;
}

TOptional<int64> native_unit_test_lib::pass_and_return_option(TOptional<int64> const& maybeInt)
{
	return maybeInt;
}

verse::subtype<script_unit_test_lib> native_unit_test_lib::pass_and_return_classof(verse::subtype<script_unit_test_lib> Class)
{
	return Class;
}

verse::castable_subtype<script_unit_test_lib> native_unit_test_lib::pass_and_return_castable_classof(verse::castable_subtype<script_unit_test_lib> Class)
{
	return Class;
}

verse::castable_concrete_subtype<script_unit_test_lib> native_unit_test_lib::pass_and_return_castable_concrete_classof(verse::castable_concrete_subtype<script_unit_test_lib> Class)
{
	return Class;
}

TOptional<int64> native_unit_test_lib::divide(int64 lhs, int64 rhs)
{
	// Fail if the division would be infinite or overflow the int.
	if (rhs == 0 || (lhs == INT64_MIN && rhs == -1))
	{
		return TOptional<int64>();
	}
	else
	{
		return lhs / rhs;
	}
}

TOptional<EVerseTrue> native_unit_test_lib::fail_if_negative(int64 i)
{
	return i < 0
			 ? TOptional<EVerseTrue>()
			 : EVerseTrue::Value;
}

TOptional<TNonNullPtr<verse::test_inheritance_object>> native_unit_test_lib::get_outer_or_fail(TOptional<TNonNullPtr<verse::test_inheritance_object>> const& Object)
{
	if (!Object.IsSet())
	{
		return {};
	}
	else if (!Object.GetValue()->outer->IsSet())
	{
		return {};
	}
	else
	{
		return TNonNullPtr<verse::test_inheritance_object>{Object.GetValue()->outer->GetValue()};
	}
}

int64 native_unit_test_lib::call_interface_func1(TInterfaceInstance<test_interface> InterfaceObject, int64 X)
{
	TOptional<int64> Result = InterfaceObject->interfaceFunc1(FExecutionContext::GetActiveContext(), X);
	return Result.Get(0);
}

double native_unit_test_lib::call_interface_func2(TInterfaceInstance<test_sub_interface> InterfaceObject, double X)
{
	TOptional<double> Result = InterfaceObject->interfaceFunc2(FExecutionContext::GetActiveContext(), X);
	return Result.Get(0);
}

TOptional<TInterfaceInstance<test_interface>> native_unit_test_lib::upcast_interface(TInterfaceInstance<test_sub_interface> InterfaceObject)
{
	return TOptional<TInterfaceInstance<test_interface>>(InterfaceObject);
}

void native_unit_test_lib::test_struct(const verse::my_compound_struct& s, verse::my_struct& Output)
{
	Output = s.w;
}

TMap<verse::string, verse::string> native_unit_test_lib::TestMapNative(TMap<verse::string, verse::string> const& M)
{
	TMap<verse::string, verse::string> Result = M;
	Result.FindOrAdd("hello") = "world";
	return Result;
}

FVerseResult native_unit_test_lib::SleepDuringGC(TVerseCall<void> Call)
{
	FExecutionContext ExecContext = FExecutionContext::GetActiveContext();

	// Just store the call and suspend, we'll have it return manually via C++
	check(!SleepDuringGCCall);
	check(!bSleepDuringGCTaskAlive);
	SleepDuringGCCall.Emplace(Call);
	bSleepDuringGCTaskAlive = true;

	// When the call gets terminated, reset the alive flag
	AutoRTFM::Open([&] {
		Call.Defer(ExecContext, [&] { bSleepDuringGCTaskAlive = false; });
	});

	return Call.Suspend(ExecContext);
}

// Note: Memory of these variables is zeroed per ANSI C standard
int64 native_unit_test_lib_vni::SwapRegister;
bool native_unit_test_lib_vni::bSwapExecuted;
bool native_unit_test_lib_vni::bAlwaysTrueExecuted;
bool native_unit_test_lib_vni::bAlwaysFalseExecuted;
bool native_unit_test_lib_vni::bAlwaysTrueExists;
test_inheritance_object_vni* native_unit_test_lib_vni::TestInst = nullptr;
TArray<int64> native_unit_test_lib_vni::IntArray;
TOptional<TStrongVerseCall<void>> native_unit_test_lib_vni::SleepDuringGCCall;
bool native_unit_test_lib_vni::bSleepDuringGCTaskAlive = false;

int64 native_unit_test_lib_vni::swap_out_test_value(int64 new_value)
{
	int64 OldValue = SwapRegister;
	SwapRegister = new_value;

	bSwapExecuted = true;

	return OldValue;
}

bool native_unit_test_lib_vni::is_the_answer(int64 value)
{
	return value == 42;
}

void native_unit_test_lib_vni::test_function_no_return()
{
	SwapRegister = 4711;
	bSwapExecuted = true;
}

bool native_unit_test_lib_vni::always_true()
{
	bAlwaysTrueExecuted = true;
	return true;
}

bool native_unit_test_lib_vni::always_false()
{
	bAlwaysFalseExecuted = true;
	return false;
}

ESolarisTestEnum_vni native_unit_test_lib_vni::enum_test(ESolarisTestEnum_vni value)
{
	return value;
}

TNonNullPtr<verse::test_inheritance_object_vni> native_unit_test_lib_vni::class_instance_test(TNonNullPtr<verse::test_inheritance_object_vni> o)
{
	return o;
}

// @todo:  Dependent on SOL-1034
// FSolarisBob USolarisEmbeddedTestLib::frank_bob_test(FSolarisFrank frank)
// {
// 	return frank.franks_bob;
// }

TNonNullPtr<test_inheritance_object_vni> native_unit_test_lib_vni::get_test_inst()
{
	return TestInst;
}

void native_unit_test_lib_vni::set_actor_float(TNonNullPtr<test_inheritance_object_vni> inst, double float_val)
{
	inst->readonly_float_val = float_val;
}

// @todo:  Dependent on SOL-1033
// void USolarisEmbeddedTestLib::set_actor_vec(AMeshActorSubType* inst, float vec_x, float vec_y, float vec_z)
// {
// 	if (inst)
// 	{
// 		inst->vec_val = FVector(vec_x, vec_y, vec_z);
// 	}
// }

TArray<int64> native_unit_test_lib_vni::get_int_array()
{
	// Trivial rollback.
	return IntArray;
}

void native_unit_test_lib_vni::set_int_array(TArray<int64> const& array)
{
	IntArray = array;
}

TOptional<int64> native_unit_test_lib_vni::pass_and_return_option(TOptional<int64> const& maybeInt)
{
	return maybeInt;
}

verse::subtype<script_unit_test_lib_vni> native_unit_test_lib_vni::pass_and_return_classof(verse::subtype<script_unit_test_lib_vni> Class)
{
	return Class;
}

verse::castable_subtype<script_unit_test_lib_vni> native_unit_test_lib_vni::pass_and_return_castable_classof(verse::castable_subtype<script_unit_test_lib_vni> Class)
{
	return Class;
}

verse::castable_concrete_subtype<script_unit_test_lib_vni> native_unit_test_lib_vni::pass_and_return_castable_concrete_classof(verse::castable_concrete_subtype<script_unit_test_lib_vni> Class)
{
	return Class;
}

TOptional<int64> native_unit_test_lib_vni::divide(int64 lhs, int64 rhs)
{
	// Fail if the division would be infinite or overflow the int.
	if (rhs == 0 || (lhs == INT64_MIN && rhs == -1))
	{
		return TOptional<int64>();
	}
	else
	{
		return lhs / rhs;
	}
}

TOptional<EVerseTrue> native_unit_test_lib_vni::fail_if_negative(int64 i)
{
	return i < 0
			 ? TOptional<EVerseTrue>()
			 : EVerseTrue::Value;
}

TOptional<TNonNullPtr<verse::test_inheritance_object_vni>> native_unit_test_lib_vni::get_outer_or_fail(TOptional<TNonNullPtr<verse::test_inheritance_object_vni>> const& Object)
{
	if (!Object.IsSet())
	{
		return {};
	}
	else if (!Object.GetValue()->outer->IsSet())
	{
		return {};
	}
	else
	{
		return TNonNullPtr<verse::test_inheritance_object_vni>{Object.GetValue()->outer->GetValue()};
	}
}

int64 native_unit_test_lib_vni::call_interface_func1(TInterfaceInstance<test_interface_vni> InterfaceObject, int64 X)
{
	TOptional<int64> Result = InterfaceObject->interfaceFunc1(FExecutionContext::GetActiveContext(), X);
	return Result.Get(0);
}

double native_unit_test_lib_vni::call_interface_func2(TInterfaceInstance<test_sub_interface_vni> InterfaceObject, double X)
{
	TOptional<double> Result = InterfaceObject->interfaceFunc2(FExecutionContext::GetActiveContext(), X);
	return Result.Get(0);
}

TOptional<TInterfaceInstance<test_interface_vni>> native_unit_test_lib_vni::upcast_interface(TInterfaceInstance<test_sub_interface_vni> InterfaceObject)
{
	return TOptional<TInterfaceInstance<test_interface_vni>>(InterfaceObject);
}

void native_unit_test_lib_vni::test_struct(const verse::my_compound_struct& s, verse::my_struct& Output)
{
	Output = s.w;
}

TMap<verse::string, verse::string> native_unit_test_lib_vni::TestMapNative(TMap<verse::string, verse::string> const& M)
{
	TMap<verse::string, verse::string> Result = M;
	Result.FindOrAdd("hello") = "world";
	return Result;
}

FVerseResult native_unit_test_lib_vni::SleepDuringGC(TVerseCall<void> Call)
{
	FExecutionContext ExecContext = FExecutionContext::GetActiveContext();

	// Just store the call and suspend, we'll have it return manually via C++
	check(!SleepDuringGCCall);
	check(!bSleepDuringGCTaskAlive);
	SleepDuringGCCall.Emplace(Call);
	bSleepDuringGCTaskAlive = true;

	// When the call gets terminated, reset the alive flag
	AutoRTFM::Open([&] {
		Call.Defer(ExecContext, [&] { bSleepDuringGCTaskAlive = false; });
	});

	return Call.Suspend(ExecContext);
}

TOptional<TArray<int64>> script_unit_test_lib_vni::TryGetArray() const
{
	return TOptional<TArray<int64>>(TArray<int64>{3, 5, 8});
}

TOptional<int64> script_unit_test_lib_vni::NativeDecidesWithContext(FDecidesContext DecidesContext, int64 X)
{
	TIfNoRuntimeError<TOptional<int64>> Result = FailIfNegativeWithContext(verse::FExecutionContext::GetActiveContext(), DecidesContext, X);
	return Result ? *Result : TOptional<int64>{};
}

TOptional<int64> script_unit_test_lib_vni::NativeDecidesWithContextNoParams(FDecidesContext DecidesContext) const
{
	return TOptional<int64>(21);
}

int64 native_class_with_interface_with_var_data::GetInterfaceValue() const
{
	FProperty* InterfaceValue = GetClass()->FindPropertyByName("__verse_0xF0D8BB64_InterfaceValue"); // QQQQ Need to add constant to interface
	int64 Value = *InterfaceValue->ContainerPtrToValuePtr<int64>(this, 0);
	return Value;
}

void native_class_with_interface_with_var_data::SetInterfaceValue(int64 X)
{
	FProperty* InterfaceValue = GetClass()->FindPropertyByName("__verse_0xF0D8BB64_InterfaceValue"); // QQQQ Need to add constant to interface
	*InterfaceValue->ContainerPtrToValuePtr<int64>(this, 0) = X;
}

int64 native_class_with_interface_with_var_data_override::GetInterfaceValue() const
{
	FProperty* InterfaceValue = GetClass()->FindPropertyByName("__verse_0xF0D8BB64_InterfaceValue"); // Nice if this was a VNI generated constant, but difficult to name.
	int64 Value = *InterfaceValue->ContainerPtrToValuePtr<int64>(this, 0);
	return Value;
}

void native_class_with_interface_with_var_data_override::SetInterfaceValue(int64 X)
{
	FProperty* InterfaceValue = GetClass()->FindPropertyByName("__verse_0xF0D8BB64_InterfaceValue"); // Nice if this was a VNI generated constant, but difficult to name.
	*InterfaceValue->ContainerPtrToValuePtr<int64>(this, 0) = X;
}

int64 native_class_with_interface_with_var_data_native_override::GetInterfaceValue() const
{
	return InterfaceValue.Get();
}

void native_class_with_interface_with_var_data_native_override::SetInterfaceValue(int64 X)
{
	InterfaceValue.Set(X, this);
}

// TODO(SOL-9825): restore under VerseVM when fixed.
#if WITH_VERSE_BPVM
int64 native_class_with_interface_with_array_native_override_with_tuple::GetInterfaceValue(int64 Index) const
{
	if (0 <= Index && Index < InterfaceValue.Get().Num())
	{
		return InterfaceValue.Get()[(int)Index];
	}
	return -3;
}
#endif

int64 FunctionTestLib::native_call(function_type function, int64 x, TOptional<int64> const& y)
{
	TOptional<int64> Result = function(FExecutionContext::GetActiveContext(), x, y);
	return Result.Get(0);
}

int64 FunctionTestLib::the_native_function(int64 x)
{
	return x + 1000;
}

int64 FunctionTestLib::operator_U_2enative__extension_U(const verse::tuple<int64, int64>& ab, int64 x)
{
	return ab.Get<0>() + x * ab.Get<1>();
}

int64 FunctionTestLib::interface_type_as_arg(verse::type InterfaceType)
{
	if (InterfaceType.IsNullUnsafeDoNotUse()) // Should not happen anymore.
	{
		return 0;
	}
	else if (InterfaceType.AsUEClassCheckedUnsafeDoNotUse()->GetName() == "FunctionTestLib_interface1") // Type erasure makes it impossible to distinguish interface1(float) and interface1(int)
	{
		return 10;
	}
	return 20;
}

int64 FunctionTestLib::class_type_as_arg(verse::type ClassType)
{
	if (ClassType.AsUEClassCheckedUnsafeDoNotUse()->GetName() == "FunctionTestLib_class1") // Type erasure makes it impossible to distinguish class1(float) and class1(int)
	{
		return 30;
	}
	return 40;
}

void test_native_references::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	Super::AddReferencedObjects(InThis, Collector);

	test_native_references* This = (test_native_references*)InThis;
	Collector.AddReferencedObject(This->native_reference);
}

int64 verse::class_with_overloaded_methods::NativeOverloadedMethod(int64 X)
{
	return X * 5;
}

double verse::class_with_overloaded_methods::NativeOverloadedMethod(double X)
{
	return X * 6.0;
}

FVerseResult verse::class_with_overloaded_methods::NativeOverloadedAsyncMethod(TVerseCall<int64> Call, int64 X)
{
	return Call.Return(FExecutionContext::GetActiveContext(), X * 7);
}

FVerseResult verse::class_with_overloaded_methods::NativeOverloadedAsyncMethod(TVerseCall<double> Call, double X)
{
	return Call.Return(FExecutionContext::GetActiveContext(), X * 8.0);
}

FVerseResult verse::class_with_async_methods_with_defer_vni::NativeAsyncMethodWithDefer(TVerseCall<void> Call, int64 X)
{
	FExecutionContext ExecContext = FExecutionContext::GetActiveContext();
	Call.Defer(ExecContext,
		[this, X] { Value.Set(X, this); });
	return Call.Return(ExecContext);
}

FVerseResult verse::class_with_async_methods_with_defer_vni::NativeAsyncMethodWithCancelledDefer(TVerseCall<void> Call, int64 X)
{
	FExecutionContext ExecContext = FExecutionContext::GetActiveContext();
	Call.Defer(ExecContext,
		[this, X] { Value.Set(X, this); });
	Call.ClearDefer();
	return Call.Return(ExecContext);
}

FVerseValue verse::class_with_any::SetToAnyNative(FVerseValue const& Value)
{
	FVerseValue PreviousValue = Anything.Get();
	Anything.Set(Value, this);
	return PreviousValue;
}

int64 native_interface_class::Method(int64 Value)
{
	return 2 * Value;
}

int64 VerseRuntimeTests::ModuleTestFunc(enum ESolarisTestEnum)
{
	return 42;
}

int64 VerseRuntimeTests::ModuleTestFunc_vni(enum ESolarisTestEnum_vni)
{
	return 42;
}

double VerseRuntimeTests::sqrt(double X)
{
	return FMath::Sqrt(X);
}

int64 VerseRuntimeTests::NativeOverloadedFunction(int64 X)
{
	return X * 9;
}

double VerseRuntimeTests::NativeOverloadedFunction(double X)
{
	return X * 10.0;
}

FVerseResult VerseRuntimeTests::operator_U_2eTestExtensionMethod1_U(
	class TVerseCall<int64> Call,
	class TNonNullPtr<native_dummy_class> Self,
	class TNonNullPtr<native_dummy_class> DummyParameter,
	struct FVerseTestNativeImportAsStruct16 const& Struct16)
{
	return Call.Return(FExecutionContext::GetActiveContext(), Self->MagicNumber + DummyParameter->MagicNumber + Struct16.AlignMeTo16Bytes.Property);
}

FVerseResult VerseRuntimeTests::operator_U_2eTestExtensionMethod2_U(
	class TVerseCall<int64> Call,
	class TNonNullPtr<native_dummy_class> Self,
	class TNonNullPtr<native_dummy_class> DummyParameter1,
	class TNonNullPtr<native_dummy_class> DummyParameter2,
	struct FVerseTestNativeImportAsStruct16 const& Struct16)
{
	return Call.Return(FExecutionContext::GetActiveContext(), Self->MagicNumber + DummyParameter1->MagicNumber + DummyParameter2->MagicNumber + Struct16.AlignMeTo16Bytes.Property);
}

TNonNullPtr<class_with_do_clause> VerseRuntimeTests::MakeClassWithDoClause()
{
	// Trivial rollback since the class_with_do_clause is written in verse where STM works.
	return NewObject<class_with_do_clause>(GetTransientPackage());
}

void NativeImportAsStruct::Create(int64 Property, native_import_as_struct& Output)
{
	Output.Property = Property;
}

void NativeImportAsStruct::Create16(int64 Property, native_import_as_struct_16& Output)
{
	Output.AlignMeTo16Bytes.Property = Property;
	Output.AlignMeTo16Bytes.OtherProperty = Property + 4711;
}

int64 NativeImportAsStruct::GetProperty(const native_import_as_struct& Arg)
{
	return Arg.Property;
}

int64 NativeImportAsStruct::GetProperty(const native_import_as_struct_16& Arg)
{
	return Arg.AlignMeTo16Bytes.Property;
}

void NativeImportAsStruct_vni::Create(int64 Property, native_import_as_struct& Output)
{
	Output.Property = Property;
}

void NativeImportAsStruct_vni::Create16(int64 Property, native_import_as_struct_16& Output)
{
	Output.AlignMeTo16Bytes.Property = Property;
	Output.AlignMeTo16Bytes.OtherProperty = Property + 4711;
}

int64 NativeImportAsStruct_vni::GetProperty(const native_import_as_struct& Arg)
{
	return Arg.Property;
}

int64 NativeImportAsStruct_vni::GetProperty(const native_import_as_struct_16& Arg)
{
	return Arg.AlignMeTo16Bytes.Property;
}

TNonNullPtr<native_class_with_extra_properties> NativeClassWithExtraProperties::Create(int64 Arg1, int64 Arg2, int64 Arg3)
{
	TNonNullPtr<native_class_with_extra_properties> Output = NewObject<native_class_with_extra_properties>();
	Output->Property1.Init(Arg1, Output.Get());
	Output->Property2.Init(Arg2, Output.Get());
	Output->Property3.Init(Arg3, Output.Get());
	return Output;
}

int64 NativeClassWithExtraProperties::GetProperty2(TNonNullPtr<native_class_with_extra_properties> Arg)
{
	return Arg->Property2;
}

void NativeStructWithExtraProperties::Create(int64 Arg1, int64 Arg2, int64 Arg3, int64 Arg4, native_struct_with_extra_properties& Output)
{
	Output.Property1 = Arg1;
	Output.Property2 = Arg2;
#if WITH_VERSE_VM_LAYOUT
	Output.__VerseOnly_Property3 = FVerseValue(Verse::VValue::FromInt32(Arg3));
#else
	Output.__VerseOnly_Property3 = Arg3;
#endif
	Output.Property4 = Arg4;
}

void NativeStructWithExtraProperties::CreateArray(int64 N, int64 Arg1, int64 Arg2, int64 Arg3, int64 Arg4, TArray<native_struct_with_extra_properties>& Output)
{
	for (int64 I = 0; I != N; ++I)
	{
#if WITH_VERSE_VM_LAYOUT
		Output.Add({Arg1, Arg2, FVerseValue(Verse::VValue::FromInt32(Arg3)), Arg4});
#else
		Output.Add({Arg1, Arg2, Arg3, Arg4});
#endif
	}
}

void NativeStructWithExtraProperties::CreateMap(int64 N, int64 Arg1, int64 Arg2, int64 Arg3, int64 Arg4, TMap<int64, native_struct_with_extra_properties>& Output)
{
	for (int64 I = 0; I != N; ++I)
	{
#if WITH_VERSE_VM_LAYOUT
		Output.Add(I, {Arg1, Arg2, FVerseValue(Verse::VValue::FromInt32(Arg3)), Arg4});
#else
		Output.Add(I, {Arg1, Arg2, Arg3, Arg4});
#endif
	}
}

void NativeStructWithExtraProperties::CreateOption(int64 Arg1, int64 Arg2, int64 Arg3, int64 Arg4, TOptional<native_struct_with_extra_properties>& Output)
{
	native_struct_with_extra_properties CreateOutput;
	Create(Arg1, Arg2, Arg3, Arg4, CreateOutput);
	Output = CreateOutput;
}

int64 NativeStructWithExtraProperties::GetProperty2(const native_struct_with_extra_properties& Arg)
{
	return Arg.Property2;
}

int64 NativeStructWithExtraProperties::GetProperty4(const native_struct_with_extra_properties& Arg)
{
	return Arg.Property4;
}

void NativeStructWithExtraProperties_vni::Create(int64 Arg1, int64 Arg2, int64 Arg3, int64 Arg4, native_struct_with_extra_properties_vni& Output)
{
	Output.Property1 = Arg1;
	Output.Property2 = Arg2;
	Output.Property3 = Arg3;
	Output.Property4 = Arg4;
}

void NativeStructWithExtraProperties_vni::CreateArray(int64 N, int64 Arg1, int64 Arg2, int64 Arg3, int64 Arg4, TArray<native_struct_with_extra_properties_vni>& Output)
{
	for (int64 I = 0; I != N; ++I)
	{
		Output.Add({Arg1, Arg2, Arg3, Arg4});
	}
}

void NativeStructWithExtraProperties_vni::CreateMap(int64 N, int64 Arg1, int64 Arg2, int64 Arg3, int64 Arg4, TMap<int64, native_struct_with_extra_properties_vni>& Output)
{
	for (int64 I = 0; I != N; ++I)
	{
		Output.Add(I, {Arg1, Arg2, Arg3, Arg4});
	}
}

void NativeStructWithExtraProperties_vni::CreateOption(int64 Arg1, int64 Arg2, int64 Arg3, int64 Arg4, TOptional<native_struct_with_extra_properties_vni>& Output)
{
	native_struct_with_extra_properties_vni CreateOutput;
	Create(Arg1, Arg2, Arg3, Arg4, CreateOutput);
	Output = CreateOutput;
}

int64 NativeStructWithExtraProperties_vni::GetProperty2(const native_struct_with_extra_properties_vni& Arg)
{
	return Arg.Property2;
}

int64 NativeStructWithExtraProperties_vni::GetProperty4(const native_struct_with_extra_properties_vni& Arg)
{
	return Arg.Property4;
}

int64 NativeStructWithDestructor::GetProperty(const native_struct_with_destructor& Arg)
{
	return *Arg.Property.Property;
}

int64 NativeStructWithDestructor_vni::GetProperty(const native_struct_with_destructor_vni& Arg)
{
	return *Arg.Property.Property;
}

int64 NativeFunctionWithParamNamedT::F(int64 T)
{
	return T;
}

int64 NativeSingleParamTuple::Get(const verse::tuple<int64, int64>& Arg)
{
	return Arg.Get<0>();
}

void VerseRuntimeTests::RaiseRuntimeError()
{
	RAISE_VERSE_RUNTIME_ERROR(::Verse::ERuntimeDiagnostic::ErrRuntime_NativeInternal, "Expected test runtime error encountered.");
}

int64 runtime_error_test_class::MixedStackRuntimeErrorTest_Native()
{
	TIfNoRuntimeError<int64> Result;

	// From a native function, we call into Verse code and trigger a runtime error.
	Result = TriggerRuntimeErrorFromVerse(FExecutionContext::GetActiveContext());

	return Result.IsSet() ? 40 : 30;
}

TNonNullPtr<collision_profile> ConvergesAndEffects::MakeProfile()
{
	return NewObject<collision_profile>();
}

int64 VerseRuntimeTests::TestNativeConvergesFunction()
{
	return 666;
}

namespace
{

FString GEventLogString;
int32 GSuppressNextReset = 0;
FWaitingTaskArray* GWaitingTasks;

} // namespace

void CoroUtils::Initialize()
{
	GWaitingTasks = new FWaitingTaskArray;
}

void CoroUtils::Reset()
{
	// CoroUtils is meant for debugging execution and should not be instrumented by transactions
	UE_AUTORTFM_OPEN
	{
		if (GSuppressNextReset)
		{
			// don't clear the event log string
			GSuppressNextReset = 0;
		}
		else
		{
			GWaitingTasks->Empty();
			GEventLogString.Empty();
		}
	};
}

int64 CoroUtils::GetNumActiveCoroutines()
{
	int64 NumActive = 0;
	UE_AUTORTFM_OPEN
	{
		if (auto TaskGroup = FContentScopeGuard::GetActiveScope()->GetTaskGroup())
		{
			NumActive = TaskGroup->GetNumActive();
		}
	};
	return NumActive;
}

FVerseResult CoroUtils::WaitTicks(TVerseCall<void> Call, int64 NumberOfTicks)
{
	return GWaitingTasks->WaitTicks(MoveTemp(Call), NumberOfTicks);
}

void CoroUtils::Tick(int64 NumberOfTicks)
{
	FExecutionContext ExecContext = FExecutionContext::GetActiveContext();

	// Individually execute each tick
	for (int64 Count = 0; Count < NumberOfTicks; ++Count)
	{
		// GEventLogString is meant for debugging execution and should not be instrumented by transactions
		UE_AUTORTFM_OPEN
		{
			GEventLogString.AppendChar(',');
		};

		GWaitingTasks->TickOnce();
	}
}

void CoroUtils::LogEvent(const verse::string& text)
{
	// CoroUtils is meant for debugging execution and should not be instrumented by transactions
	UE_AUTORTFM_OPEN
	{
		GEventLogString.Append(text);
	};
}

verse::string CoroUtils::GetEventLogString()
{
	return verse::string(GEventLogString);
}

string NativeNamed::Greeting(string const& Name, TOptional<string> const& OptionalPunctuation)
{
	static const string DefaultPunctuation = "!";
	const string& Punctuation = OptionalPunctuation ? *OptionalPunctuation : DefaultPunctuation;
	return string("hello, ") + Name + Punctuation;
}

FVerseResult NativeNamed::GreetingAsync(TVerseCall<string> Call, string const& Name, TOptional<string> const& Punctuation, TOptional<Egreeting_style> const& Style)
{
	if (Style == Egreeting_style::Friendly)
	{
		return Call.Return(FExecutionContext::GetActiveContext(), string("hello, ") + Name + Punctuation.GetValue());
	}
	else if (Style == Egreeting_style::Hostile)
	{
		return Call.Return(FExecutionContext::GetActiveContext(), string("grr, ") + Name + Punctuation.GetValue());
	}
	else
	{
		return Call.Return(FExecutionContext::GetActiveContext(), "???");
	}
}

string NativeNamed_vni::Greeting(string const& Name, TOptional<string> const& OptionalPunctuation)
{
	static const string DefaultPunctuation = "!";
	const string& Punctuation = OptionalPunctuation ? *OptionalPunctuation : DefaultPunctuation;
	return string("hello, ") + Name + Punctuation;
}

FVerseResult NativeNamed_vni::GreetingAsync(TVerseCall<string> Call, string const& Name, TOptional<string> const& Punctuation, TOptional<Egreeting_style_vni> const& Style)
{
	if (Style == Egreeting_style_vni::Friendly)
	{
		return Call.Return(FExecutionContext::GetActiveContext(), string("hello, ") + Name + Punctuation.GetValue());
	}
	else if (Style == Egreeting_style_vni::Hostile)
	{
		return Call.Return(FExecutionContext::GetActiveContext(), string("grr, ") + Name + Punctuation.GetValue());
	}
	else
	{
		return Call.Return(FExecutionContext::GetActiveContext(), "???");
	}
}

TMap<int64, int64> WeakMap::NativeIdentity(TMap<int64, int64> const& Arg)
{
	return Arg;
}

string logger_vni::Print(string const& Message, TOptional<double> const& OptionalDuration)
{
	return Message;
}
} // namespace verse
