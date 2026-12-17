# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# What the definitions of package Constraint constrain: parametric types, qualified names and overloads, each as published.

# A class in a function with no parameter is the class of a parametric type, named `cr_none()`
cr_none<public>() := class:
    A<public>:int = 0
cr_none_struct<public>() := struct:
    B<public>:int = 0

# A parametric union whose variants name no type variable, and a parametric class beside it
cr_choice<public>(t:type) := union:
    Count:int
    Nothing:void
cr_box<public>(t:type) := class:
    Size<public>:int = 0

# A module with a qualifier, and the definitions in it
cr_outer<public> := module:
    (cr_outer:)cr_inner<public> := module:
        cr_leaf<public> := class:
            Depth<public>:int = 0
        Inside<public>():int = 1

# A class, an enumeration and a data definition with a qualifier
cr_names<public> := module:
    (cr_names:)cr_kind<public> := enum:
        First
        Second
    (cr_names:)cr_item<public> := class:
        Kind<public>:cr_kind = cr_kind.First
    (cr_names:)Limit<public>:int = 3

# Functions that are linked by their types: overloads whose signatures name each other's types and their own
cr_left<public> := class:
    Value<public>:int = 0
cr_right<public> := class:
    Value<public>:float = 0.0
CrTurn<public>(X:cr_left):cr_right = cr_right{}
CrTurn<public>(X:cr_right):cr_left = cr_left{}
