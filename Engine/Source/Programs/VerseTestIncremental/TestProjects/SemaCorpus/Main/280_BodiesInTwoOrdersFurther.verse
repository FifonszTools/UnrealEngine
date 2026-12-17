# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

bodies_in_two_orders_further := module:
    # Suspending functions: `sync`, `race`, `branch`, `spawn`
    btf_suspends_uses_first := module:
        Start():void =
            spawn{Both()}
            spawn{Background()}
        Background()<suspends>:void =
            branch:
                Wait()
            Winner := First()
            Pair := Both()
            Use(Winner + Pair(0) + Pair(1))
        First()<suspends>:int =
            race:
                Wait()
                block:
                    Wait()
                    2
        Both()<suspends>:tuple(int, int) =
            sync:
                Wait()
                Wait() + 1
        Use(X:int):void = {}
        Wait()<suspends>:int = 1

    btf_suspends_uses_last := module:
        Wait()<suspends>:int = 1
        Use(X:int):void = {}
        Both()<suspends>:tuple(int, int) =
            sync:
                Wait()
                Wait() + 1
        First()<suspends>:int =
            race:
                Wait()
                block:
                    Wait()
                    2
        Background()<suspends>:void =
            branch:
                Wait()
            Winner := First()
            Pair := Both()
            Use(Winner + Pair(0) + Pair(1))
        Start():void =
            spawn{Both()}
            spawn{Background()}

    # Arrays of arrays, options in arrays, maps of arrays, `set` of an element
    btf_collections_uses_first := module:
        Shape():int =
            Grid:[][]int = array{Row(1), Row(2), array{}}
            Maybe:[]?int = array{option{1}, false, option{Cell(Grid)}}
            var Seen:[int][]int = map{}
            var Flat:[]int = array{}
            for (R : Grid, X : R):
                set Flat += array{X}
            for (I -> M : Maybe, V := M?):
                if (set Seen[I] = Flat + array{V}) {}
            if (set Flat[0] = 7) {}
            Flat.Length + (Seen[0][0] or 0) + Cell(Grid)
        Cell(Grid:[][]int)<transacts>:int = Grid[1][0] or Default
        Row(N:int):[]int = array{N, N + Default}
        Default:int = 10

    btf_collections_uses_last := module:
        Default:int = 10
        Row(N:int):[]int = array{N, N + Default}
        Cell(Grid:[][]int)<transacts>:int = Grid[1][0] or Default
        Shape():int =
            Grid:[][]int = array{Row(1), Row(2), array{}}
            Maybe:[]?int = array{option{1}, false, option{Cell(Grid)}}
            var Seen:[int][]int = map{}
            var Flat:[]int = array{}
            for (R : Grid, X : R):
                set Flat += array{X}
            for (I -> M : Maybe, V := M?):
                if (set Seen[I] = Flat + array{V}) {}
            if (set Flat[0] = 7) {}
            Flat.Length + (Seen[0][0] or 0) + Cell(Grid)

    # Strings, characters, `logic`, `not`, `and`, `or`
    btf_strings_uses_first := module:
        Words():logic =
            Greeting := Hello + " " + Name()
            Starts := logic{Greeting[0] = 'h'}
            Both := logic{Starts? and Greeting.Length > Limit}
            Either := logic{Starts? or Empty[Greeting]}
            if (not Both?, Either?) then Starts else logic{not Empty[Hello]}
        Empty(S:string)<decides><transacts>:void =
            S.Length = 0
        Name():string =
            var Out:string = ""
            for (C : "world", C <> 'o'):
                set Out += array{C}
            Out
        Limit:int = 3
        Hello:string = "hello"

    btf_strings_uses_last := module:
        Hello:string = "hello"
        Limit:int = 3
        Name():string =
            var Out:string = ""
            for (C : "world", C <> 'o'):
                set Out += array{C}
            Out
        Empty(S:string)<decides><transacts>:void =
            S.Length = 0
        Words():logic =
            Greeting := Hello + " " + Name()
            Starts := logic{Greeting[0] = 'h'}
            Both := logic{Starts? and Greeting.Length > Limit}
            Either := logic{Starts? or Empty[Greeting]}
            if (not Both?, Either?) then Starts else logic{not Empty[Hello]}

    # A class with a `block` clause, `<unique>` instances compared, access levels used inside
    btf_trackers_uses_first := module:
        Track():int =
            A := tracker{}
            B := tracker{Start := 2}
            A.Bump()
            Same := if (A = B) then 1 else 0
            Same + A.Read() + B.Read()
        tracker := class<unique>:
            Start:int = Base
            var<private> Count<private>:int = 0
            block:
                set Count = Start
            Bump():void =
                set Count = Step(Count)
            Read():int = Count
            Step<private>(N:int):int = N + Base
        Base:int = 1

    btf_trackers_uses_last := module:
        Base:int = 1
        tracker := class<unique>:
            Start:int = Base
            var<private> Count<private>:int = 0
            block:
                set Count = Start
            Bump():void =
                set Count = Step(Count)
            Read():int = Count
            Step<private>(N:int):int = N + Base
        Track():int =
            A := tracker{}
            B := tracker{Start := 2}
            A.Bump()
            Same := if (A = B) then 1 else 0
            Same + A.Read() + B.Read()

    # Functions over type variables: a function parameter, two type variables, a bound of `comparable`
    btf_generics_uses_first := module:
        Mapped():int =
            Lengths := Map(array{"a", "bc"}, Size)
            Doubled := Map(Lengths, Twice)
            Found := if (Index[Doubled, 4]) then 1 else 0
            Found + Doubled.Length + Pick(Lengths, 0, 5) + (if (Same[Size("x"), 1]) then 1 else 0)
        Pick(Xs:[]t, I:int, Else:t where t:type):t = Xs[I] or Else
        Index(Xs:[]t, X:t where t:subtype(comparable))<decides><transacts>:int =
            var Found:?int = false
            for (I -> Y : Xs, Y = X, not Found?):
                set Found = option{I}
            Found?
        Same(X:t, Y:t where t:subtype(comparable))<decides><transacts>:void =
            X = Y
        Map(Xs:[]t, F(:t):u where t:type, u:type):[]u =
            for (X : Xs) { F(X) }
        Twice(X:int):int = X * 2
        Size(S:string)<computes>:int = S.Length

    btf_generics_uses_last := module:
        Size(S:string)<computes>:int = S.Length
        Twice(X:int):int = X * 2
        Map(Xs:[]t, F(:t):u where t:type, u:type):[]u =
            for (X : Xs) { F(X) }
        Same(X:t, Y:t where t:subtype(comparable))<decides><transacts>:void =
            X = Y
        Index(Xs:[]t, X:t where t:subtype(comparable))<decides><transacts>:int =
            var Found:?int = false
            for (I -> Y : Xs, Y = X, not Found?):
                set Found = option{I}
            Found?
        Pick(Xs:[]t, I:int, Else:t where t:type):t = Xs[I] or Else
        Mapped():int =
            Lengths := Map(array{"a", "bc"}, Size)
            Doubled := Map(Lengths, Twice)
            Found := if (Index[Doubled, 4]) then 1 else 0
            Found + Doubled.Length + Pick(Lengths, 0, 5) + (if (Same[Size("x"), 1]) then 1 else 0)
