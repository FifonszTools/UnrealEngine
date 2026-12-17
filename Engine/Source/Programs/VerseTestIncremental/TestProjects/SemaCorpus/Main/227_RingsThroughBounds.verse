# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Instances of a parametric type whose bound is a class, an interface, comparable or a castable class, where the argument is within the bound only by its super types and the instance is written in a member of the bound class, of the argument's base or of the argument itself, each also with the definitions in another order. Each program is in a module of its own. Every definition here is valid.

# A member of the bound class holds an instance over its subclass
rbd_k1 := module:
    p(t:subtype(b)) := class{}
    b := class{X:?p(d) = false}
    d := class(b){}

# Subclass first
rbd_k1o := module:
    d := class(b){}
    b := class{X:?p(d) = false}
    p(t:subtype(b)) := class{}

# Subclass last, parametric type last
rbd_k1p := module:
    b := class{X:?p(d) = false}
    d := class(b){}
    p(t:subtype(b)) := class{}

# A member of a class holds an instance over the class, the bound an interface the class implements
rbd_k2 := module:
    i := interface{}
    p(t:subtype(i)) := class{}
    c := class(i){X:?p(c) = false}

# Class first
rbd_k2o := module:
    c := class(i){X:?p(c) = false}
    p(t:subtype(i)) := class{}
    i := interface{}

# The bound is comparable, the class unique through its base
rbd_k3 := module:
    p(t:subtype(comparable)) := class{}
    b := class<unique>{}
    c := class(b){X:?p(c) = false}

# Class first
rbd_k3o := module:
    c := class(b){X:?p(c) = false}
    b := class<unique>{}
    p(t:subtype(comparable)) := class{}

# A map keyed by the class that is unique through its base, in a member of the base
rbd_k4 := module:
    b := class<unique>{M:[c]int = map{}}
    c := class(b){}

# Other order
rbd_k4o := module:
    c := class(b){}
    b := class<unique>{M:[c]int = map{}}

# Castable_subtype bound, the class castable through its base, in a member of the base
rbd_k5 := module:
    p(t:castable_subtype(b)) := class{}
    b := class<castable>{X:?p(c) = false}
    c := class(b){}

# Other order
rbd_k5o := module:
    c := class(b){}
    b := class<castable>{X:?p(c) = false}
    p(t:castable_subtype(b)) := class{}

# A method's where bound is a subclass of the method's class, called in a default of a sibling
rbd_k6 := module:
    b := class{F(X:t where t:subtype(d)):t = X}
    d := class(b){}

# Other order
rbd_k6o := module:
    d := class(b){}
    b := class{F(X:t where t:subtype(d)):t = X}

# A signature at module scope holds an instance over a class whose base holds the function's type
rbd_k7 := module:
    p(t:subtype(b)) := class{}
    F(X:p(d)):void = {}
    b := class{G:?type{_(:p(d)):void} = false}
    d := class(b){}

# Other order
rbd_k7o := module:
    d := class(b){}
    b := class{G:?type{_(:p(d)):void} = false}
    F(X:p(d)):void = {}
    p(t:subtype(b)) := class{}

# The argument is outside the bound until the override of a subclass is linked
rbd_k9 := module:
    p(t:subtype(b)) := class{}
    b := class{X:?p(b) = false}

# The half with the instance in a body
rbd_k13 := module:
    p(t:subtype(b)) := class{}
    b := class{F():void = { X:?p(d) = false }}
    d := class(b){}

# Data of a module whose type is an instance over a class under the bound, written first
rbd_k14 := module:
    D:?p(d) = false
    p(t:subtype(b)) := class{}
    d := class(b){}
    b := class{}
