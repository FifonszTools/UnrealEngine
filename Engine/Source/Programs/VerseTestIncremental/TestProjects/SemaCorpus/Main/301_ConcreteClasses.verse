# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Concrete classes: the values of their members, of the members they inherit and override, and their instances

# A concrete class whose members all have values, and its instance with no arguments
ccl_a_c := class<concrete>:
    A:int = 1
    B:float = 2.0
    C:string = "c"
ccl_a_Use():int = ccl_a_c{}.A + ccl_a_c{A := 2}.A

# A concrete class below a class whose members it gives values
ccl_b_base := class:
    A:int
    B:int = 2
ccl_b_c := class<concrete>(ccl_b_base):
    A<override>:int = 1
ccl_b_Use():int = ccl_b_c{}.A + ccl_b_c{}.B

# A concrete class of an interface with data that has values
ccl_c_i := interface:
    A:int = 1
    F():int
ccl_c_c := class<concrete>(ccl_c_i):
    B:int = 2
    F<override>():int = A + B
ccl_c_Use():int = ccl_c_c{}.F()

# A member that is an instance of another concrete class
ccl_d_inner := class<concrete>:
    V:int = 1
ccl_d_c := class<concrete>:
    Held:ccl_d_inner = ccl_d_inner{}
    Other:ccl_d_inner = ccl_d_inner{V := 2}
ccl_d_Use():int = ccl_d_c{}.Held.V + ccl_d_c{}.Other.V

# Values that are an option, an array, a map, a tuple and a logic
ccl_e_c := class<concrete>:
    O:?int = false
    P:?int = option{1}
    A:[]int = array{1, 2}
    M:[int]string = map{1 => "a"}
    T:tuple(int, float) = (1, 2.0)
    L:logic = true
ccl_e_Use():int = ccl_e_c{}.A.Length + ccl_e_c{}.T(0)

# `var` members with values, set in a method
ccl_f_c := class<concrete>:
    var Count:int = 0
    var Names:[]string = array{}
    Add(Name:string)<transacts>:void =
        set Count += 1
        set Names += array{Name}
ccl_f_Use()<transacts>:int =
    C := ccl_f_c{}
    C.Add("a")
    C.Count

# Values that name data of the module written after the class
ccl_g_c := class<concrete>:
    A:int = ccl_g_D
    B:int = ccl_g_D + ccl_g_E
ccl_g_D:int = 3
ccl_g_E:int = 4
ccl_g_Use():int = ccl_g_c{}.A + ccl_g_c{}.B

# A chain of three classes, the last concrete
ccl_h_base := class:
    A:int = 1
ccl_h_mid := class(ccl_h_base):
    B:int
ccl_h_c := class<concrete>(ccl_h_mid):
    B<override>:int = 2
    C:int = 3
ccl_h_Use():int = ccl_h_c{}.A + ccl_h_c{}.B + ccl_h_c{}.C

# A function that makes an instance of a concrete subtype
ccl_i_base := class<concrete>:
    V:int = 1
ccl_i_sub := class<concrete>(ccl_i_base):
    W:int = 2
ccl_i_Make(T:concrete_subtype(ccl_i_base)):ccl_i_base = T{}
ccl_i_Use():int = ccl_i_Make(ccl_i_base).V + ccl_i_Make(ccl_i_sub).V

# A concrete class that is unique and one that is final, with a final member
ccl_j_u := class<concrete><unique>:
    A:int = 1
ccl_j_f := class<concrete><final>:
    A<final>:int = 1
    B<public>:int = 2
ccl_j_Use()<transacts>:int = ccl_j_u{}.A + ccl_j_f{}.B

# Values that are a value of an enumeration and an instance of a struct
ccl_k_e := enum{One, Two}
ccl_k_s := struct{X:int = 0, Y:int = 0}
ccl_k_c := class<concrete>:
    E:ccl_k_e = ccl_k_e.Two
    S:ccl_k_s = ccl_k_s{X := 1}
ccl_k_Use():int = ccl_k_c{}.S.X

# A concrete class in a module, used from another module
ccl_l_m := module:
    c<public> := class<concrete>:
        A<public>:int = 1
ccl_l_n := module:
    using{ccl_l_m}
    Use():int = c{}.A + ccl_l_m.c{A := 2}.A

# A member whose type is a parametric class, and a concrete parametric class
ccl_m_box(t:type) := class:
    V:t
ccl_m_c := class<concrete>:
    Box:ccl_m_box(int) = ccl_m_box(int){V := 1}
ccl_m_p(t:type) := class<concrete>:
    O:?t = false
ccl_m_Use():int = ccl_m_c{}.Box.V

# A concrete class with a constructor function
ccl_n_c := class<concrete>:
    A:int = 1
    B:int = 2
ccl_n_Make<constructor>(X:int) := ccl_n_c:
    A := X
ccl_n_Use():int = ccl_n_Make(3).A + ccl_n_c{}.B
