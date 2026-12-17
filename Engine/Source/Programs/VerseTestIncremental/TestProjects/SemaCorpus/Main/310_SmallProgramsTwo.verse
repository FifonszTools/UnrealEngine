# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# More small programs as a user writes them: a queue, tuples, a map that is set, casts, floats, loops, aliases, modules, extension methods

# A queue over a var array with set, a slice and a filter
rle_a_queue := class:
    var Items:[]int = array{}
    Push(X:int)<transacts>:void =
        set Items += array{X}
    Pop()<decides><transacts>:int =
        Front := Items[0]
        Rest := Items.Slice[1]
        set Items = Rest
        Front
    Evens()<transacts>:[]int = for (X : Items, Mod[X, 2] = 0) { X }
    Count<public>()<transacts>:int = Items.Length
rle_a_Use()<transacts>:int =
    Q := rle_a_queue{}
    Q.Push(1)
    Q.Push(2)
    (Q.Pop[] or 0) + Q.Evens().Length + Q.Count()

# Tuples: a function that returns one, taken apart, indexed and passed on
rle_b_MinMax(Xs:[]int)<decides><transacts>:tuple(int, int) =
    var Lo:int = Xs[0]
    var Hi:int = Xs[0]
    for (X : Xs):
        if (X < Lo) { set Lo = X }
        if (X > Hi) { set Hi = X }
    (Lo, Hi)
rle_b_Span(Range:tuple(int, int))<computes>:int = Range(1) - Range(0)
rle_b_Sum(A:int, B:int)<computes>:int = A + B
rle_b_Use(Xs:[]int)<transacts>:int =
    if (Pair := rle_b_MinMax[Xs], Lo := Pair(0), Hi := Pair(1)):
        rle_b_Span(Pair) + rle_b_Sum(Pair) + Lo + Hi
    else:
        0

# A var map: counts, an update of an entry, iteration over keys and values
rle_c_tally := class:
    var Counts:[string]int = map{}
    Add(Word:string)<transacts>:void =
        Old := Counts[Word] or 0
        if (set Counts[Word] = Old + 1) {}
    Bump(Word:string)<decides><transacts>:void =
        set Counts[Word] += 1
    Total()<transacts>:int =
        var Sum:int = 0
        for (Word -> N : Counts, Word.Length > 0):
            set Sum += N
        Sum
    Most()<decides><transacts>:string =
        var Best:?string = false
        var BestN:int = 0
        for (Word -> N : Counts, N > BestN):
            set Best = option{Word}
            set BestN = N
        Best?

# Casts down a hierarchy, a unique class compared, an interface test
rle_e_named := interface:
    Name():string
rle_e_base := class<unique>:
    Id:int = 0
rle_e_pet := class(rle_e_base, rle_e_named):
    Name<override>():string = "pet"
rle_e_toy := class(rle_e_base){}
rle_e_Describe(B:rle_e_base):string =
    if (P := rle_e_pet[B]):
        P.Name()
    else if (N := rle_e_named[B]):
        N.Name()
    else if (rle_e_toy[B]):
        "toy"
    else:
        "thing"
rle_e_Same(A:rle_e_base, B:rle_e_base)<decides><transacts>:rle_e_base = A = B

# Floats: conversions, roots and rounding, a struct of two floats with methods outside it
rle_f_vec := struct<computes>:
    X:float = 0.0
    Y:float = 0.0
rle_f_Length(V:rle_f_vec)<transacts>:float = Sqrt(V.X * V.X + V.Y * V.Y)
rle_f_Scale(V:rle_f_vec, K:float)<computes>:rle_f_vec = rle_f_vec{X := V.X * K, Y := V.Y * K}
rle_f_Cells(V:rle_f_vec)<decides><transacts>:int = Floor[V.X] + Round[V.Y] + Ceil[V.X * 0.5]
rle_f_Mid(A:int, B:int)<computes>:float = (A * 1.0 + B * 1.0) / 2.0
rle_f_Use()<transacts>:float = rle_f_Length(rle_f_Scale(rle_f_vec{X := 3.0, Y := 4.0}, rle_f_Mid(1, 3)))

# Loop with break, a block, an early return, and recursion
rle_g_Find(Xs:[]int, Target:int):int =
    var I:int = 0
    loop:
        if (Xs[I] = Target) { return I }
        set I += 1
        if (I >= Xs.Length) { break }
    -1
rle_g_Fact(N:int):int = if (N <= 1) then 1 else N * rle_g_Fact(N - 1)
rle_g_Even(N:int)<decides><transacts>:void = { N = 0 or rle_g_Odd[N - 1] }
rle_g_Odd(N:int)<decides><transacts>:void = { N <> 0; rle_g_Even[N - 1] }
rle_g_Use(Xs:[]int):int =
    Base := block:
        F := rle_g_Fact(3)
        F + 1
    Base + rle_g_Find(Xs, 2)

# Type aliases, a parametric alias, and a function over a subtype
rle_h_id := int
rle_h_pair(t:type) := tuple(t, t)
rle_h_table := [rle_h_id]string
rle_h_base := class{Tag:string = "b"}
rle_h_leaf := class(rle_h_base){}
rle_h_Swap(P:rle_h_pair(t) where t:type)<computes>:rle_h_pair(t) = (P(1), P(0))
rle_h_Lookup(T:rle_h_table, Id:rle_h_id)<computes>:string = T[Id] or "none"
rle_h_Make(T:subtype(rle_h_base))<computes>:string = "made"
rle_h_First(Xs:[]t where t:subtype(rle_h_base))<decides><transacts>:t = Xs[0]
rle_h_Use(Leaves:[]rle_h_leaf)<decides><transacts>:string =
    rle_h_Lookup(map{1 => "a"}, rle_h_Swap((1, 2))(1)) + rle_h_Make(rle_h_leaf) + rle_h_First[Leaves].Tag

# Nested modules with using, a qualified name, and private members
rle_i_game := module:
    rules<public> := module:
        MaxPlayers<public>:int = 4
        Clamp<public>(N:int)<computes>:int = if (N > MaxPlayers) then MaxPlayers else N
    state<public> := class:
        var<private> Players<public>:int = 0
        Join<public>()<transacts>:void =
            set Players = rules.Clamp(Players + 1)
using { rle_i_game }
rle_i_Use()<transacts>:int =
    S := state{}
    S.Join()
    S.Players + rle_i_game.rules.MaxPlayers + rules.Clamp(9)

# Extension methods on arrays and strings, and a case over an int
(S:string).rle_j_Twice()<computes>:string = S + S
(Xs:[]int).rle_j_Sum()<transacts>:int =
    var Total:int = 0
    for (X : Xs) { set Total += X }
    Total
(X:int).rle_j_Name()<computes>:string =
    case (X):
        0 => "zero"
        1 => "one"
        _ => "many"
rle_j_Use()<transacts>:string = array{1, 2}.rle_j_Sum().rle_j_Name().rle_j_Twice()
