# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# A call with no argument as a super type: the interface of a function with no parameter, and an instance that such a function returns

# The interface of a function with no parameter, of a class and of an interface
cna_m1 := module:
    cna_q() := interface{}
    cna_c := class(cna_q()){}
    cna_i := interface(cna_q()){}

# Through an alias of the call
cna_m2 := module:
    cna_q() := interface{}
    cna_a := cna_q()
    cna_c := class(cna_a){}

# An instance that a function with no parameter returns, next to an instance that is written
cna_m3 := module:
    cna_p(t:type) := interface{}
    cna_q() := cna_p(int)
    cna_c := class(cna_q(), cna_p(int)){}

# The call written before the function
cna_m4 := module:
    cna_c := class(cna_p(int), cna_q()){}
    cna_q() := cna_p(int)
    cna_p(t:type) := interface{}

# Two functions with no parameter that each return an instance
cna_m5 := module:
    cna_p(t:type) := interface{}
    cna_q() := cna_p(int)
    cna_r() := cna_p(int)
    cna_c := class(cna_q(), cna_r()){}
    cna_i := interface(cna_r(), cna_q()){}
