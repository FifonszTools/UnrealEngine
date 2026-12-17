# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Extension methods: of numbers, tuples, classes, arrays, options, interfaces, structs and parametric classes, with type variables, overloads, defaults and effects, and their calls

# Extension methods of int and float, called on literals and data
(X:int).exm_a_Double():int = X * 2
(X:float).exm_a_Half():float = X / 2.0
exm_a_D:int = 3
exm_a_Use():int = 1.exm_a_Double() + exm_a_D.exm_a_Double()
exm_a_Use2():float = 1.0.exm_a_Half()

# An extension method of a tuple, and its call on a tuple
(P:tuple(int, int)).exm_b_Sum():int = P(0) + P(1)
exm_b_Use():int = (1, 2).exm_b_Sum()

# Extension methods of a class and of its subclass
exm_c_base := class{V:int = 1}
exm_c_sub := class(exm_c_base){W:int = 2}
(B:exm_c_base).exm_c_Get():int = B.V
(S:exm_c_sub).exm_c_Both():int = S.V + S.W + S.exm_c_Get()
exm_c_Use(S:exm_c_sub):int = S.exm_c_Get() + S.exm_c_Both()

# Extension methods of an array and of an option
(A:[]int).exm_d_First()<decides><transacts>:int = A[0]
(O:?int).exm_d_Or(D:int):int = if (V := O?) then V else D
exm_d_Use(A:[]int):int = (A.exm_d_First[] or 0) + option{1}.exm_d_Or(2)

# An extension method with a type variable
(X:t where t:type).exm_e_Twice():tuple(t, t) = (X, X)
exm_e_Use():tuple(int, int) = 1.exm_e_Twice()

# Overloaded extension methods of two types
(X:int).exm_f_Show():string = "int"
(X:float).exm_f_Show():string = "float"
exm_f_Use():string = 1.exm_f_Show() + 1.0.exm_f_Show()

# An extension method that calls a method of the class and one of the same name as a member of another class
exm_g_c := class:
    V:int = 1
    Get():int = V
exm_g_d := class{exm_g_Twice:int = 0}
(C:exm_g_c).exm_g_Twice():int = C.Get() * 2
exm_g_Use(C:exm_g_c, D:exm_g_d):int = C.exm_g_Twice() + D.exm_g_Twice

# An extension method with parameters and a named default
(X:int).exm_h_Add(Y:int, ?Z:int = 0):int = X + Y + Z
exm_h_Use():int = 1.exm_h_Add(2) + 1.exm_h_Add(2, ?Z := 3)

# An extension method of an interface, called on a class that has it
exm_i_i := interface{Get():int}
exm_i_c := class(exm_i_i){Get<override>():int = 1}
(I:exm_i_i).exm_i_Twice():int = I.Get() * 2
exm_i_Use(C:exm_i_c):int = C.exm_i_Twice()

# An extension method with effects, called in a failure context
(X:int).exm_j_Positive()<decides><transacts>:int = X > 0
exm_j_Use(X:int):int = if (P := X.exm_j_Positive[]) then P else 0

# An extension method of a struct and of a parametric class
exm_l_s := struct{V:int = 0}
exm_l_p(t:type) := class{V:t}
(S:exm_l_s).exm_l_Get():int = S.V
(P:exm_l_p(int)).exm_l_Get2():int = P.V
exm_l_Use(S:exm_l_s, P:exm_l_p(int)):int = S.exm_l_Get() + P.exm_l_Get2()
