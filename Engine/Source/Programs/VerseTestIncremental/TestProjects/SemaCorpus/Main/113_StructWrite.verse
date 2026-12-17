# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# A write through a member of a struct in a `var`, and a read of one. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# A member of a struct in a `var`: the struct is written in place, and the member is a reference
sw_inner := struct<computes>:
    Count:int = 0
    Names:[]string = array{}

sw_outer := struct<computes>:
    SwPart:sw_inner = sw_inner{}
    Table:[int]string = map{}

SwSet()<transacts>:void =
    var S:sw_outer = sw_outer{}
    set S.Table = map{1 => "x"}

# A member of a member
SwSetNested()<transacts>:void =
    var S:sw_outer = sw_outer{}
    set S.SwPart.Count = 1

# An element of a member, and a compound assignment of one
SwSetElement()<transacts><decides>:void =
    var S:sw_outer = sw_outer{}
    set S.Table[1] = "x"
    set S.SwPart.Names[0] = "y"
    set S.SwPart.Count += 2

# A read of a member of a struct in a `var`
SwRead()<transacts>:[int]string =
    var S:sw_outer = sw_outer{}
    S.Table

SwReadNested()<transacts>:int =
    var S:sw_outer = sw_outer{}
    S.SwPart.Count + 1

# Of a struct in a `var` member of a class
sw_class := class:
    var State:sw_outer = sw_outer{}
    Touch()<transacts>:int =
        set State.SwPart.Count = 3
        State.SwPart.Count

# Of a struct in an element of an array in a `var`
SwArray()<transacts><decides>:void =
    var A:[]sw_inner = array{sw_inner{}}
    set A[0].Count = 4

# A struct whose constructor has an effect is read: its member is no reference
sw_plain := struct:
    Count:int = 0

SwPlainRead()<transacts>:int =
    var P:sw_plain = sw_plain{}
    P.Count

# Of a class in an element of an array in a `var`: the element is read
sw_item := class:
    var Total:int = 0

SwArrayClass()<transacts><decides>:int =
    var A:[]sw_item = array{sw_item{}}
    set A[0].Total = 5
    A[0].Total
