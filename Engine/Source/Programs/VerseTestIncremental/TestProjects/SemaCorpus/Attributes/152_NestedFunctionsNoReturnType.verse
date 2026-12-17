# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Functions written in the body of a function with no return type: of a constructor function, where one reads the parameter, has a function of its own and is called by another; and in a method of a parametric class, where one names the type parameter.

nr_class := class:
    A:int = 0
    B:int = 0

NrMake<constructor>(X:int) := nr_class:
    A := block:
        Inner(Y:int):int = Y + X
        Inner(1)
    B := block:
        Outer(Y:int):int = block:
            Inner(Z:int):int = Z
            Inner(Y)
        Other(Y:int):int = Outer(Y) + 1
        Other(X)

nr_parametric(t:type) := class:
    M(X:t):t =
        Inner(Y:t):t = Y
        Inner(X)
