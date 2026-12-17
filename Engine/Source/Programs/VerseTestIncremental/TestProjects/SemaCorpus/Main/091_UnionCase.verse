# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# `case` over a union: variants as patterns, payloads that are bound and payloads that are matched against values.

unc_shape := union{Empty : void, Leaf : int, Pair : tuple(int, int), Name : string, Next : unc_shape}
unc_open := union<open>{A : int, B : void}

# Every variant, each with its payload bound
UncSum(S:unc_shape):int =
    case (S):
        unc_shape.Empty() => 0
        unc_shape.Leaf(N : int) => N
        unc_shape.Pair(A : int, B : int) => A + B
        unc_shape.Name(T : string) => if (T = "a") then 1 else 2
        unc_shape.Next(Rest : unc_shape) => UncSum(Rest)

# A wildcard for the variants that are left
UncIsLeaf(S:unc_shape):logic =
    case (S):
        unc_shape.Leaf(N : int) => true
        _ => false

# The payload as a tuple
UncFirst(S:unc_shape):int =
    case (S):
        unc_shape.Pair(P : tuple(int, int)) => P(0)
        _ => 0

# A value of a variant, and a value beside a binding
UncValues(S:unc_shape):int =
    case (S):
        unc_shape.Leaf(1) => 10
        unc_shape.Leaf(2) => 20
        unc_shape.Pair(3, B : int) => B
        unc_shape.Name("a") => 30
        _ => 0

# Variants left with no wildcard: the `case` can fail
UncPartial(S:unc_shape)<decides><transacts>:int =
    case (S):
        unc_shape.Leaf(N : int) => N
        unc_shape.Empty() => 0

# An open union needs a wildcard
UncOpen(O:unc_open):int =
    case (O):
        unc_open.A(N : int) => N
        unc_open.B() => 0
        _ => -1

# A result that is a union
UncNext(S:unc_shape):unc_shape =
    case (S):
        unc_shape.Next(Rest : unc_shape) => Rest
        unc_shape.Leaf(N : int) => unc_shape.Leaf(N + 1)
        _ => unc_shape.Empty()

# A value of a union as the payload
unc_outer := union{None : void, Some : unc_open}
UncNested(U:unc_outer, W:unc_open):int =
    case (U):
        unc_outer.Some(unc_open.A(1)) => 1
        unc_outer.Some(unc_open.B()) => 2
        unc_outer.Some(W) => 3
        _ => 0

# Every variant, and then one of them with a value
UncAfter(O:unc_open, S:unc_shape):int =
    case (S):
        unc_shape.Empty() => 0
        unc_shape.Leaf(N : int) => N
        unc_shape.Pair(A : int, B : int) => A
        unc_shape.Name(T : string) => 1
        unc_shape.Next(Rest : unc_shape) => 2
        unc_shape.Leaf(2) => 3
