# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# `Inf` and `NaN`, the data the language itself defines, as values: in a body, as the value of data of a module and of a class, as an operand, an argument and an element, and with a qualifier. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

IanTake(X:float):float = X

IanInf():float = Inf

IanNaN():float = NaN

IanNegative():float = -Inf

IanLocals():void =
    X := NaN
    Y:float = Inf

IanSum():float = Inf + 1.0

IanProduct():float = NaN * 2.0

IanArgument():float = IanTake(Inf)

IanCompare()<decides>:void =
    Inf > 0.0

IanElements():[]float = array{Inf, NaN, -Inf}

IanQualified():float = (/Verse.org/Verse:)Inf

IanRange():void =
    X:type{_X:float where 0.0 <= _X} = Inf

# As the value of data of a module and of a class
IanData:float = Inf

IanNegativeData:float = -Inf

IanClass := class:
    X:float = NaN
