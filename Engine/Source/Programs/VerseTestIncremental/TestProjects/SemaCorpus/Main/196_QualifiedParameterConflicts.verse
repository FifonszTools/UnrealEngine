# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Parameters with a qualifier whose name a scope around has, and that are in no conflict.

# The class has the name from its super class
qpc_base := class:
    X:int = 0
qpc_sub := class(qpc_base):
    F((qpc_sub:)X:int):int = 0

# `local` in a method of a class that has the name
qpc_local := class:
    X:int = 0
    F((local:)X:int):int = (local:)X

# A parameter of a parameter that is a function
qpc_inner := class:
    X:int = 0
    F(G((qpc_inner:)X:int):int):int = 0
