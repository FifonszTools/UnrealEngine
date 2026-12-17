# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Small programs as a user writes them: classes, interfaces, generics, maps, loops, failure, concurrency

# A table of players with scores, a map of instances and an event
rlc_a_player := class<unique>:
    Name:string
    var Score:int = 0
    var Items:[]string = array{}
rlc_a_board := class:
    var Players:[string]rlc_a_player = map{}
    Updated:event(rlc_a_player) = event(rlc_a_player){}
    AddPlayer(Name:string)<transacts>:rlc_a_player =
        if (Existing := Players[Name]):
            Existing
        else:
            P := rlc_a_player{Name := Name}
            if (set Players[Name] = P) {}
            P
    AddScore(Name:string, Amount:int):void =
        if (P := Players[Name]):
            set P.Score += Amount
            Updated.Signal(P)
    Best()<transacts><decides>:rlc_a_player =
        var Result:?rlc_a_player = false
        for (Name->P : Players):
            if (R := Result?, R.Score >= P.Score) {} else { set Result = option{P} }
        Result?
    Describe()<transacts>:string =
        var S:string = ""
        for (Name->P : Players):
            set S += "{Name}: {P.Score}\n"
        S

# A worker with a stop event, a race, a loop and a spawn
rlc_b_worker := class:
    Stop:event() = event(){}
    Ticked:event(int) = event(int){}
    var Count:int = 0
    Run()<suspends>:void =
        race:
            Stop.Await()
            loop:
                N := Ticked.Await()
                set Count += N
    Start():void =
        spawn{Run()}
    Finish():void =
        Stop.Signal()

# An enumeration, a case, a struct and an extension method of an array
rlc_c_kind := enum{Small, Medium, Large}
rlc_c_item := struct:
    Kind:rlc_c_kind = rlc_c_kind.Small
    Weight:float = 1.0
(Items:[]rlc_c_item).rlc_c_Total()<transacts>:float =
    var Sum:float = 0.0
    for (Item : Items):
        set Sum += Item.Weight * rlc_c_Scale(Item.Kind)
    Sum
rlc_c_Scale(Kind:rlc_c_kind)<computes>:float =
    case (Kind):
        rlc_c_kind.Small => 1.0
        rlc_c_kind.Medium => 2.0
        rlc_c_kind.Large => 4.0
rlc_c_Use()<transacts>:float = array{rlc_c_item{}, rlc_c_item{Kind := rlc_c_kind.Large, Weight := 2.5}}.rlc_c_Total()

# An interface, an abstract class, overrides, `super` and a cast
rlc_d_shape := interface:
    Area():float
    Name():string = "shape"
rlc_d_base := class<abstract>(rlc_d_shape):
    Scale:float = 1.0
    Describe():string = "{Name()} of {Area()}"
rlc_d_square := class(rlc_d_base):
    Side:float = 1.0
    Area<override>():float = Side * Side * Scale
    Name<override>():string = "square"
rlc_d_big := class(rlc_d_square):
    Area<override>():float = (super:)Area() * 2.0
rlc_d_Use(S:rlc_d_shape):float =
    if (Sq := rlc_d_square[S]) then Sq.Side else S.Area()

# Options through members, defaults with `or`, and index iteration
rlc_e_node := class:
    Value:int = 0
    Next:?rlc_e_node = false
rlc_e_Second(N:rlc_e_node):int = N.Next?.Value or -1
rlc_e_Third(N:rlc_e_node)<decides><transacts>:int = N.Next?.Next?.Value
rlc_e_Find(Xs:[]int, Target:int)<decides><transacts>:int =
    var Found:?int = false
    for (I -> X : Xs, X = Target, not Found?):
        set Found = option{I}
    Found?
rlc_e_Use(Xs:[]int):int = rlc_e_Find[Xs, 3] or Xs.Length

# The math functions of the library and comparisons
rlc_f_Clamp(X:int, Lo:int, Hi:int):int = Min(Max(X, Lo), Hi)
rlc_f_Wrap(X:int, N:int)<decides><transacts>:int = Mod[X, N]
rlc_f_Dist(A:float, B:float):float = Abs(A - B)
rlc_f_Half(X:int)<decides><transacts>:int = Floor(X / 2)
rlc_f_In(X:int, Lo:int, Hi:int)<decides><transacts>:void =
    Lo <= X
    X <= Hi

# Concurrency: sync, rush, branch and defer
rlc_g_c := class:
    E:event(int) = event(int){}
    A()<suspends>:int = E.Await()
    B()<suspends>:int = E.Await() + 1
    F()<suspends>:int =
        Results := sync:
            A()
            B()
        First := rush:
            A()
            B()
        branch:
            A()
        defer:
            E.Signal(0)
        Results(0) + Results(1) + First

# Functions with type variables over arrays and options
rlc_h_First(Xs:[]t where t:type)<decides><transacts>:t = Xs[0]
rlc_h_OrElse(O:?t, D:t where t:type):t = O? or D
rlc_h_Map(Xs:[]t, F(:t)<computes>:u where t:type, u:type)<computes>:[]u = for (X : Xs) { F(X) }
rlc_h_Inc(X:int)<computes>:int = X + 1
rlc_h_Use(Xs:[]int):int = rlc_h_OrElse(option{rlc_h_First[rlc_h_Map(Xs, rlc_h_Inc)]}, 0)

# A generic stack over an array, with a constructor function
rld_a_stack(t:type) := class:
    Elements:[]t = array{}
    Push(Element:t)<transacts>:rld_a_stack(t) = rld_a_stack(t){Elements := Elements + array{Element}}
    Peek()<decides><transacts>:t = Elements[Elements.Length - 1]
    Pop()<decides><transacts>:tuple(rld_a_stack(t), t) =
        Top := Peek[]
        Rest := for (I -> X : Elements, I < Elements.Length - 1) { X }
        (rld_a_stack(t){Elements := Rest}, Top)
    Size()<computes>:int = Elements.Length
rld_a_Make<constructor>(First:t where t:type)<transacts> := rld_a_stack(t):
    Elements := array{First}
rld_a_Use()<decides><transacts>:int =
    S := rld_a_Make(1).Push(2).Push(3)
    Popped := S.Pop[]
    Popped(1) + Popped(0).Size()

# Access levels, a class block, and a member that is set through a method
rld_b_m := module:
    counter<public> := class:
        var<private> Value<public>:int = 0
        Step<protected>:int = 1
        var<private> Notes:[]string = array{}
        block:
            set Value = Step
        Increment<public>():int =
            set Value += Step
            Note("inc {Value}")
            Value
        Note<private>(Text:string):void =
            set Notes += array{Text}
    fast<public> := class(counter):
        Step<override>:int = 10
rld_b_Use():int =
    C := rld_b_m.fast{}
    C.Increment() + C.Value

# A localized message with parameters, and a function that gives one
rld_c_Welcome<localizes>(Name:string, Count:int):message = "Welcome {Name}, you are number {Count}"
rld_c_Plain<localizes>:message = "Nothing to say"
rld_c_Pick(Name:string, Count:int):message =
    if (Count > 0) then rld_c_Welcome(Name, Count) else rld_c_Plain

# Nested arrays, a map of arrays, and strings as arrays of characters
rld_d_Grid(W:int, H:int):[][]int = for (Y := 0..H - 1) { for (X := 0..W - 1) { X + Y * W } }
rld_d_At(G:[][]int, X:int, Y:int)<decides><transacts>:int = G[Y][X]
rld_d_Group(Words:[]string)<transacts>:[int][]string =
    var Result:[int][]string = map{}
    for (Word : Words):
        Existing := Result[Word.Length] or array{}
        if (set Result[Word.Length] = Existing + array{Word}) {}
    Result
rld_d_Count(Text:string, C:char):int =
    var N:int = 0
    for (Ch : Text, Ch = C):
        set N += 1
    N
rld_d_Same(A:string, B:string)<decides><transacts>:void = A = B

# A parametric interface, two classes that have it, and a function over it
rld_e_source(t:type) := interface:
    Next()<decides><transacts>:t
rld_e_counter := class(rld_e_source(int)):
    var N:int = 0
    Next<override>()<decides><transacts>:int =
        set N += 1
        N < 10
        N
rld_e_fixed(t:type) := class(rld_e_source(t)):
    Value:t
    Next<override>()<decides><transacts>:t = Value
rld_e_Take(S:rld_e_source(t), Count:int where t:type)<transacts>:[]t =
    for (I := 1..Count, X := S.Next[]) { X }
rld_e_Use()<transacts>:int = rld_e_Take(rld_e_counter{}, 3).Length + rld_e_Take(rld_e_fixed(string){Value := "a"}, 2).Length

# Logic values, `not`, comparison of options and tuples, and `profile`
rld_g_c := class:
    var On:logic = false
    Toggle():logic =
        if (On?) then set On = false else set On = true
        On
    Both(A:logic, B:logic):logic = logic{A? and B?}
    Either(A:?int, B:?int)<decides><transacts>:int = A? or B?
    Equal(A:tuple(int, string), B:tuple(int, string))<decides><transacts>:void = A = B
    Timed():int = profile("timed") { 1 + 2 }

# A state machine: an enumeration with a `var`, transitions in a case, and an event of the old and new state
rld_h_state := enum{Idle, Running, Done}
rld_h_machine := class:
    var State:rld_h_state = rld_h_state.Idle
    Changed:event(tuple(rld_h_state, rld_h_state)) = event(tuple(rld_h_state, rld_h_state)){}
    Advance():void =
        Old := State
        New := case (Old):
            rld_h_state.Idle => rld_h_state.Running
            rld_h_state.Running => rld_h_state.Done
            rld_h_state.Done => rld_h_state.Done
        if (New <> Old):
            set State = New
            Changed.Signal((Old, New))
    WaitDone()<suspends>:void =
        loop:
            Pair := Changed.Await()
            if (Pair(1) = rld_h_state.Done) then break
