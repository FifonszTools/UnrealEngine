# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

where_in_bodies := module:
    WibIdentity(t:type, X:t):t = X

    # `type{..}` of a definition with a `where`, written in a body: the type is the range the comparisons leave
    WibBoth():int = WibIdentity(type{Y:int where Y >= 1, Y <= 2}, 1)

    WibFlipped():int = WibIdentity(type{Y:int where 1 <= Y, 2 >= Y}, 1)

    WibStrict():int = WibIdentity(type{Y:int where Y > 0, Y < 10}, 1)

    WibNarrowest():int = WibIdentity(type{Y:int where Y > 1, Y > 3, Y < 9, Y < 7}, 6)

    WibNegative():int = WibIdentity(type{Y:int where Y >= -5, Y <= -1}, -2)

    WibFloat():float = WibIdentity(type{Y:float where Y >= 1.0, Y <= 2.0}, 1.5)

    WibFloatStrict():float = WibIdentity(type{Y:float where Y > 0.0}, 1.5)

    WibFloatInf():float = WibIdentity(type{Y:float where -Inf < Y, Y < Inf, Y <= 0.0}, -1.5)

    # As the type of a local
    WibLocal():int =
        X:type{Y:int where Y >= 1, Y <= 2} = 1
        X

    # Two of one name in one body, each in the scope of its `type{..}`
    WibTwo(P:logic):int =
        A := WibIdentity(type{Y:int where Y >= 1, Y <= 2}, 1)
        B := if (P?) then WibIdentity(type{Y:int where Y >= 1, Y <= 3}, 3) else WibIdentity(type{Z:int where Z >= 3}, 4)
        A + B

    wib_box(t:type) := class:
        var Value:t

    WibMakeBox(t:type, X:t)<transacts>:wib_box(t) = wib_box(t):
        Value := X

    WibSet()<transacts>:void =
        Box := WibMakeBox(type{Y:int where Y >= 1, Y <= 2}, 1)
        set Box.Value = 2

    wib_class := class:
        Method():int = WibIdentity(type{Y:int where Y >= 1, Y <= 2}, 1)

    # Used before the function it calls is written
    WibBefore():int = WibAfter(type{Y:int where Y >= 1}, 1)

    WibAfter(t:type, X:t):t = X
