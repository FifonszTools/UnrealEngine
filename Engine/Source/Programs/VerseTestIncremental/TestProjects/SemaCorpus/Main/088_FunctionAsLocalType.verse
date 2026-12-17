# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# A closed function as the type of a local: the value is of the function's parameter type and the local of its result type. Constant and `var`, with one parameter and two, the local read, set and passed on. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

FaltToFloat(X:int)<closed><computes>:float = 1.0

FaltFirst(X:int, Y:int)<closed><computes>:int = X

FaltSame(X:int)<closed><computes>:int = X

FaltTake(X:float):float = X

FaltLocal():void =
    X:FaltToFloat = 1

FaltRead():float =
    X:FaltToFloat = 1
    X

FaltVar():void =
    var X:FaltToFloat = 1
    set X = 2

FaltVarRead():float =
    var X:FaltToFloat = 1
    X

FaltPair():void =
    X:FaltFirst = (1, 2)

FaltPairRead():int =
    X:FaltFirst = (1, 2)
    X + 1

FaltArgument():float =
    X:FaltToFloat = 3
    FaltTake(X)

FaltTwo():int =
    X:FaltSame = 1
    Y:FaltSame = X
    X + Y

FaltFromParameter(P:int):float =
    X:FaltToFloat = P
    X

FaltInBlock():float =
    block:
        X:FaltToFloat = 1
        X

FaltInIf(P:int):float =
    if (P > 0):
        X:FaltToFloat = P
        X
    else:
        0.0

falt_class := class:
    FaltMember<internal>(X:int)<closed><computes>:float = 1.0

    FaltOfMember():float =
        X:FaltMember = 1
        X

FaltParameterArray(T:u where u:subtype(type)):void =
    X:[]T = array{}

FaltParameterOption(T:u where u:subtype(type)):void =
    X:?T = false
