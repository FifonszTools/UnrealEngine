# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Methods whose signatures name their own class through an instance of a parametric type, a type function and a where bound, where bounds that are instances over the bounded variables, and a default that makes the method's class, each also with the definitions in another order where there are two. Each program is in a module of its own. Every definition here is valid.

# Parameter type is an instance over the method's class
rsg_g1 := module:
    p(t:type) := class{}
    c := class{F(X:p(c)):void = {}}

# The class first
rsg_g1o := module:
    c := class{F(X:p(c)):void = {}}
    p(t:type) := class{}

# Return type is an instance over the class
rsg_g2 := module:
    p(t:type) := class{}
    c := class{F():p(c) = p(c){}}

# A type function alias of the class
rsg_g3 := module:
    mk(t:type) := ?t
    c := class{F(X:mk(c)):mk(c) = false}

# A type function alias of the class, class first
rsg_g3o := module:
    c := class{F(X:mk(c)):mk(c) = false}
    mk(t:type) := ?t

# Where bound is the method's class
rsg_g5 := module:
    c := class{F(X:t where t:subtype(c)):t = X}

# Where bound is an instance over the method's class
rsg_g6 := module:
    p(t:type) := class{}
    c := class{F(X:t where t:subtype(p(c))):t = X}

# Where bound is an instance over the where variable
rsg_g7 := module:
    p(t:type) := class{}
    F(X:t where t:subtype(p(t))):void = {}

# Where bounds through a second variable
rsg_g8 := module:
    p(t:type) := class{}
    F(X:t, Y:u where t:subtype(p(u)), u:subtype(p(t))):void = {}

# Default is an archetype of the class of the method
rsg_g19 := module:
    c := class{F(?X:c = c{}):c = X}
