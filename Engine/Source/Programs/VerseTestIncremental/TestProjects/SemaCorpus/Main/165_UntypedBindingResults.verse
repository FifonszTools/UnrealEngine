# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Results of an arm of a `case` that use a binding with no type of its own in an operator, a call, an array, a condition
# and a definition: the binding has the type of the payload of its variant.

ubr_u := union{N : int, S : string, V : void}
UbrNext(X:int):int = X + 1

UbrSum(U:ubr_u):int =
    case(U):
        ubr_u.N(X := 9) => X + 1
        _ => 0

UbrCall(U:ubr_u):int =
    case(U):
        ubr_u.N(X := 9) => UbrNext(X)
        _ => 0

UbrArray(U:ubr_u):[]int =
    case(U):
        ubr_u.N(X := 9) => array{X}
        _ => array{}

UbrIf(U:ubr_u):int =
    case(U):
        ubr_u.N(X := 9) => if (X > 3) then 1 else 2
        _ => 0

UbrLocal(U:ubr_u):int =
    case(U):
        ubr_u.N(X := 9) =>
            L := X
            L
        _ => 0
