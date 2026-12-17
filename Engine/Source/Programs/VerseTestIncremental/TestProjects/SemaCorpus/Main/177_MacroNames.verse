# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

mn_names := module:
    mn_class := class:
        A:int = 0

    mn_other := class:
        X:int = 0

    # A macro call whose name is no identifier: the name is analyzed in the scope the macro is in
    MnParenthesized():mn_class = (mn_class){A := 1}

    MnBlock():mn_class = (block{T := 1; mn_class}){}

    MnBlockArgument():mn_class = (block{T := 2; mn_class}){A := block{U := 6; U}}

    MnIf(B:logic):mn_class = (if (B?) then mn_class else mn_class){A := 2}

    MnIfLocal(P:?int):mn_class = (if (Q := P?) then mn_class else mn_class){A := 3}

    MnTwo():int =
        First := (block{T := 1; mn_class}){A := 4}
        Second := (block{T := 5; mn_class}){A := 7}
        First.A + Second.A

    # The context of a `using` in a body is analyzed in the scope the `using` is in
    MnUsing():int =
        V := mn_other{X := 1}
        using{V}
        X

    MnUsingInBlock(B:logic):int =
        if (B?):
            W := mn_other{X := 2}
            using{W}
            X
        else:
            0
