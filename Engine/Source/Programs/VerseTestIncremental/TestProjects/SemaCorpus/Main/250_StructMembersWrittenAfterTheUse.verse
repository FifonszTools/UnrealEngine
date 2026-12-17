# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# A struct as the argument of a parameter bounded by comparable, what its members are made of written after the use

# A comparable bound over a struct with a member of an alias written last
rsm_t1 := module:
    rsm_s := struct{rsm_A:rsm_al = 0}
    rsm_p(t:subtype(comparable)) := class{}
    rsm_X:?rsm_p(rsm_s) = false
    rsm_al := int

# The alias first
rsm_t1o := module:
    rsm_al := int
    rsm_s := struct{rsm_A:rsm_al = 0}
    rsm_p(t:subtype(comparable)) := class{}
    rsm_X:?rsm_p(rsm_s) = false

# A comparable bound over a struct with a member typed by a type function written last
rsm_t2 := module:
    rsm_s := struct{rsm_A:rsm_mk(int) = false}
    rsm_p(t:subtype(comparable)) := class{}
    rsm_X:?rsm_p(rsm_s) = false
    rsm_mk(t:type) := ?t

# The type function first
rsm_t2o := module:
    rsm_mk(t:type) := ?t
    rsm_s := struct{rsm_A:rsm_mk(int) = false}
    rsm_p(t:subtype(comparable)) := class{}
    rsm_X:?rsm_p(rsm_s) = false

# A comparable bound over a struct with a member of an instance of a parametric struct written last
rsm_t3 := module:
    rsm_s := struct{rsm_A:?rsm_ps(int) = false}
    rsm_p(t:subtype(comparable)) := class{}
    rsm_X:?rsm_p(rsm_s) = false
    rsm_ps(t:type) := struct{rsm_B:t}

# The parametric struct first
rsm_t3o := module:
    rsm_ps(t:type) := struct{rsm_B:t}
    rsm_s := struct{rsm_A:?rsm_ps(int) = false}
    rsm_p(t:subtype(comparable)) := class{}
    rsm_X:?rsm_p(rsm_s) = false

# A comparable bound over a struct with a member of an enum written last
rsm_t4 := module:
    rsm_s := struct{rsm_A:rsm_e = rsm_e.rsm_One}
    rsm_p(t:subtype(comparable)) := class{}
    rsm_X:?rsm_p(rsm_s) = false
    rsm_e := enum{rsm_One, rsm_Two}

# A comparable bound over a struct with a member of a class that is unique by an interface written last
rsm_t5 := module:
    rsm_s := struct{rsm_A:?rsm_c = false}
    rsm_p(t:subtype(comparable)) := class{}
    rsm_X:?rsm_p(rsm_s) = false
    rsm_c := class(rsm_i){}
    rsm_i := interface<unique>{}

# A comparable bound over a struct with a member that is an instance of a unique parametric class over the struct
rsm_t6 := module:
    rsm_q(t:type) := class<unique>{}
    rsm_s := struct{rsm_A:?rsm_q(rsm_s) = false}
    rsm_p(t:subtype(comparable)) := class{}
    rsm_X:?rsm_p(rsm_s) = false

# A comparable bound over a struct in a member of a parametric class written first, the instance after the struct
rsm_t9 := module:
    rsm_p(t:subtype(comparable)) := class{}
    rsm_g(u:type) := class{rsm_X:?rsm_p(rsm_s) = false}
    rsm_s := struct{rsm_A:int = 0}
    rsm_Y:?rsm_g(int) = false

# The struct first
rsm_t9o := module:
    rsm_s := struct{rsm_A:int = 0}
    rsm_p(t:subtype(comparable)) := class{}
    rsm_g(u:type) := class{rsm_X:?rsm_p(rsm_s) = false}
    rsm_Y:?rsm_g(int) = false

# The struct first
rsm_t10o := module:
    rsm_s := struct{rsm_A:int = 0}
    rsm_p(t:subtype(comparable)) := class{}
    rsm_g(u:subtype(comparable)) := class{rsm_X:?rsm_p(u) = false}
    rsm_Y:?rsm_g(rsm_s) = false
