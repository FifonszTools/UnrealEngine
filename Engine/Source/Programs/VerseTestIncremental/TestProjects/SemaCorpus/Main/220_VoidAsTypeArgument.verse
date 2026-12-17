# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# `void` as the argument of a parametric type, and in the argument

# In a signature, with a member of the parameter type
vta_m1 := module:
    vta_p(t:type) := class{ V:t }
    F(X:vta_p(void)):vta_p(void) = X
    H(X:vta_p(void)):void = X.V
    G(X:vta_p([]void)):vta_p([]void) = X
    K(X:vta_p(?void)):?void = X.V
    L(X:vta_p(tuple(void, int))):vta_p(tuple(void, int)) = X

# As a super type, and as an instance that is made
vta_m2 := module:
    vta_i(t:type) := interface{ Get():t }
    vta_c := class(vta_i(void)){ Get<override>():void = {} }
    vta_q(t:type) := class{ V:t }
    vta_d := class(vta_q(void)){}
    Make():vta_q(void) = vta_q(void){V := void(7)}
    Use(X:vta_d):void = X.V

# A function with no parameter of the name of the parametric type
vta_m3 := module:
    vta_s(t:type) := interface:
        F():t
    vta_s() := vta_s(void)

# The same before what it names, with a class
vta_m4 := module:
    vta_s() := vta_s(void)
    vta_s(t:type) := class:
        F(X:t):t = X

# Two parameters
vta_m5 := module:
    vta_p(t:type, u:type) := class{ V:t; W:u }
    F(X:vta_p(void, int)):vta_p(void, int) = X
    G(X:vta_p(int, void)):int = X.V
