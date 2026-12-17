# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

bodies_in_two_orders_more := module:
    # Functions as values, extension methods, tuples
    btm_functions_uses_first := module:
        UseFunctions():int =
            F:type{_(:int):int} = Double
            G := Apply
            Fs := array{Double, Negate}
            P := Pair(3)
            T:tuple(int, int) = (P(1), P(0))
            G(F, 2) + Apply(Negate, T(0)) + 4.Halve() + (if (H := Fs[1]) then H(5) else 0) + Swap(T)(0)
        Swap(T:tuple(int, int)):tuple(int, int) = (T(1), T(0))
        Pair(X:int):tuple(int, int) = (X, Double(X))
        (X:int).Halve():int = if (H := Floor(X / 2)) then H else 0
        Apply(F:type{_(:int):int}, X:int):int = F(X)
        Negate(X:int):int = -X
        Double(X:int):int = X * 2

    btm_functions_uses_last := module:
        Double(X:int):int = X * 2
        Negate(X:int):int = -X
        Apply(F:type{_(:int):int}, X:int):int = F(X)
        (X:int).Halve():int = if (H := Floor(X / 2)) then H else 0
        Pair(X:int):tuple(int, int) = (X, Double(X))
        Swap(T:tuple(int, int)):tuple(int, int) = (T(1), T(0))
        UseFunctions():int =
            F:type{_(:int):int} = Double
            G := Apply
            Fs := array{Double, Negate}
            P := Pair(3)
            T:tuple(int, int) = (P(1), P(0))
            G(F, 2) + Apply(Negate, T(0)) + 4.Halve() + (if (H := Fs[1]) then H(5) else 0) + Swap(T)(0)

    # An interface, classes of it, a cast, an enumeration in a `case`, a struct
    btm_interfaces_uses_first := module:
        Describe(S:shape):string =
            K := S.Kind()
            N := case (K):
                kind.Curved => "round"
                kind.Cornered => "square"
            if (C := circle[S], C.Radius > Limits.Low) then N + "!" else N
        Areas():[]float =
            Shapes:[]shape = array{circle{Radius := 2.0}, square{}, circle{}}
            for (S : Shapes, S.Area() < Limits.High) { S.Area() }
        Limits:limits = limits{High := 100.0}
        limits := struct<computes>:
            Low:float = 1.0
            High:float = 10.0
        square := class(shape):
            Side:float = 1.0
            Area<override>()<computes>:float = Side * Side
            Kind<override>():kind = kind.Cornered
        circle := class(shape):
            Radius:float = 1.0
            Area<override>()<computes>:float = 3.0 * Radius * Radius
            Kind<override>():kind = kind.Curved
        shape := interface:
            Area()<computes>:float
            Kind():kind
        kind := enum{Curved, Cornered}

    btm_interfaces_uses_last := module:
        kind := enum{Curved, Cornered}
        shape := interface:
            Area()<computes>:float
            Kind():kind
        circle := class(shape):
            Radius:float = 1.0
            Area<override>()<computes>:float = 3.0 * Radius * Radius
            Kind<override>():kind = kind.Curved
        square := class(shape):
            Side:float = 1.0
            Area<override>()<computes>:float = Side * Side
            Kind<override>():kind = kind.Cornered
        limits := struct<computes>:
            Low:float = 1.0
            High:float = 10.0
        Limits:limits = limits{High := 100.0}
        Areas():[]float =
            Shapes:[]shape = array{circle{Radius := 2.0}, square{}, circle{}}
            for (S : Shapes, S.Area() < Limits.High) { S.Area() }
        Describe(S:shape):string =
            K := S.Kind()
            N := case (K):
                kind.Curved => "round"
                kind.Cornered => "square"
            if (C := circle[S], C.Radius > Limits.Low) then N + "!" else N

    # `var` members, `set` through `Self` and through a map, a constructor function
    btm_counters_uses_first := module:
        Tally():int =
            C := MakeCounter(2)
            C.Add(3)
            C.Note("a")
            C.Note("a")
            D := counter{MakeCounter<constructor>(1)}
            C.Total + D.Total + (C.Seen["a"] or 0)
        MakeCounter<constructor>(Start:int) := counter:
            Total := Start + Step
        counter := class:
            var Total:int = 0
            var Seen:[string]int = map{}
            Add(N:int):void =
                set Total += N * Step
                set Self.Total = Total + 1
            Note(Key:string):void =
                Old := Seen[Key] or 0
                if (set Seen[Key] = Old + 1) {}
        Step:int = 2

    btm_counters_uses_last := module:
        Step:int = 2
        counter := class:
            var Total:int = 0
            var Seen:[string]int = map{}
            Add(N:int):void =
                set Total += N * Step
                set Self.Total = Total + 1
            Note(Key:string):void =
                Old := Seen[Key] or 0
                if (set Seen[Key] = Old + 1) {}
        MakeCounter<constructor>(Start:int) := counter:
            Total := Start + Step
        Tally():int =
            C := MakeCounter(2)
            C.Add(3)
            C.Note("a")
            C.Note("a")
            D := counter{MakeCounter<constructor>(1)}
            C.Total + D.Total + (C.Seen["a"] or 0)

    # Mutual recursion, a bound on a type variable, joins of two branches
    btm_recursion_uses_first := module:
        Choose(B:logic):animal =
            if (B?) then cat{} else dog{}
        Loudest(X:t, Y:t where t:subtype(animal)):t =
            if (X.Volume() >= Y.Volume()) then X else Y
        IsEven(N:int):logic =
            if (N = 0) then true else IsOdd(N - 1)
        IsOdd(N:int):logic =
            if (N = 0) then false else IsEven(N - 1)
        Noise():int =
            A := Choose(IsEven(4))
            C := Loudest(cat{}, cat{Lives := 3})
            Loudest(A, dog{}).Volume() + C.Lives
        dog := class(animal):
            Volume<override>()<computes>:int = 9
        cat := class(animal):
            Lives:int = 9
            Volume<override>()<computes>:int = Lives
        animal := class<abstract>:
            Volume()<computes>:int

    btm_recursion_uses_last := module:
        animal := class<abstract>:
            Volume()<computes>:int
        cat := class(animal):
            Lives:int = 9
            Volume<override>()<computes>:int = Lives
        dog := class(animal):
            Volume<override>()<computes>:int = 9
        Noise():int =
            A := Choose(IsEven(4))
            C := Loudest(cat{}, cat{Lives := 3})
            Loudest(A, dog{}).Volume() + C.Lives
        IsOdd(N:int):logic =
            if (N = 0) then false else IsEven(N - 1)
        IsEven(N:int):logic =
            if (N = 0) then true else IsOdd(N - 1)
        Loudest(X:t, Y:t where t:subtype(animal)):t =
            if (X.Volume() >= Y.Volume()) then X else Y
        Choose(B:logic):animal =
            if (B?) then cat{} else dog{}

    # Nested modules, qualified names, a `using` of a module and one of a local
    btm_modules_uses_first := module:
        using{outer.inner}
        using{outer}
        Reach():int =
            P := point{X := Deep()}
            using{P}
            X + Y + Shallow() + (outer.inner:)Deep() + (outer:)Shallow() + outer.inner.Depth + inner.Depth
        outer := module:
            Shallow<public>():int = inner.Deep() + inner.Depth
            inner<public> := module:
                point<public> := class:
                    X<public>:int = 1
                    Y<public>:int = Depth
                Deep<public>():int = Depth * 2
                Depth<public>:int = 2

    btm_modules_uses_last := module:
        outer := module:
            inner<public> := module:
                Depth<public>:int = 2
                Deep<public>():int = Depth * 2
                point<public> := class:
                    X<public>:int = 1
                    Y<public>:int = Depth
            Shallow<public>():int = inner.Deep() + inner.Depth
        Reach():int =
            P := point{X := Deep()}
            using{P}
            X + Y + Shallow() + (outer.inner:)Deep() + (outer:)Shallow() + outer.inner.Depth + inner.Depth
        using{outer}
        using{outer.inner}
