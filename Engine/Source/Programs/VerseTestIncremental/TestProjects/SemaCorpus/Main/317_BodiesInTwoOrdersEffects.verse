# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

bodies_in_two_orders_effects := module:
    # Concurrency expressions over functions that suspend, the functions written after
    bte_concurrency_uses_first := module:
        Run()<suspends>:int =
            A := rush:
                Slow(1)
                Slow(2)
            B := race:
                Slow(3)
                Fast()
            C := sync:
                Slow(4)
                Fast()
            branch:
                Slow(5)
            spawn{Slow(6)}
            A + B + C(0) + C(1)
        Slow(X:int)<suspends>:int = X
        Fast()<suspends>:int = 0

    bte_concurrency_uses_last := module:
        Fast()<suspends>:int = 0
        Slow(X:int)<suspends>:int = X
        Run()<suspends>:int =
            A := rush:
                Slow(1)
                Slow(2)
            B := race:
                Slow(3)
                Fast()
            C := sync:
                Slow(4)
                Fast()
            branch:
                Slow(5)
            spawn{Slow(6)}
            A + B + C(0) + C(1)

    # Effects of functions that call each other: one that reads, one that only computes, one that transacts
    bte_effects_uses_first := module:
        Effects():int =
            C := counter{}
            C.Bump()
            Read(C) + Pure(3) + Make().Value
        counter := class:
            var Value:int = 0
            Bump():void = set Value += 1
        Read(C:counter)<reads>:int = C.Value
        Pure(X:int)<computes>:int = X * X
        Make()<transacts>:counter = counter{}

    bte_effects_uses_last := module:
        Make()<transacts>:counter = counter{}
        Pure(X:int)<computes>:int = X * X
        Read(C:counter)<reads>:int = C.Value
        counter := class:
            var Value:int = 0
            Bump():void = set Value += 1
        Effects():int =
            C := counter{}
            C.Bump()
            Read(C) + Pure(3) + Make().Value

    # Casts down a class hierarchy and to an interface in the conditions of an if with else if, the classes written after
    bte_casts_uses_first := module:
        Cast(S:shape):int =
            if (C := circle[S]):
                C.Radius
            else if (Q := square[S]):
                Q.Side
            else if (N := named[S]):
                N.Name().Length
            else:
                0
        shape := class{}
        circle := class(shape):
            Radius:int = 1
        square := class(shape):
            Side:int = 2
        named := interface:
            Name():string
        label := class(shape, named):
            Name<override>():string = "l"

    bte_casts_uses_last := module:
        label := class(shape, named):
            Name<override>():string = "l"
        named := interface:
            Name():string
        square := class(shape):
            Side:int = 2
        circle := class(shape):
            Radius:int = 1
        shape := class{}
        Cast(S:shape):int =
            if (C := circle[S]):
                C.Radius
            else if (Q := square[S]):
                Q.Side
            else if (N := named[S]):
                N.Name().Length
            else:
                0

    # Division of integers, a rational that is floored and ceiled, in functions that can fail
    bte_division_uses_first := module:
        Lib(X:int)<decides><transacts>:int = Abs(Half[X] - Up[X]) + Half[X]
        Half(X:int)<decides><transacts>:int = Floor(X / 2)
        Up(X:int)<decides><transacts>:int = Ceil(X / 2)

    bte_division_uses_last := module:
        Up(X:int)<decides><transacts>:int = Ceil(X / 2)
        Half(X:int)<decides><transacts>:int = Floor(X / 2)
        Lib(X:int)<decides><transacts>:int = Abs(Half[X] - Up[X]) + Half[X]

    # Methods that pass Self on, to functions and methods written after
    bte_self_uses_first := module:
        Use():int =
            R := registry{}
            N := node{Value := 2}
            N.Register(R)
            N.Me().Sum() + R.Nodes.Length
        node := class:
            Value:int = 1
            Next:?node = false
            Sum():int = Value + (if (N := Next?) then N.Sum() else 0)
            Register(R:registry):void = R.Add(Self)
            Me():node = Self
        registry := class:
            var Nodes:[]node = array{}
            Add(N:node):void = set Nodes += array{N}

    bte_self_uses_last := module:
        registry := class:
            var Nodes:[]node = array{}
            Add(N:node):void = set Nodes += array{N}
        node := class:
            Value:int = 1
            Next:?node = false
            Sum():int = Value + (if (N := Next?) then N.Sum() else 0)
            Register(R:registry):void = R.Add(Self)
            Me():node = Self
        Use():int =
            R := registry{}
            N := node{Value := 2}
            N.Register(R)
            N.Me().Sum() + R.Nodes.Length

    # A loop with break and else if, and a profile block around the result
    bte_loops_uses_first := module:
        Steps(N:int):int =
            var I:int = 0
            var Acc:int = 0
            loop:
                if (I >= N):
                    break
                else if (I > 2):
                    set Acc += Even(I)
                else:
                    set Acc += Odd(I)
                set I += 1
            profile("steps"):
                Acc
        Even(X:int):int = X
        Odd(X:int):int = 0 - X

    bte_loops_uses_last := module:
        Odd(X:int):int = 0 - X
        Even(X:int):int = X
        Steps(N:int):int =
            var I:int = 0
            var Acc:int = 0
            loop:
                if (I >= N):
                    break
                else if (I > 2):
                    set Acc += Even(I)
                else:
                    set Acc += Odd(I)
                set I += 1
            profile("steps"):
                Acc

    # A concrete subtype passed to a function that makes an instance of it
    bte_concrete_uses_first := module:
        Types():int = Make(derived_thing).Id + Make(base_thing).Id
        Make(T:concrete_subtype(base_thing)):base_thing = T{}
        base_thing := class<concrete>:
            Id:int = 0
        derived_thing := class<concrete>(base_thing):
            Id<override>:int = 1

    bte_concrete_uses_last := module:
        derived_thing := class<concrete>(base_thing):
            Id<override>:int = 1
        base_thing := class<concrete>:
            Id:int = 0
        Make(T:concrete_subtype(base_thing)):base_thing = T{}
        Types():int = Make(derived_thing).Id + Make(base_thing).Id

    # A castable subtype used as a cast in the filter of a for
    bte_castable_uses_first := module:
        Parts():int = Find(wheel, array{wheel{}, door{}, wheel{}})
        Find(T:castable_subtype(part), Ps:[]part):int =
            var N:int = 0
            for (P : Ps, T[P]):
                set N += 1
            N
        part := class<castable>{}
        wheel := class(part){}
        door := class(part){}

    bte_castable_uses_last := module:
        door := class(part){}
        wheel := class(part){}
        part := class<castable>{}
        Find(T:castable_subtype(part), Ps:[]part):int =
            var N:int = 0
            for (P : Ps, T[P]):
                set N += 1
            N
        Parts():int = Find(wheel, array{wheel{}, door{}, wheel{}})
