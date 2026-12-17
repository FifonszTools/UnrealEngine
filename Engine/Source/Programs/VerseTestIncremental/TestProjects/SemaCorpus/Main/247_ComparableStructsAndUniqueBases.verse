# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Structs and classes as the argument of a parameter bounded by comparable: comparable by members, by a unique base, in each order where the struct is written before its use

# A comparable bound over a struct of ints, the struct first
rsc_a1 := module:
    rsc_s := struct{rsc_A:int = 0}
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_s) = false

# A comparable bound over a struct with a member of a unique class written after it
rsc_a3 := module:
    rsc_s := struct{rsc_A:?rsc_c = false}
    rsc_c := class<unique>{}
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_s) = false

# A class that is unique by its interface, as a map key
rsc_a7 := module:
    rsc_i := interface<unique>{}
    rsc_c := class(rsc_i){}
    rsc_X:[rsc_c]int = map{}

# The other order
rsc_a7o := module:
    rsc_X:[rsc_c]int = map{}
    rsc_c := class(rsc_i){}
    rsc_i := interface<unique>{}

# A class with a member that is a map keyed by its derived class, the derived class unique by an interface
rsc_a8 := module:
    rsc_i := interface<unique>{}
    rsc_c := class{rsc_M:[rsc_d]int = map{}}
    rsc_d := class(rsc_c, rsc_i){}

# The other order
rsc_a8o := module:
    rsc_d := class(rsc_c, rsc_i){}
    rsc_c := class{rsc_M:[rsc_d]int = map{}}
    rsc_i := interface<unique>{}

# A comparable bound over a struct, in the struct's own member through a second struct
rsc_a9 := module:
    rsc_p(t:subtype(comparable)) := class<unique>{}
    rsc_s1 := struct{rsc_A:int = 0}
    rsc_s2 := struct{rsc_B:?rsc_p(rsc_s1) = false, rsc_C:rsc_s1 = rsc_s1{}}

# A comparable bound over a struct that has a member of float
rsc_a10 := module:
    rsc_s := struct{rsc_A:float = 0.0}
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_s) = false

# A comparable bound over a parametric struct instance
rsc_a11 := module:
    rsc_s(t:type) := struct{rsc_A:?t = false}
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_s(int)) = false

# A comparable bound over a class that is unique by an interface, the use first
rsc_e1 := module:
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_c) = false
    rsc_c := class(rsc_i){}
    rsc_i := interface<unique>{}

# The class first
rsc_e1o := module:
    rsc_i := interface<unique>{}
    rsc_c := class(rsc_i){}
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_c) = false

# The struct first
rsc_e2o := module:
    rsc_s := struct{rsc_A:int = 0}
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(?rsc_s) = false

# The struct first
rsc_e3o := module:
    rsc_s := struct{rsc_A:int = 0}
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(tuple(rsc_s, int)) = false

# The struct first
rsc_e4o := module:
    rsc_s := struct{rsc_A:int = 0}
    rsc_al := rsc_s
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_al) = false

# A comparable bound over an enum, the use first
rsc_e5 := module:
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_e) = false
    rsc_e := enum{rsc_A, rsc_B}

# The struct first
rsc_e7o := module:
    rsc_s := struct{rsc_A:int = 0}
    rsc_q(t:subtype(comparable)) := ?t
    rsc_X:rsc_q(rsc_s) = false

# The struct first
rsc_e8o := module:
    rsc_s := struct{rsc_A:int = 0}
    rsc_p(t:subtype(comparable)) := class{}
    rsc_F(rsc_X:rsc_p(rsc_s)):void = {}

# The module first
rsc_e11o := module:
    rsc_M := module{rsc_s<public> := struct{rsc_A:int = 0}}
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_M.rsc_s) = false

# A struct with a member of a struct written after it, as the argument of a comparable bound written last
rsc_e12 := module:
    rsc_s := struct{rsc_A:rsc_s2 = rsc_s2{}}
    rsc_s2 := struct{rsc_B:int = 0}
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_s) = false

# A comparable bound over a class that is unique by its base class, the use first
rsc_u1 := module:
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_c) = false
    rsc_c := class(rsc_b){}
    rsc_b := class<unique>{}

# The base first
rsc_u1o := module:
    rsc_b := class<unique>{}
    rsc_c := class(rsc_b){}
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_c) = false

# The class, the use, the base
rsc_u1m := module:
    rsc_c := class(rsc_b){}
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_c) = false
    rsc_b := class<unique>{}

# A comparable bound over a class whose base is an instance of a unique parametric class, the use first
rsc_u2 := module:
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_c) = false
    rsc_c := class(rsc_q(int)){}
    rsc_q(t:type) := class<unique>{}

# The bases first
rsc_u2o := module:
    rsc_q(t:type) := class<unique>{}
    rsc_c := class(rsc_q(int)){}
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_c) = false

# A comparable bound over an instance of a unique parametric class written after the use
rsc_u3 := module:
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_q(int)) = false
    rsc_q(t:type) := class<unique>{}

# The parametric class first
rsc_u3o := module:
    rsc_q(t:type) := class<unique>{}
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_q(int)) = false

# A comparable bound over an instance of a parametric struct written after the use
rsc_u4 := module:
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_ps(int)) = false
    rsc_ps(t:type) := struct{rsc_A:t}

# The parametric struct first
rsc_u4o := module:
    rsc_ps(t:type) := struct{rsc_A:t}
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_ps(int)) = false

# The structs first
rsc_u5o := module:
    rsc_s := struct{rsc_B:int = 0}
    rsc_ps(t:type) := struct{rsc_A:t}
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_ps(rsc_s)) = false

# The struct first
rsc_u6o := module:
    rsc_s := struct{rsc_A:int = 0}
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p([]rsc_s) = false

# The struct first
rsc_u7o := module:
    rsc_s := struct{rsc_A:int = 0}
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p([int]rsc_s) = false

# A comparable bound over a struct with a member of a class that is unique by its base, the base last
rsc_u8 := module:
    rsc_s := struct{rsc_A:?rsc_c = false}
    rsc_c := class(rsc_b){}
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_s) = false
    rsc_b := class<unique>{}

# The base first
rsc_u8o := module:
    rsc_b := class<unique>{}
    rsc_c := class(rsc_b){}
    rsc_s := struct{rsc_A:?rsc_c = false}
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_s) = false

# A struct with a member that is an instance over itself where the parameter is comparable, and a use of the struct after it
rsc_u9 := module:
    rsc_p(t:subtype(comparable)) := class<unique>{}
    rsc_s := struct{rsc_A:?rsc_p(int) = false, rsc_B:int = 0}
    rsc_X:?rsc_p(rsc_s) = false

# A comparable bound over a class that is unique by an interface it gets through its base, the use first
rsc_u10 := module:
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_c) = false
    rsc_c := class(rsc_b){}
    rsc_b := class(rsc_i){}
    rsc_i := interface<unique>{}

# The interface first
rsc_u10o := module:
    rsc_i := interface<unique>{}
    rsc_b := class(rsc_i){}
    rsc_c := class(rsc_b){}
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(rsc_c) = false

# A comparable bound over a tuple of a class that is unique by its base and a struct of it
rsc_u12 := module:
    rsc_p(t:subtype(comparable)) := class{}
    rsc_X:?rsc_p(tuple(rsc_c, int)) = false
    rsc_c := class(rsc_b){}
    rsc_b := class<unique>{}
