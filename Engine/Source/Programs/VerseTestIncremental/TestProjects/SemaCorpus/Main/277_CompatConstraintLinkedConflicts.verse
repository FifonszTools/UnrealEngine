# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# What package Constraint constrains of each form here is as it is published: the
# conflict check of a definition with the name of a function that is linked by its type or by its qualifier.

# Overloads of a module, and one of the name in a module inside, with parameters of its own
lc_overloads<public> := module:
    LcTake<public>(X:int):int = X
    LcTake<public>(X:float):float = X
    lc_inner<public> := module:
        LcTake<public>(X:char):char = X
        LcOther<public>:int = 1
    # A method of the name
    lc_method_class<public> := class:
        LcTake<public>(X:logic):logic = X

# Functions with a qualifier, of one name
lc_qualified<public> := module:
    (lc_qualified:)LcOne<public>():int = 1
    (lc_qualified:)LcOne<public>(X:int):int = X
    lc_deeper<public> := module:
        (lc_deeper:)LcOne<public>(X:float):float = X

# A parameter and a local with the name of an overload of another module
lc_user<public> := module:
    LcTakes<public>(LcTake:int):int = LcTake
    LcHolds<public>():int =
        LcOne:int = 2
        LcOne
