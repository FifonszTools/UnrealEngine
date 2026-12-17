# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Classes whose super type is an instance over a function type, a tuple and an instance of the class itself, an override qualified by an alias of its base written after it, extension methods whose types lead to themselves, and a class of one module that inherits an instance of a parametric class of another over itself, each also with the definitions in another order where there are two. Each program is in a module of its own. Every definition here is valid.

# Super instance over a function type of the class
rmq_l4 := module:
    p(t:type) := class{}
    c := class(p(type{_(:c):c})){}

# Other order
rmq_l4o := module:
    c := class(p(type{_(:c):c})){}
    p(t:type) := class{}

# Super instance over a tuple of the class
rmq_l5 := module:
    p(t:type) := class{}
    c := class(p(tuple(c, ?c))){}

# Super instance over an instance over the class
rmq_l6 := module:
    p(t:type) := class{}
    c := class(p(p(c))){}

# Other order
rmq_l6o := module:
    c := class(p(p(c))){}
    p(t:type) := class{}

# The qualifier of an override is the base named through an alias written after
rmq_l13 := module:
    b := class{V:int = 0}
    c := class(b){(al:)V<override>:int = 1}
    al := b

# Other order
rmq_l13o := module:
    al := b
    c := class(b){(al:)V<override>:int = 1}
    b := class{V:int = 0}

# An extension method on the class whose member's type is the type of the extension method
rmq_l14 := module:
    c := class{G:?type{_(:c):int} = false}
    (X:c).Ext():int = 0

# An extension method whose receiver type is an alias of the function type of another extension method on it
rmq_l15 := module:
    al := type{_(:int):int}
    (X:al).Ext():al = X

# A using of a module in a class's method whose parameter type comes from the module
rmq_l16 := module:
    M := module{t<public> := int}
    c := class{F(X:M.t):M.t = X}

# Two modules: a class in one inherits an instance of a parametric class in the other over itself
rmq_l17 := module:
    M1 := module:
        using{M2}
        c<public> := class(p(c)){}
    M2 := module:
        using{M1}
        p<public>(t:type) := class{V<public>:?c = false}

# Other order
rmq_l17o := module:
    M2 := module:
        using{M1}
        p<public>(t:type) := class{V<public>:?c = false}
    M1 := module:
        using{M2}
        c<public> := class(p(c)){}
