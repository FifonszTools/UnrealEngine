# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Classes with super types that are the bodies of functions with no parameters.

pst_base := class{}
pst_class() := class(pst_base){}
pst_interface := interface{}
pst_implements() := class(pst_interface){}
pst_parametric(t:type) := class{}
pst_instance() := class(pst_parametric(int)){}
pst_plain() := class{}
pst_call() := class(pst_plain()){}
pst_parametric_interface(t:type) := interface{}
pst_own_argument() := class(pst_parametric_interface(pst_own_argument())){}
pst_own_class_argument() := class(pst_parametric(pst_own_class_argument())){}
pst_abstract := class<abstract>{}
pst_of_abstract() := class(pst_abstract){}
PstOfAbstract:?pst_of_abstract() = false
pst_alias := pst_base
pst_alias_of_call := pst_plain()
pst_of_alias() := class(pst_alias){}
pst_of_alias_of_call() := class(pst_alias_of_call){}
pst_castable(t:castable_subtype(pst_base)) := class{}
PstCastable:?pst_castable(pst_class()) = false
PstCastableAlias:?pst_castable(pst_of_alias()) = false
pst_through_module_class() := class(pst_names_function){}
pst_names_function := class(pst_parametric_interface(pst_through_module_class())){}
pst_member_names() := class(pst_has_member){}
pst_has_member := class{PstMember:?pst_member_names() = false}
pst_interface_base() := interface(pst_interface){}
pst_data_base := class{PstX:int = 0}
pst_data() := class(pst_data_base){PstY:int = 0}
PstRead(A:pst_data()):int = A.PstX
pst_module_class := class(pst_plain()){}
pst_two_up() := class(pst_module_class){}
pst_unique_base := class<unique>{}
pst_unique() := class<unique>(pst_unique_base){}
PstKey(X:[pst_unique()]int):int = 0
pst_both() := class(pst_base, pst_interface){}
pst_interface_two := interface(pst_interface){}
pst_interfaces() := class(pst_interface, pst_interface_two){}
PstUpInterface(A:pst_interfaces()):pst_interface_two = A
PstUpClass(A:pst_both()):pst_base = A
PstUpCall(A:pst_two_up()):pst_plain() = A
pst_concrete_base := class<concrete>{}
pst_concrete() := class<concrete>(pst_concrete_base){PstZ:int = 0}
pst_concrete_subtype(t:concrete_subtype(pst_concrete_base)) := class{}
PstConcrete:?pst_concrete_subtype(pst_concrete()) = false
pst_abstract_method := class<abstract>{PstM():int}
pst_overrides() := class(pst_abstract_method){PstM<override>():int = 1}
pst_overrides_again() := class(pst_overrides()){PstM<override>():int = 2}
PstMake():pst_overrides() = pst_overrides_again(){}
pst_override_data_base := class{PstV:int = 0}
pst_override_data() := class(pst_override_data_base){PstV<override>:int = 1}
pst_marked_castable() := class<castable>(pst_base){}
PstMarkedCastable:?pst_castable(pst_marked_castable()) = false
pst_method_interface := interface{PstI():int}
pst_method() := class(pst_method_interface){PstI<override>():int = 0}
pst_method_sub() := class(pst_method()){}
PstUpMethod(A:pst_method_sub()):pst_method_interface = A
