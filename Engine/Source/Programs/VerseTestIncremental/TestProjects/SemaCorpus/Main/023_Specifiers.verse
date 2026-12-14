# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The specifiers of definitions: the class each attribute is, and what the specifiers of a class, a struct, an interface and an enumeration say of it. Every fact and identifier line `semacompare Main` lists of this file is expected to be `same`.

# Each property with the specifier written by its plain name
sp_plain := class{}
sp_abstract := class<abstract>{}
sp_unique := class<unique>{}
sp_final := class<final>{}
sp_concrete := class<concrete>{}
sp_castable := class<castable>{}
sp_persistable := class<final><persistable>{}
sp_computes := class<computes>{}
sp_transacts := class<transacts>{}
sp_many := class<abstract><unique><transacts>{}

sp_struct := struct{}
sp_struct_concrete := struct<concrete>{}
sp_struct_persistable := struct<persistable>{}
sp_struct_computes := struct<computes>{}

sp_interface := interface{}
sp_interface_unique := interface<unique>{}
sp_interface_castable := interface<castable>{}

# The class of a parametric type is never castable
sp_param(t:type) := class<concrete>{V:int = 0}

# A specifier named with a qualifier counts for every property but the constructor's effects, which are the default
sp_q_unique := class<(/Verse.org/Verse:)unique>{}
sp_q_concrete := class<(/Verse.org/Verse:)concrete>{}
sp_q_castable := class<(/Verse.org/Verse:)castable>{}
sp_q_persistable := class<final><(/Verse.org/Verse:)persistable>{}
sp_q_abstract := class<(/Verse.org/Verse:)abstract>{}
sp_q_final := class<(/Verse.org/Verse:)final>{}
sp_q_computes := class<(/Verse.org/Verse:)computes>{}
sp_q_internal := class<(/Verse.org/Verse:)internal>{}
sp_q_open := enum<(/Verse.org/Verse:)open>{A, B}

# The constructor's access level: the access attributes of the macro. That of the class is another.
sp_ca_public := class<public>{}
sp_ca_internal := class<internal>{}
sp_ca_protected := class<protected>{}
sp_ca_scoped := class<scoped{/incremental.test/SemaCorpus/Main}>{}
sp_ca_both<public> := class<internal>{}
sp_ca_struct := struct<internal>{}
sp_ca_interface := interface<internal>{}
sp_ca_mixed := class<internal><abstract><computes>{}
sp_ca_derived := class(sp_ca_protected){}

# `unique` is inherited from the super class and the super interfaces, and `castable` is of every class and interface
sp_unique_child := class(sp_unique){}
sp_unique_impl := class(sp_interface_unique){}
sp_unique_far := class(sp_unique_child){}
sp_not_unique := class(sp_plain){}
sp_castable_child := class(sp_castable){}

# Concrete: every data member of the class and of what it inherits has a value, with no member of the same name below
sp_all_set := class{A:int = 1, B:float = 2.0}
sp_one_unset := class{A:int = 1, B:float}
sp_abstract_set := class<abstract>{A:int = 1}
sp_marked := class<concrete>{A:int = 1}
sp_struct_set := struct{A:int = 1}
sp_struct_unset := struct{A:int}
sp_base_unset := class{A:int}
sp_derived_adds := class(sp_base_unset){B:int = 1}
sp_base_set := class{A:int = 1}
sp_derived_set := class(sp_base_set){B:int = 2}
sp_marked_child := class(sp_marked){B:int = 2}
sp_method := class{F():int = 1}
sp_abstract_method := class<abstract>{F():int}
sp_interface_unset := interface{A:int}
sp_interface_set := interface{A:int = 1}
sp_impl_unset := class(sp_interface_unset){}
sp_impl_set := class(sp_interface_set){}

# An enumeration is closed unless it says `open`
sp_enum := enum{A, B}
sp_enum_open := enum<open>{A, B}
sp_enum_closed := enum<closed>{A, B}
sp_enum_persistable := enum<persistable>{A, B}
sp_enum_public<public> := enum<open>{A, B}

# The attributes of a definition and of a member: `final`, and those of `var`. A member's are looked up from the scope the class is in.
SpData<public>:int = 1
SpFunction<internal>():int = 1
sp_members := class:
    F<final>():int = 1
    G<final>:int = 2
    var<private> I<public>:int = 4
    var<protected> J:int = 5
    K<protected>():int = 6
    L<private>:int = 7
