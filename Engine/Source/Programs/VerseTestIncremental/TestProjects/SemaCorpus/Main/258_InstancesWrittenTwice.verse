# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# An instance of a parametric interface that a class inherits more than once: written twice, through an alias, through a base, through two interfaces

# An instance and an alias of the same instance in the list
rit_h3 := module:
    rit_i(t:type) := interface{}
    rit_al := rit_i(int)
    rit_c := class(rit_i(int), rit_al){}

# Two aliases of the same instance in the list
rit_h4 := module:
    rit_i(t:type) := interface{}
    rit_a1 := rit_i(int)
    rit_a2 := rit_i(int)
    rit_c := class(rit_a1, rit_a2){}

# An interface over the instance and the instance, in the list of an interface
rit_h6 := module:
    rit_i(t:type) := interface{}
    rit_j := interface(rit_i(int), rit_i(int)){}

# The instance of a parametric interface over the parameter, twice, in a parametric class
rit_h7 := module:
    rit_i(t:type) := interface{}
    rit_p(t:type) := class(rit_i(t), rit_i(t)){}
    rit_U():rit_p(int) = rit_p(int){}

# A class base through an alias of an instance and the instance as an interface
rit_h9 := module:
    rit_i(t:type) := interface{}
    rit_b := class(rit_i(int)){}
    rit_al := rit_b
    rit_c := class(rit_al, rit_i(int)){}
    rit_G(rit_X:rit_i(int)):void = {}
    rit_U():void = rit_G(rit_c{})

# One instance named twice, no member
rit_t2 := module:
    rit_c := class(rit_i(int), rit_i(int)){}
    rit_i(t:type) := interface{}

# One instance of an interface inherited twice, once through an alias
rit_i5 := module:
    rit_c := class(rit_i(int), rit_al){}
    rit_al := rit_i(int)
    rit_i(t:type) := interface{}

# Other order
rit_i5o := module:
    rit_i(t:type) := interface{}
    rit_al := rit_i(int)
    rit_c := class(rit_i(int), rit_al){}

# An instance with data that has no default, the class used in an archetype
rit_n1 := module:
    rit_i(t:type) := interface{rit_V:t}
    rit_c := class(rit_i(int)){}
    rit_U():rit_c = rit_c{rit_V := 1}

# Through a base
rit_n2 := module:
    rit_i(t:type) := interface{rit_V:t}
    rit_b := class(rit_i(int)){}
    rit_c := class(rit_b){}
    rit_U():rit_c = rit_c{rit_V := 1}

# Through a base and again in the list
rit_n3 := module:
    rit_i(t:type) := interface{rit_V:t}
    rit_b := class(rit_i(int)){}
    rit_c := class(rit_b, rit_i(int)){}
    rit_U():rit_c = rit_c{rit_V := 1}

# Through two interfaces that inherit the same instance
rit_n6 := module:
    rit_i(t:type) := interface{rit_V:t}
    rit_j := interface(rit_i(int)){}
    rit_k := interface(rit_i(int)){}
    rit_c := class(rit_j, rit_k){}
    rit_U():rit_c = rit_c{rit_V := 1}

# The same instance twice in the list
rit_n8 := module:
    rit_i(t:type) := interface{rit_V:t}
    rit_c := class(rit_i(int), rit_i(int)){}
    rit_U():rit_c = rit_c{rit_V := 1}

# The same, the data has a default in the interface
rit_m3 := module:
    rit_i(t:type) := interface{rit_V:?t = false}
    rit_b := class(rit_i(int)){}
    rit_c := class(rit_b, rit_i(int)){}
    rit_U():?int = rit_c{}.rit_V

# The same, the class overrides the data
rit_m4 := module:
    rit_i(t:type) := interface{rit_V:?t = false}
    rit_b := class(rit_i(int)){}
    rit_c := class(rit_b, rit_i(int)){rit_V<override>:?int = false}
    rit_U():?int = rit_c{}.rit_V

# The base overrides, the class overrides again
rit_m5 := module:
    rit_i(t:type) := interface{rit_V:?t = false}
    rit_b := class(rit_i(int)){rit_V<override>:?int = false}
    rit_c := class(rit_b, rit_i(int)){rit_V<override>:?int = false}

# Data with no default, not given: the archetype of the class
rit_m7 := module:
    rit_i(t:type) := interface{rit_V:t}
    rit_b := class(rit_i(int)){}
    rit_c := class(rit_b, rit_i(int)){}
    rit_U():rit_c = rit_c{rit_V := 1}

# Through two interfaces that inherit the same instance
rit_m8 := module:
    rit_i(t:type) := interface{rit_V:?t = false}
    rit_j := interface(rit_i(int)){}
    rit_k := interface(rit_i(int)){}
    rit_c := class(rit_j, rit_k){}
    rit_U():?int = rit_c{}.rit_V

# The same with an override in the class
rit_m9 := module:
    rit_i(t:type) := interface{rit_V:?t = false}
    rit_j := interface(rit_i(int)){}
    rit_k := interface(rit_i(int)){}
    rit_c := class(rit_j, rit_k){rit_V<override>:?int = false}
    rit_U():?int = rit_c{}.rit_V

# A method of the same instance through two interfaces, one override
rit_m11 := module:
    rit_i(t:type) := interface{rit_M():t}
    rit_j := interface(rit_i(int)){}
    rit_k := interface(rit_i(int)){}
    rit_c := class(rit_j, rit_k){rit_M<override>():int = 1}
    rit_G(rit_X:rit_k):int = rit_X.rit_M()
    rit_U():int = rit_G(rit_c{})

# A method of the same instance through the base and the class list, no override in the class
rit_m12 := module:
    rit_i(t:type) := interface{rit_M():t}
    rit_b := class(rit_i(int)){rit_M<override>():int = 1}
    rit_c := class(rit_b, rit_i(int)){}
    rit_U():int = rit_c{}.rit_M()

# The instance over the class itself through the base and the class list
rit_m14 := module:
    rit_i(t:type) := interface{rit_V:?t = false}
    rit_b := class(rit_i(rit_b)){}
    rit_c := class(rit_b, rit_i(rit_b)){}
    rit_U():?rit_b = rit_c{}.rit_V

# One interface that inherits the instance, reached through two interfaces, in a body
rit_g7 := module:
    rit_i(t:type) := interface{rit_V:t}
    rit_j := interface(rit_i(int)){}
    rit_k := interface(rit_j){}
    rit_l := interface(rit_j){}
    rit_c := class(rit_k, rit_l){rit_V<override>:int = 1}
    rit_F(rit_T:concrete_subtype(any)):void = {}
    rit_U():void = rit_F(rit_c)

# The instance once, in a body
rit_g8 := module:
    rit_i(t:type) := interface{rit_V:t}
    rit_c := class(rit_i(int)){rit_V<override>:int = 1}
    rit_F(rit_T:concrete_subtype(any)):void = {}
    rit_U():void = rit_F(rit_c)

# The instance with a default, inherited twice, in a body
rit_g10 := module:
    rit_i(t:type) := interface{rit_V:?t = false}
    rit_b := class<abstract>(rit_i(int)){}
    rit_c := class(rit_b, rit_i(int)){}
    rit_F(rit_T:concrete_subtype(any)):void = {}
    rit_U():void = rit_F(rit_c)
