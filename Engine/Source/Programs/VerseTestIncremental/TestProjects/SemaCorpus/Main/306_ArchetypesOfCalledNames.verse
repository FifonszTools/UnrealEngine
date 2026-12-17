# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Archetypes whose class is a call: of a parametric class with super instances, of a type function, of a name that means several functions, and of event

# An archetype of an instance of a parametric class whose super class is an instance, as the value of a member
arc_a_base(t:type) := class{V:?t = false}
arc_a_p(t:type) := class(arc_a_base(t)){}
arc_a_c := class:
    E:arc_a_p(int) = arc_a_p(int){}

# The same in a body
arc_b_base(t:type) := class{V:?t = false}
arc_b_p(t:type) := class(arc_b_base(t)){}
arc_b_F()<transacts>:arc_b_p(int) = arc_b_p(int){}

# An archetype of an instance whose super types are instances of parametric interfaces
arc_c_i(t:type) := interface{F():?t}
arc_c_j(t:type) := interface{G(X:t):void}
arc_c_p(t:type) := class(arc_c_i(t), arc_c_j(t)):
    F<override>():?t = false
    G<override>(X:t):void = {}
arc_c_c := class:
    E:arc_c_p(int) = arc_c_p(int){}

# A parametric class with no parameter, and its archetype
arc_d_base(t:type) := class{V:?t = false}
arc_d_p() := class(arc_d_base(int)){}
arc_d_c := class:
    E:arc_d_p() = arc_d_p(){}

# An archetype that gives a member of the super instance a value
arc_e_base(t:type) := class{V:?t = false}
arc_e_p(t:type) := class(arc_e_base(t)){W:int = 0}
arc_e_c := class:
    E:arc_e_p(int) = arc_e_p(int){V := option{1}, W := 2}

# `event` of the library, as the value of a member and in a body
arc_f_c := class:
    E:event() = event(){}
    F:event(int) = event(int){}
arc_f_F()<transacts>:event(int) = event(int){}

# An archetype of an instance with no super type
arc_g_p(t:type) := class{V:?t = false}
arc_g_c := class:
    E:arc_g_p(int) = arc_g_p(int){}
arc_g_F()<transacts>:arc_g_p(float) = arc_g_p(float){V := option{1.0}}

# An archetype of an instance whose super class is a class with no parameter
arc_h_base := class{V:int = 0}
arc_h_p(t:type) := class(arc_h_base){W:?t = false}
arc_h_c := class:
    E:arc_h_p(int) = arc_h_p(int){V := 1}

# A type function of no parameter whose result is an instance, and its archetype
arc_i_p(t:type) := class{V:?t = false}
arc_i_q() := arc_i_p(int)
arc_i_c := class:
    E:arc_i_q() = arc_i_q(){}

# The same in a body
arc_j_p(t:type) := class{V:?t = false}
arc_j_q() := arc_j_p(int)
arc_j_F()<transacts>:arc_j_q() = arc_j_q(){}

# A parametric class and a type function of its name with no parameter: the archetype of the function's call
arc_k_p(t:type) := class{V:?t = false}
arc_k_p() := arc_k_p(tuple())
arc_k_c := class:
    E:arc_k_p() = arc_k_p(){}

# The same: the archetype of the class's call
arc_l_p(t:type) := class{V:?t = false}
arc_l_p() := arc_l_p(tuple())
arc_l_c := class:
    F:arc_l_p(int) = arc_l_p(int){}

# The same in a body, both
arc_m_p(t:type) := class{V:?t = false}
arc_m_p() := arc_m_p(tuple())
arc_m_F()<transacts>:arc_m_p() = arc_m_p(){}
arc_m_G()<transacts>:arc_m_p(int) = arc_m_p(int){}

# The types alone, with no archetype
arc_n_p(t:type) := class{V:?t = false}
arc_n_p() := arc_n_p(tuple())
arc_n_c := class:
    E:?arc_n_p() = false
    F:?arc_n_p(int) = false

# `event` of the library: the types alone, and each archetype
arc_o_c := class:
    E:?event() = false
    F:?event(int) = false

# `event()` of the library, the archetype
arc_p_c := class:
    E:event() = event(){}

# `event(int)` of the library, the archetype
arc_q_c := class:
    F:event(int) = event(int){}

# Several functions of a module, named with the module
ovm_e_m := module:
    p<public>(t:type) := class<public>{V<public>:?t = false}
    p<public>() := p(tuple())
ovm_e_F()<transacts>:void =
    X := ovm_e_m.p(){}
    Y := ovm_e_m.p(int){V := option{1}}

# Two parametric classes of one name, with one and two parameters
ovm_h_p(t:type) := class{V:?t = false}
ovm_h_p(t:type, u:type) := class{V:?t = false, W:?u = false}
ovm_h_c := class:
    A:ovm_h_p(int) = ovm_h_p(int){}
    B:ovm_h_p(int, float) = ovm_h_p(int, float){V := option{1}, W := option{2.0}}

# A class with events of the library, signaled and awaited
ovm_i_c := class:
    Done:event() = event(){}
    Changed:event(int) = event(int){}
    Fire():void =
        Done.Signal()
        Changed.Signal(1)
    Wait()<suspends>:int =
        Done.Await()
        Changed.Await()
