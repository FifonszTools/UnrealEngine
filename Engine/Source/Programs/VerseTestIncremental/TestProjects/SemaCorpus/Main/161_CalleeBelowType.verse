# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

cbt_callee := module:
    c := class:
        Value:int = 0

    # A value of `false` is below `type`: what is called is a cast
    CastOfFalse(X:false):void =
        X(1)

    CastOfFalseToInt(X:false):int =
        X(1)

    CastOfFalseToClass(X:false, Y:false):c =
        X(Y)

    CallOfFunction(X:int->int):int =
        X(1)
