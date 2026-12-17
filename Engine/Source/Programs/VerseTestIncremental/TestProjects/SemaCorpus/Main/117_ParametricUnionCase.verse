# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# `case` over an instance of a parametric union.

puc_option(t:type) := union{Some : t, None : void}
puc_either(a:type, b:type) := union{L : a, R : b}
puc_pair(t:type) := union{Pair : tuple(t, t), Nil : void}
puc_open(t:type) := union<open>{Some : t, None : void}

# Each variant of the value's instance, with a binding and with a value for the payload
PucBind(U:puc_option(int)):int =
    case(U):
        puc_option(int).Some(X : int) => X
        puc_option(int).None() => 0
PucValue(U:puc_option(int)):int =
    case(U):
        puc_option(int).Some(1) => 1
        puc_option(int).Some(X : int) => X
        puc_option(int).None() => 0

# Two type parameters, and a payload that is a tuple
PucEither(U:puc_either(int, float)):int =
    case(U):
        puc_either(int, float).L(X : int) => X
        puc_either(int, float).R(Y : float) => 0
PucPair(U:puc_pair(int)):int =
    case(U):
        puc_pair(int).Pair(A : int, B : int) => A + B
        puc_pair(int).Pair(1, B : int) => B
        puc_pair(int).Nil() => 0

# An arm of a wider instance matches by its tag
PucWider(U:puc_option(int)):int =
    case(U):
        puc_option(rational).Some(X : int) => X
        puc_option(comparable).None() => 0

# A wildcard, and an open union
PucWildcard(U:puc_option(int)):int =
    case(U):
        puc_option(int).Some(X : int) => X
        _ => 0
PucOpen(U:puc_open(int)):int =
    case(U):
        puc_open(int).Some(X : int) => X
        _ => 0

# The value is made in place, and is of a function of a type variable
PucMade():int =
    case(puc_option(int).Some(2)):
        puc_option(int).Some(X : int) => X
        puc_option(int).None() => 0
PucOf(U:puc_option(t), D:t where t:subtype(comparable)):t =
    case(U):
        puc_option(t).Some(X : t) => X
        puc_option(t).None() => D

# Nested instances
PucNested(U:puc_option(puc_option(int))):int =
    case(U):
        puc_option(puc_option(int)).Some(I : puc_option(int)) =>
            case(I):
                puc_option(int).Some(X : int) => X
                puc_option(int).None() => 0
        puc_option(puc_option(int)).None() => 0
