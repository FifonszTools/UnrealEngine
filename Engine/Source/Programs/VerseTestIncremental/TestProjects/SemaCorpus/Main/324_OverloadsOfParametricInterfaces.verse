# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Two parametric interfaces of one name with one and with two parameters, and an interface of a function with no parameters that inherits an instance of the one with one parameter: the one with two parameters inherits that interface or holds it in a member, in the orders in which it is written before the interface it inherits.

# No class, order ABC
ror_o25 := module:
    ror_f(t:type, u:type) := interface(ror_g()){}
    ror_f(t:type) := interface{}
    ror_g() := interface(ror_f(int)){}

# No class, order ACB
ror_o26 := module:
    ror_f(t:type, u:type) := interface(ror_g()){}
    ror_g() := interface(ror_f(int)){}
    ror_f(t:type) := interface{}

# No class, order BAC
ror_o27 := module:
    ror_f(t:type) := interface{}
    ror_f(t:type, u:type) := interface(ror_g()){}
    ror_g() := interface(ror_f(int)){}

# The two-parameter overload has no super type
ror_o31 := module:
    ror_f(t:type, u:type) := interface{}
    ror_f(t:type) := interface{}
    ror_g() := interface(ror_f(int)){}
    ror_c := class(ror_g()){}

# The two-parameter overload has no super type, reversed
ror_o32 := module:
    ror_c := class(ror_g()){}
    ror_g() := interface(ror_f(int)){}
    ror_f(t:type) := interface{}
    ror_f(t:type, u:type) := interface{}

# No overload: the one-parameter interface alone
ror_o33 := module:
    ror_f(t:type) := interface{}
    ror_g() := interface(ror_f(int)){}
    ror_c := class(ror_g()){}

# No overload, reversed
ror_o34 := module:
    ror_c := class(ror_g()){}
    ror_g() := interface(ror_f(int)){}
    ror_f(t:type) := interface{}

# The overload holds g in a member
ror_o38 := module:
    ror_f(t:type, u:type) := interface{ror_M:?ror_g()}
    ror_f(t:type) := interface{}
    ror_g() := interface(ror_f(int)){}
    ror_c := class(ror_g()){}

# The overload holds g in a member, reversed
ror_o39 := module:
    ror_c := class(ror_g()){}
    ror_g() := interface(ror_f(int)){}
    ror_f(t:type) := interface{}
    ror_f(t:type, u:type) := interface{ror_M:?ror_g()}
