# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# An instance, at runtime, of a type that is one of two classes, one of them an instance of a parametric class made by a call
ri_base<public>(t:type) := class:
    Value<public>:int = 1
    Maybe<public>:?t = false

ri_sub<public> := class(ri_base(int)){}

ri_parametric_sub<public>(t:type) := class(ri_base(t)){}

RiEither<public>(P:logic):ri_base(int) =
    T := if (P?) then ri_base(int) else ri_sub
    T{}

RiOtherOrder<public>(P:logic):ri_base(int) =
    T := if (P?) then ri_sub else ri_base(int)
    T{}

RiTwoInstances<public>(P:logic):ri_base(int) =
    T := if (P?) then ri_base(int) else ri_parametric_sub(int)
    T{}

RiUsed<public>(P:logic):int =
    T := if (P?) then ri_base(int) else ri_sub
    T{}.Value
