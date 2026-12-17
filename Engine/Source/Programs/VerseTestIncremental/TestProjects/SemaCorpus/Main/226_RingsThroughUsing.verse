# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Modules whose using names a module written later, each other, a module nested in the other and the module around them, where a definition the using brings in is what a type of the module names, also with the definitions in another order. Each program is in a module of its own. Every definition here is valid.

# Using of a module written after, a type from it
rus_u1 := module:
    using{M}
    X:t = 1
    M := module{t<public> := int}

# Two modules that use each other
rus_u3 := module:
    M1 := module:
        using{M2}
        a<public> := ?b
    M2 := module:
        using{M1}
        b<public> := []int
        c<public> := ?a

# Other order
rus_u3o := module:
    M2 := module:
        using{M1}
        b<public> := []int
        c<public> := ?a
    M1 := module:
        using{M2}
        a<public> := ?b

# The using of a module inside the module, of its own nested module
rus_u6 := module:
    M := module:
        using{N}
        N<public> := module{t<public> := int}
        X:t = 0

# A nested module's using of its parent that brings a name of the nested module
rus_u7 := module:
    M := module:
        t<public> := int
        N<public> := module:
            using{M}
            Y:t = 0

# Two modules each of whose using target is nested in the other
rus_u9 := module:
    A := module:
        using{B.Nested}
        Nested<public> := module{ta<public> := int}
        X:tb = 0
    B := module:
        using{A.Nested}
        Nested<public> := module{tb<public> := int}
        Y:ta = 0

# Other order
rus_u9o := module:
    B := module:
        using{A.Nested}
        Nested<public> := module{tb<public> := int}
        Y:ta = 0
    A := module:
        using{B.Nested}
        Nested<public> := module{ta<public> := int}
        X:tb = 0

# A class in a used module that inherits a class brought by the using of the outer module
rus_u11 := module:
    Outer := module:
        using{Nested}
        base<public> := class{}
        Nested<public> := module:
            using{Outer}
            derived<public> := class(base){}
        X:?derived = false

# Using of an instance in a body whose class is brought by a using
rus_u12 := module:
    using{M}
    M := module{c<public> := class{V<public>:int = 0}}
    F(X:c):int =
        using{X}
        V
