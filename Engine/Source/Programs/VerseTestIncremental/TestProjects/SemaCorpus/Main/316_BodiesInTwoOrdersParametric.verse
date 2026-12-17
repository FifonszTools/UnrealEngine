# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

bodies_in_two_orders_parametric := module:
    # Parametric aliases in the types of locals and parameters, one inside another
    btp_aliases_uses_first := module:
        Wrap():int =
            A:opt(int) = option{1}
            B:pair_of(int) = (1, 2)
            C:table(string, int) = map{"a" => 1}
            D := Both(B)
            E:opt(pair_of(opt(int))) = option{(A, false)}
            (A? or 0) + B(0) + (C["a"] or 0) + D + (if (P := E?, F := P(0)?) then F else 0)
        Both(P:pair_of(int)):int = P(0) + P(1)
        table(k:subtype(comparable), v:type) := [k]v
        pair_of(t:type) := tuple(t, t)
        opt(t:type) := ?t

    btp_aliases_uses_last := module:
        opt(t:type) := ?t
        pair_of(t:type) := tuple(t, t)
        table(k:subtype(comparable), v:type) := [k]v
        Both(P:pair_of(int)):int = P(0) + P(1)
        Wrap():int =
            A:opt(int) = option{1}
            B:pair_of(int) = (1, 2)
            C:table(string, int) = map{"a" => 1}
            D := Both(B)
            E:opt(pair_of(opt(int))) = option{(A, false)}
            (A? or 0) + B(0) + (C["a"] or 0) + D + (if (P := E?, F := P(0)?) then F else 0)

    # A parametric class that names its own instances in its members, with function parameters over the type variable
    btp_trees_uses_first := module:
        Tree():int =
            Leaf := tree(int){Value := 1}
            Root := tree(int){Value := 2, Kids := array{Leaf, Leaf.With(3)}}
            Root.Total(Add) + Root.Depth() + Root.Map(Twice).Value
        tree(t:type) := class:
            Value:t
            Kids:[]tree(t) = array{}
            With(V:t):tree(t) = tree(t){Value := V, Kids := Kids}
            Depth():int = 1 + (if (K := Kids[0]) then K.Depth() else 0)
            Total(F(:t, :t):t):t =
                var Sum:t = Value
                for (K : Kids):
                    set Sum = F(Sum, K.Total(F))
                Sum
            Map(F(:t):t):tree(t) = tree(t){Value := F(Value), Kids := for (K : Kids) { K.Map(F) }}
        Add(X:int, Y:int):int = X + Y
        Twice(X:int):int = X * 2

    btp_trees_uses_last := module:
        Twice(X:int):int = X * 2
        Add(X:int, Y:int):int = X + Y
        tree(t:type) := class:
            Value:t
            Kids:[]tree(t) = array{}
            With(V:t):tree(t) = tree(t){Value := V, Kids := Kids}
            Depth():int = 1 + (if (K := Kids[0]) then K.Depth() else 0)
            Total(F(:t, :t):t):t =
                var Sum:t = Value
                for (K : Kids):
                    set Sum = F(Sum, K.Total(F))
                Sum
            Map(F(:t):t):tree(t) = tree(t){Value := F(Value), Kids := for (K : Kids) { K.Map(F) }}
        Tree():int =
            Leaf := tree(int){Value := 1}
            Root := tree(int){Value := 2, Kids := array{Leaf, Leaf.With(3)}}
            Root.Total(Add) + Root.Depth() + Root.Map(Twice).Value

    # Functions over type variables that call each other, results typed by an annotation and by the arguments
    btp_composed_uses_first := module:
        Compose():int =
            Xs := Repeat(1, 3)
            Ys:[]string = Repeat("a", 2)
            Zs := Zip(Xs, Ys)
            First := Head(Zs, (0, ""))
            Apply(Twice, First(0)) + Head(Ys, "").Length + Count(Zs) + Ident(Count(Ident(Xs)))
        Count(Xs:[]t where t:type):int = Xs.Length
        Head(Xs:[]t, Else:t where t:type):t = Xs[0] or Else
        Zip(Xs:[]t, Ys:[]u where t:type, u:type):[]tuple(t, u) =
            for (I -> X : Xs, Y := Ys[I]) { (X, Y) }
        Repeat(X:t, N:int where t:type):[]t =
            for (I := 1..N) { X }
        Apply(F(:int):int, X:int):int = F(X)
        Ident(X:t where t:type):t = X
        Twice(X:int):int = X * 2

    btp_composed_uses_last := module:
        Twice(X:int):int = X * 2
        Ident(X:t where t:type):t = X
        Apply(F(:int):int, X:int):int = F(X)
        Repeat(X:t, N:int where t:type):[]t =
            for (I := 1..N) { X }
        Zip(Xs:[]t, Ys:[]u where t:type, u:type):[]tuple(t, u) =
            for (I -> X : Xs, Y := Ys[I]) { (X, Y) }
        Head(Xs:[]t, Else:t where t:type):t = Xs[0] or Else
        Count(Xs:[]t where t:type):int = Xs.Length
        Compose():int =
            Xs := Repeat(1, 3)
            Ys:[]string = Repeat("a", 2)
            Zs := Zip(Xs, Ys)
            First := Head(Zs, (0, ""))
            Apply(Twice, First(0)) + Head(Ys, "").Length + Count(Zs) + Ident(Count(Ident(Xs)))

    # One name for the locals of blocks beside each other, a local of a class written after
    btp_scopes_uses_first := module:
        Scopes(Count:int):int =
            A := if (Count > 0):
                Local := Count * 2
                Local + 1
            else:
                Local := 0 - Count
                Local
            B := block:
                Local := holder{}
                Local.Value
            Cs := for (Local := 1..2) { Local + A }
            A + B + Cs.Length
        holder := class:
            Value:int = Base
        Base:int = 1

    btp_scopes_uses_last := module:
        Base:int = 1
        holder := class:
            Value:int = Base
        Scopes(Count:int):int =
            A := if (Count > 0):
                Local := Count * 2
                Local + 1
            else:
                Local := 0 - Count
                Local
            B := block:
                Local := holder{}
                Local.Value
            Cs := for (Local := 1..2) { Local + A }
            A + B + Cs.Length

    # Classes and functions as values: a class in an array of subtypes, a constructor function held in a local
    btp_rosters_uses_first := module:
        Roster():int =
            Kinds:[]subtype(unit) = array{scout, soldier}
            Make := MakeUnit
            U := Make(2)
            S:unit = scout{}
            Kinds.Length + U.Power + S.Power + (if (K := Kinds[0]) then 1 else 0)
        MakeUnit(P:int):unit = soldier{Power := P}
        soldier := class(unit):
            Power<override>:int = 3
        scout := class(unit):
            Power<override>:int = 1
        unit := class<abstract>:
            Power:int = 0

    btp_rosters_uses_last := module:
        unit := class<abstract>:
            Power:int = 0
        scout := class(unit):
            Power<override>:int = 1
        soldier := class(unit):
            Power<override>:int = 3
        MakeUnit(P:int):unit = soldier{Power := P}
        Roster():int =
            Kinds:[]subtype(unit) = array{scout, soldier}
            Make := MakeUnit
            U := Make(2)
            S:unit = scout{}
            Kinds.Length + U.Power + S.Power + (if (K := Kinds[0]) then 1 else 0)
