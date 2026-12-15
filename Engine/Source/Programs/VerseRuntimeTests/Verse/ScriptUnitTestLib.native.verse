# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using { /Verse.org/Native }

magnitude<native_callable>(x:float, y:float):float =
    return sqrt(x*x + y*y)

@import_as("/Script/CoreUObject.UObject")
my_imported_class<native> := class{}

@import_as("/*.FVMyCompoundStruct")
my_compound_struct<native> := struct:
    z<native>:int  # WRONG
    w<native>:my_struct  # WRONG

my_compound_struct_vni<native> := struct:
    z:int
    w:my_struct

@import_as("/*.FVMyStruct")
my_struct<native> := struct:
    x<native>:int
    y<native>:int

@cpp_name("my_struct_vni_alt_name")
my_struct_vni<native> := struct:
    x<native>:int
    y<native>:int

@import_as("/*.UVMyClass")
my_class<native> := class{}

my_class_vni<native> := class{}

@import_as("/*.UVMyEnumClass")
my_enum_class<native> := class:
    var E<native>:SolarisTestEnum

my_enum_class_vni<native> := class:
    var E<native>:SolarisTestEnum_vni

@import_as("/*.UVMyTypeClass")
my_type_class<native> := class:
    var c<native>:subtype(script_unit_test_lib)
    var d<native>:type

@cpp_name("my_type_class_vni_alt_name")
my_type_class_vni<native> := class:
    var c<native>:subtype(script_unit_test_lib_vni)
    var d<native>:type

@import_as("/*.UVScriptUnitTestLib2")
script_unit_test_lib2<native> := class(script_unit_test_lib) {}

@import_as("/*.UVScriptUnitTestLib")
script_unit_test_lib<native> := class<castable>:

    # Data members

    
    IntMember<native>:int = 0xDEADBEEF

    # Methods in the same order as in VerseNativeTests.cpp

    
    Return42Test<native_callable>():int=
    {
        return(42)
    }
    
    
    OptionTest_ReturnOptionalInt<native_callable>(maybeInt:?int):?int=
    { 
        return (native_unit_test_lib.pass_and_return_option(maybeInt))
    }

    OptionTest_ReturnArrayOfOptionalInts<native_callable>(ArrayOfOptionalInts:[]?int):[]?int=ArrayOfOptionalInts
    
    StringTest_AlwaysArmadillo<native_callable>(param:string):string=
    {
         return ("Armadillo")
    }
    
    
    StringTest_ReturnParam<native_callable>(param:string):string=
    {
        return (param)
    }

    
    CharTest_ReturnParam<native_callable>(param:char):char=param
    
    
    BoolTest_AlwaysFalse<native_callable>():logic=
        return false

    
    BoolTest_AlwaysTrue<native_callable>():logic=
        return true

    
    BoolTest_ReturnParam<native_callable>(x:logic):logic=
        return x
    
    
    Call_SwapValue<native_callable>():int=
    {
        return (native_unit_test_lib.swap_out_test_value(1337))
    }
    
    
    Call_NoReturnTest<native_callable>():void=
    {
        native_unit_test_lib.test_function_no_return()
    }

    
    EnumTest_ReturnKris<native_callable>(param:SolarisTestEnum):SolarisTestEnum=
    {
        return(SolarisTestEnum.Kris)
    }

    EnumTest_SwapEnum<native_callable>(Param:SolarisTestEnum, Obj:my_enum_class):SolarisTestEnum=
    {
        Temp := Obj.E
        set Obj.E = Param
        return(native_unit_test_lib.enum_test(Temp))
    }

    ObjectTest_ReturnObject<native_callable>(Object:my_class):my_class=
    { 
        return(Object)
    }
    
    
    ObjectTest_ReturnOptionObject<native_callable>(Object:my_class):?my_class=
    { 
        return(option{Object})
    }
    
    
    ObjectTest_OptionObjectArg<native_callable>(maybeObject:?my_class):?my_class=
    { 
        return(maybeObject)
    }
    
    
    ObjectTest_ArchetypeInstantiation<native_callable>(passthroughVal:string):string=
    {
        p := pod_test_object{s:=passthroughVal}
        return(p.s)
    }

    
    ClassTest_ReturnClass<native_callable>(c:type):type=
    {
        return (c)
    }

    
    ClassTest_ReturnMyClass<native_callable>(c:type):type=
    {
        return (my_class)
    }
    
    
    ClassTest_Identity<native_callable>(c:subtype(script_unit_test_lib)):subtype(script_unit_test_lib)=
        return native_unit_test_lib.pass_and_return_classof(c)
    ClassTest_Identity_Castable<native_callable>(c:castable_subtype(script_unit_test_lib)):castable_subtype(script_unit_test_lib)=
        return native_unit_test_lib.pass_and_return_castable_classof(c)
    ClassTest_Identity_Castable_Concrete<native_callable>(c:castable_concrete_subtype(script_unit_test_lib)):castable_concrete_subtype(script_unit_test_lib)=
        return native_unit_test_lib.pass_and_return_castable_concrete_classof(c)

    ClassTest_Swap1<native_callable>(param:subtype(script_unit_test_lib), Obj:my_type_class):subtype(script_unit_test_lib)=
    {
        Temp := Obj.c
        set Obj.c = param
        return(native_unit_test_lib.pass_and_return_classof(Temp))
    }
    
    
    ClassTest_Swap2<native_callable>(param:type, Obj:my_type_class):type=
    {
        Temp := Obj.d
        set Obj.d = param
        return(Temp)
    }
    
    
    divide<native_callable>(lhs:int, rhs:int)<transacts><decides>:int =
        return(native_unit_test_lib.divide[lhs, rhs])

    
    fail_if_negative<native_callable>(i:int)<transacts><decides>:void=
        native_unit_test_lib.fail_if_negative[i]

    
    get_outer_or_fail<native_callable>(Object:?test_inheritance_object)<transacts><decides>:test_inheritance_object =
        return(native_unit_test_lib.get_outer_or_fail[Object])


    TryGetArray<native>()<transacts><decides>:[]int


    TestTryGetArray<native_callable>()<decides>:void =
        TryGetArray[] = array{3, 5, 8}

    FailIfNegativeWithContext<native_callable>(X:int)<transacts><decides>:int =
        X >= 0
        X

    NativeDecidesWithContext<native>(X:int)<transacts><decides>:int

    NativeDecidesWithContextNoParams<native>()<transacts><decides>:int

    TestNativeDecidesWithContext<native_callable>(X:int)<transacts>:int =
        var Counter:int = 0
        if:
            set Counter += 10
            Result := NativeDecidesWithContext[X]
        then:
            Counter * 100 + Result
        else:
            Counter

    TestNativeDecidesWithContextNoParams<native_callable>()<transacts><decides>:int =
        NativeDecidesWithContextNoParams[]

    
    call_interface_func1<native_callable>(interfaceObject:test_interface, x:int):int =
        return(interfaceObject.interfaceFunc1(x))

    
    native_call_interface_func1<native_callable>(interfaceObject:test_interface, x:int):int =
        return native_unit_test_lib.call_interface_func1(interfaceObject, x)

    
    call_interface_func2<native_callable>(interfaceObject:test_sub_interface, x:float):float =
        return(interfaceObject.interfaceFunc2(x))

    
    native_call_interface_func2<native_callable>(interfaceObject:test_sub_interface, x:float):float =
        return native_unit_test_lib.call_interface_func2(interfaceObject, x)

    
    upcast_call_interface_func1<native_callable>(interfaceObject:test_sub_interface, x:int)<transacts><decides>:int =
        return(native_unit_test_lib.upcast_interface[interfaceObject].interfaceFunc1(x))

    
    upcast_native_call_interface_func1<native_callable>(interfaceObject:test_sub_interface, x:int)<transacts><decides>:int =
        return native_unit_test_lib.call_interface_func1(native_unit_test_lib.upcast_interface[interfaceObject], x)
    
    
    ComprehensionTest<native_callable>():void=
        native_unit_test_lib.set_int_array(for (item:native_unit_test_lib.get_int_array()) { item * item })
        
    
    ObjectTest_ReturnInteger<native_callable>(Object:?test_inheritance_object):int=
    { 
        return(if (validObject := Object?)
        { 
            TestInheritanceObject.get_int_var(validObject) + 42
        } 
        else 
        { 
            -7 
        })
    }
    
    
    ObjectTest_NestedObject<native_callable>(Object:test_inheritance_object):int=
    { 
        return(if (valid_object := test_inheritance_object_child[Object])
        { 
            TestInheritanceObject.get_int_var(valid_object) + 42
        } 
        else 
        { 
            if (nested_object := test_inheritance_object[Object])
            { 
                TestInheritanceObject.get_int_var(nested_object) + 4711
            } 
            else 
            {
                -7
            }
        })
    }

    
    TestNativeClassWithDefaults0<native_callable>()<transacts><decides>:void=
        o0 := native_class_with_defaults{}
        o0.a = 1 and o0.b = 1.0

    
    TestNativeClassWithDefaults1<native_callable>()<transacts><decides>:void=
        o1 := native_class_with_defaults{a:=2, b:=2.0}
        o1.a = 2 and o1.b = 2.0

    
    TestStruct<native_callable>(s:my_compound_struct):my_struct=
        return native_unit_test_lib.test_struct(s)


    
    TestNativeInterface_CallClass<native_callable>(V:int):int=
        NativeInterfaceClass := native_interface_class{}
        return NativeInterfaceClass.Method(V)

    
    TestNativeInterface_CallInterface<native_callable>(V:int):int=
        NativeInterfaceClass := native_interface_class{}
        return TestNativeInterface_Call(NativeInterfaceClass, V)

    TestNativeInterface_Call(X:interface_interface, V:int):int=
        return X.Method(V)

    
    TestMapNativeCallable<native_callable>(M:[string]string):[string]string=
        native_unit_test_lib.TestMapNative(M)

    # Coroutine that "sleeps" while GC runs (for GC testing)
    SleepDuringGCCallable<native_callable>()<suspends>:void=
        native_unit_test_lib.SleepDuringGC()

    # The following methods exist just to test UHT generating function signature
    SignatureTest01<native>(c:subtype(script_unit_test_lib)):void
    SignatureTest02<native>(c:[]subtype(script_unit_test_lib)):void
    SignatureTest03<native>(:string, :subtype(t) where t:type):void
    SignatureTest04<native>(:string, :[]subtype(t) where t:type):void
    SignatureTest05<native>(:string, :[]subtype(t2), :[]subtype(t) where t2:type, t:type):void
    SignatureTest06<native>(:string, :[]type):void

@import_as("/*.VInterfaceInterface")
interface_interface<public> := interface:
    
    Method<public>(Value:int):int
 

native_interface_class<native><public> := class<final>(interface_interface):
    
    Method<override><native>(Value:int):int

script_unit_test_lib2_vni<native> := class(script_unit_test_lib_vni) {}

script_unit_test_lib_vni<native> := class<castable><concrete>:

    # Data members

    
    IntMember<native>:int = 0xDEADBEEF

    # Methods in the same order as in VerseNativeTests.cpp

    
    Return42Test<native_callable>():int=
    {
        return(42)
    }
    
    
    OptionTest_ReturnOptionalInt<native_callable>(maybeInt:?int):?int=
    { 
        return (native_unit_test_lib_vni.pass_and_return_option(maybeInt))
    }

    OptionTest_ReturnArrayOfOptionalInts<native_callable>(ArrayOfOptionalInts:[]?int):[]?int=ArrayOfOptionalInts
    
    StringTest_AlwaysArmadillo<native_callable>(param:string):string=
    {
         return ("Armadillo")
    }
    
    
    StringTest_ReturnParam<native_callable>(param:string):string=
    {
        return (param)
    }

    
    CharTest_ReturnParam<native_callable>(param:char):char=param
    
    
    BoolTest_AlwaysFalse<native_callable>():logic=
        return false

    
    BoolTest_AlwaysTrue<native_callable>():logic=
        return true

    
    BoolTest_ReturnParam<native_callable>(x:logic):logic=
        return x
    
    
    Call_SwapValue<native_callable>():int=
    {
        return (native_unit_test_lib_vni.swap_out_test_value(1337))
    }
    
    
    Call_NoReturnTest<native_callable>():void=
    {
        native_unit_test_lib_vni.test_function_no_return()
    }

    
    EnumTest_ReturnKris<native_callable>(param:SolarisTestEnum_vni):SolarisTestEnum_vni=
    {
        return(SolarisTestEnum_vni.Kris)
    }

    EnumTest_SwapEnum<native_callable>(Param:SolarisTestEnum_vni, Obj:my_enum_class_vni):SolarisTestEnum_vni=
    {
        Temp := Obj.E
        set Obj.E = Param
        return(native_unit_test_lib_vni.enum_test(Temp))
    }

    ObjectTest_ReturnObject<native_callable>(Object:my_class):my_class=
    { 
        return(Object)
    }
    
    
    ObjectTest_ReturnOptionObject<native_callable>(Object:my_class):?my_class=
    { 
        return(option{Object})
    }
    
    
    ObjectTest_OptionObjectArg<native_callable>(maybeObject:?my_class):?my_class=
    { 
        return(maybeObject)
    }
    
    
    ObjectTest_ArchetypeInstantiation<native_callable>(passthroughVal:string):string=
    {
        p := pod_test_object{s:=passthroughVal}
        return(p.s)
    }

    
    ClassTest_ReturnClass<native_callable>(c:type):type=
    {
        return (c)
    }

    
    ClassTest_ReturnMyClass<native_callable>(c:type):type=
    {
        return (my_class)
    }
    
    
    ClassTest_Identity<native_callable>(c:subtype(script_unit_test_lib_vni)):subtype(script_unit_test_lib_vni)=
        return native_unit_test_lib_vni.pass_and_return_classof(c)
    ClassTest_Identity_Castable<native_callable>(c:castable_subtype(script_unit_test_lib_vni)):castable_subtype(script_unit_test_lib_vni)=
        return native_unit_test_lib_vni.pass_and_return_castable_classof(c)
    ClassTest_Identity_Castable_Concrete<native_callable>(c:castable_concrete_subtype(script_unit_test_lib_vni)):castable_concrete_subtype(script_unit_test_lib_vni)=
        return native_unit_test_lib_vni.pass_and_return_castable_concrete_classof(c)

    ClassTest_Swap1<native_callable>(param:subtype(script_unit_test_lib_vni), Obj:my_type_class_vni):subtype(script_unit_test_lib_vni)=
    {
        Temp := Obj.c
        set Obj.c = param
        return(native_unit_test_lib_vni.pass_and_return_classof(Temp))
    }
    
    
    ClassTest_Swap2<native_callable>(param:type, Obj:my_type_class_vni):type=
    {
        Temp := Obj.d
        set Obj.d = param
        return(Temp)
    }
    
    
    divide<native_callable>(lhs:int, rhs:int)<transacts><decides>:int =
        return(native_unit_test_lib_vni.divide[lhs, rhs])

    
    fail_if_negative<native_callable>(i:int)<transacts><decides>:void=
        native_unit_test_lib_vni.fail_if_negative[i]

    
    get_outer_or_fail<native_callable>(Object:?test_inheritance_object_vni)<transacts><decides>:test_inheritance_object_vni =
        return(native_unit_test_lib_vni.get_outer_or_fail[Object])


    TryGetArray<native>()<transacts><decides>:[]int


    TestTryGetArray<native_callable>()<decides>:void =
        TryGetArray[] = array{3, 5, 8}

    FailIfNegativeWithContext<native_callable>(X:int)<transacts><decides>:int =
        X >= 0
        X

    NativeDecidesWithContext<native>(X:int)<transacts><decides>:int

    NativeDecidesWithContextNoParams<native>()<transacts><decides>:int

    TestNativeDecidesWithContext<native_callable>(X:int)<transacts>:int =
        var Counter:int = 0
        if:
            set Counter += 10
            Result := NativeDecidesWithContext[X]
        then:
            Counter * 100 + Result
        else:
            Counter

    TestNativeDecidesWithContextNoParams<native_callable>()<transacts><decides>:int =
        NativeDecidesWithContextNoParams[]

    
    call_interface_func1<native_callable>(interfaceObject:test_interface_vni, x:int):int =
        return(interfaceObject.interfaceFunc1(x))

    
    native_call_interface_func1<native_callable>(interfaceObject:test_interface_vni, x:int):int =
        return native_unit_test_lib_vni.call_interface_func1(interfaceObject, x)

    
    call_interface_func2<native_callable>(interfaceObject:test_sub_interface_vni, x:float):float =
        return(interfaceObject.interfaceFunc2(x))

    
    native_call_interface_func2<native_callable>(interfaceObject:test_sub_interface_vni, x:float):float =
        return native_unit_test_lib_vni.call_interface_func2(interfaceObject, x)

    
    upcast_call_interface_func1<native_callable>(interfaceObject:test_sub_interface_vni, x:int)<transacts><decides>:int =
        return(native_unit_test_lib_vni.upcast_interface[interfaceObject].interfaceFunc1(x))

    
    upcast_native_call_interface_func1<native_callable>(interfaceObject:test_sub_interface_vni, x:int)<transacts><decides>:int =
        return native_unit_test_lib_vni.call_interface_func1(native_unit_test_lib_vni.upcast_interface[interfaceObject], x)
    
    
    ComprehensionTest<native_callable>():void=
        native_unit_test_lib_vni.set_int_array(for (item:native_unit_test_lib_vni.get_int_array()) { item * item })
        
    
    ObjectTest_ReturnInteger<native_callable>(Object:?test_inheritance_object_vni):int=
    { 
        return(if (validObject := Object?)
        { 
            TestInheritanceObject_vni.get_int_var(validObject) + 42
        } 
        else 
        { 
            -7 
        })
    }
    
    
    ObjectTest_NestedObject<native_callable>(Object:test_inheritance_object_vni):int=
    { 
        return(if (valid_object := test_inheritance_object_child_vni[Object])
        { 
            TestInheritanceObject_vni.get_int_var(valid_object) + 42
        } 
        else 
        { 
            if (nested_object := test_inheritance_object_vni[Object])
            { 
                TestInheritanceObject_vni.get_int_var(nested_object) + 4711
            } 
            else 
            {
                -7
            }
        })
    }

    
    TestNativeClassWithDefaults0<native_callable>()<transacts><decides>:void=
        o0 := native_class_with_defaults{}
        o0.a = 1 and o0.b = 1.0

    
    TestNativeClassWithDefaults1<native_callable>()<transacts><decides>:void=
        o1 := native_class_with_defaults{a:=2, b:=2.0}
        o1.a = 2 and o1.b = 2.0

    
    TestStruct<native_callable>(s:my_compound_struct):my_struct=
        return native_unit_test_lib_vni.test_struct(s)


    
    TestNativeInterface_CallClass<native_callable>(V:int):int=
        NativeInterfaceClass := native_interface_class{}
        return NativeInterfaceClass.Method(V)

    
    TestNativeInterface_CallInterface<native_callable>(V:int):int=
        NativeInterfaceClass := native_interface_class{}
        return TestNativeInterface_Call(NativeInterfaceClass, V)

    TestNativeInterface_Call(X:interface_interface, V:int):int=
        return X.Method(V)

    
    TestMapNativeCallable<native_callable>(M:[string]string):[string]string=
        native_unit_test_lib_vni.TestMapNative(M)

    # Coroutine that "sleeps" while GC runs (for GC testing)
    SleepDuringGCCallable<native_callable>()<suspends>:void=
        native_unit_test_lib_vni.SleepDuringGC()
