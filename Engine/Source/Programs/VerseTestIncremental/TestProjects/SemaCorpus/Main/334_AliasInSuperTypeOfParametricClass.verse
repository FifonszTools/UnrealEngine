# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# An alias in a super type of the class of a parametric type, where the alias leads back to that class through a plain class or not at all, in the orders that are valid on both sides.

# An alias in a ring with the class of a parametric type
asp_h28 := module:
    asp_p1(t:type) := class(asp_p0(asp_c)){}
    asp_p0(t:type) := class{}
    asp_c := class(asp_p1(int)){}

# An alias in a ring with the class of a parametric type
asp_h29 := module:
    asp_c := class(asp_p1(int)){}
    asp_p0(t:type) := class{}
    asp_p1(t:type) := class(asp_p0(asp_c)){}

# An alias in a ring with the class of a parametric type
asp_h31 := module:
    asp_c := class(asp_p1(int)){}
    asp_a0 := asp_c
    asp_p0(t:type) := class{}
    asp_p1(t:type) := class(asp_p0(asp_a0)){}

# An alias in a ring with the class of a parametric type
asp_h54 := module:
    asp_p1(t:type) := class(asp_p0(asp_a0)){}
    asp_p0(t:type) := class{}
    asp_a0 := int
    asp_a1 := asp_p1(asp_a0)

# An alias in a ring with the class of a parametric type
asp_h55 := module:
    asp_p1(t:type) := class(asp_p0(asp_a0)){}
    asp_p0(t:type) := class{}
    asp_a0 := asp_c
    asp_c := class{asp_N:?asp_p1(int) = false}

# An alias in a ring with the class of a parametric type
asp_h56 := module:
    asp_c := class{asp_N:?asp_p1(int) = false}
    asp_a0 := asp_c
    asp_p0(t:type) := class{}
    asp_p1(t:type) := class(asp_p0(asp_a0)){}

# An alias in a ring with the class of a parametric type
asp_h61 := module:
    asp_p1(t:type) := class(asp_p0(asp_p1(t))){}
    asp_p0(t:type) := class<abstract>{asp_N:t}

# An alias in a ring with the class of a parametric type
asp_h82 := module:
    asp_p1(t:type) := class(asp_p0(asp_a0)){}
    asp_p0(t:type) := class{}
    asp_a0 := asp_u0
    asp_u0 := union{asp_A : asp_p1(int), asp_N : void}

# An alias in a ring with the class of a parametric type
asp_h83 := module:
    asp_u0 := union{asp_A : asp_p1(int), asp_N : void}
    asp_a0 := asp_u0
    asp_p0(t:type) := class{}
    asp_p1(t:type) := class(asp_p0(asp_a0)){}

# An alias in a ring with the class of a parametric type
asp_h84 := module:
    asp_p1(t:type) := class(asp_p0(asp_a0)){}
    asp_p0(t:type) := class{}
    asp_a0 := asp_s0
    asp_s0 := struct{asp_X:?asp_p1(int) = false}

# An alias in a ring with the class of a parametric type
asp_h85 := module:
    asp_p1(t:type) := interface(asp_q0(asp_a0)){}
    asp_q0(t:type) := interface{}
    asp_a0 := asp_i0
    asp_i0 := interface{asp_M(asp_X:asp_p1(int)):void}
