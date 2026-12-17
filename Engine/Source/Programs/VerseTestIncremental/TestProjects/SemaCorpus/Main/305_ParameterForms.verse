# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Parameters of functions and methods: tuples of parameters, named parameters, function types, type variables with bounds, types as parameters, and their calls

# A parameter that is a tuple of parameters, and its call
par_a_F(A:int, (B:int, C:float)):int = A + B
par_a_Use():int = par_a_F(1, (2, 3.0))

# A parameter whose type is a tuple, called with a tuple and with two arguments
par_b_F(P:tuple(int, int)):int = P(0) + P(1)
par_b_T:tuple(int, int) = (1, 2)
par_b_Use():int = par_b_F(1, 2) + par_b_F(par_b_T) + par_b_F((3, 4))

# A function of two parameters called with data that is a tuple
par_c_F(A:int, B:int):int = A + B
par_c_T:tuple(int, int) = (1, 2)
par_c_Use():int = par_c_F(par_c_T) + par_c_F(3, 4)

# Named parameters given in another order, and left out
par_d_F(A:int, ?B:int = 1, ?C:int = 2):int = A + B + C
par_d_Use():int = par_d_F(1, ?C := 3, ?B := 4) + par_d_F(1, ?C := 5) + par_d_F(1)

# A parameter whose type is a function type, given a function
par_e_Apply(F:type{_(:int):int}, X:int):int = F(X)
par_e_Inc(X:int):int = X + 1
par_e_Use():int = par_e_Apply(par_e_Inc, 1)

# Parameters with type variables
par_f_Id(X:t where t:type):t = X
par_f_Pair(X:t, Y:u where t:type, u:type):tuple(t, u) = (X, Y)
par_f_Use():int = par_f_Id(1) + par_f_Pair(2, "a")(0)

# A parameter that is a type, and a parameter of that type
par_g_Make(t:type, X:t):?t = option{X}
par_g_Use():?int = par_g_Make(int, 1)

# A parameter that is a subtype of a class, given the class and a subclass
par_h_base := class{V:int = 1}
par_h_sub := class(par_h_base){}
par_h_F(T:subtype(par_h_base)):int = 1
par_h_Use():int = par_h_F(par_h_base) + par_h_F(par_h_sub)

# Parameters that are an option, an array and a map
par_i_F(O:?int, A:[]int, M:[string]int):int = (O? or 0) + A.Length + M.Length
par_i_Use():int = par_i_F(false, array{}, map{}) + par_i_F(option{1}, array{2}, map{"a" => 3})

# A parameter whose type is a class written after the function, and one that is an instance of a parametric class
par_j_F(C:par_j_c, B:par_j_box(int)):int = C.V + B.W
par_j_c := class{V:int = 1}
par_j_box(t:type) := class{W:t}
par_j_Use():int = par_j_F(par_j_c{}, par_j_box(int){W := 2})

# A parameter of type void and one of type any
par_k_F(X:void):int = 1
par_k_G(X:any):int = 2
par_k_Use():int = par_k_F(1) + par_k_F("a") + par_k_G(1.0)

# A parameter with a type variable that is a subtype of a class
par_l_base := class{V:int = 1}
par_l_sub := class(par_l_base){W:int = 2}
par_l_F(X:t where t:subtype(par_l_base)):t = X
par_l_Use():int = par_l_F(par_l_sub{}).W + par_l_F(par_l_base{}).V

# Parameters with a type variable that is comparable
par_m_Eq(A:t, B:t where t:subtype(comparable))<decides><transacts>:t =
    A = B
par_m_Use():int = if (X := par_m_Eq[1, 1]) then X else 0

# Methods with a tuple parameter, a named parameter and a type variable
par_n_c := class:
    V:int = 1
    M(A:int, (B:int, C:int), ?D:int = 0):int = V + A + B + C + D
    N(X:t where t:type):tuple(t, int) = (X, V)
par_n_Use(C:par_n_c):int = C.M(1, (2, 3)) + C.M(1, (2, 3), ?D := 4) + C.N("a")(1)
