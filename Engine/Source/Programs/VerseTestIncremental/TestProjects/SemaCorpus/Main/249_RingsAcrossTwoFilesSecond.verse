# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Definitions of one module in two files that name each other (the second of the two files)

# A class that is the argument of an instance bounded by an interface it implements, the class in the other file
rxf_f15_c := class(rxf_f15_i){}

# A class that is unique by a base of the other file, as the argument of a comparable bound
rxf_f16_b := class<unique>{}

# A class and its base in two files, a member of the base holds an instance bounded by the base over the class
rxf_f7_c := class(rxf_f7_b){}

# A class whose member default is data of the other file
rxf_i3_Y:int = 1

# A type alias of a type alias of the other file
rxf_i5_a2 := int

# A class that inherits a type alias of the other file
rxf_i6_al := rxf_i6_b
rxf_i6_b := class{}

# An enum value of the other file as a default
rxf_i7_e := enum{rxf_i7_One, rxf_i7_Two}

# A struct whose member is a struct of the other file, with a default
rxf_i8_s2 := struct{rxf_i8_B:int = 0}

# A struct in one file and a comparable bound over it in a later file
rxf_v1_p(t:subtype(comparable)) := class{}
rxf_v1_X:?rxf_v1_p(rxf_v1_s) = false

# A struct in one file and a weak_map keyed by it in a member of a class of a later file
rxf_v2_c := class{var rxf_v2_M:weak_map(rxf_v2_s, int) = map{}}

# Data that is a type and a type function whose body names it in one file, a caller in a later file
rxf_v3_X:rxf_v3_mk(int) = false

# Two overloads over two structs of the other file
rxf_o2_s1 := struct{}
rxf_o2_s2 := struct{}

# Two overloads over two classes that share no base, the classes in the other file
rxf_o4_c := class{}
rxf_o4_d := class{}

# One overload in each file, over two classes of the first that share no base
rxf_o7_F(rxf_o7_X:rxf_o7_d):void = {}

# Two overloads over a struct and an option of it, one file each
rxf_o9_F(rxf_o9_X:?rxf_o9_s):void = {}

# Two overloads over two enums, one file each, each enum in the file of the other overload
rxf_o10_F(rxf_o10_X:rxf_o10_e2):void = {}
rxf_o10_e1 := enum{rxf_o10_B}
