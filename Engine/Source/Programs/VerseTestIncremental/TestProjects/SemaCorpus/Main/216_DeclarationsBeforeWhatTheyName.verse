# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Declarations written before everything they name: super types, aliases of aliases, a parametric class, an enumeration,
# a default, a `where` bound, an extension method and overloads over classes that come later in the file.

dbn_user<public> := class(dbn_base, dbn_face):
    Held:?dbn_alias = false
    Kind:dbn_enum = dbn_enum.DbnOne
    Make(X:dbn_alias, ?Count:int = DbnDefault()):dbn_pair(dbn_alias, dbn_enum) =
        dbn_pair(dbn_alias, dbn_enum){First := X, Second := Kind}
    Run<override>():int = DbnDefault()

(X:dbn_user).DbnExt(Y:t where t:subtype(dbn_base)):t = Y

DbnOver(X:dbn_user):int = 1
DbnOver(X:dbn_leaf):int = 2
DbnOver(X:dbn_pair(int, dbn_enum)):int = 3

DbnSwap(P:dbn_pair(dbn_alias, dbn_enum)):dbn_pair(dbn_enum, dbn_once) = dbn_pair(dbn_enum, dbn_once){First := P.Second, Second := P.First}

DbnTake(X:dbn_twice):dbn_once = X
DbnHeld():?dbn_twice = false

dbn_twice := dbn_once
dbn_once := dbn_user

dbn_alias := dbn_user

dbn_pair(t:type, u:type) := class:
    First:t
    Second:u

dbn_enum := enum{DbnOne, DbnTwo}

dbn_leaf := class(dbn_base):
    Next:?dbn_leaf = false

dbn_face := interface:
    Run():int

dbn_base := class<abstract>:
    Depth():int = 0

DbnDefault()<computes>:int = 3

dbn_calls():int =
    U := dbn_user{}
    L := dbn_leaf{}
    P := DbnSwap(U.Make(U, ?Count := 2))
    DbnOver(U) + DbnOver(L) + DbnOver(dbn_pair(int, dbn_enum){First := 1, Second := dbn_enum.DbnTwo}) + U.DbnExt(L).Depth() + DbnTake(P.Second).Run()
