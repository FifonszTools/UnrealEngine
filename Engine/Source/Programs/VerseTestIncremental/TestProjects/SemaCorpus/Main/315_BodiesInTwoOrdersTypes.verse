# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

bodies_in_two_orders_types := module:
    # A parametric class under a parametric interface, a parametric alias, a method that returns an option of the type variable
    bty_stacks_uses_first := module:
        Stacked():int =
            S := stack(int){Items := Seed}
            T := S.Push(4).Push(5)
            C:container(int) = T
            Names:list(string) = array{"a"}
            (T.Top[] or 0) + C.Size() + Names.Length + (if (X := T.Peek()?) then X else 0)
        stack(t:type) := class(container(t)):
            Items:list(t) = array{}
            Size<override>():int = Items.Length
            Push(X:t):stack(t) = stack(t){Items := Items + array{X}}
            Top()<decides><transacts>:t = Items[Items.Length - 1]
            Peek()<transacts>:?t = option{Top[]}
        container(t:type) := interface:
            Size():int
        list(t:type) := []t
        Seed:list(int) = array{1, 2, 3}

    bty_stacks_uses_last := module:
        Seed:list(int) = array{1, 2, 3}
        list(t:type) := []t
        container(t:type) := interface:
            Size():int
        stack(t:type) := class(container(t)):
            Items:list(t) = array{}
            Size<override>():int = Items.Length
            Push(X:t):stack(t) = stack(t){Items := Items + array{X}}
            Top()<decides><transacts>:t = Items[Items.Length - 1]
            Peek()<transacts>:?t = option{Top[]}
        Stacked():int =
            S := stack(int){Items := Seed}
            T := S.Push(4).Push(5)
            C:container(int) = T
            Names:list(string) = array{"a"}
            (T.Top[] or 0) + C.Size() + Names.Length + (if (X := T.Peek()?) then X else 0)

    # Types written with `where`: a parameter, a cast in a failure context, an alias of one
    bty_bounded_uses_first := module:
        Clamp():int =
            D:digit = 7
            P := if (N := small[Offset]) then Half(N) else 0
            Q := if (M := digit[Offset + 100]) then 1 else 0
            P + Q + Half(D) + Half(3)
        Half(N:small):int = if (H := Floor(N / 2)) then H else 0
        digit := small
        small := type{_X:int where 0 <= _X, _X < 10}
        Offset:int = 4

    bty_bounded_uses_last := module:
        Offset:int = 4
        small := type{_X:int where 0 <= _X, _X < 10}
        digit := small
        Half(N:small):int = if (H := Floor(N / 2)) then H else 0
        Clamp():int =
            D:digit = 7
            P := if (N := small[Offset]) then Half(N) else 0
            Q := if (M := digit[Offset + 100]) then 1 else 0
            P + Q + Half(D) + Half(3)

    # Interfaces under interfaces, overloads by the number of parameters
    bty_movers_uses_first := module:
        Speak():int =
            D := duck{}
            W:walker = D
            S:swimmer = D
            M:mover = S
            Move() + Move(W) + Swim(S) + Move(M, 2) + Move(D, 1, 1)
        Move():int = 0
        Move(W:walker):int = W.Legs()
        Swim(S:swimmer):int = S.Fins() + S.Speed()
        Move(M:mover, Times:int):int = M.Speed() * Times
        Move(D:duck, A:int, B:int):int = D.Legs() + A + B
        duck := class(walker, swimmer):
            Legs<override>():int = 2
            Fins<override>():int = 0
            Speed<override>():int = 3
        swimmer := interface(mover):
            Fins():int
        walker := interface(mover):
            Legs():int
        mover := interface:
            Speed():int

    bty_movers_uses_last := module:
        mover := interface:
            Speed():int
        walker := interface(mover):
            Legs():int
        swimmer := interface(mover):
            Fins():int
        duck := class(walker, swimmer):
            Legs<override>():int = 2
            Fins<override>():int = 0
            Speed<override>():int = 3
        Move(D:duck, A:int, B:int):int = D.Legs() + A + B
        Move(M:mover, Times:int):int = M.Speed() * Times
        Swim(S:swimmer):int = S.Fins() + S.Speed()
        Move(W:walker):int = W.Legs()
        Move():int = 0
        Speak():int =
            D := duck{}
            W:walker = D
            S:swimmer = D
            M:mover = S
            Move() + Move(W) + Swim(S) + Move(M, 2) + Move(D, 1, 1)

    # Options through members, an array of two classes typed by their super class, arrays compared, options made by a `for`
    bty_herds_uses_first := module:
        Herd():int =
            Pets := array{cat{}, dog{Friend := option{cat{Lives := 3}}}, cat{}}
            Loud := for (P : Pets, P.Volume() > Quiet) { P }
            Friends := for (P : Pets) { option{dog[P].Friend?} }
            Lives := if (D := dog[Pets[1]], F := D.Friend?, C := cat[F]) then C.Lives else 0
            Same := if (array{1, 2} = array{1, Quiet}) then 1 else 0
            Loud.Length + Friends.Length + Lives + Same + (if (Friends[1]?.Volume() > 0) then 1 else 0)
        dog := class(animal):
            Friend:?animal = false
            Volume<override>()<computes>:int = 9
        cat := class(animal):
            Lives:int = 9
            Volume<override>()<computes>:int = Lives
        animal := class<abstract>:
            Volume()<computes>:int
        Quiet:int = 2

    bty_herds_uses_last := module:
        Quiet:int = 2
        animal := class<abstract>:
            Volume()<computes>:int
        cat := class(animal):
            Lives:int = 9
            Volume<override>()<computes>:int = Lives
        dog := class(animal):
            Friend:?animal = false
            Volume<override>()<computes>:int = 9
        Herd():int =
            Pets := array{cat{}, dog{Friend := option{cat{Lives := 3}}}, cat{}}
            Loud := for (P : Pets, P.Volume() > Quiet) { P }
            Friends := for (P : Pets) { option{dog[P].Friend?} }
            Lives := if (D := dog[Pets[1]], F := D.Friend?, C := cat[F]) then C.Lives else 0
            Same := if (array{1, 2} = array{1, Quiet}) then 1 else 0
            Loud.Length + Friends.Length + Lives + Same + (if (Friends[1]?.Volume() > 0) then 1 else 0)

    # `defer`, an `if` with no `else`, a `var` tuple, a map of maps, floats
    bty_ledgers_uses_first := module:
        Ledger():float =
            var Pair:tuple(int, float) = (1, Rate)
            var Books:[string][int]float = map{}
            var Closed:logic = false
            defer:
                set Closed = true
            if (Pair(0) > 0):
                set Pair = (Pair(0) + 1, Pair(1) * 2.0)
            if (set Books["a"] = map{Pair(0) => Pair(1)}) {}
            if (Sheet := Books["a"], set Books["b"] = Sheet) {}
            Entry := Books["b"][2] or -1.5
            if (Closed?) then 0.0 else Entry / 2.0 + Rate - 0.25
        Rate:float = 1.5

    bty_ledgers_uses_last := module:
        Rate:float = 1.5
        Ledger():float =
            var Pair:tuple(int, float) = (1, Rate)
            var Books:[string][int]float = map{}
            var Closed:logic = false
            defer:
                set Closed = true
            if (Pair(0) > 0):
                set Pair = (Pair(0) + 1, Pair(1) * 2.0)
            if (set Books["a"] = map{Pair(0) => Pair(1)}) {}
            if (Sheet := Books["a"], set Books["b"] = Sheet) {}
            Entry := Books["b"][2] or -1.5
            if (Closed?) then 0.0 else Entry / 2.0 + Rate - 0.25
