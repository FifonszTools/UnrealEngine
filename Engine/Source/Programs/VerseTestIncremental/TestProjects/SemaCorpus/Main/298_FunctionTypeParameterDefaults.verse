# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Defaults of the parameters of the function of a type{..} written in the type of a declaration: an alias, data, a class member, a return type, a super type

# An alias with a literal default, and data of it
tmd_a_fn := type{_(?Y:int = 1):int}
tmd_a_Impl(?Y:int = 2):int = Y
tmd_a_Data:tmd_a_fn = tmd_a_Impl
tmd_a_Use():int = tmd_a_Data() + tmd_a_Data(?Y := 3)

# Aliases whose defaults call a computes function and name data, used by a class
tmd_b_F()<computes>:int = 1
tmd_b_E:int = 2
tmd_b_a1 := type{_(?Y:int = tmd_b_F()):int}
tmd_b_a2 := type{_(?Y:int = tmd_b_E):int}
tmd_b_c := class{G:?tmd_b_a1 = false, H:?tmd_b_a2 = false}

# Class members with a literal default and a default that names data
tmd_c_E:int = 2
tmd_c_c := class:
    G1:?type{_(?Y:int = 1):int} = false
    G2:?type{_(?Y:int = tmd_c_E):int} = false

# Return types: a default that names a parameter of the function, and two literals
tmd_d_H(X:int):?type{_(?Y:int = X):int} = false
tmd_d_K():?type{_(?Y:int = 1, ?Z:float = 1.5):int} = false

# Method results: a default that calls a computes function, and one that names a member
tmd_e_F()<computes>:int = 1
tmd_e_c := class:
    A:int = 1
    M():?type{_(?Y:int = tmd_e_F()):int} = false
    N():?type{_(?Y:int = A):int} = false

# A transacts function type whose default calls a transacts function
tmd_f_F()<transacts>:int = 1
tmd_f_al := type{_(?Y:int = tmd_f_F())<transacts>:int}

# Members of a struct, an interface and a parametric class, and data of a module
tmd_g_s := struct{G:?type{_(?Y:int = 1):int} = false}
tmd_g_i := interface{G:?type{_(?Y:int = 1):int} = false}
tmd_g_D:?type{_(?Y:int = 1):int} = false
tmd_g_p(t:type) := class{G:?type{_(?Y:int = 1):t} = false}
tmd_g_U():?tmd_g_p(int) = false

# The argument of a super type
tmd_h_p(t:type) := class{}
tmd_h_c := class(tmd_h_p(type{_(?Y:int = 1):int})){}

# A default of a parameter of a parameter
tmd_i_al := type{_(G(?Y:int = 1):int):int}

# Defaults that are a string, an array and an option
tmd_j_al := type{_(?S:string = "a", ?A:[]int = array{1, 2}, ?O:?int = false):int}

# A default that adds to data
tmd_k_E:int = 2
tmd_k_al := type{_(?Y:int = tmd_k_E + 1):int}

# A default that makes an instance of a class
tmd_l_c := class{V:int = 0}
tmd_l_al := type{_(?C:tmd_l_c = tmd_l_c{}):int}
