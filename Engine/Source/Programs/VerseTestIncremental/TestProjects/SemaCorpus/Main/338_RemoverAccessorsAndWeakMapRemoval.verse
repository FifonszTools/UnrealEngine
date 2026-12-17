# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# `set W[K] : false` of a weak map that is no `var` of a module, in a function with `predicts`, and of a member whose accessors have a remover (`Attributes/122_AttributeArgumentClasses.verse`). Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

using{/UnrealEngine.com/SemaCorpusAttributes}

# Of a local weak map: a call of the built-in function that removes a key of a weak map
WmrLocal()<transacts>:void =
    var W:weak_map(int, string) = map{1 => "a", 2 => "b"}
    set W[1] : false

# The key is an expression, and the weak map is a copy of a parameter
WmrCopy(W:weak_map(int, string), K:int)<transacts>:weak_map(int, string) =
    var Copy:weak_map(int, string) = W
    set Copy[K + 1] : false
    Copy

# Of a weak map that is a `var` member, in a method and through a value
wmr_holder := class:
    var W:weak_map(int, string) = map{}
    Drop(K:int)<transacts>:void =
        set W[K] : false

WmrMember(H:wmr_holder)<transacts>:void =
    set H.W[1] : false

# Of a map that is the value of a weak map: the function that removes a key of a map
WmrNestedMap()<transacts><decides>:void =
    var W:weak_map(int, [int]int) = map{1 => map{1 => 10, 2 => 20}}
    set W[1][1] : false

# Of a map in an array that is the value of a weak map
WmrNestedArray()<transacts><decides>:void =
    var W:weak_map(int, [][int]int) = map{1 => array{map{1 => 10, 2 => 20}}}
    set W[1][0][2] : false

# Of a map in a member of a struct that is the value of a weak map
wmr_value := struct<computes>:
    Data:[int]int = map{}

WmrNestedStruct()<transacts><decides>:void =
    var W:weak_map(int, wmr_value) = map{1 => wmr_value{Data := map{1 => 10}}}
    set W[1].Data[1] : false

# In a clause of an `if`, which undoes it where the clause fails
WmrIf()<transacts>:void =
    var W:weak_map(int, string) = map{1 => "a"}
    if (set W[1] : false; false?) {}

# In a function with `predicts`: of a map and of a weak map
WmrPredictsMap(M:[int]int, K:int)<transacts><predicts>:[int]int =
    var Copy:[int]int = M
    set Copy[K] : false
    Copy

WmrPredictsWeak(W:weak_map(int, int), K:int)<transacts><predicts>:weak_map(int, int) =
    var Copy:weak_map(int, int) = W
    set Copy[K] : false
    Copy

# Of a member with accessors that has a remover: of a key of its map, and of a key of a map in it
WmrAccessors(Object:aa_with_remover)<transacts>:void =
    set Object.AaEntries["a"] : false

WmrAccessorsNested(Object:aa_with_remover)<transacts><decides>:void =
    set Object.AaEntries["a"][1] : false
