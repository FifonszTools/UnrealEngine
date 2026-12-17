# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Values of a variant of an instance of a parametric union whose payload is itself an instance over the type parameter: the
# union itself, plain and under type formers, and another parametric union.

uip_r(t:type) := union{Cons : t, Rec : uip_r(t)}
uip_l(t:type) := union{Leaf : t, Opt : ?uip_l(t), Arr : []uip_l(t), Nil : void}
uip_q(t:type) := union{Some : t, None : void}
uip_h(t:type) := union{Inner : uip_q(t), Other : t}

UipRec : uip_r(int) = uip_r(int).Rec(uip_r(int).Cons(1))
UipRecTwice : uip_r(string) = uip_r(string).Rec(uip_r(string).Rec(uip_r(string).Cons("a")))
UipArr : uip_l(int) = uip_l(int).Arr(array{uip_l(int).Leaf(1), uip_l(int).Nil()})
UipOpt : uip_l(float) = uip_l(float).Opt(option{uip_l(float).Leaf(1.0)})
UipInner : uip_h(int) = uip_h(int).Inner(uip_q(int).Some(1))
UipMake(X:uip_r(string)):uip_r(string) = uip_r(string).Rec(X)
UipDepth(Z:uip_r(int)):int =
    case(Z):
        uip_r(int).Cons(N : int) => N
        uip_r(int).Rec(uip_r(int).Cons(1)) => 1
        uip_r(int).Rec(R : uip_r(int)) => UipDepth(uip_r(int).Rec(R))
UipInnerValue(Z:uip_h(int)):int =
    case(Z):
        uip_h(int).Inner(uip_q(int).Some(1)) => 1
        uip_h(int).Inner(Q : uip_q(int)) => 0
        uip_h(int).Other(N : int) => N
