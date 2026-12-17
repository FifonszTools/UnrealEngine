# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# More small programs as a user writes them: a generic container, overloads, super calls, an enumeration as a key, nested archetypes, comparable values, two interfaces

# A generic container with methods over its parameter, held in a var member of another class
rlf_a_bag(t:type) := class:
    var Items:[]t = array{}
    Add(X:t)<transacts>:void =
        set Items += array{X}
    Each(F(:t)<transacts>:void)<transacts>:void =
        for (X : Items) { F(X) }
    HeadOr(Default:t)<transacts>:t = Items[0] or Default
    Size()<transacts>:int = Items.Length
rlf_a_owner := class:
    var Names:rlf_a_bag(string) = rlf_a_bag(string){}
    var Total:int = 0
    Count(S:string)<transacts>:void =
        set Total += S.Length
    Run()<transacts>:int =
        Names.Add("a")
        Names.Each(Count)
        Total + Names.Size() + Names.HeadOr("none").Length

# Functions of one name told apart by their parameters, and methods of one name
rlf_b_Show(X:int)<computes>:string = "int"
rlf_b_Show(X:string)<computes>:string = X
rlf_b_Show(X:float)<computes>:string = "float"
rlf_b_Show(X:int, Y:int)<computes>:string = "two"
rlf_b_c := class:
    Take(X:int)<computes>:int = X
    Take(X:string)<computes>:int = X.Length
rlf_b_Use(C:rlf_b_c)<transacts>:int =
    rlf_b_Show(1).Length + rlf_b_Show("s").Length + rlf_b_Show(1.5).Length + rlf_b_Show(1, 2).Length + C.Take(1) + C.Take("ab")

# A class that calls the method of its super class, with data it overrides and a final method
rlf_c_base := class<abstract>:
    Name<public>:string = "base"
    Cost<public>()<computes>:int
    Describe<final>()<computes>:string = Name
    Total()<computes>:int = Cost()
rlf_c_item := class(rlf_c_base):
    Name<override>:string = "item"
    Cost<override>()<computes>:int = 5
    Total<override>()<computes>:int = (super:)Total() + 1
rlf_c_gem := class<final>(rlf_c_item):
    Cost<override>()<computes>:int = (super:)Cost() * 10
rlf_c_Use()<transacts>:int = rlf_c_gem{}.Total() + rlf_c_item{}.Describe().Length

# An enumeration as the key of a map, compared, and a var of it in a class
rlf_e_team := enum{Red, Blue, None}
rlf_e_score := class:
    var Points:[rlf_e_team]int = map{rlf_e_team.Red => 0, rlf_e_team.Blue => 0}
    var Leader:rlf_e_team = rlf_e_team.None
    Add(T:rlf_e_team, N:int)<transacts>:void =
        if (Old := Points[T], set Points[T] = Old + N) {}
        if (Red := Points[rlf_e_team.Red], Blue := Points[rlf_e_team.Blue]):
            set Leader = if (Red > Blue) then rlf_e_team.Red else if (Blue > Red) then rlf_e_team.Blue else rlf_e_team.None
    IsLeader(T:rlf_e_team)<decides><transacts>:void =
        T = Leader
        T <> rlf_e_team.None

# Archetypes in archetypes, a var struct whose member is set, and an array of instances built in a for
rlf_f_pos := struct<computes>:
    X:int = 0
    Y:int = 0
rlf_f_cell := class:
    var At:rlf_f_pos = rlf_f_pos{}
    Label:string = ""
rlf_f_grid := class:
    Origin:rlf_f_cell = rlf_f_cell{At := rlf_f_pos{X := 1, Y := 1}, Label := "origin"}
    var Cells:[]rlf_f_cell = array{}
    Fill(N:int)<transacts>:void =
        set Cells = for (I := 0..N - 1) { rlf_f_cell{At := rlf_f_pos{X := I}, Label := "c{I}"} }
    Shift()<transacts>:void =
        for (C : Cells):
            set C.At.X += 1
            set C.At = rlf_f_pos{X := C.At.X, Y := Origin.At.Y}

# A function over comparable values, a generic pair class and a function that makes one
rlf_g_Has(Xs:[]t, X:t where t:subtype(comparable))<decides><transacts>:void =
    Xs.Find[X]
rlf_g_Unique(Xs:[]t where t:subtype(comparable))<transacts>:[]t =
    var Out:[]t = array{}
    for (X : Xs, not rlf_g_Has[Out, X]) { set Out += array{X} }
    Out
rlf_g_pair(a:type, b:type) := class:
    Left:a
    Right:b
rlf_g_Pair(L:a, R:b where a:type, b:type)<transacts>:rlf_g_pair(a, b) = rlf_g_pair(a, b){Left := L, Right := R}
rlf_g_Use()<transacts>:int =
    P := rlf_g_Pair(rlf_g_Unique(array{1, 1, 2}), "x")
    P.Left.Length + P.Right.Length

# An interface with a method that has a body, two interfaces on one class, and a call through each
rlf_i_named := interface:
    Name()<computes>:string
    Greeting()<computes>:string = "hello"
rlf_i_counted := interface:
    Count()<computes>:int
rlf_i_thing := class(rlf_i_named, rlf_i_counted):
    Name<override>()<computes>:string = "thing"
    Count<override>()<computes>:int = 1
rlf_i_Use(N:rlf_i_named, C:rlf_i_counted)<transacts>:int = N.Greeting().Length + N.Name().Length + C.Count()
rlf_i_Both()<transacts>:int =
    T := rlf_i_thing{}
    rlf_i_Use(T, T)
