# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

pt_values := module:
    # A type parameter of a parametric type is a value in the bodies and defaults of its class: the type of types of
    # its type variable
    pt_base := class<concrete><castable>{}

    pt_plain(t:type) := class:
        AsDefault:type = t
        AsResult():type = t
        Same(A:t):t = A
        Maybe(A:t):?t = option{A}
        InLocal():void =
            Y:type = t
            Z:?t = false

    pt_two(t:type, u:type) := class:
        Both():tuple(type, type) = (t, u)
        Elements():[]type = array{t, u}

    pt_bounded(t:subtype(pt_base)) := class:
        Bound():subtype(pt_base) = t

    pt_castable(t:castable_subtype(pt_base)) := class:
        Cast(A:pt_base)<decides>:pt_base = t[A]
        Bound():castable_subtype(pt_base) = t

    pt_concrete(t:concrete_subtype(pt_base)) := class:
        Bound():concrete_subtype(pt_base) = t
        Make(u:concrete_subtype(pt_base)):pt_base = u{}
        MakeOfBound():pt_base = Make(t)

    pt_inner(u:type) := class{}
    pt_outer(t:type) := class:
        OfInner():type = pt_inner(t)

    pt_interface(t:type) := interface:
        AsResult():type = t

    pt_struct(t:type) := struct:
        AsDefault:type = t
