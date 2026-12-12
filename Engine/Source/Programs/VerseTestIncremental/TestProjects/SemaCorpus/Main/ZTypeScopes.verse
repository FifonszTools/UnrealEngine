# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The scopes of classes and enumerations: the super types of a class and of an interface, each looked up from the scope the class is written in, and an enumeration with enumerators as a type. Every fact and identifier line `semacompare Main` lists of this file is expected to be `same`.

# Super types: classes and interfaces in any order, one defined later in the file, a type alias of a class, interfaces of an interface. A struct has none.
scope_base := class{}
scope_interface_one := interface{}
scope_interface_two := interface{}
scope_any_order := class(scope_interface_one, scope_base, scope_interface_two){}
scope_defined_later := class(scope_later){}
scope_later := class(scope_base){}
scope_base_alias := scope_base
scope_of_alias := class(scope_base_alias){}
scope_interface_of_interfaces := interface(scope_interface_one, scope_interface_two){}
scope_struct := struct{}

# A class with members and super types: the members are of the class's scope, the super types of the scope around it
scope_with_members := class(scope_base, scope_interface_one):
    Data:int = 0
    Method():int = 1

# An instance of a parametric class and of a parametric interface as super types: of a type, of a type variable of the class's own function, of a type made of one
scope_parametric(t:type) := class{}
scope_parametric_interface(u:type) := interface{}
scope_of_instance := class(scope_parametric(int)){}
scope_of_two_instances := class(scope_parametric_interface(int), scope_parametric_interface(float)){}
scope_of_variable(v:type) := class(scope_parametric(v), scope_parametric_interface(v)){}
scope_of_array(w:type, k:type) := class(scope_of_variable([]w)){}
scope_of_bounded(b:subtype(scope_base)) := class(scope_parametric(b)){}

# A function type as the argument of an instance in a super type, which names a class and a type variable of the class's function
scope_of_function_type := class(scope_parametric(type{_(:scope_base):int})){}
scope_of_function_type_variable(f:type) := class(scope_parametric(type{_(:f):scope_base}), scope_parametric_interface(type{_(:int):f})){}

# A type alias in a super type that names an instance whose argument is the class. The class is written first: with the alias first the legacy compiler makes an error of it.
scope_ring_class := class(scope_ring_alias){}
scope_ring_alias := scope_parametric(scope_ring_class)

# Super types with a qualifier and on the right of a dot: the qualifier filters what the walk from the scope around the class finds
ScopeModule := module:
    scope_module_class := class{}
    scope_module_interface := interface{}
    scope_qualified := class((ScopeModule:)scope_module_class, (ScopeModule:)scope_module_interface){}
    ScopeInner := module:
        scope_dotted := class(ScopeModule.scope_module_class, ScopeModule.scope_module_interface){}
        scope_from_around := class(scope_module_class, scope_interface_one){}

# Enumerations with an enumerator of one name, and each as a type
scope_enum := enum{ScopeFirst, ScopeSecond}
scope_enum_other := enum{ScopeFirst, ScopeThird}
ScopeEnumData:scope_enum = scope_enum.ScopeFirst
ScopeEnumOtherData:?scope_enum_other = false
ScopeEnumFunction(P:scope_enum, Q:[]scope_enum_other):scope_enum = P
