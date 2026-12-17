# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Uses, in a body, of definitions of the libraries that have an attribute that is a call of a constructor function, `@doc("..")`.

la_uses := module:
    using { /Verse.org/Random }
    Roll()<transacts>:int = GetRandomInt(1, 6)
    RollFloat()<transacts>:float = GetRandomFloat(0.0, 1.0)
    Both(A:[]int, B:[]int)<computes>:[]int = Concatenate(array{A, B})
