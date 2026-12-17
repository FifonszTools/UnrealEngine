# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Values of data of a module and of a class: arithmetic, comparisons, if, for, case, blocks, tuples, arrays, maps, strings, functions and instances

# Data of a module whose value is arithmetic over data written before it
dvl_a_B:int = 3
dvl_a_C:int = -1
dvl_a_A:int = dvl_a_B * 2 + dvl_a_C

# Values that are an `if` with a comparison
dvl_b_B:int = 3
dvl_b_O:?int = option{1}
dvl_b_A:int = if (dvl_b_B > 0) then 1 else 2
dvl_b_C:int = if (dvl_b_B > 5 or dvl_b_B < 0) then dvl_b_A else 0

# A value that is a `for` over an array of the module
dvl_c_Xs:[]int = array{1, 2, 3}
dvl_c_Ys:[]int = for (X : dvl_c_Xs) { X * 2 }
dvl_c_Zs:[]int = for (X : dvl_c_Xs, X > 1) { X }

# Values that read a tuple, an array and a map of the module
dvl_d_T:tuple(int, string) = (1, "a")
dvl_d_A:int = dvl_d_T(0)
dvl_d_Xs:[]int = array{1, 2}
dvl_d_B:int = dvl_d_Xs[0] or 0
dvl_d_M:[string]int = map{"a" => 1}
dvl_d_C:int = dvl_d_M["a"] or dvl_d_A

# Data whose type is a function type and whose value is a function
dvl_e_G(X:int):int = X + 1
dvl_e_F:type{_(:int):int} = dvl_e_G
dvl_e_Use():int = dvl_e_F(1)

# Members of a class whose values name other members and data of the module
dvl_f_D:int = 5
dvl_f_c := class:
    A<final>:int = 1
    B<final>:int = A + dvl_f_D
    C:[]int = array{A, B}
dvl_f_Use():int = dvl_f_c{}.B

# Values that are strings and characters
dvl_g_T:string = "t"
dvl_g_S:string = "a" + "b"
dvl_g_U:string = dvl_g_T + dvl_g_S
dvl_g_C:char = 'c'
dvl_g_D:char32 = 0u41

# Values that are a logic, with `and`, `or` and `not`
dvl_h_A:int = 5
dvl_h_L:logic = logic{dvl_h_A > 0 and dvl_h_A < 10}
dvl_h_M:logic = logic{dvl_h_A = 1 or not dvl_h_A = 2}
dvl_h_N:?int = option{dvl_h_A > 3}

# Values that are floats
dvl_i_F:float = 1.0 * 2.0 / 3.0 - 4.0
dvl_i_G:float = dvl_i_F + 1.0
dvl_i_H:float = -dvl_i_G

# A value that is a `case` over a value of an enumeration
dvl_j_e := enum{One, Two}
dvl_j_E:dvl_j_e = dvl_j_e.One
dvl_j_A:int = case (dvl_j_E):
    dvl_j_e.One => 1
    dvl_j_e.Two => 2

# Data of nested modules, named with a path
dvl_k_m := module:
    A<public>:int = 1
    n<public> := module:
        B<public>:int = A + 1
dvl_k_C:int = dvl_k_m.A + dvl_k_m.n.B

# A value that is a block with definitions of its own
dvl_l_A:int = block:
    X := 1
    Y:int = X + 1
    X + Y

# Values that are instances of a class and of a struct with members of their own instances
dvl_m_s := struct<computes>{X:int = 0, Y:int = 0}
dvl_m_c := class<computes>:
    S:dvl_m_s = dvl_m_s{}
    N:?dvl_m_c = false
dvl_m_A:dvl_m_c = dvl_m_c{S := dvl_m_s{X := 1}, N := option{dvl_m_c{}}}
dvl_m_B:int = dvl_m_A.S.X

# Values with the type of a subclass, of an interface and of an option of a class
dvl_n_i := interface<computes>{F():int}
dvl_n_base := class<computes>(dvl_n_i){F<override>():int = 1}
dvl_n_sub := class<computes>(dvl_n_base){}
dvl_n_A:dvl_n_base = dvl_n_sub{}
dvl_n_B:dvl_n_i = dvl_n_base{}
dvl_n_C:?dvl_n_base = option{dvl_n_sub{}}
