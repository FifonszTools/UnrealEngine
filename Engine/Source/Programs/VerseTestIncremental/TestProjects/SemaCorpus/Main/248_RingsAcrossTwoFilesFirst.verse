# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Definitions of one module in two files that name each other (the first of the two files)

# A class that is the argument of an instance bounded by an interface it implements, the class in the other file
rxf_f15_i := interface{}
rxf_f15_p(t:subtype(rxf_f15_i)) := class{}
rxf_f15_X:?rxf_f15_p(rxf_f15_c) = false

# A class that is unique by a base of the other file, as the argument of a comparable bound
rxf_f16_p(t:subtype(comparable)) := class{}
rxf_f16_X:?rxf_f16_p(rxf_f16_c) = false
rxf_f16_c := class(rxf_f16_b){}

# A class and its base in two files, a member of the base holds an instance bounded by the base over the class
rxf_f7_b := class{rxf_f7_X:?rxf_f7_p(rxf_f7_c) = false}
rxf_f7_p(t:subtype(rxf_f7_b)) := class{}

# A class whose member default is data of the other file
rxf_i3_c := class{rxf_i3_A:int = rxf_i3_Y}

# A type alias of a type alias of the other file
rxf_i5_a1 := rxf_i5_a2
rxf_i5_X:rxf_i5_a1 = 1

# A class that inherits a type alias of the other file
rxf_i6_c := class(rxf_i6_al){}

# An enum value of the other file as a default
rxf_i7_c := class{rxf_i7_A:rxf_i7_e = rxf_i7_e.rxf_i7_One}

# A struct whose member is a struct of the other file, with a default
rxf_i8_s := struct{rxf_i8_A:rxf_i8_s2 = rxf_i8_s2{}}

# A struct in one file and a comparable bound over it in a later file
rxf_v1_s := struct{rxf_v1_A:int = 0}

# A struct in one file and a weak_map keyed by it in a member of a class of a later file
rxf_v2_s := struct{rxf_v2_A:int = 0}

# Data that is a type and a type function whose body names it in one file, a caller in a later file
rxf_v3_T:type = int
rxf_v3_mk(t:type) := ?rxf_v3_T

# Two overloads over two structs of the other file
rxf_o2_F(rxf_o2_X:rxf_o2_s1):void = {}
rxf_o2_F(rxf_o2_X:rxf_o2_s2):void = {}

# Two overloads over two classes that share no base, the classes in the other file
rxf_o4_F(rxf_o4_X:rxf_o4_c):void = {}
rxf_o4_F(rxf_o4_X:rxf_o4_d):void = {}

# One overload in each file, over two classes of the first that share no base
rxf_o7_F(rxf_o7_X:rxf_o7_c):void = {}
rxf_o7_c := class{}
rxf_o7_d := class{}

# Two overloads over a struct and an option of it, one file each
rxf_o9_F(rxf_o9_X:rxf_o9_s):void = {}
rxf_o9_s := struct{}

# Two overloads over two enums, one file each, each enum in the file of the other overload
rxf_o10_F(rxf_o10_X:rxf_o10_e1):void = {}
rxf_o10_e2 := enum{rxf_o10_A}
