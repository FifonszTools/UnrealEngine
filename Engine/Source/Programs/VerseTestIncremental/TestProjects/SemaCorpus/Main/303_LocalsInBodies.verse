# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Locals in the bodies of functions and methods: in branches, conditions, for clauses, case arms, loops and nested blocks, with and without types

# Locals with and without a type, and a `var` local that is set
loc_a_F(X:int)<transacts>:int =
    A := X + 1
    B:int = A * 2
    var C:int = B
    set C += A
    C

# Locals of one name in the two branches of an `if`
loc_b_F(X:int):int =
    R:int = if (X > 0):
        A := X
        A + 1
    else:
        A := -X
        A + 2
    R

# Locals defined in the condition of an `if`, used in the condition and in the branch
loc_c_F(O:?int, Xs:[]int):int =
    if (V := O?, W := Xs[V]):
        V + W
    else:
        0

# Definitions in the clauses of a `for`, and a local in its body
loc_d_F(Xs:[]int):[]int =
    for (X : Xs, Y := X * 2, Y > 2):
        Z := Y + 1
        Z

# A local that is an instance of a class, and locals read from its members
loc_e_c := class:
    V:int = 1
    Ws:[]int = array{}
loc_e_F()<transacts>:int =
    C := loc_e_c{V := 2}
    D:loc_e_c = loc_e_c{}
    N := C.Ws.Length
    C.V + D.V + N

# Locals whose values are calls that may fail, with `or` and in an option
loc_f_G(X:int)<decides><transacts>:int =
    X > 0
    X
loc_f_F(X:int)<transacts>:int =
    A := loc_f_G[X] or 0
    B := option{loc_f_G[X]}
    A + (B? or 1)

# Locals of a method that read members, with and without `Self`
loc_g_c := class:
    V:int = 1
    M(X:int):int =
        A := V + X
        B := Self.V
        A + B

# `var` locals that are an array and a map, with an element set
loc_h_F()<transacts>:int =
    var Xs:[]int = array{1, 2}
    var M:[string]int = map{}
    if (set Xs[0] = 3, set M["a"] = 4) {}
    Xs.Length + M.Length

# A local whose value is a block with a local of its own
loc_i_F(X:int):int =
    A := block:
        B := X * 2
        B + 1
    A

# A local in a `loop` that ends with `break`
loc_j_F(N:int)<transacts>:int =
    var I:int = 0
    loop:
        J := I + 1
        if (J > N) then break
        set I = J
    I

# Locals whose types are an option of an array, a map and a tuple
loc_k_F(X:int):int =
    A:?[]int = option{array{X}}
    B:[int]string = map{X => "a"}
    C:tuple(int, float) = (X, 1.0)
    B.Length + C(0) + (A?.Length or 0)

# Locals of one name in the arms of a `case`
loc_l_e := enum{One, Two}
loc_l_F(E:loc_l_e):int =
    case (E):
        loc_l_e.One =>
            A := 1
            A
        loc_l_e.Two =>
            A := 2
            A * 2

# A local whose type is a function type, and its call
loc_m_H(X:int):int = X + 1
loc_m_F():int =
    G:type{_(:int):int} = loc_m_H
    K := loc_m_H
    G(1) + K(2)

# Locals in nested blocks that read the locals and parameters around them
loc_n_F(X:int, Y:int):int =
    A := X + Y
    block:
        B := A * 2
        block:
            C := B + X
            C + A
