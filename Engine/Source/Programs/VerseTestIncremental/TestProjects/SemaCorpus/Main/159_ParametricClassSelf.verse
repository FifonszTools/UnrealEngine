# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# In the class of a parametric type: a method of the class named with no context, and `Self`, as a context, as a value and as an argument.

pcs_self := module:
    pcs_box(t:type) := class:
        Value:t
        var Count:int = 0
        Get():t = Value
        Twice():tuple(t, t) = (Get(), Self.Get())
        Field():t = Self.Value
        Me():pcs_box(t) = Self
        Pick(X:u, Y:t where u:type):u = X
        First():int = Pick(1, Value)
        Second():t = Self.Pick(Value, Value)
        Bump()<transacts>:int =
            set Count += 1
            set Self.Count += 1
            Count
        Use(Other:pcs_box(t)):t = Other.Value
        Same():t = Use(Self)
    pcs_face(t:type) := interface:
        Get():t
        Both():tuple(t, t) = (Get(), Self.Get())
    pcs_base(t:type) := class:
        Held:t
        Read():t = Held
    pcs_derived(t:type) := class(pcs_base(t)):
        Mine():t = Self.Read()
    Call(B:pcs_box(int)):int = B.Twice()(0) + B.First()
