# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# `type{..}` as the type of a local: the type of a function, `type{_(:t):u}`, and a range of numbers, `type{X:t where ..}`, alone and under a type former. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

TmlInc(X:int):int = X

TmlPure(X:int)<computes>:int = X

TmlSecond(X:int, Y:float):float = Y

TmlOne():int = 1

TmlFirst(Xs:[]int):?int = false

# The type of a function
TmlFunction():void =
    X:type{_(:int):int} = TmlInc

TmlEffect():void =
    X:type{_(:int)<computes>:int} = TmlPure

TmlTwoParameters():void =
    X:type{_(:int, :float):float} = TmlSecond

TmlNamedParameter():void =
    X:type{_(A:int):int} = TmlInc

TmlNoParameter():void =
    X:type{_():int} = TmlOne

TmlFormers():void =
    X:type{_(:[]int):?int} = TmlFirst

# The local is called
TmlCalled():int =
    X:type{_(:int):int} = TmlInc
    X(1)

# Under a type former
TmlOption():void =
    X:?type{_(:int):int} = option{TmlInc}

# A range of numbers
TmlIntRange():void =
    X:type{_X:int where 0 <= _X, _X < 256} = 5

TmlFloatRange():void =
    X:type{_X:float where 0.0 <= _X} = 5.0

TmlVarRange():void =
    var X:type{_X:int where 0 <= _X} = 5
    set X = 6

TmlArrayOfRange():void =
    X:[]type{_X:int where 0 <= _X} = array{1, 2}
