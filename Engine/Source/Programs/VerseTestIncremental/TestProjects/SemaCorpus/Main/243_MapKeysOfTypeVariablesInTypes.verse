# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Maps keyed by a type variable in parametric types, type functions, function types and overrides, the bound making the key comparable.

# A map keyed by a where variable bounded by an instance of a unique interface over itself
rmv_w3 := module:
    rmv_i(t:type) := interface<unique>{}
    rmv_F(rmv_X:[t]int where t:subtype(rmv_i(t))):void = {}

# The interface last
rmv_w3o := module:
    rmv_F(rmv_X:[t]int where t:subtype(rmv_i(t))):void = {}
    rmv_i(t:type) := interface<unique>{}

# A parametric class whose parameter is comparable, with a map keyed by it
rmv_w4 := module:
    rmv_p(t:subtype(comparable)) := class{rmv_X:[t]int = map{}}
    rmv_Y:?rmv_p(int) = false

# The use first
rmv_w4o := module:
    rmv_Y:?rmv_p(int) = false
    rmv_p(t:subtype(comparable)) := class{rmv_X:[t]int = map{}}

# A function with an explicit comparable type parameter and a map keyed by it
rmv_w5 := module:
    rmv_F(t:subtype(comparable), rmv_X:[t]int):void = {}

# The class's parameter comparable
rmv_w6c := module:
    rmv_p(t:subtype(comparable)) := class{rmv_M(rmv_X:[tuple(t, u)]int where u:subtype(comparable)):void = {}}

# The variable comparable
rmv_w7c := module:
    rmv_X:?type{rmv__(:[t]int where t:subtype(comparable)):void} = false

# The parameter comparable
rmv_w8c := module:
    rmv_mk(t:subtype(comparable)) := [t]int
    rmv_X:rmv_mk(int) = map{}

# The use first
rmv_w8o := module:
    rmv_X:rmv_mk(int) = map{}
    rmv_mk(t:subtype(comparable)) := [t]int

# An override whose signature has a map keyed by a where variable
rmv_w9 := module:
    rmv_c := class{rmv_M(rmv_X:[t]int where t:subtype(comparable)):void = {}}
    rmv_d := class(rmv_c){rmv_M<override>(rmv_X:[t]int where t:subtype(comparable)):void = {}}

# The derived class first
rmv_w9o := module:
    rmv_d := class(rmv_c){rmv_M<override>(rmv_X:[t]int where t:subtype(comparable)):void = {}}
    rmv_c := class{rmv_M(rmv_X:[t]int where t:subtype(comparable)):void = {}}

# A parameter bounded by an instance of a unique class, and a map keyed by it
rmv_w10 := module:
    rmv_q(t:type) := class<unique>{}
    rmv_p(t:subtype(rmv_q(int))) := class{rmv_X:[t]int = map{}}

# The other order
rmv_w10o := module:
    rmv_p(t:subtype(rmv_q(int))) := class{rmv_X:[t]int = map{}}
    rmv_q(t:type) := class<unique>{}

# A map keyed by a where variable bounded by a class that is unique through its base, the base last
rmv_w11 := module:
    rmv_F(rmv_X:[t]int where t:subtype(rmv_d)):void = {}
    rmv_d := class(rmv_c){}
    rmv_c := class<unique>{}

# A map keyed by a where variable bounded by a struct
rmv_w12 := module:
    rmv_s := struct{rmv_A:int = 0}
    rmv_F(rmv_X:[t]int where t:subtype(rmv_s)):void = {}

# A map keyed by a where variable bounded by an enum
rmv_w14 := module:
    rmv_e := enum{rmv_A, rmv_B}
    rmv_F(rmv_X:[t]int where t:subtype(rmv_e)):void = {}

# A map keyed by a where variable bounded by a class that holds a map keyed by the class
rmv_w15 := module:
    rmv_c := class<unique>{rmv_M:[rmv_c]int = map{}, rmv_G(rmv_X:[t]int where t:subtype(rmv_c)):void = {}}

# A map keyed by a where variable bounded by a derived class that is unique, in a method of the base
rmv_w17 := module:
    rmv_c := class{rmv_G(rmv_X:[t]int where t:subtype(rmv_d)):void = {}}
    rmv_d := class<unique>(rmv_c){}

# A parametric class with a var map keyed by its parameter
rmv_t9 := module:
    rmv_p(t:subtype(comparable)) := class{var rmv_X:[t]int = map{}}
