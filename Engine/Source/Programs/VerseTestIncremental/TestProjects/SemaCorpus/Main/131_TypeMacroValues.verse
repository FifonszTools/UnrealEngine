# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# `type{..}` of a function as a value in a body, where a type is joined with it: the function has the name `_` or any other, parameters with and with no name, effects, and no body. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

tmv_class := class<castable>{}

TmvJoin(P:castable_subtype(tmv_class), X:int):void =
    T := if (X > 0) then P else type{_():void}

TmvJoinFirst(P:castable_subtype(tmv_class), X:int):void =
    T := if (X > 0) then type{_():void} else P

TmvParameters(P:castable_subtype(tmv_class), X:int):void =
    T := if (X > 0) then P else type{_(A:int, B:float)<transacts>:int}
    U := if (X > 1) then type{_(:int):int} else type{_(:float)<computes>:void}
    V := if (X > 2) then type{_(:tmv_class)<decides><transacts>:tmv_class} else P

TmvNamed(P:castable_subtype(tmv_class), X:int):void =
    T := if (X > 0) then P else type{Named(:int):void}

TmvInBlock(P:castable_subtype(tmv_class), X:int):void =
    if (X > 3):
        W := if (X > 4) then type{_(:[]int):?int} else P
