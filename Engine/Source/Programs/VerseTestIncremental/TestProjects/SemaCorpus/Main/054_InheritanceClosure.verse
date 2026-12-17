# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# What a class or an interface inherits through its super class and super interfaces, each class once, and what reads it: whether a class is a subtype of another, `unique`, a `protected` member, the functions a class must implement, two classes that have one name. No class here inherits from itself: `semacompare Main` lists no glitch of this file, and every fact and identifier line it lists of it is expected to be `same`.

# A chain: a class is a subtype of each class it inherits from
ic_a := class{A:int = 0}
ic_b := class(ic_a){B:int = 0}
ic_c := class(ic_b){C:int = 0}
IcC:?ic_c = false
IcB:?ic_b = IcC
IcA:?ic_a = IcC

# A diamond of interfaces, and a class that has an interface both itself and by its super class
ic_top := interface{T():void}
ic_left := interface(ic_top){L():void}
ic_right := interface(ic_top){R():void}
ic_both := class(ic_left, ic_right){T<override>():void = {}, L<override>():void = {}, R<override>():void = {}}
ic_more := class(ic_both, ic_top){}
IcMore:?ic_more = false
IcTop:?ic_top = IcMore
IcRight:?ic_right = IcMore

# `unique` by a super class, by an interface, and by the interface of a super class
ic_u := class<unique>{}
ic_u_leaf := class(ic_u){}
ic_ui := interface<unique>{}
ic_ui_impl := class(ic_ui){}
ic_ui_leaf := class(ic_ui_impl){}
ic_not_u := class(ic_a){}

# A `protected` member is accessible in a class that inherits its class
ic_p := class{P<protected>:int = 0}
ic_p_mid := class(ic_p){}
ic_p_leaf := class(ic_p_mid){Q():int = P}

# A class that is not abstract implements the functions of each class and interface it inherits
ic_abs := class<abstract>(ic_left){F():void}
ic_abs_mid := class<abstract>(ic_abs){L<override>():void = {}}
ic_impl := class(ic_abs_mid, ic_right){F<override>():void = {}, T<override>():void = {}, R<override>():void = {}}

# A class with its own type in a member and in the argument of a super type inherits nothing of itself
ic_node := class{Next:?ic_node = false}
ic_base(t:type) := class{V:?t = false}
ic_self_arg := class(ic_base(ic_self_arg)){}

# Through instances of a parametric class
ic_mid(t:type) := class(ic_base(t)){}
ic_leaf := class(ic_mid(int)){W:int = 0}
ic_leaf2 := class(ic_mid(ic_leaf)){}
IcLeaf:?ic_leaf = false
IcMid:?ic_mid(int) = IcLeaf
IcBase:?ic_base(int) = IcLeaf

# Across modules
ic_m := module{a<public> := class(ic_n.b){}}
ic_n := module{b<public> := class{X:?ic_m.a = false}}
IcMA:?ic_m.a = false
IcNB:?ic_n.b = IcMA

# Two classes neither of which inherits from the other may have one name; one that inherits both has both
ic_x := class{N:int = 0}
ic_y := class{N:float = 0.0}
ic_z := class(ic_a){N:int = 0}
