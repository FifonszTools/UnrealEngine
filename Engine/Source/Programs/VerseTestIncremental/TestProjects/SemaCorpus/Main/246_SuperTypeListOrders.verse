# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Super type lists in more than one order where the order decides nothing.

# Two interfaces with data of one name, the second with a value
rsl_z8 := module:
    rsl_i := interface{rsl_X:int}
    rsl_j := interface{rsl_X:int = 1}
    rsl_c := class(rsl_i, rsl_j){}

# The one with a value first
rsl_z8r := module:
    rsl_i := interface{rsl_X:int}
    rsl_j := interface{rsl_X:int = 1}
    rsl_c := class(rsl_j, rsl_i){}

# Two interfaces with a method of one name and both with a body
rsl_z9 := module:
    rsl_i := interface{rsl_F():int = 1}
    rsl_j := interface{rsl_F():int = 2}
    rsl_c := class(rsl_i, rsl_j){}

# Two interfaces, the second inherits the first, both in the list
rsl_z11 := module:
    rsl_i := interface{}
    rsl_j := interface(rsl_i){}
    rsl_c := class(rsl_i, rsl_j){}

# The derived interface first
rsl_z11r := module:
    rsl_i := interface{}
    rsl_j := interface(rsl_i){}
    rsl_c := class(rsl_j, rsl_i){}

# A class after an interface in the list
rsl_z12 := module:
    rsl_i := interface{}
    rsl_b := class{}
    rsl_c := class(rsl_i, rsl_b){}
