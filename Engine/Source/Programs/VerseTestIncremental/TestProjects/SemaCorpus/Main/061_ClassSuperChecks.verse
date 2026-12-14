# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The checks of the super types a class or an interface writes, of the effects a class, struct or interface may have, and of a class against its super types: the constructor, `final`, `native` and the effects of each, and `allocates` of a unique class. Every definition here is valid, beside each rule of the checks: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# What the lists name: a class, interfaces, a parametric class and interface, aliases of them, and those of a module
csc_class := class{}
csc_iface := interface{}
csc_iface_two := interface{}
csc_param(t:type) := class{}
csc_param_iface(t:type) := interface{}
csc_alias_class := csc_class
csc_alias_iface := csc_iface
CscModule<public> := module:
    csc_inner_class<public> := class{}
    csc_inner_iface<public> := interface{}
    csc_inner_protected<public> := class<protected>{}
    csc_inner_internal<public> := class<internal>{}
    csc_inner_iface_internal<public> := interface<internal>{}
    csc_inner_scoped<public> := class<scoped{CscOther}>{}
    csc_inner_param<public>(t:type) := class<internal>{}
    # A constructor that is internal can be used in the module and in a module in it
    csc_inner_sub := class(csc_inner_internal, csc_inner_iface_internal){}
    CscInnerDeep := module:
        csc_deep_sub := class(csc_inner_internal, csc_inner_iface_internal){}
        csc_deep_iface := interface(csc_inner_iface_internal){}
        csc_deep_instance := class(csc_inner_param(int)){}
CscOther := module:
    # A scoped constructor can be used in the module it names
    csc_scoped_sub := class(CscModule.csc_inner_scoped){}

# One super class and any number of interfaces, in any order; an interface has interfaces
csc_one_class := class(csc_class){}
csc_class_ifaces := class(csc_class, csc_iface, csc_iface_two){}
csc_iface_first := class(csc_iface, csc_class, csc_iface_two){}
csc_only_ifaces := class(csc_iface, csc_iface_two){}
csc_iface_ifaces := interface(csc_iface, csc_iface_two){}
csc_through_alias := class(csc_alias_class, csc_alias_iface){}
csc_iface_through_alias := interface(csc_alias_iface){}
csc_instance := class(csc_param(int), csc_param_iface(int)){}
csc_iface_instance := interface(csc_param_iface(int)){}
csc_of_module := class(CscModule.csc_inner_class, CscModule.csc_inner_iface){}
csc_iface_of_module := interface(CscModule.csc_inner_iface){}
csc_of_digest := class(digest_class){}
csc_abstract_of_digest := class<abstract>(digest_class, digest_interface){}
csc_iface_of_digest := interface(digest_interface){}
csc_parametric(t:type) := class(csc_class, csc_iface){}
csc_parametric_instance(t:type) := class(csc_param(t), csc_param_iface(t)){}
csc_parametric_iface(t:type) := interface(csc_iface){}

# A struct has no super type
csc_plain_struct := struct{}
csc_param_struct(t:type) := struct{}

# An interface that is written once and inherited by more than one way
csc_diamond_left := interface(csc_iface){}
csc_diamond_right := interface(csc_iface){}
csc_diamond := class(csc_diamond_left, csc_diamond_right){}
csc_has_iface := class(csc_iface){}
csc_iface_again := class(csc_has_iface, csc_iface){}
# Two instances of one parametric interface are two interfaces
csc_two_instances := class(csc_param_iface(int), csc_param_iface(float)){}

# A final class over a class that is not final
csc_final := class<final>(csc_class){}
csc_final_instance := class<final>(csc_param(int)){}
csc_final_param(t:type) := class<final>(csc_class){}
csc_final_iface := class<final>(csc_iface){}
csc_final_of_digest := class<final>(digest_class){}

# A constructor that can be used from the class: protected from a subclass, internal in its module
csc_protected := class<protected>{}
csc_protected_sub := class(csc_protected){}
csc_protected_param(t:type) := class<protected>{}
csc_protected_instance := class(csc_protected_param(int)){}
csc_protected_of_module := class(CscModule.csc_inner_protected){}
csc_internal := class<internal>{}
csc_internal_iface := interface<internal>{}
csc_internal_sub := class(csc_internal, csc_internal_iface){}
csc_internal_iface_sub := interface(csc_internal_iface){}
csc_internal_alias := csc_internal
csc_internal_alias_sub := class(csc_internal_alias){}
CscInternalUser := module:
    csc_internal_user := class(csc_internal, csc_internal_iface){}

# The effects a class, a struct and an interface may have: no more than `transacts`
csc_computes := class<computes>{}
csc_transacts := class<transacts>{}
csc_reads := class<reads>{}
csc_writes := class<writes>{}
csc_allocates := class<allocates>{}
csc_reads_writes := class<reads><writes>{}
csc_iface_computes := interface<computes>{}
csc_iface_transacts := interface<transacts>{}
csc_iface_reads := interface<reads>{}
csc_struct_computes := struct<computes>{}
csc_struct_transacts := struct<transacts>{}
csc_struct_predicts := struct<predicts>{}
csc_param_computes(t:type) := class<computes>{}

# The effects of each super type are among those of the class
csc_computes_sub := class<computes>(csc_computes){}
csc_transacts_sub := class<transacts>(csc_computes){}
csc_reads_sub := class<reads>(csc_computes){}
csc_default_sub := class(csc_computes){}
csc_default_over_transacts := class(csc_transacts){}
csc_reads_writes_sub := class<reads><writes>(csc_reads){}
csc_iface_computes_sub := interface<computes>(csc_iface_computes){}
csc_iface_reads_sub := interface<reads>(csc_iface_computes, csc_iface_reads){}
csc_class_iface_computes := class<computes>(csc_computes, csc_iface_computes){}
csc_computes_instance := class<computes>(csc_param_computes(int)){}
csc_computes_param(t:type) := class<computes>(csc_computes){}
csc_transacts_over_digest := class<transacts>(digest_class){}
# An effect is read by its plain name: a qualified one is none, and the class has the default effects
csc_qualified_effect := class<(/Verse.org/Verse:)computes>(csc_class){}

# A unique class or interface whose effects have `allocates`, its own `unique` or an inherited one
csc_unique := class<unique>{}
csc_unique_allocates := class<unique><allocates>{}
csc_unique_transacts := class<unique><transacts>{}
csc_unique_reads_allocates := class<unique><reads><allocates>{}
csc_unique_iface := interface<unique>{}
csc_unique_iface_allocates := interface<unique><allocates>{}
csc_unique_by_class := class(csc_unique){}
csc_unique_by_iface := class(csc_unique_iface){}
csc_unique_by_iface_allocates := class<allocates>(csc_unique_iface_allocates){}
csc_unique_iface_sub := interface(csc_unique_iface){}
csc_unique_param(t:type) := class<unique>{}
csc_unique_by_instance := class(csc_unique_param(int)){}
