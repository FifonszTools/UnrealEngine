# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# A method with type variables of the class of a parametric type, called on an instance: the arguments of the instance are in its type, and its own type variables are instantiated at the call.

im_methods := module:
    im_box(t:type) := class:
        Value:t
        Pick(X:u, Y:t where u:type):u = X
        Pair(X:u where u:type):tuple(t, u) = (Value, X)
    im_base := class{}
    im_derived := class<castable>(im_base){}
    im_holder(t:type) := class:
        Take(Type:castable_subtype(im_base)):int = 42
    im_inner(t:type) := class:
        Held:t
        Same(X:v where v:type):v = X
    First():string =
        B:im_box(int) = im_box(int){Value := 1}
        B.Pick("a", 2)
    Second():int =
        B:im_box(int) = im_box(int){Value := 1}
        P:tuple(int, string) = B.Pair("b")
        P(0)
    Third():int =
        H:im_holder(float) = im_holder(float){}
        H.Take(im_derived)
    Fourth(B:im_box(im_inner(int))):tuple(im_inner(int), int) = B.Pair(1)
