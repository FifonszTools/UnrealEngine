# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Functions with no return type whose body names a class, a struct, an interface, a union or an enum, with and without a type variable, and classes whose members name such a function

# A body that is the name of a class: the function returns the type the class is as a value where the function is
# written, concrete and castable as the class is there
tfc_concrete := class<concrete>{ X:int = 1 }

tfc_of_concrete(t:type) := tfc_concrete

TfcTakesConcrete(T:concrete_subtype(tfc_concrete)):void = {}

TfcGivesConcrete():void = TfcTakesConcrete(tfc_of_concrete(float))

tfc_plain := class{}

tfc_of_plain(t:type) := tfc_plain

TfcTakesCastable(T:castable_subtype(tfc_plain)):void = {}

TfcGivesCastable():void = TfcTakesCastable(tfc_of_plain(float))

# Through an alias of the class
tfc_alias := tfc_plain

tfc_of_alias(t:type) := tfc_alias

TfcGivesAlias():void = TfcTakesCastable(tfc_of_alias(float))

# A struct and an interface
tfc_struct := struct{}

tfc_of_struct(t:type) := tfc_struct

tfc_interface := interface{}

tfc_of_interface(t:type) := tfc_interface

TfcTakesType(T:type):void = {}

TfcTakesInterface(T:subtype(tfc_interface)):void = {}

TfcGivesOthers():void =
    TfcTakesType(tfc_of_struct(float))
    TfcTakesInterface(tfc_of_interface(float))

# A class of a module, named through the module by a function written outside it and used inside it
tfc_inner := module:
    tfc_member<public> := class<concrete>{}

    TfcTakesMember<public>(T:concrete_subtype(tfc_member)):void = {}

    TfcGivesMember<public>():void = TfcTakesMember(tfc_of_member(float))

tfc_of_member(t:type) := tfc_inner.tfc_member

# A function with no type variable: its return type is what its body denotes
tfc_no_variable() := tfc_concrete

TfcGivesNoVariable():void = TfcTakesConcrete(tfc_no_variable())

tfc_array() := []int

TfcArray:tfc_array() = array{1}

TfcGetArray():tfc_array() = TfcArray

# A class with members whose types call a function whose body names the class, in both orders
tfc_option(t:type) := ?tfc_node

tfc_node := class{ Next:tfc_option(int) = false; F(X:tfc_option(int)):void = {} }

tfc_holder := class{ F(X:tfc_bounded(tfc_holder)):void = {} }

tfc_bounded(t:subtype(tfc_holder)) := ?t

# A class that is the whole body, whose super class has a member of the function
tfc_base := class<concrete>{ X:?tfc_of_derived(int) = false }

tfc_derived := class<concrete>(tfc_base){}

tfc_of_derived(t:type) := tfc_derived

TfcTakesBase(T:concrete_subtype(tfc_base)):void = {}

TfcGivesDerived():void = TfcTakesBase(tfc_of_derived(int))

# A union whose payload is a function of the union, and an enum
tfc_union := union{TfcInt:int, TfcMore:tfc_of_union()}

tfc_of_union() := ?tfc_union

tfc_enum := enum{TfcA, TfcB}

tfc_of_enum() := ?tfc_enum

TfcEnum:tfc_of_enum() = false

# A function with no parameter over the class of a function with no parameter, whose members name the first: the call in a
# member is of the one function, in the ring of the class's body or not
tfc_opt() := ?tfc_ring_node()

tfc_ring_node() := class{ Next:tfc_opt() = false; F(X:tfc_opt()):tfc_opt() = X }

TfcOpt:tfc_opt() = false

TfcTakesOpt(Y:tfc_opt()):tfc_opt() = Y

tfc_based := class{}

tfc_opt_based() := ?tfc_based_node()

tfc_based_node() := class(tfc_based){ Next:tfc_opt_based() = false }

# The class as the whole body, an interface, and the function of a class in the ring of another class
tfc_whole() := tfc_whole_node()

tfc_whole_node() := class{ Next:?tfc_whole() = false }

tfc_opt_interface() := ?tfc_ring_interface()

tfc_ring_interface() := interface{ F():tfc_opt_interface() }

tfc_opt_first() := ?tfc_first()

tfc_first() := class{ B:?tfc_second() = false }

tfc_second() := class{ A:tfc_opt_first() = false }
