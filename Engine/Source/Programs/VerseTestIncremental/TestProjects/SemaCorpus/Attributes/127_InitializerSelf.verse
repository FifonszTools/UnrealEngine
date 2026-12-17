# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# `InitializerSelf(t)` in the default of an instance data member: of a class and of an interface, as the value, in an archetype, in `option{..}` and in `array{..}`, of a `var`; with the class itself, a super class, a super interface and a `subtype(..)` value as the argument. It is in this package because the function is epic-internal. Every definition here is valid: `semacompare Attributes` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

is_grandchild := class:
    Owner:is_child

is_child := class<unique>:
    Owner:is_parent
    Child:is_grandchild = is_grandchild{Owner := InitializerSelf(is_child)}

is_parent := class<unique>:
    Me:is_parent = InitializerSelf(is_parent)
    Child:is_child = is_child{Owner := InitializerSelf(is_parent)}

is_sub_class := class(is_parent){}

is_super_class := class<unique>{}
is_derived_class := class<unique>(is_super_class):
    Me:is_super_class = InitializerSelf(is_super_class)

IsSuperClassType:subtype(is_super_class) = is_derived_class
is_subtype_holder := class<unique>(is_super_class):
    Me:is_super_class = InitializerSelf(IsSuperClassType)

is_interface_child := class:
    Owner:is_interface

is_interface := interface<unique>:
    Child:is_interface_child = is_interface_child{Owner := InitializerSelf(is_interface)}

is_implements := class(is_interface):
    Me:is_interface = InitializerSelf(is_interface)

is_forms := class:
    Maybe:?is_forms = option{InitializerSelf(is_forms)}
    var Variable:?is_forms = option{InitializerSelf(is_forms)}
    Several:[]is_forms = array{InitializerSelf(is_forms)}
