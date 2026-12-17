# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

bodies_in_two_orders_values := module:
    # Options of options read in conditions with not, and, or, the helper written after
    btv_options_uses_first := module:
        Chain(X:?int, Y:??int):int =
            A := X? or 0
            B := if (I := Y?, J := I?) then J else 1
            C := if (not X?) then 2 else 3
            D := if (X? = 1 or Deep(Y) = 2) then 4 else 5
            E := if (X? > 0 and not Y?) then 6 else 7
            A + B + C + D + E + Deep(Y)
        Deep(Y:??int)<transacts>:int = if (V := (Y?)?) then V else Zero()
        Zero()<computes>:int = 0

    btv_options_uses_last := module:
        Zero()<computes>:int = 0
        Deep(Y:??int)<transacts>:int = if (V := (Y?)?) then V else Zero()
        Chain(X:?int, Y:??int):int =
            A := X? or 0
            B := if (I := Y?, J := I?) then J else 1
            C := if (not X?) then 2 else 3
            D := if (X? = 1 or Deep(Y) = 2) then 4 else 5
            E := if (X? > 0 and not Y?) then 6 else 7
            A + B + C + D + E + Deep(Y)

    # Variables that are arrays of arrays and maps of arrays, set by index and by key
    btv_sets_uses_first := module:
        Fill(N:int):int =
            var Rows:[][]int = array{array{1, 2}, array{3}}
            var Index:[string][]int = map{}
            if (set Rows[0][1] = N) {}
            First := Rows[0] or array{}
            if (set Index["a"] = First) {}
            set Rows += array{Row(N)}
            (Rows[0][1] or 0) + (Index["a"][0] or 0) + Rows.Length + Sum(Rows[2] or array{})
        Row(N:int):[]int = for (I := 1..N) { I }
        Sum(Xs:[]int):int =
            var S:int = 0
            for (X : Xs) { set S += X }
            S

    btv_sets_uses_last := module:
        Sum(Xs:[]int):int =
            var S:int = 0
            for (X : Xs) { set S += X }
            S
        Row(N:int):[]int = for (I := 1..N) { I }
        Fill(N:int):int =
            var Rows:[][]int = array{array{1, 2}, array{3}}
            var Index:[string][]int = map{}
            if (set Rows[0][1] = N) {}
            First := Rows[0] or array{}
            if (set Index["a"] = First) {}
            set Rows += array{Row(N)}
            (Rows[0][1] or 0) + (Index["a"][0] or 0) + Rows.Length + Sum(Rows[2] or array{})

    # Tuples inside tuples returned, indexed twice and passed on
    btv_tuples_uses_first := module:
        Tup():int =
            P := Pair(1, 2)
            Q := (P, 3)
            Add(P) + Add(Swap(P)) + Q(0)(1) + Q(1) + Third(Nest())
        Pair(X:int, Y:int):tuple(int, int) = (X, Y)
        Swap(P:tuple(int, int)):tuple(int, int) = (P(1), P(0))
        Add(X:int, Y:int):int = X + Y
        Nest():tuple(int, tuple(int, string), float) = (1, (2, "a"), 3.0)
        Third(T:tuple(int, tuple(int, string), float)):int = T(1)(0) + T(1)(1).Length

    btv_tuples_uses_last := module:
        Third(T:tuple(int, tuple(int, string), float)):int = T(1)(0) + T(1)(1).Length
        Nest():tuple(int, tuple(int, string), float) = (1, (2, "a"), 3.0)
        Add(X:int, Y:int):int = X + Y
        Swap(P:tuple(int, int)):tuple(int, int) = (P(1), P(0))
        Pair(X:int, Y:int):tuple(int, int) = (X, Y)
        Tup():int =
            P := Pair(1, 2)
            Q := (P, 3)
            Add(P) + Add(Swap(P)) + Q(0)(1) + Q(1) + Third(Nest())

    # Strings as arrays of characters: indexed, joined, compared, iterated with a filter
    btv_strings_uses_first := module:
        Str(S:string):int =
            T := S + "!" + Tail(S)
            var N:int = 0
            for (C : T, C <> '!'):
                set N += 1
            (if (T[0] = 'a') then 1 else 0) + (if (S = "abc") then 1 else 0) + N + T.Length + Count('a', T)
        Tail(S:string):string = for (I -> C : S, I > 0) { C }
        Count(C:char, S:string):int =
            var N:int = 0
            for (D : S, D = C) { set N += 1 }
            N

    btv_strings_uses_last := module:
        Count(C:char, S:string):int =
            var N:int = 0
            for (D : S, D = C) { set N += 1 }
            N
        Tail(S:string):string = for (I -> C : S, I > 0) { C }
        Str(S:string):int =
            T := S + "!" + Tail(S)
            var N:int = 0
            for (C : T, C <> '!'):
                set N += 1
            (if (T[0] = 'a') then 1 else 0) + (if (S = "abc") then 1 else 0) + N + T.Length + Count('a', T)

    # A function over a subtype of an interface, called with classes written after
    btv_subtypes_uses_first := module:
        Best():int = Most(array{crate{Mass := 2}, crate{Mass := 5}}, crate{}).Mass + Most(array{}, drum{}).Weigh()
        Most(Xs:[]t, Else:t where t:subtype(weighted)):t =
            var Top:t = Else
            for (X : Xs, X.Weigh() > Top.Weigh()):
                set Top = X
            Top
        weighted := interface:
            Weigh()<transacts>:int
        crate := class(weighted):
            Mass:int = 0
            Weigh<override>()<transacts>:int = Mass
        drum := class(weighted):
            Weigh<override>()<transacts>:int = 9

    btv_subtypes_uses_last := module:
        drum := class(weighted):
            Weigh<override>()<transacts>:int = 9
        crate := class(weighted):
            Mass:int = 0
            Weigh<override>()<transacts>:int = Mass
        weighted := interface:
            Weigh()<transacts>:int
        Most(Xs:[]t, Else:t where t:subtype(weighted)):t =
            var Top:t = Else
            for (X : Xs, X.Weigh() > Top.Weigh()):
                set Top = X
            Top
        Best():int = Most(array{crate{Mass := 2}, crate{Mass := 5}}, crate{}).Mass + Most(array{}, drum{}).Weigh()

    # A function that returns from inside a for and an if, with a defer and a block that is a value
    btv_returns_uses_first := module:
        Early(Xs:[]int, Stop:int):int =
            var Seen:int = 0
            defer:
                Note(Seen)
            for (X : Xs):
                if (X = Stop):
                    return Seen
                set Seen += block:
                    Y := X * 2
                    Y - X
            Seen + Fallback()
        Note(X:int):void = {}
        Fallback():int = 0 - 1

    btv_returns_uses_last := module:
        Fallback():int = 0 - 1
        Note(X:int):void = {}
        Early(Xs:[]int, Stop:int):int =
            var Seen:int = 0
            defer:
                Note(Seen)
            for (X : Xs):
                if (X = Stop):
                    return Seen
                set Seen += block:
                    Y := X * 2
                    Y - X
            Seen + Fallback()
