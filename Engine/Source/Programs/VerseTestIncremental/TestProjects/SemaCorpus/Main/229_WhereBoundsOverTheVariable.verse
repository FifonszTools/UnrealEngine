# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Type variables of a `where` whose bounds name the variable itself, or each other, through an instance of a parametric class, interface, struct or union, and chains of bounds that are no ring, each also with the variables in the other order where there are two. Each program is in a module of its own. Every definition here is valid.

# A where variable bounded by an instance of a parametric class over itself
rwb_v1 := module:
    q(t:type) := class{}
    F(X:t where t:subtype(q(t))):void = {}

# A where variable bounded by an instance of a parametric interface over itself
rwb_v2 := module:
    i(t:type) := interface{Less(O:t):logic}
    Lesser(A:t, B:t where t:subtype(i(t))):t = A

# Two where variables bounded by instances over each other
rwb_v4 := module:
    q(t:type) := class{}
    F(X:t, Y:u where t:subtype(q(u)), u:subtype(q(t))):void = {}

# The two in the other order
rwb_v4o := module:
    q(t:type) := class{}
    F(X:t, Y:u where u:subtype(q(t)), t:subtype(q(u))):void = {}

# A map key that is a where variable bounded by an instance of a unique class over itself
rwb_v5 := module:
    q(t:type) := class<unique>{}
    F(X:[t]int where t:subtype(q(t))):void = {}

# A where variable bounded by an instance of a parametric union over itself, compared in the body
rwb_v6 := module:
    pu(t:type) := union{Some : t, None : void}
    F(X:t where t:subtype(pu(t))):void = { if (X = X) {} }

# Bounded by an instance of a parametric struct over itself, compared in the body
rwb_v7 := module:
    q(t:type) := struct{V:t}
    F(X:t where t:subtype(q(t))):void = { if (X = X) {} }

# A chain of bounds that is no ring, read in the body
rwb_v8 := module:
    F(X:t, Y:u where t:subtype(u), u:subtype(int)):int = X

# The chain with the bound variable written first
rwb_v8o := module:
    F(X:t, Y:u where u:subtype(int), t:subtype(u)):int = X

# A where variable bounded by an option of a later one
rwb_v9 := module:
    F(X:t, Y:u where t:subtype(?u), u:type):void = {}

# The later one written first
rwb_v9o := module:
    F(X:t, Y:u where u:type, t:subtype(?u)):void = {}

# The where variable of a function type bounded by an option of the outer variable
rwb_v10 := module:
    F(X:t, G:type{_(:u where u:subtype(?t)):void} where t:type):void = {}

# A bound that is a call of a type function with no variable in it
rwb_v11 := module:
    opt(u:type) := ?u
    F(X:t where t:subtype(opt(?int))):void = { if (X = X) {} }

# A bound through a class instance over a second variable that is bounded by an option of the first
rwb_v12 := module:
    q(t:type) := class{}
    F(X:t, Y:u where t:subtype(q(u)), u:subtype(?t)):void = {}

# A method's where variable bounded by an option of the class's type parameter
rwb_v13 := module:
    c(t:type) := class{M(X:u where u:subtype(?t)):void = {}}
