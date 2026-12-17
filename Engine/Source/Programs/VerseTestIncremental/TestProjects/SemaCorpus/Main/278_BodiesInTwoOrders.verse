# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

bodies_in_two_orders := module:
    # Overloads, named parameters with defaults, a tuple for the parameters
    bto_overloads_uses_first := module:
        UseAll():int =
            Pick(1) + Pick(1.0) + Pick("a") + Twice(3) + Named(?B := 2) + Named(?A := 1, ?B := 3) + Sum((1, 2)) + Sum(1, 2)
        Twice(X:int):int = Pick(X) + Pick(X)
        Named(?A:int = 10, ?B:int = Pick(1.5)):int = A + B
        Sum(X:int, Y:int):int = X + Y
        Pick(X:int):int = X
        Pick(X:float)<computes>:int = 2
        Pick(X:string):int = 3

    bto_overloads_uses_last := module:
        Pick(X:string):int = 3
        Pick(X:float)<computes>:int = 2
        Pick(X:int):int = X
        Sum(X:int, Y:int):int = X + Y
        Named(?A:int = 10, ?B:int = Pick(1.5)):int = A + B
        Twice(X:int):int = Pick(X) + Pick(X)
        UseAll():int =
            Pick(1) + Pick(1.0) + Pick("a") + Twice(3) + Named(?B := 2) + Named(?A := 1, ?B := 3) + Sum((1, 2)) + Sum(1, 2)

    # Methods, overrides, `(super:)`, archetypes, a default that names data of the module
    bto_methods_uses_first := module:
        MakeTotal():int =
            D := derived{Start := 3, Bonus := Origin}
            B:base = D
            E := base{}
            B.Total() + D.Extra() + E.Total() + D.Name().Length
        derived := class(base):
            Bonus:int = 2
            Name<override>():string = "derived"
            Extra<override>():int = (super:)Extra() + Bonus
        base := class:
            Start:int = Origin
            Name():string = "base"
            Total():int = Start + Extra()
            Extra():int = 1
        Origin:int = 5

    bto_methods_uses_last := module:
        Origin:int = 5
        base := class:
            Start:int = Origin
            Name():string = "base"
            Total():int = Start + Extra()
            Extra():int = 1
        derived := class(base):
            Bonus:int = 2
            Name<override>():string = "derived"
            Extra<override>():int = (super:)Extra() + Bonus
        MakeTotal():int =
            D := derived{Start := 3, Bonus := Origin}
            B:base = D
            E := base{}
            B.Total() + D.Extra() + E.Total() + D.Name().Length

    # Failure contexts: an index, a comparison, a call in square brackets, an option
    bto_failure_uses_first := module:
        Count(Xs:[]int):int =
            var N:int = 0
            for (I -> X : Xs, X > I, Y := FirstPositive[Xs]):
                set N += Y + Lookup(map{"a" => X}, "a")
            N + OptValue(option{N})
        OptValue(O:?int):int = O? or Lookup(map{"a" => 1}, "a")
        Lookup(M:[string]int, K:string):int =
            if (V := M[K], V > 0) then V else 0
        FirstPositive(Xs:[]int)<decides><transacts>:int =
            X := Xs[0]
            X > 0
            X

    bto_failure_uses_last := module:
        FirstPositive(Xs:[]int)<decides><transacts>:int =
            X := Xs[0]
            X > 0
            X
        Lookup(M:[string]int, K:string):int =
            if (V := M[K], V > 0) then V else 0
        OptValue(O:?int):int = O? or Lookup(map{"a" => 1}, "a")
        Count(Xs:[]int):int =
            var N:int = 0
            for (I -> X : Xs, X > I, Y := FirstPositive[Xs]):
                set N += Y + Lookup(map{"a" => X}, "a")
            N + OptValue(option{N})

    # Parametric functions and a parametric class
    bto_parametric_uses_first := module:
        UseParametric():int =
            B := box(int){Value := Id(1)}
            Fs := array{B.Get(), Id(2)}
            if (F := First[Fs]) then F + Id(B).Get() else 0
        box(t:type) := class:
            Value:t
            Get():t = Value
        First(Xs:[]t where t:type)<decides><transacts>:t = Xs[0]
        Id(X:t where t:type):t = X

    bto_parametric_uses_last := module:
        Id(X:t where t:type):t = X
        First(Xs:[]t where t:type)<decides><transacts>:t = Xs[0]
        box(t:type) := class:
            Value:t
            Get():t = Value
        UseParametric():int =
            B := box(int){Value := Id(1)}
            Fs := array{B.Get(), Id(2)}
            if (F := First[Fs]) then F + Id(B).Get() else 0

    # `case`, `loop` with `break`, `block`
    bto_control_uses_first := module:
        Run():int =
            Loop(3) + Blocks() + Classify(Loop(1)).Length
        Blocks():int =
            A := block:
                B := Loop(2)
                B + 1
            A * 2
        Loop(N:int):int =
            var I:int = 0
            var Acc:int = 0
            loop:
                if (I >= N):
                    break
                set Acc += I
                set I += 1
            Acc
        Classify(X:int):string =
            case (X):
                0 => "zero"
                1 => "one"
                _ => "many"

    bto_control_uses_last := module:
        Classify(X:int):string =
            case (X):
                0 => "zero"
                1 => "one"
                _ => "many"
        Loop(N:int):int =
            var I:int = 0
            var Acc:int = 0
            loop:
                if (I >= N):
                    break
                set Acc += I
                set I += 1
            Acc
        Blocks():int =
            A := block:
                B := Loop(2)
                B + 1
            A * 2
        Run():int =
            Loop(3) + Blocks() + Classify(Loop(1)).Length
