# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

mutable_struct<public><native> := struct<computes><persistable>:
    X<public><native>:int = 0

mutable_wrapper_struct<public><native> := struct<computes><persistable>:
    Struct<public><native>:mutable_struct = mutable_struct{}

# Holds a container, so is not a map key.
mutable_array_struct<public><native> := struct<computes>:
    Values<public><native>:[]int = array{}

# One native field of each persistable type, plus a non-native field.
native_persistable_fields<public><native> := struct<computes><persistable>:
    Logic<public><native>:logic = false
    Integer<public><native>:int = 0
    Float<public><native>:float = 0.0
    Char<public><native>:char = 'a'
    Char32<public><native>:char32 = 0u0041
    String<public><native>:string = ""
    Option<public><native>:?int = false
    Tuple<public><native>:tuple(int, float) = (0, 0.0)
    CharPair<public><native>:tuple(char, char) = ('a', 'b')
    Enum<public><native>:native_persistable_enum1 = native_persistable_enum1.A
    Array<public><native>:[]int = array{}
    Map<public><native>:[string]int = map{}
    Struct<public><native>:mutable_struct = mutable_struct{}
    StructArray<public><native>:[]mutable_struct = array{}
    # Not a container: comparing native structs with non-native container fields raises a runtime error.
    NonNative<public>:int = 0

@predicts_compatible
native_deeply_mutable<public><native> := class:
    var Array<public><native><predicts>:[]int = array{}
    var String<public><native>:string = ""
    var Map<public><native><predicts>:[int]int = map{}
    var Struct<public><native>:mutable_struct = mutable_struct{}

    var ArrayArray<public><native><predicts>:[][]int = array{}
    var MapArray<public><native><predicts>:[int][]int = map{}
    var MapMap<public><native><predicts>:[int][int]int = map{}
    var MapMapMap<public><native><predicts>:[int][int][int]int = map{}
    var OptionMap<public><native>:[?int]int = map{}
    var StructStruct<public><native>:mutable_wrapper_struct = mutable_wrapper_struct{}

    # Observe native struct state that is not represented by a reflected field.
    MakeStructWithUnreflectedValue<public><native>(Value:int)<computes>:mutable_struct
    GetUnreflectedValue<public><native>(Value:mutable_struct)<computes>:int

    # Native code can remove an element; Verse itself cannot. An array element is removed in place, keeping the
    # container's storage; a string, being copy-on-write, keeps its storage only when it owns its payload alone; a map
    # key is removed by rebuilding the map, which keeps its insertion order.
    RemoveArrayElement<public><native>(Index:int)<transacts>:void
    RemoveStringChar<public><native>(Index:int)<transacts>:void
    RemoveMapKey<public><native>(Key:int)<transacts>:void
    RemoveArrayArrayElement<public><native>(Index:int)<transacts>:void
    RemoveMapArrayKey<public><native>(Key:int)<transacts>:void

    # Deterministic storage tests: reserve before taking the reference, then append with or without reallocation.
    ReserveArray<public><native>(Capacity:int)<transacts>:void
    AppendArrayElement<public><native>(Value:int, Reallocate:logic)<transacts>:void

mutable_map_struct<public><native> := struct<computes>:
    MapMap<public><native>:[int][int]int = map{}

non_native_map_interface<public> := interface:
    var Map<public>:[int]int = map{}
    var MapMap<public>:[int][int]int = map{}

native_map_override<public><native> := class(non_native_map_interface):
    var Map<override><native>:[int]int = map{}
    var MapMap<override><native>:[int][int]int = map{}
    var Struct<public><native>:mutable_map_struct = mutable_map_struct{}
