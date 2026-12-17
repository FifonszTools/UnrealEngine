# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# A binding with no type of its own in a pattern of a `case` over a union, which matches the payload with its value and
# binds it, and arms of a `case` over a union with the `ignore_unreachable` attribute.

ucb_u := union{N : int, S : string, V : void}
ucb_p := union{N : int, P : tuple(int, string), V : void}
ucb_q(t:type) := union{Some : t, None : void}
ucb_e := union{P : void}
ucb_d := union{P : void, Q : void}
ucb_i := union{P : int, Q : void}

# The binding has the type of the payload
UcbBindAndMatch(U:ucb_u):int =
    case(U):
        ucb_u.N(X := 9) => X
        ucb_u.N(Numb : int) => Numb + 10
        ucb_u.S(T := "a") => 1
        ucb_u.S(T : string) => T.Length
        ucb_u.V() => 0
UcbEmptyArms(U:ucb_u):void =
    case(U):
        ucb_u.N(X := 9) =>
        ucb_u.N(Numb : int) =>
        _ =>
UcbSet(U:ucb_u):int =
    var Res : int = 0
    case(U):
        ucb_u.N(X := 9) => set Res = X
        _ => set Res = 1
    Res
UcbString(U:ucb_u):string =
    case(U):
        ucb_u.S(T := "a") => T
        _ => "b"

# The elements of a payload that is a tuple
UcbTuple(U:ucb_p):int =
    case(U):
        ucb_p.P(X := 9, S : string) => X
        ucb_p.P(X := 1, S := "b") => X
        ucb_p.P(A : int, B : string) => A
        ucb_p.N(X := 9) => X
        _ => 0

# A variant of an instance of a parametric union
UcbInstance(U:ucb_q(int)):int =
    case(U):
        ucb_q(int).Some(X := 9) => X
        ucb_q(int).Some(Y : int) => Y
        ucb_q(int).None() => 0

# After the arm that binds the whole payload
UcbAfter(U:ucb_u):int =
    case(U):
        ucb_u.N(Numb : int) => Numb
        ucb_u.S(T : string) => 1
        ucb_u.V() => 0
        ucb_u.N(X := 9) => X

# Arms with `ignore_unreachable`: after all variants are covered, a variant again, and a payload again
UcbIgnoreWildcard(U:ucb_e):void =
    case(U):
        ucb_e.P() =>
        @ignore_unreachable _=>
UcbIgnoreVariant(U:ucb_d):void =
    case(U):
        ucb_d.P() =>
        ucb_d.Q() =>
        @ignore_unreachable ucb_d.P() =>
        @ignore_unreachable _=>
UcbIgnorePayload(U:ucb_i):int =
    case(U):
        ucb_i.P(1) => 1
        @ignore_unreachable ucb_i.P(1) => 2
        ucb_i.P(X : int) => X
        @ignore_unreachable ucb_i.P(Y : int) => Y
        ucb_i.Q() => 0
