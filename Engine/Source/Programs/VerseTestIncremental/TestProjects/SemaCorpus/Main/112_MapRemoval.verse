# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# `set M[K] : false`: the call that removes a key of a map. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# `set M[K] : false` of a local map: a call of the built-in function that removes a key
MrLocal()<transacts>:void =
    var M:[int]string = map{1 => "a", 2 => "b"}
    set M[1] : false

# The key is an expression
MrKeyExpr(K:int)<transacts>:void =
    var M:[int]int = map{1 => 2}
    set M[K + 1] : false

# Of a map in a map
MrNested()<transacts><decides>:void =
    var M:[int][string]int = map{1 => map{"a" => 2}}
    set M[1]["a"] : false

# Of a `var` member, in a method and through a value
mr_class := class:
    var Data:[int]string = map{}
    Drop(K:int)<transacts>:void =
        set Data[K] : false

MrMember(C:mr_class)<transacts>:void =
    set C.Data[1] : false

# Of a member of a struct in a `var`
mr_struct := struct<computes>:
    Data:[int]string = map{}

MrStruct()<transacts>:void =
    var S:mr_struct = mr_struct{}
    set S.Data[1] : false

# In a clause of an `if`
MrIf()<transacts>:void =
    var M:[string]int = map{}
    if (M["a"]):
        set M["a"] : false
