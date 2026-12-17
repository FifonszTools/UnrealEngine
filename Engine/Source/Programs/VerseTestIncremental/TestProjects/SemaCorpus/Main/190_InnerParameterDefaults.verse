# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Defaults of the parameters of a parameter that is a function.

IpdG()<transacts>:int = 1
IpdH(X:int):int = X
IpdF1(F(?A:int = 1):int):int = F(?A := 2)
IpdF3(F(?A:int = IpdG()):int)<transacts>:int = 1
IpdF4(F(?G(X:int):int = IpdH):int):int = 0
IpdF5(X:int, F(?A:int = X):int):int = F(?A := 2)
IpdF6(F(G(?A:int = 3):int):int):int = 0
IpdF7(F(?A:int = 1, ?B:float = 2.0):int, ?C:int = 3):int = F(?B := 1.0) + C
ipd_class := class:
    Y:int = 0
    M(F(?A:int = Y):int):int = F()
