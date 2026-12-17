# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

bodies_in_two_orders_classes := module:
    # Three levels of classes with two interfaces, a qualified override, data overridden, a constructor that calls another
    btc_hierarchy_uses_first := module:
        Build():int =
            L := MakeLeaf(3)
            N:named = L
            C:counted = L
            M:middle = L
            N.Label().Length + C.Count() + M.Weight + L.Depth() + (if (D := leaf[M], D.Extra > 0) then D.Extra else 0)
        MakeLeaf<constructor>(X:int) := leaf:
            Extra := X
            MakeMiddle<constructor>(X + 1)
        MakeMiddle<constructor>(W:int) := middle:
            Weight := W
        leaf := class<final>(middle):
            Extra:int = 0
            Weight<override>:int = 7
            Depth<override>():int = (super:)Depth() + 1
            (named:)Label<override>():string = "leaf"
        middle := class(root, counted):
            Weight:int = 1
            Depth<override>():int = 2
            Count<override>():int = Weight
        root := class<abstract>(named):
            Depth():int
            Label<override>():string = "root"
        counted := interface:
            Count():int
        named := interface:
            Label():string

    btc_hierarchy_uses_last := module:
        named := interface:
            Label():string
        counted := interface:
            Count():int
        root := class<abstract>(named):
            Depth():int
            Label<override>():string = "root"
        middle := class(root, counted):
            Weight:int = 1
            Depth<override>():int = 2
            Count<override>():int = Weight
        leaf := class<final>(middle):
            Extra:int = 0
            Weight<override>:int = 7
            Depth<override>():int = (super:)Depth() + 1
            (named:)Label<override>():string = "leaf"
        MakeMiddle<constructor>(W:int) := middle:
            Weight := W
        MakeLeaf<constructor>(X:int) := leaf:
            Extra := X
            MakeMiddle<constructor>(X + 1)
        Build():int =
            L := MakeLeaf(3)
            N:named = L
            C:counted = L
            M:middle = L
            N.Label().Length + C.Count() + M.Weight + L.Depth() + (if (D := leaf[M], D.Extra > 0) then D.Extra else 0)

    # A linked class that names itself, an option of it, recursion over it
    btc_linked_uses_first := module:
        Total():int =
            List := Push(1, option{Push(2, option{Push(3, false)})})
            Sum(List) + Length(option{List}) + (Last(List).Value)
        Last(N:node):node =
            if (M := N.Next?) then Last(M) else N
        Length(N:?node):int =
            if (M := N?) then 1 + Length(M.Next) else 0
        Sum(N:node):int =
            N.Value + (if (M := N.Next?) then Sum(M) else 0)
        Push(V:int, Rest:?node)<transacts>:node = node{Value := V, Next := Rest}
        node := class:
            Value:int
            Next:?node = false

    btc_linked_uses_last := module:
        node := class:
            Value:int
            Next:?node = false
        Push(V:int, Rest:?node)<transacts>:node = node{Value := V, Next := Rest}
        Sum(N:node):int =
            N.Value + (if (M := N.Next?) then Sum(M) else 0)
        Length(N:?node):int =
            if (M := N?) then 1 + Length(M.Next) else 0
        Last(N:node):node =
            if (M := N.Next?) then Last(M) else N
        Total():int =
            List := Push(1, option{Push(2, option{Push(3, false)})})
            Sum(List) + Length(option{List}) + (Last(List).Value)

    # A parametric class of two type variables, functions that make and turn instances, an extension method over a type variable
    btc_pairs_uses_first := module:
        Pairs():int =
            P := MakePair(1, "one")
            Q := Flip(P)
            R := Flip(Q)
            Ps := array{P, R}
            Q.First.Length + R.First + (if (S := Ps.Second[]) then S.First else 0) + Firsts(Ps).Length
        Firsts(Ps:[]pair(t, u) where t:type, u:type):[]t =
            for (P : Ps) { P.First }
        (Xs:[]t where t:type).Second()<decides><transacts>:t = Xs[1]
        Flip(P:pair(t, u) where t:type, u:type):pair(u, t) = MakePair(P.Second, P.First)
        MakePair(X:t, Y:u where t:type, u:type):pair(t, u) = pair(t, u){First := X, Second := Y}
        pair(t:type, u:type) := class:
            First:t
            Second:u

    btc_pairs_uses_last := module:
        pair(t:type, u:type) := class:
            First:t
            Second:u
        MakePair(X:t, Y:u where t:type, u:type):pair(t, u) = pair(t, u){First := X, Second := Y}
        Flip(P:pair(t, u) where t:type, u:type):pair(u, t) = MakePair(P.Second, P.First)
        (Xs:[]t where t:type).Second()<decides><transacts>:t = Xs[1]
        Firsts(Ps:[]pair(t, u) where t:type, u:type):[]t =
            for (P : Ps) { P.First }
        Pairs():int =
            P := MakePair(1, "one")
            Q := Flip(P)
            R := Flip(Q)
            Ps := array{P, R}
            Q.First.Length + R.First + (if (S := Ps.Second[]) then S.First else 0) + Firsts(Ps).Length

    # Ranges, several generators, an index, a map, a condition written as a block, a chain of comparisons, `return`
    btc_scans_uses_first := module:
        Scan():int =
            Squares := for (I := 1..Size) { I * I }
            Cross := for (I := 0..1, J -> S : Squares, I <> J) { (I, S) }
            Table:[int]string = map{1 => "a", Size => "b"}
            var Sum:int = 0
            for (K -> V : Table, 0 < K <= Size):
                set Sum += K + V.Length
            Hit := if:
                P := Cross[0]
                P(1) > 0
            then:
                P(0) + P(1)
            else:
                0
            Sum + Hit + Find(Squares, 4)
        Find(Xs:[]int, Target:int):int =
            for (I -> X : Xs):
                if (X = Target):
                    return I
            -1
        Size:int = 3

    btc_scans_uses_last := module:
        Size:int = 3
        Find(Xs:[]int, Target:int):int =
            for (I -> X : Xs):
                if (X = Target):
                    return I
            -1
        Scan():int =
            Squares := for (I := 1..Size) { I * I }
            Cross := for (I := 0..1, J -> S : Squares, I <> J) { (I, S) }
            Table:[int]string = map{1 => "a", Size => "b"}
            var Sum:int = 0
            for (K -> V : Table, 0 < K <= Size):
                set Sum += K + V.Length
            Hit := if:
                P := Cross[0]
                P(1) > 0
            then:
                P(0) + P(1)
            else:
                0
            Sum + Hit + Find(Squares, 4)

    # Structs in structs, a struct and a tuple as the keys of maps, structs compared, a function type with effects
    btc_keys_uses_first := module:
        Keys():int =
            A := spot{At := point{X := 1}}
            B := spot{}
            Names:[point]string = map{A.At => "a", B.At => "b"}
            Pairs:[tuple(int, int)]int = map{(1, 2) => 3}
            H:check = Positive
            Equal := if (A.At = B.At) then 1 else 0
            Equal + (Names[point{}] or "").Length + (Pairs[(1, 2)] or 0) + (if (H[A.At.X]) then 1 else 0)
        Positive(N:int)<decides><transacts>:void =
            N > 0
        check := type{_(:int)<decides><transacts>:void}
        spot := struct<computes>:
            At:point = point{}
            Name:string = ""
        point := struct<computes><concrete>:
            X:int = 0
            Y:int = 0

    btc_keys_uses_last := module:
        point := struct<computes><concrete>:
            X:int = 0
            Y:int = 0
        spot := struct<computes>:
            At:point = point{}
            Name:string = ""
        check := type{_(:int)<decides><transacts>:void}
        Positive(N:int)<decides><transacts>:void =
            N > 0
        Keys():int =
            A := spot{At := point{X := 1}}
            B := spot{}
            Names:[point]string = map{A.At => "a", B.At => "b"}
            Pairs:[tuple(int, int)]int = map{(1, 2) => 3}
            H:check = Positive
            Equal := if (A.At = B.At) then 1 else 0
            Equal + (Names[point{}] or "").Length + (Pairs[(1, 2)] or 0) + (if (H[A.At.X]) then 1 else 0)
