# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# A name of functions that is used before a function of that name is written in the same body: the use means the functions written before it. A function of the module and a method used before an overload written in the body, as a call, in a function written in the body, as a value and in a block; an overload written in the body used before the next one; two overloads of the module with a third in the body; an overload written in a block further in; and a method called through `Self`.

NuModuleFunction(Y:float):int = 0
NuBeforeOverload(X:int):int =
    R := NuModuleFunction(1.0)
    NuModuleFunction(Y:int):int = Y
    R + NuModuleFunction(X)

nu_class := class:
    Pick(Y:float):int = 0
    BeforeOverload(X:int):int =
        R := Pick(1.0)
        Pick(Y:int):int = Y
        R + Pick(X)
    ThroughSelf(X:int):int =
        R := Self.Pick(1.0)
        Pick(Y:int):int = Y
        R + Pick(X)

NuBetweenOverloads(X:int):int =
    Pick(Y:int):int = Y
    R := Pick(X)
    Pick(Y:float):int = 0
    R + Pick(1.0)

NuInNested(Y:float):int = 0
NuInNestedFunction(X:int):int =
    Call():int = NuInNested(1.0)
    NuInNested(Y:int):int = Y
    Call() + NuInNested(X)

NuAsValue(Y:float):int = 0
NuApply(H(:float):int):int = H(1.0)
NuValueBeforeOverload(X:int):int =
    R := NuApply(NuAsValue)
    NuAsValue(Y:int):int = Y
    R + NuAsValue(X)

NuTwo(Y:float):int = 0
NuTwo(Y:string):int = 1
NuThirdOverload(X:int):int =
    R := NuTwo(1.0) + NuTwo("a")
    NuTwo(Y:int):int = Y
    R + NuTwo(X)

NuBlock(Y:float):int = 0
NuUseInBlock(X:int):int =
    R := block:
        NuBlock(1.0)
    NuBlock(Y:int):int = Y
    R + NuBlock(X)

NuInner(Y:float):int = 0
NuOverloadInBlock(X:int):int =
    R := NuInner(1.0)
    block:
        NuInner(Y:int):int = Y
        R + NuInner(X)

NuThree(Y:string):int = 2
NuThreeOverloads(X:int):int =
    A := NuThree("a")
    NuThree(Y:int):int = Y
    B := NuThree(X) + NuThree("b")
    NuThree(Y:float):int = 0
    A + B + NuThree(1.0)
