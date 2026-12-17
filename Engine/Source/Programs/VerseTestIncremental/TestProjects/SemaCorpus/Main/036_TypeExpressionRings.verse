# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# A type alias of a map whose key is a class or interface that names the alias in its own super type list, through an instance of a parametric class. The legacy compiler checks that the key is comparable after the types exist, so none of these is a ring. Every fact and identifier line `semacompare Main` lists of this file is expected to be `same`.

ter_p(t:type) := class<unique>{}
ter_i(t:type) := interface<unique>{}
ter_q(t:type) := class<unique>(ter_p(t)){}

# The key's super type is an instance of a parametric class over the map
ter_ring_c := class(ter_p(ter_ring_a)){}
ter_ring_a := [ter_ring_c]int

# The key is an interface with a super interface list
ter_iface_i := interface(ter_i(ter_iface_a)){}
ter_iface_a := [ter_iface_i]int

# The key is an instance of a parametric class, and the argument of one names the map
ter_inst_a := [ter_p(int)]int
ter_inst_c := class(ter_q(ter_inst_b)){}
ter_inst_b := [ter_q(ter_inst_c)]int

# A struct with a member typed by the alias of the map, in the ring through the key's super type
ter_struct_s := struct{ M:?ter_struct_a = false }
ter_struct_c := class(ter_p(ter_struct_s)){}
ter_struct_a := [ter_struct_c]int

# The key's super type is an alias: of a class, and of an instance of a parametric class
ter_alias_base := class<unique>{}
ter_alias_s := ter_alias_base
ter_alias_c := class(ter_alias_s){}
ter_alias_a := [ter_alias_c]int
ter_alias_t := ter_p(int)
ter_alias_d := class(ter_alias_t){}
ter_alias_m := [ter_alias_d][]ter_alias_o
ter_alias_o := ?ter_alias_d

# The key is nested in a tuple and in an option
ter_tuple_c := class(ter_p(ter_tuple_a)){}
ter_tuple_a := [tuple(ter_tuple_c, int)]int
ter_option_c := class(ter_p(ter_option_a)){}
ter_option_a := [?ter_option_c]int

# A key that is comparable by its own specifier, and by that of its super class
ter_key_u := class<unique>{}
ter_key_d := class(ter_key_u){}
ter_key_own := [ter_key_u]int
ter_key_inherited := [ter_key_d]int

# A use of each alias
TerRingUse:?ter_ring_a = false
TerIfaceUse:?ter_iface_a = false
TerInstUse:?ter_inst_a = false
TerInstUse2:?ter_inst_b = false
TerStructUse:?ter_struct_a = false
TerAliasUse:?ter_alias_a = false
TerAliasUse2:?ter_alias_m = false
TerTupleUse:?ter_tuple_a = false
TerOptionUse:?ter_option_a = false
TerKeyUse:?ter_key_own = false
TerKeyUse2:?ter_key_inherited = false
