# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Defaults of the parameters of functions and methods: what a default names and calls, written before and after it, and calls with and without the named argument

# A default that calls a function written after it
pdf_a_F(?Y:int = pdf_a_G()):int = Y
pdf_a_G()<computes>:int = 1
pdf_a_Use():int = pdf_a_F() + pdf_a_F(?Y := 2)

# A default that names data of the module written after it
pdf_b_F(X:int, ?Y:int = pdf_b_D):int = X + Y
pdf_b_D:int = 3
pdf_b_Use():int = pdf_b_F(1) + pdf_b_F(1, ?Y := 2)

# Methods whose defaults name a member of the class and call a method
pdf_c_c := class:
    A:int = 1
    M(?Y:int = A)<computes>:int = Y
    N(?Y:int = M()):int = Y
pdf_c_Use(C:pdf_c_c):int = C.M() + C.N(?Y := 2)

# A default that names an earlier parameter
pdf_d_F(X:int, ?Y:int = X):int = X + Y
pdf_d_Use():int = pdf_d_F(1) + pdf_d_F(1, ?Y := 2)

# Defaults that are a string, an array, an option, a tuple and an instance
pdf_e_c := class{V:int = 0}
pdf_e_F(?S:string = "a", ?A:[]int = array{1}, ?O:?int = false, ?T:tuple(int, float) = (1, 2.0), ?C:pdf_e_c = pdf_e_c{}):int = A.Length
pdf_e_Use():int = pdf_e_F() + pdf_e_F(?A := array{1, 2}, ?S := "b")

# An extension method with a default
(X:int).pdf_g_Add(?Y:int = 1):int = X + Y
pdf_g_Use():int = 2.pdf_g_Add(?Y := 3)

# Defaults that call an overloaded function
pdf_h_G(X:int)<computes>:int = X
pdf_h_G(X:float)<computes>:float = X
pdf_h_F(?Y:int = pdf_h_G(1), ?Z:float = pdf_h_G(1.0)):int = Y

# A function with a default where a function type with a default is expected
pdf_i_T := type{_(?Y:int = 1):int}
pdf_i_F(?Y:int = 5):int = Y
pdf_i_Call(G:pdf_i_T):int = G() + G(?Y := 2)
pdf_i_Use():int = pdf_i_Call(pdf_i_F)

# A method of an interface with a default, and the class that has it
pdf_j_i := interface:
    M(?Y:int = 1):int
pdf_j_c := class(pdf_j_i):
    M<override>(?Y:int = 2):int = Y
pdf_j_Use(I:pdf_j_i):int = I.M() + I.M(?Y := 3)

# A constructor function with a default
pdf_k_c := class{V:int}
pdf_k_Make<constructor>(?V:int = 7) := pdf_k_c{V := V}
pdf_k_Use():pdf_k_c = pdf_k_Make()

# Defaults that compute from data
pdf_l_D:int = 2
pdf_l_F(?Y:int = pdf_l_D * 2 + 1, ?Z:float = 1.5 * 2.0):int = Y

# A default of a parameter of a parameter
pdf_n_F(G(?Y:int = 1):int):int = G()

# A default that names a function of a module written after it, with a qualifier
pdf_o_F(?Y:int = pdf_o_m.G()):int = Y
pdf_o_m := module:
    G<public>()<computes>:int = 4

# A default that calls a method of data of the module
pdf_p_c := class<concrete>:
    V:int = 1
    Get()<computes>:int = V
pdf_p_F(?Y:int = pdf_p_c{}.Get()):int = Y
