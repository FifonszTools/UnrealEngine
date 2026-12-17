# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The key of a map type that is checked once the types exist: a struct, a class with a super type, a union with such a
# payload, a union whose payloads are written with an alias, and an instance of a parametric union or struct.

mkv_s := struct{N : int}
mkv_c := class<unique>{}
mkv_d := class(mkv_c){}
mkv_ds := struct{D : mkv_d}
mkv_u := union{S : mkv_s, V : void}
mkv_t := int
mkv_w := union{C : mkv_t}
mkv_q(t:type) := union{A : t}
mkv_p(t:type) := struct{A : t}
mkv_a := [mkv_s]int

MkvStruct : [mkv_s]int = map{}
MkvClass : [mkv_d]int = map{}
MkvStructOfClass : [mkv_ds]int = map{}
MkvUnion : [mkv_u]int = map{}
MkvAliasPayload : [mkv_w]int = map{}
MkvInstance : [mkv_q(int)]int = map{}
MkvStructInstance : [mkv_p(int)]int = map{}
MkvTuple : [tuple(mkv_s, int)]int = map{}
MkvOption : [?mkv_s]int = map{}
MkvNested : [int][mkv_s]int = map{}
MkvAlias : mkv_a = map{}
MkvSignature(X:[mkv_s]int, Y:[mkv_w]int):[mkv_u]int = map{}
MkvInstanceSignature(X:[mkv_q(int)]int):[mkv_q(int)]int = X
mkv_class := class:
    Member : [mkv_s]int = map{}
    Method(X:[mkv_u]int):[mkv_w]int = map{}
mkv_keyed := union{M : [mkv_s]int, N : [mkv_w]int}
MkvLocal():void =
    X : [mkv_s]int = map{}
    Y : [mkv_u]int = map{}
    Z : [mkv_w]int = map{}
