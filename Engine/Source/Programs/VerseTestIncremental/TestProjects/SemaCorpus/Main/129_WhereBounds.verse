# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# The bounds of a `where` in a `type{..}`: `Inf` by its qualified name, on either side of a comparison and with a `-`, beside a literal bound and a plain `Inf`. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

wb_below_inf := type{_X:float where _X <= (/Verse.org/Verse:)Inf}
wb_inf_above := type{_X:float where (/Verse.org/Verse:)Inf >= _X, 0.0 <= _X}
wb_above_negative_inf := type{_X:float where _X >= -(/Verse.org/Verse:)Inf, _X < 1.0}
wb_between := type{_X:float where -Inf <= _X, _X <= (/Verse.org/Verse:)Inf}

WbBelowInf:wb_below_inf = 1.0
WbInfAbove:wb_inf_above = 2.0
WbAboveNegativeInf:wb_above_negative_inf = 0.5
WbBetween:wb_between = 3.0

WbClamp(X:wb_inf_above):wb_below_inf = X
WbUse():float = WbClamp(WbInfAbove) + WbBetween

# A `block` as an argument of an archetype, which stays where it is written: before, between and after the definitions, with a call, with a local of its own, and in an archetype that is itself the value of an argument.

ab_point := class:
    X:int = 0
    Y:int = 0

ab_pair := class:
    First:ab_point = ab_point{}
    Second:ab_point = ab_point{}

AbOne():int = 1

AbEmptyBlock():ab_point = ab_point{block{}}
AbBlockFirst():ab_point = ab_point{block{AbOne()}; X := 1}
AbBlockBetween():ab_point = ab_point{X := 1; block{AbOne()}; Y := 2}
AbBlockLocal():ab_point =
    ab_point:
        X := 1
        block:
            Z := AbOne()
            Z + 1
        Y := 2
AbBlockNested():ab_pair = ab_pair{First := ab_point{block{AbOne()}; X := 3}; block{AbOne()}}

# `let` as an argument of an archetype: its definitions are locals of the archetype, read by the arguments after it and by an archetype under one of them.

AbLet():ab_point = ab_point{let{A := 1}; X := A}
AbLetTwo():ab_point = ab_point{let{A := AbOne(); B := A + 1}; X := A; Y := B}
AbLetEmpty():ab_point = ab_point{let{}; X := 1}
AbLetTyped(P:int):ab_point =
    ab_point:
        let:
            A:int = P + 1
            B := A * 2
        X := A
        Y := B
AbLetNested():ab_pair = ab_pair{let{A := 4}; First := ab_point{X := A}; Second := ab_point{let{C := A + 1}; Y := C}}
