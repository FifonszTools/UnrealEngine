# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# A `union` definition as a type: its access level and specifiers, its variants and their payload types, a union that names itself, payloads of other definitions, a union in a module, and a union as the type of data, of a parameter, of a result and of a member. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# Access levels and specifiers
und_shape<public> := union{Circle : float, Rect : tuple(float, float), Empty : void}
und_internal := union{N : int}
und_open<internal> := union<open>{N : int, S : string}
und_closed := union<closed>{N : int}
und_persistable := union<persistable>{N : int, S : string}
und_computes := union<computes>{N : int}
und_converges := union<converges>{N : int}
und_macro_public := union<public>{N : int}
und_macro_internal<public> := union<internal>{N : int}
und_persistable_payloads := union<persistable>{U : und_persistable, A : []und_persistable, O : ?int, V : void}

# A union that names itself, and two that name each other
und_rec := union{Leaf : int, Children : []und_rec, Next : ?und_rec, Again : und_rec}
und_a := union{B : und_b, V : void}
und_b := union{A : und_a, V : void}

# Payloads of other definitions
und_class := class{X : int = 0}
und_struct := struct{X : int = 0}
und_enum := enum{A, B}
und_alias := und_shape
und_payloads := union:
    C : und_class
    S : und_struct
    E : und_enum
    A : und_alias
    P : scope_parametric(int)
    U : scope_parametric(und_payloads)
    F : int->int
    M : [int]string

# A variant with the name of a definition around the union
und_names := union{und_class : int, UndData : void}

# A variant with a reserved name, qualified by its union
und_qualified := union{(und_qualified:)Self : int, V : void}

# In a module
und_module := module:
    inner<public> := union{N : int, O : und_shape}
    other := union{I : inner, J : und_module.inner}

# As a type
UndData : ?und_shape = false
UndArray : []und_rec = array{}
UndMap : [und_internal]int = map{}
UndInner : ?und_module.inner = false
UndId(X : und_shape) : und_shape = X
UndSecond(X : und_a, Y : und_b) : und_b = Y
UndSub(T : subtype(und_shape)) : void = {}
UndOver(X : und_shape) : int = 1
UndOver(X : und_internal) : int = 2
UndEqual(X : und_internal, Y : und_internal)<decides><transacts> : void =
    X = Y
und_holder := class:
    Shape : ?und_shape = false
    Shapes : []und_shape = array{}
    Get(X : und_shape) : und_shape = X
