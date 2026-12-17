# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# String interpolation in a body: the desugarer makes a call of `ToString` of each interpolant and a `+` between the parts.

si_strings := module:
    One(X:int):string = "X is {X}"
    Three(X:int, Y:float):string = "{X} and {Y} and {X}"
    Nested(S:string):string = "a {"b {S} c"} d"
    Empty():string = "no interpolant {} here"
    Char():string = "a tab {'\t'} there"

    si_named := class:
        Name:string = "n"
        Label():string = "name {Name}"
        Both(Other:si_named):string = "{Label()} with {Other.Label()}"

    Local():string =
        A := 1
        B := "b"
        var C:string = "c {A}"
        set C = "{C} {B}"
        C
