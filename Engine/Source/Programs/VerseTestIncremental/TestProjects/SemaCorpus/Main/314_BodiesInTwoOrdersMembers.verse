# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

bodies_in_two_orders_members := module:
    # An interface with data and a method with a body, access levels used from a subclass and from another instance
    btb_access_uses_first := module:
        Meet():int =
            A := guest{}
            B := host{}
            G:greeter = A
            G.Greet().Length + A.Peek(B) + B.Open() + guest{}.Open()
        guest := class(host):
            Open<override>():int = Hidden() + 1
        host := class(greeter):
            Secret<private>:int = 1
            Name<override>():string = "host"
            Hidden<protected>():int = Secret + Offset
            Peek(Other:host):int = Other.Secret + Other.Hidden()
            Open():int = Hidden()
        greeter := interface:
            Greeting:string = "hi "
            Greet():string = Greeting + Name()
            Name():string
        Offset<internal>:int = 3

    btb_access_uses_last := module:
        Offset<internal>:int = 3
        greeter := interface:
            Greeting:string = "hi "
            Greet():string = Greeting + Name()
            Name():string
        host := class(greeter):
            Secret<private>:int = 1
            Name<override>():string = "host"
            Hidden<protected>():int = Secret + Offset
            Peek(Other:host):int = Other.Secret + Other.Hidden()
            Open():int = Hidden()
        guest := class(host):
            Open<override>():int = Hidden() + 1
        Meet():int =
            A := guest{}
            B := host{}
            G:greeter = A
            G.Greet().Length + A.Peek(B) + B.Open() + guest{}.Open()

    # One name for functions of two modules, both found through `using`
    btb_usings_uses_first := module:
        using{numbers}
        using{texts}
        Render():int =
            Show(1) + Show("a") + numbers.Show(2) + (texts:)Show("b") + Twice(Show(3))
        numbers := module:
            Show<public>(X:int):int = X
            Twice<public>(X:int):int = X + X
        texts := module:
            Show<public>(X:string):int = X.Length

    btb_usings_uses_last := module:
        texts := module:
            Show<public>(X:string):int = X.Length
        numbers := module:
            Show<public>(X:int):int = X
            Twice<public>(X:int):int = X + X
        Render():int =
            Show(1) + Show("a") + numbers.Show(2) + (texts:)Show("b") + Twice(Show(3))
        using{texts}
        using{numbers}

    # Methods with named parameters whose defaults name members, a failing method called in square brackets, a return type an override narrows
    btb_methods_uses_first := module:
        Chain():int =
            S := scaled{Factor := 3}
            T := S.With(2).With(1, ?By := 4)
            C:plain = T.Clone()
            D := T.Clone()
            (T.Get[0] or 0) + (C.Get[9] or S.Scale()) + D.Factor + D.Scale(?By := 2)
        scaled := class(plain):
            Factor:int = 2
            Scale(?By:int = Factor):int = Items.Length * By
            With(N:int, ?By:int = 1):scaled = scaled{Items := Items + array{N * By}, Factor := Factor}
            Clone<override>():scaled = scaled{Items := Items, Factor := Factor}
            Get<override>(I:int)<decides><transacts>:int = (super:)Get[I] * Factor
        plain := class:
            Items:[]int = array{}
            Clone():plain = plain{Items := Items}
            Get(I:int)<decides><transacts>:int = Items[I]

    btb_methods_uses_last := module:
        plain := class:
            Items:[]int = array{}
            Clone():plain = plain{Items := Items}
            Get(I:int)<decides><transacts>:int = Items[I]
        scaled := class(plain):
            Factor:int = 2
            Scale(?By:int = Factor):int = Items.Length * By
            With(N:int, ?By:int = 1):scaled = scaled{Items := Items + array{N * By}, Factor := Factor}
            Clone<override>():scaled = scaled{Items := Items, Factor := Factor}
            Get<override>(I:int)<decides><transacts>:int = (super:)Get[I] * Factor
        Chain():int =
            S := scaled{Factor := 3}
            T := S.With(2).With(1, ?By := 4)
            C:plain = T.Clone()
            D := T.Clone()
            (T.Get[0] or 0) + (C.Get[9] or S.Scale()) + D.Factor + D.Scale(?By := 2)

    # An enumeration as the key of a map and in a `case` with every enumerator, a `var` of an option and of a class, `set` through members
    btb_paints_uses_first := module:
        Paint():int =
            var Current:?color = false
            var Box:holder = holder{}
            Costs:[color]int = map{color.Red => 1, color.Green => 2}
            for (C : array{color.Red, color.Blue, color.Green}):
                set Current = option{C}
                set Box.Held.Count += Costs[C] or Price(C)
            set Box = holder{Held := counter{Count := Box.Held.Count * 2}}
            Box.Held.Count + (if (Last := Current?, Last = color.Green) then 1 else 0)
        Price(C:color):int =
            case (C):
                color.Red => 1
                color.Green => 2
                color.Blue => 3
        holder := class:
            Held:counter = counter{}
        counter := class:
            var Count:int = 0
        color := enum{Red, Green, Blue}

    btb_paints_uses_last := module:
        color := enum{Red, Green, Blue}
        counter := class:
            var Count:int = 0
        holder := class:
            Held:counter = counter{}
        Price(C:color):int =
            case (C):
                color.Red => 1
                color.Green => 2
                color.Blue => 3
        Paint():int =
            var Current:?color = false
            var Box:holder = holder{}
            Costs:[color]int = map{color.Red => 1, color.Green => 2}
            for (C : array{color.Red, color.Blue, color.Green}):
                set Current = option{C}
                set Box.Held.Count += Costs[C] or Price(C)
            set Box = holder{Held := counter{Count := Box.Held.Count * 2}}
            Box.Held.Count + (if (Last := Current?, Last = color.Green) then 1 else 0)

    # Failure in failure: `not`, `or` between calls that may fail, `logic` and `option` around them, a `for` that filters by one
    btb_failures_uses_first := module:
        Sift():int =
            Evens := for (X : Inputs, Even[X]) { X }
            Odd := logic{not Even[Inputs[0]]}
            Pick := option{Small[Inputs[1]] or Even[Inputs[2]]}
            Both := if (X := Small[5], Even[X] or Small[X]) then X else 0
            Evens.Length + (if (Odd?) then 1 else 0) + (Pick? or Both)
        Small(X:int)<decides><transacts>:int =
            X < Limit
            X
        Even(X:int)<decides><transacts>:int =
            Half := Floor(X / 2)
            Half * 2 = X
            Half
        Inputs:[]int = array{1, 2, 3, 4}
        Limit:int = 10

    btb_failures_uses_last := module:
        Limit:int = 10
        Inputs:[]int = array{1, 2, 3, 4}
        Even(X:int)<decides><transacts>:int =
            Half := Floor(X / 2)
            Half * 2 = X
            Half
        Small(X:int)<decides><transacts>:int =
            X < Limit
            X
        Sift():int =
            Evens := for (X : Inputs, Even[X]) { X }
            Odd := logic{not Even[Inputs[0]]}
            Pick := option{Small[Inputs[1]] or Even[Inputs[2]]}
            Both := if (X := Small[5], Even[X] or Small[X]) then X else 0
            Evens.Length + (if (Odd?) then 1 else 0) + (Pick? or Both)
