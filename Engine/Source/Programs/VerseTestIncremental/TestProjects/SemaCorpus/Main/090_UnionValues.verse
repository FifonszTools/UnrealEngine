# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Union values: a variant that is called, its payload, and a union value where a union is expected.

unv_shape := union{Empty : void, Leaf : int, Pair : tuple(int, int), Name : string, Next : unv_shape}
unv_inner := class<computes>{V : int = 0}
unv_boxes := union{Box : unv_inner, Many : []int, Maybe : ?int}
unv_tag := enum{unv_first, unv_second}
unv_tags := union{Tag : unv_tag, Other : unv_shape}

UnvEmpty : unv_shape = unv_shape.Empty()
UnvLeaf : unv_shape = unv_shape.Leaf(1)
UnvPair : unv_shape = unv_shape.Pair(1, 2)
UnvName : unv_shape = unv_shape.Name("a")
UnvNext : unv_shape = unv_shape.Next(unv_shape.Next(unv_shape.Empty()))
UnvBox : unv_boxes = unv_boxes.Box(unv_inner{})
UnvMany : unv_boxes = unv_boxes.Many(array{1, 2})
UnvMaybe : unv_boxes = unv_boxes.Maybe(option{1})
UnvTag : unv_tags = unv_tags.Tag(unv_tag.unv_first)
UnvOther : unv_tags = unv_tags.Other(UnvLeaf)
UnvArray : []unv_shape = array{unv_shape.Empty(), unv_shape.Leaf(3)}
UnvOption : ?unv_shape = option{unv_shape.Leaf(4)}
UnvKeys : [unv_shape]int = map{unv_shape.Empty() => 0}
UnvValues : [int]unv_shape = map{0 => unv_shape.Empty()}

unv_holder := class:
    Shape : unv_shape = unv_shape.Empty()
    Maybe : ?unv_shape = false
    Make(N:int):unv_shape = unv_shape.Leaf(N)

UnvId(X:unv_shape):unv_shape = X
UnvCall():unv_shape = UnvId(unv_shape.Leaf(5))
UnvLocal():unv_shape =
    L : unv_shape = unv_shape.Pair(1, 2)
    M := unv_shape.Next(L)
    UnvId(M)
UnvVoidOfValue():unv_shape = unv_shape.Empty(1)
UnvEqual()<decides><transacts>:void =
    unv_shape.Leaf(1) = unv_shape.Leaf(2)
UnvIf(B:logic):unv_shape =
    if (B?):
        unv_shape.Empty()
    else:
        unv_shape.Leaf(0)
