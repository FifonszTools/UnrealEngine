# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

bodies_in_two_orders_names := module:
    # Data of the module, one a struct, read in a function written before
    btn_data_uses_first := module:
        UseTotal():int = Base + Limits.Low + Limits.High
        Base:int = 21
        Limits:limits = limits{High := 5}
        limits := struct<computes>:
            Low:int = 0
            High:int

    btn_data_uses_last := module:
        limits := struct<computes>:
            Low:int = 0
            High:int
        Limits:limits = limits{High := 5}
        Base:int = 21
        UseTotal():int = Base + Limits.Low + Limits.High

    # Functions of modules inside modules, named with a path and with a qualifier
    btn_paths_uses_first := module:
        Paths():int = shed.Top() + shed.shelf.Deep() + shed.shelf.(shed.shelf:)Deep() + shed.(shed:)Top()
        shed := module:
            Top<public>():int = shelf.Deep() + 1
            shelf<public> := module:
                Deep<public>():int = 2

    btn_paths_uses_last := module:
        shed := module:
            Top<public>():int = shelf.Deep() + 1
            shelf<public> := module:
                Deep<public>():int = 2
        Paths():int = shed.Top() + shed.shelf.Deep() + shed.shelf.(shed.shelf:)Deep() + shed.(shed:)Top()

    # One name for functions of several parameter types, and extension methods of the name, chosen by the arguments
    btn_overloads_uses_first := module:
        Pick():int = Size(1) + Size("ab") + Size(1, 2) + Size(1.5) + 3.Size() + "abc".Size()
        Size(X:int):int = X
        Size(X:string):int = X.Length
        Size(X:float):int = 1
        Size(X:int, Y:int):int = X + Y
        (X:int).Size():int = X + 100
        (X:string).Size():int = X.Length + 100

    btn_overloads_uses_last := module:
        (X:string).Size():int = X.Length + 100
        (X:int).Size():int = X + 100
        Size(X:int, Y:int):int = X + Y
        Size(X:float):int = 1
        Size(X:string):int = X.Length
        Size(X:int):int = X
        Pick():int = Size(1) + Size("ab") + Size(1, 2) + Size(1.5) + 3.Size() + "abc".Size()

    # An interface with a method that has a body, classes that take it and override it, called through the interface
    btn_interfaces_uses_first := module:
        Speak():int = Loud(dog{}) + Loud(cat{}) + Loud(fish{})
        Loud(A:animal):int = A.Sound().Length + A.Legs()
        animal := interface:
            Sound():string
            Legs():int = 4
        dog := class(animal):
            Sound<override>():string = "woof"
        cat := class(animal):
            Sound<override>():string = "meow"
        fish := class(animal):
            Sound<override>():string = ""
            Legs<override>():int = 0

    btn_interfaces_uses_last := module:
        fish := class(animal):
            Sound<override>():string = ""
            Legs<override>():int = 0
        cat := class(animal):
            Sound<override>():string = "meow"
        dog := class(animal):
            Sound<override>():string = "woof"
        animal := interface:
            Sound():string
            Legs():int = 4
        Loud(A:animal):int = A.Sound().Length + A.Legs()
        Speak():int = Loud(dog{}) + Loud(cat{}) + Loud(fish{})

    # Structs inside structs compared, and as keys of a map
    btn_structs_uses_first := module:
        Geo():int =
            A := point{X := 1, Y := 2}
            B := point{X := 1, Y := 2}
            S := segment{From := A, To := B}
            M:[point]int = map{A => 1}
            (if (A = B) then 1 else 0) + (if (S.From = S.To) then 1 else 0) + (M[B] or 0) + Len(S)
        Len(S:segment):int = Abs(S.To.X - S.From.X) + Abs(S.To.Y - S.From.Y)
        segment := struct:
            From:point = point{}
            To:point = point{}
        point := struct:
            X:int = 0
            Y:int = 0

    btn_structs_uses_last := module:
        point := struct:
            X:int = 0
            Y:int = 0
        segment := struct:
            From:point = point{}
            To:point = point{}
        Len(S:segment):int = Abs(S.To.X - S.From.X) + Abs(S.To.Y - S.From.Y)
        Geo():int =
            A := point{X := 1, Y := 2}
            B := point{X := 1, Y := 2}
            S := segment{From := A, To := B}
            M:[point]int = map{A => 1}
            (if (A = B) then 1 else 0) + (if (S.From = S.To) then 1 else 0) + (M[B] or 0) + Len(S)

    # A function chosen by a case over an enumeration, returned and called
    btn_chosen_uses_first := module:
        Calc():int = Op(op.Add)(1, 2) + Op(op.Mul)(3, 4) + Apply2(Op(op.Sub), 5, 6)
        Op(O:op):type{_(:int, :int):int} =
            case (O):
                op.Add => Plus
                op.Mul => Times
                op.Sub => Minus
        Apply2(F(:int, :int):int, X:int, Y:int):int = F(X, Y)
        Plus(X:int, Y:int):int = X + Y
        Times(X:int, Y:int):int = X * Y
        Minus(X:int, Y:int):int = X - Y
        op := enum{Add, Mul, Sub}

    btn_chosen_uses_last := module:
        op := enum{Add, Mul, Sub}
        Minus(X:int, Y:int):int = X - Y
        Times(X:int, Y:int):int = X * Y
        Plus(X:int, Y:int):int = X + Y
        Apply2(F(:int, :int):int, X:int, Y:int):int = F(X, Y)
        Op(O:op):type{_(:int, :int):int} =
            case (O):
                op.Add => Plus
                op.Mul => Times
                op.Sub => Minus
        Calc():int = Op(op.Add)(1, 2) + Op(op.Mul)(3, 4) + Apply2(Op(op.Sub), 5, 6)
