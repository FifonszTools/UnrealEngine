# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# A super type that is an instance of a parametric type whose parameter has a bound, a class with no super type: the argument is the class, or a type variable that the class bounds

# A type variable of the class as the argument, with a member type that names the parametric class again
bas_m1 := module:
    bas_a := class {}
    bas_b(t:subtype(bas_a)) := class:
        F:?bas_b(t) = false
    bas_c(t:subtype(bas_a)) := class(bas_b(t)) {}
    M(X:bas_c(bas_a)):bas_b(bas_a) = X

# The same before what it names
bas_m2 := module:
    M(X:bas_c(bas_a)):bas_b(bas_a) = X
    bas_c(t:subtype(bas_a)) := class(bas_b(t)) {}
    bas_b(t:subtype(bas_a)) := class:
        F:?bas_b(t) = false
    bas_a := class {}

# The class of the bound as the argument, and a member of the parameter type through the base
bas_m3 := module:
    bas_a := class {}
    bas_b(t:subtype(bas_a)) := class:
        V:?t = false
    bas_d := class(bas_b(bas_a)) {}
    G(X:bas_d):?bas_a = X.V
    H(X:bas_d):bas_b(bas_a) = X

# The same before what it names
bas_m4 := module:
    H(X:bas_d):bas_b(bas_a) = X
    G(X:bas_d):?bas_a = X.V
    bas_d := class(bas_b(bas_a)) {}
    bas_b(t:subtype(bas_a)) := class:
        V:?t = false
    bas_a := class {}

# Through two parametric classes
bas_m5 := module:
    bas_a := class {}
    bas_b(t:subtype(bas_a)) := class:
        V:?t = false
    bas_c(t:subtype(bas_a)) := class(bas_b(t)) {}
    bas_d(t:subtype(bas_a)) := class(bas_c(t)) {}
    bas_e := class(bas_d(bas_a)) {}
    G(X:bas_d(bas_a)):?bas_a = X.V
    K(X:bas_e):bas_b(bas_a) = X

# An interface as the bound
bas_m6 := module:
    bas_i := interface {}
    bas_p(t:subtype(bas_i)) := interface:
        F():?t
    bas_q(t:subtype(bas_i)) := interface(bas_p(t)) {}
    bas_k := class(bas_q(bas_i)):
        F<override>():?bas_i = false
    G(X:bas_k):bas_p(bas_i) = X
