# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Programs of a random generator, valid on both sides: declarations that name each other, with functions whose bodies construct the classes, index arrays and maps, unwrap options with a default, filter by equality, call extension methods and methods of the elements, and join two values.

# Generated program 18:100
gbg_g100 := module:
    gbg_F2(gbg_X:[]type{_(:gbg_q0(int)):gbg_q0(gbg_c1)}, gbg_Y:[]type{_(:gbg_q0(int)):gbg_q0(gbg_c1)}):[]any = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_q0(t:type) := interface(gbg_i0){}
    gbg_c0 := class<abstract>{}
    gbg_a0 := gbg_c1
    gbg_s0 := struct{gbg_X:gbg_c0}
    gbg_c3 := class<final>(gbg_q0(gbg_c0)){gbg_N(gbg_X:gbg_c0):gbg_c0 = gbg_X, gbg_V:gbg_c2}
    gbg_c1 := class<unique>(gbg_c0){}
    gbg_i0 := interface{}
    gbg_B1(gbg_X:gbg_c2):gbg_c3 = gbg_c3{gbg_V := gbg_X}
    gbg_B2():gbg_c2 = gbg_c2{}
    gbg_c2 := class(gbg_i0){gbg_M(gbg_X:gbg_a0):gbg_a0 = gbg_X, gbg_N(gbg_X:gbg_c2):gbg_c2 = gbg_X, gbg_W:int = 0}
    gbg_F0(gbg_X:gbg_c1):gbg_c1 = gbg_X
    gbg_u0 := union{gbg_A : []int, gbg_B : int, gbg_N : void}
    gbg_B0(gbg_X:gbg_u0):int =
        case (gbg_X):
            gbg_u0.gbg_A(gbg_Y : []int) => 1
            gbg_u0.gbg_B(gbg_Z : int) => 2
            gbg_u0.gbg_N() => 0
    gbg_M0(gbg_X:[]int):gbg_u0 = gbg_u0.gbg_A(gbg_X)
    gbg_F1(gbg_X:u where u:subtype([int][]gbg_c2)):u = gbg_X
    gbg_F3(gbg_X:int, gbg_Y:gbg_c0):gbg_c0 = gbg_Y

# Generated program 18:101
gbg_g101 := module:
    gbg_F1(gbg_X:gbg_q0(gbg_p0(int))):any = gbg_X
    gbg_p0(t:type) := class<abstract>{gbg_V(gbg_X:gbg_p0(t)):gbg_p0(t), gbg_N:t, gbg_W(gbg_X:?gbg_c0):?gbg_c0 = gbg_X}
    gbg_q0(t:type) := interface{gbg_V:[]t = array{}, gbg_W(gbg_X:gbg_q0(t)):gbg_q0(t)}
    gbg_c0 := class<unique>{gbg_M:gbg_c0, gbg_V(gbg_X:[int]gbg_c0):[int]gbg_c0 = gbg_X, gbg_N:int}
    gbg_B0(gbg_X:[]int, gbg_Y:int):[]int = for (gbg_Z : gbg_X, gbg_Z = gbg_Y) { gbg_Z }
    gbg_i0 := interface{gbg_W:gbg_p0([]int), gbg_V(gbg_X:?gbg_i0):?gbg_i0}
    gbg_F0(gbg_X:u where u:subtype(int)):u = gbg_X
    gbg_B1(gbg_X:[]?tuple(int, gbg_c0), gbg_D:?tuple(int, gbg_c0)):?tuple(int, gbg_c0) = { if (gbg_V := gbg_X[0]) then gbg_V else gbg_D }

# Generated program 18:108
gbg_g108 := module:
    gbg_F0(gbg_X:gbg_i0):gbg_p0([]gbg_c1) = gbg_X.gbg_W
    gbg_B1(gbg_X:[]gbg_c0, gbg_N:int):[]gbg_c0 = for (gbg_I -> gbg_Y : gbg_X, gbg_I > gbg_N) { gbg_Y }
    gbg_c0 := class(gbg_c1){gbg_W<override>:gbg_s0, gbg_V<override>:gbg_c0}
    gbg_B3(gbg_X:[]gbg_c2, gbg_N:int):[]gbg_c2 = for (gbg_I -> gbg_Y : gbg_X, gbg_I > gbg_N) { gbg_Y }
    gbg_p0(t:type) := class(gbg_i2){gbg_M:gbg_c2, gbg_N(gbg_X:t):t = gbg_X}
    gbg_i1 := interface{gbg_V(gbg_X:gbg_p0(gbg_c0)):gbg_p0(gbg_c0), gbg_M:[int]gbg_c1 = map{}}
    gbg_c1 := class(gbg_i2){gbg_M(gbg_X:gbg_i2):gbg_i2 = gbg_X, gbg_W:gbg_s0}
    gbg_F2(gbg_X:[]?gbg_c0, gbg_Y:[]?gbg_c0):[]?gbg_c0 = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_i0 := interface(gbg_i1){gbg_W:gbg_p0([]gbg_c1), gbg_N(gbg_X:gbg_s0):gbg_s0}
    gbg_i2 := interface{gbg_V:gbg_c0}
    gbg_c2 := class(gbg_i2){}
    gbg_O2(gbg_X:gbg_p0(logic)):int = 1
    gbg_O2(gbg_X:gbg_p0(gbg_i1)):int = 2
    gbg_B2(gbg_X:gbg_p0(logic)):int = gbg_O2(gbg_X)
    gbg_B4(gbg_X:[]?gbg_c1, gbg_D:?gbg_c1):?gbg_c1 = { if (gbg_V := gbg_X[0]) then gbg_V else gbg_D }
    gbg_B0(gbg_X:gbg_c0):gbg_c2 = gbg_c2{gbg_V := gbg_X}
    gbg_s0 := struct{gbg_X:gbg_c1}
    gbg_F1(gbg_X:u where u:subtype(gbg_p0([int]gbg_i0))):u = gbg_X

# Generated program 18:109
gbg_g109 := module:
    gbg_i1 := interface(gbg_i0){gbg_M:gbg_i0, gbg_V:gbg_i1}
    gbg_c0 := class<abstract>{gbg_M:gbg_c1, gbg_W(gbg_X:gbg_i1):gbg_i1 = gbg_X}
    gbg_q1(t:type) := interface(gbg_i1){}
    gbg_c2 := class<final>(gbg_c0){}
    gbg_F0(gbg_X:[]int, gbg_Y:[]int):[]any = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_q0(t:type) := interface(gbg_i1){gbg_N(gbg_X:int):int}
    gbg_c1 := class<final>(gbg_c0){gbg_W<override>(gbg_X:gbg_i1):gbg_i1 = gbg_X}
    gbg_s0 := struct{gbg_X:?int}
    gbg_w0 := union{gbg_A : gbg_c2, gbg_B : ?gbg_c2}
    gbg_M0(gbg_X:gbg_c2, gbg_Y:?gbg_c2, gbg_C:logic):gbg_w0 = if (gbg_C?) then gbg_w0.gbg_A(gbg_X) else gbg_w0.gbg_B(gbg_Y)
    gbg_B1(gbg_X:[int]gbg_c2, gbg_K:int):?gbg_c2 = { if (gbg_V := gbg_X[gbg_K]) then option{gbg_V} else false }
    gbg_B2(gbg_X:[]tuple([]int, []gbg_c0), gbg_Y:tuple([]int, []gbg_c0)):[]tuple([]int, []gbg_c0) = gbg_X + array{gbg_Y}
    gbg_i0 := interface{gbg_W:int = 0}
    gbg_i2 := interface{gbg_N:gbg_q0(tuple(gbg_c0, gbg_i2)), gbg_V:gbg_i1}

# Generated program 18:112
gbg_g112 := module:
    gbg_B1(gbg_X:[]int, gbg_Y:[]int):[]int = gbg_X + gbg_Y
    gbg_c1 := class<unique>{}
    gbg_a0 := tuple(int, tuple(int, gbg_c1))
    gbg_B2(gbg_X:gbg_i0, gbg_Y:gbg_c1):gbg_c1 = { gbg_L := gbg_X; gbg_L.gbg_W(gbg_Y) }
    gbg_F0(gbg_X:gbg_i1, gbg_Y:??gbg_c0):??gbg_c0 = gbg_Y
    gbg_c0 := class(gbg_i1){gbg_W<override>(gbg_X:gbg_c1):gbg_c1 = gbg_X, gbg_M<override>:int}
    gbg_i0 := interface(gbg_q0(gbg_p0(gbg_c1))){gbg_V:gbg_q0(?gbg_i1)}
    gbg_B0(gbg_X:?gbg_c1, gbg_D:gbg_c1):gbg_c1 = if (gbg_Y := gbg_X?) then gbg_Y else gbg_D
    gbg_q0(t:type) := interface(gbg_i1){}
    gbg_p0(t:type) := class{gbg_N:gbg_c0, gbg_M:gbg_c0, gbg_W(gbg_X:type{_(:t):int}):type{_(:t):int} = gbg_X}
    gbg_i1 := interface{gbg_W(gbg_X:gbg_c1):gbg_c1, gbg_N:gbg_c1, gbg_M:int}
    gbg_p1(t:type) := class(gbg_c1){gbg_M:[int]gbg_p0(t) = map{}, gbg_W(gbg_X:t):t = gbg_X, gbg_N:gbg_c1}

# Generated program 18:113
gbg_g113 := module:
    gbg_B0(gbg_X:[]gbg_q0(gbg_a0)):[]gbg_c1 = for (gbg_Y : gbg_X) { gbg_Y.gbg_N }
    gbg_F1(gbg_X:gbg_c2, gbg_Y:gbg_i1):gbg_i1 = gbg_X.gbg_M(gbg_Y)
    gbg_c3 := class(gbg_i1){gbg_M<override>(gbg_X:gbg_i1):gbg_i1 = gbg_X}
    gbg_B2(gbg_X:gbg_p1(gbg_p0(gbg_a1)), gbg_Y:gbg_p1(gbg_p0(gbg_a1)), gbg_C:logic):gbg_p1(gbg_p0(gbg_a1)) = if (gbg_C?) then gbg_X else gbg_Y
    gbg_B3(gbg_X:[]gbg_q1(gbg_c1), gbg_Y:[]gbg_c2):[][]gbg_c2 = for (gbg_Z : gbg_X) { gbg_Z.gbg_V(gbg_Y) }
    (gbg_X:tuple(gbg_a1, gbg_q1(gbg_a1))).gbg_E1():tuple(gbg_a1, gbg_q1(gbg_a1)) = gbg_X
    gbg_B1(gbg_Y:tuple(gbg_a1, gbg_q1(gbg_a1))):tuple(gbg_a1, gbg_q1(gbg_a1)) = gbg_Y.gbg_E1()
    gbg_c0 := class<final>(gbg_q0(gbg_p1(gbg_i0))){gbg_N<override>:gbg_c1, gbg_W<override>(gbg_X:tuple(gbg_p1(gbg_i0), gbg_i2)):tuple(gbg_p1(gbg_i0), gbg_i2) = gbg_X, gbg_V<override>(gbg_X:[]gbg_c2):[]gbg_c2 = gbg_X}
    gbg_q1(t:type) := interface(gbg_i2){gbg_V(gbg_X:[]gbg_c2):[]gbg_c2}
    gbg_c1 := class(gbg_p1(gbg_s0)){gbg_M<override>:gbg_c1, gbg_V:[int][int]gbg_c2 = map{}}
    gbg_i2 := interface{gbg_N:gbg_c1, gbg_M:gbg_c1}
    gbg_s0 := struct{gbg_X:gbg_c1}
    gbg_i0 := interface(gbg_i2){gbg_W:gbg_c3}
    gbg_p1(t:type) := class<abstract>(gbg_i2){}
    gbg_c2 := class<abstract>(gbg_c3){}
    gbg_F0(gbg_X:[][]gbg_c0, gbg_Y:[][]gbg_c0):[]any = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_p0(t:type) := class<unique>(gbg_c1){}
    gbg_B4(gbg_X:[]int, gbg_Y:int):[]int = gbg_X + array{gbg_Y}
    gbg_a0 := gbg_q1(gbg_c0)
    gbg_a1 := gbg_p0([]gbg_c3)
    gbg_i1 := interface{gbg_M(gbg_X:gbg_i1):gbg_i1}
    gbg_q0(t:type) := interface(gbg_q1(gbg_c3)){gbg_W(gbg_X:tuple(t, gbg_i2)):tuple(t, gbg_i2)}

# Generated program 18:114
gbg_g114 := module:
    gbg_B1(gbg_X:[]gbg_i2, gbg_N:int):[]gbg_i2 = for (gbg_I -> gbg_Y : gbg_X, gbg_I > gbg_N) { gbg_Y }
    gbg_i1 := interface{}
    gbg_B0(gbg_X:[]?gbg_c0):[]gbg_c0 = for (gbg_Y : gbg_X, gbg_Z := gbg_Y?) { gbg_Z }
    gbg_p0(t:type) := class<abstract>(gbg_c0, gbg_i1){}
    gbg_q0(t:type) := interface(gbg_i1, gbg_i0){}
    gbg_F0(gbg_X:[]gbg_p0(int), gbg_Y:[]gbg_p0(int)):[]gbg_p0(int) = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_c0 := class<castable>{gbg_M(gbg_X:gbg_i1):gbg_i1 = gbg_X, gbg_N(gbg_X:gbg_c0):gbg_c0 = gbg_X}
    gbg_B2(gbg_X:gbg_p0(int), gbg_Y:gbg_i1):gbg_i1 = { gbg_L := gbg_X; gbg_L.gbg_M(gbg_Y) }
    gbg_c1 := class(gbg_p0(gbg_q0(gbg_c0))){gbg_V(gbg_X:int):int = gbg_X}
    gbg_F1(gbg_X:gbg_c1, gbg_Y:int):int = gbg_X.gbg_V(gbg_Y)
    gbg_i2 := interface{gbg_V:gbg_c0, gbg_N(gbg_X:gbg_c1):gbg_c1, gbg_W:gbg_i2}
    gbg_a0 := gbg_q0(gbg_i2)
    gbg_i0 := interface(gbg_i1){gbg_M(gbg_X:gbg_p0(gbg_i2)):gbg_p0(gbg_i2), gbg_W(gbg_X:[int]gbg_c1):[int]gbg_c1, gbg_N(gbg_X:[]int):[]int}

# Generated program 18:117
gbg_g117 := module:
    gbg_p0(t:type) := class{}
    gbg_q1(t:type) := interface{gbg_W(gbg_X:gbg_c3):gbg_c3, gbg_M:t}
    gbg_q0(t:type) := interface{gbg_N:?gbg_c3, gbg_V:[]t = array{}}
    gbg_D1:??gbg_q1(gbg_c2) = false
    gbg_F0(gbg_X:u where u:subtype(gbg_q0(gbg_c0))):u = gbg_X
    gbg_c2 := class<abstract>(gbg_q1(gbg_c0)){gbg_N(gbg_X:gbg_c2):gbg_c2 = gbg_X, gbg_M<override>:gbg_c0}
    gbg_c0 := class(gbg_i1){gbg_N<override>:?gbg_c3 = false, gbg_V<override>:[]gbg_s0 = array{}, gbg_M:gbg_c0}
    gbg_a1 := gbg_q1(gbg_q1(gbg_s0))
    gbg_c3 := class<unique>{gbg_W(gbg_X:gbg_c1):gbg_c1 = gbg_X, gbg_M(gbg_X:gbg_c3):gbg_c3 = gbg_X, gbg_N(gbg_X:[int]gbg_a1):[int]gbg_a1 = gbg_X}
    gbg_c1 := class<unique>(gbg_c0){gbg_M<override>:gbg_c0, gbg_N<override>:?gbg_c3 = false, gbg_W:gbg_c0}
    gbg_a0 := gbg_i0
    gbg_B0(gbg_X:gbg_c0):gbg_c0 = gbg_c0{gbg_M := gbg_X}
    gbg_s0 := struct{gbg_X:gbg_c1}
    gbg_B1(gbg_X:gbg_c2):?gbg_c2 = option{gbg_X}
    gbg_i0 := interface{gbg_W(gbg_X:gbg_c2):gbg_c2, gbg_V:gbg_c3}
    gbg_i1 := interface(gbg_q0(gbg_s0)){}
    gbg_F2(gbg_X:gbg_c0):[]gbg_s0 = gbg_X.gbg_V
    gbg_B2(gbg_X:?gbg_a1, gbg_D:gbg_a1):gbg_a1 = gbg_X? or gbg_D
    gbg_v3(t:type) := union{gbg_Some : t, gbg_None : void}
    gbg_B3(gbg_X:gbg_v3(logic)):?logic =
        case (gbg_X):
            gbg_v3(logic).gbg_Some(gbg_Y : logic) => option{gbg_Y}
            gbg_v3(logic).gbg_None() => false
    gbg_M3(gbg_X:logic):gbg_v3(logic) = gbg_v3(logic).gbg_Some(gbg_X)

# Generated program 18:118
gbg_g118 := module:
    gbg_c1 := class(gbg_c0){gbg_M:?tuple(gbg_s0, gbg_c1) = false, gbg_N(gbg_X:gbg_c0):gbg_c0 = gbg_X, gbg_V:gbg_c0}
    gbg_c2 := class<abstract>(gbg_c0){gbg_N:gbg_c1}
    gbg_B1(gbg_X:[]int):[]int = for (gbg_Y : gbg_X) { gbg_Y }
    gbg_B2(gbg_X:int):int = { gbg_Y:int = gbg_X; gbg_Y }
    gbg_c0 := class<castable>{gbg_W(gbg_X:gbg_s0):gbg_s0 = gbg_X}
    gbg_B0(gbg_X:[]int, gbg_Y:int):[]int = gbg_X + array{gbg_Y}
    gbg_a0 := gbg_c0
    gbg_s0 := struct{gbg_X:?int}
    gbg_F0(gbg_X:gbg_c2, gbg_Y:gbg_c2):gbg_c2 = gbg_Y
    gbg_F1(gbg_X:?[]int):?[]int = gbg_X

# Generated program 18:119
gbg_g119 := module:
    gbg_F1(gbg_X:gbg_q0(?gbg_c0), gbg_Y:[int]?int):[int]?int = gbg_Y
    gbg_F2(gbg_X:[]gbg_c0):[]gbg_c0 = gbg_X
    gbg_F3(gbg_X:u where u:subtype([int]gbg_c0)):u = gbg_X
    gbg_q0(t:type) := interface{}
    gbg_B2(gbg_X:[]gbg_c0):[]int = for (gbg_Y : gbg_X) { gbg_Y.gbg_W }
    gbg_v1(t:type) := union{gbg_Some : t, gbg_None : void}
    gbg_M1(gbg_X:gbg_c0):gbg_v1(gbg_c0) = gbg_v1(gbg_c0).gbg_Some(gbg_X)
    gbg_B0(gbg_X:[int]tuple(int, int), gbg_Y:[int]tuple(int, int), gbg_C:logic):[int]tuple(int, int) = if (gbg_C?) then gbg_X else gbg_Y
    gbg_c0 := class{gbg_W:int, gbg_M(gbg_X:tuple(int, gbg_c0)):tuple(int, gbg_c0) = gbg_X}
    gbg_B4(gbg_X:tuple(int, [int]gbg_c0), gbg_Y:gbg_c0):tuple(tuple(int, [int]gbg_c0), gbg_c0) = (gbg_X, gbg_Y)
    gbg_F0(gbg_X:int, gbg_Y:gbg_c0):gbg_c0 = gbg_Y
    gbg_B3(gbg_X:[int]tuple(int, gbg_q0(int)), gbg_K:int):?tuple(int, gbg_q0(int)) = { if (gbg_V := gbg_X[gbg_K]) then option{gbg_V} else false }

# Generated program 18:120
gbg_g120 := module:
    gbg_c0 := class(gbg_i1){gbg_M<override>:int = 0, gbg_V<override>(gbg_X:gbg_s0):gbg_s0 = gbg_X, gbg_N<override>(gbg_X:?gbg_c1):?gbg_c1 = gbg_X}
    gbg_B2(gbg_X:gbg_c1):gbg_c1 = { gbg_Y:gbg_c1 = gbg_X; gbg_Y }
    gbg_s0 := struct{gbg_X:?int}
    gbg_a0 := ?int
    gbg_i0 := interface{gbg_M:int = 0}
    gbg_c1 := class<castable>{gbg_W(gbg_X:?gbg_i1):?gbg_i1 = gbg_X, gbg_V:gbg_s0, gbg_N(gbg_X:gbg_c1):gbg_c1 = gbg_X}
    gbg_i1 := interface(gbg_i0){gbg_V(gbg_X:gbg_s0):gbg_s0, gbg_N(gbg_X:?gbg_c1):?gbg_c1}
    gbg_F0(gbg_X:gbg_c1):gbg_s0 = gbg_X.gbg_V
    gbg_B0(gbg_X:?gbg_c1, gbg_D:gbg_c1):gbg_c1 = if (gbg_Y := gbg_X?) then gbg_Y else gbg_D
    (gbg_X:tuple([int]gbg_c1, gbg_c1)).gbg_E1():tuple([int]gbg_c1, gbg_c1) = gbg_X
    gbg_B1(gbg_Y:tuple([int]gbg_c1, gbg_c1)):tuple([int]gbg_c1, gbg_c1) = gbg_Y.gbg_E1()

# Generated program 18:121
gbg_g121 := module:
    gbg_F0(gbg_X:gbg_c2, gbg_Y:gbg_s0):any = gbg_Y
    gbg_v4(t:type) := union{gbg_Some : t, gbg_None : void}
    gbg_M4(gbg_X:gbg_a0):gbg_v4(gbg_a0) = gbg_v4(gbg_a0).gbg_Some(gbg_X)
    gbg_p0(t:type) := class{}
    gbg_a0 := gbg_c0
    gbg_O0(gbg_X:gbg_p0(logic)):int = 1
    gbg_O0(gbg_X:int):int = 2
    gbg_B0(gbg_X:gbg_p0(logic), gbg_Y:int):int = gbg_O0(gbg_X) + gbg_O0(gbg_Y)
    gbg_c0 := class(gbg_c2){gbg_V<override>(gbg_X:int):int = gbg_X, gbg_W:[]gbg_c1 = array{}}
    gbg_c2 := class(gbg_p0([]gbg_c2)){gbg_M:gbg_c1, gbg_V(gbg_X:int):int = gbg_X, gbg_N:int}
    gbg_c1 := class<unique>(gbg_p1(gbg_p0(int)), gbg_q0(type{_(:gbg_a0):int})){gbg_W(gbg_X:[]gbg_c2):[]gbg_c2 = gbg_X, gbg_M:gbg_p0(gbg_p1(int)), gbg_V(gbg_X:gbg_p1(gbg_c0)):gbg_p1(gbg_c0) = gbg_X}
    gbg_s0 := struct{gbg_X:gbg_c1}
    gbg_p1(t:type) := class(gbg_q0(?gbg_a0)){gbg_N:[]gbg_c2 = array{}}
    gbg_B1(gbg_X:int):int = { var gbg_Y:int = gbg_X; set gbg_Y = gbg_X; gbg_Y }
    gbg_q0(t:type) := interface{}
    (gbg_X:int).gbg_E3():int = gbg_X
    gbg_B3(gbg_Y:int):int = gbg_Y.gbg_E3()
    gbg_B2(gbg_X:[int]gbg_a0, gbg_Y:[int]gbg_a0):[][int]gbg_a0 = array{gbg_X, gbg_Y}

# Generated program 18:123
gbg_g123 := module:
    gbg_c0 := class<abstract>{}
    gbg_c1 := class<unique>(gbg_i0){gbg_V:int = 0, gbg_M:gbg_c2}
    gbg_c3 := class<abstract>(gbg_p0(gbg_c3)){}
    gbg_F0(gbg_X:gbg_p0(gbg_a0)):gbg_c1 = gbg_X.gbg_W
    gbg_p1(t:type) := class<unique>(gbg_p0(gbg_c0)){}
    gbg_i0 := interface{gbg_N:gbg_c3, gbg_W:gbg_c1}
    gbg_B1(gbg_X:[int][]gbg_c3, gbg_K:int):?[]gbg_c3 = { if (gbg_V := gbg_X[gbg_K]) then option{gbg_V} else false }
    gbg_F1(gbg_X:gbg_c1):gbg_c1 = gbg_X
    gbg_B0(gbg_X:gbg_c3, gbg_Y:gbg_p0(gbg_c3), gbg_C:logic):gbg_p0(gbg_c3) = if (gbg_C?) then gbg_X else gbg_Y
    gbg_B2(gbg_X:gbg_c3):int = { gbg_L := gbg_X.gbg_V; gbg_L }
    gbg_p0(t:type) := class<unique>(gbg_c1){gbg_M<override>:gbg_c2}
    gbg_c2 := class<unique>{gbg_M:gbg_c2}
    gbg_B3(gbg_X:?gbg_p0(gbg_c1), gbg_Y:gbg_c1):tuple(?gbg_p0(gbg_c1), gbg_c1) = (gbg_X, gbg_Y)
    gbg_a0 := gbg_c2

# Generated program 18:124
gbg_g124 := module:
    gbg_F2(gbg_X:u where u:subtype([int]tuple(int, gbg_a0))):[int]tuple(int, gbg_a0) = gbg_X
    gbg_F1(gbg_X:u where u:subtype(gbg_c2)):gbg_c2 = gbg_X
    gbg_c2 := class<unique>{gbg_V:[int][]int = map{}, gbg_M(gbg_X:int):int = gbg_X, gbg_W(gbg_X:[]gbg_c2):[]gbg_c2 = gbg_X}
    gbg_F3(gbg_X:gbg_s0, gbg_Y:[int]gbg_c1):[int]gbg_c1 = gbg_Y
    gbg_B1(gbg_X:gbg_a0, gbg_Y:gbg_q0([]int)):tuple(gbg_a0, gbg_q0([]int)) = (gbg_X, gbg_Y)
    gbg_q1(t:type) := interface(gbg_i0, gbg_q0(tuple(gbg_c2, gbg_c1))){gbg_V:gbg_c2}
    gbg_D0:?[int]?gbg_c0 = false
    gbg_a0 := []int
    gbg_c1 := class{gbg_V(gbg_X:int):int = gbg_X, gbg_N(gbg_X:gbg_c1):gbg_c1 = gbg_X, gbg_W:gbg_a0}
    gbg_u2 := union{gbg_A : tuple(int, logic), gbg_B : int, gbg_N : void}
    gbg_B2(gbg_X:gbg_u2):int =
        case (gbg_X):
            gbg_u2.gbg_A(gbg_Y : tuple(int, logic)) => 1
            gbg_u2.gbg_B(gbg_Z : int) => 2
            gbg_u2.gbg_N() => 0
    gbg_M2(gbg_X:tuple(int, logic)):gbg_u2 = gbg_u2.gbg_A(gbg_X)
    gbg_c0 := class{}
    gbg_B0(gbg_X:gbg_q1([]gbg_c2)):gbg_c2 = { gbg_L := gbg_X.gbg_V; gbg_L }
    gbg_q0(t:type) := interface{gbg_W:gbg_c1, gbg_M(gbg_X:gbg_a0):gbg_a0}
    gbg_i0 := interface{gbg_N:gbg_c2}
    gbg_s0 := struct{gbg_X:gbg_c1}
    gbg_p0(t:type) := class{gbg_V:gbg_c2}

# Generated program 18:126
gbg_g126 := module:
    gbg_B1():gbg_c0 = gbg_c0{}
    gbg_p0(t:type) := class<unique>{gbg_N(gbg_X:gbg_c1):gbg_c1 = gbg_X, gbg_V(gbg_X:?gbg_c0):?gbg_c0 = gbg_X, gbg_W(gbg_X:t):t = gbg_X}
    gbg_B0(gbg_X:[]gbg_q0(gbg_p0(gbg_c0)), gbg_Y:gbg_q0(gbg_p0(gbg_c0))):[]gbg_q0(gbg_p0(gbg_c0)) = gbg_X + array{gbg_Y}
    gbg_q1(t:type) := interface{}
    gbg_q0(t:type) := interface(gbg_q1(int)){gbg_W:gbg_c0, gbg_V(gbg_X:gbg_c1):gbg_c1, gbg_N(gbg_X:int):int}
    gbg_F0(gbg_X:u where u:subtype(gbg_p0(gbg_p0(gbg_c1)))):gbg_p0(gbg_p0(gbg_c1)) = gbg_X
    gbg_i1 := interface(gbg_q0(gbg_c1)){}
    gbg_p1(t:type) := class<abstract>(gbg_q0(gbg_q1(t))){gbg_W<override>:gbg_c0, gbg_M(gbg_X:int):int = gbg_X, gbg_N<override>(gbg_X:int):int = gbg_X}
    gbg_c1 := class{gbg_W:tuple(gbg_c1, gbg_q0(gbg_c0)), gbg_V(gbg_X:tuple(gbg_i0, gbg_c0)):tuple(gbg_i0, gbg_c0) = gbg_X}
    gbg_s0 := struct{gbg_X:gbg_c1}
    gbg_i0 := interface(gbg_q0(?int)){}
    gbg_c0 := class<final>(gbg_q1(int)){}

# Generated program 18:128
gbg_g128 := module:
    gbg_B2(gbg_X:[]gbg_i0, gbg_Y:gbg_i0):[]gbg_i0 = gbg_X + array{gbg_Y}
    gbg_B1(gbg_X:[][][]gbg_i0, gbg_D:[][]gbg_i0):[][]gbg_i0 = { if (gbg_V := gbg_X[0]) then gbg_V else gbg_D }
    gbg_B0(gbg_X:[]int):[]int = for (gbg_Y : gbg_X) { gbg_Y }
    gbg_i0 := interface{gbg_M(gbg_X:tuple(int, int)):tuple(int, int), gbg_N:gbg_c0, gbg_W(gbg_X:int):int}
    gbg_D0:??tuple(int, gbg_i0) = false
    gbg_F1(gbg_X:int, gbg_Y:?tuple(gbg_i0, gbg_i1)):?tuple(gbg_i0, gbg_i1) = gbg_Y
    gbg_i1 := interface{gbg_V:int}
    gbg_c0 := class{gbg_M:int, gbg_V:gbg_i1}

# Generated program 18:130
gbg_g130 := module:
    gbg_c2 := class<castable>(gbg_p1(gbg_p0(gbg_c1))){gbg_W:gbg_p0(gbg_c1), gbg_V:gbg_a1, gbg_M(gbg_X:gbg_s0):gbg_s0 = gbg_X}
    gbg_p1(t:type) := class(gbg_p0(gbg_c1)){gbg_N:t}
    gbg_s0 := struct{gbg_X:gbg_c1}
    gbg_B2(gbg_X:?gbg_a0, gbg_D:gbg_a0):gbg_a0 = if (gbg_Y := gbg_X?) then gbg_Y else gbg_D
    gbg_B0(gbg_X:[int]gbg_p1(gbg_p0(gbg_s0)), gbg_K:int):?gbg_p1(gbg_p0(gbg_s0)) = { if (gbg_V := gbg_X[gbg_K]) then option{gbg_V} else false }
    gbg_p0(t:type) := class{}
    gbg_O1(gbg_X:gbg_p1(gbg_c1)):int = 1
    gbg_O1(gbg_X:gbg_p1(logic)):int = 2
    gbg_B1(gbg_X:gbg_p1(gbg_c1)):int = gbg_O1(gbg_X)
    gbg_c0 := class(gbg_i0){}
    gbg_i0 := interface{gbg_M:gbg_c0, gbg_V:?gbg_a0 = false, gbg_N:[int]gbg_p0(int)}
    gbg_D1:?gbg_a1 = false
    gbg_a1 := gbg_c2
    gbg_F2(gbg_X:gbg_a0, gbg_Y:[int]gbg_c1):[int]gbg_c1 = gbg_Y
    gbg_B3(gbg_X:[]?gbg_c0, gbg_N:int):[]?gbg_c0 = for (gbg_I -> gbg_Y : gbg_X, gbg_I > gbg_N) { gbg_Y }
    gbg_a0 := gbg_p1(gbg_c0)
    gbg_F0(gbg_X:gbg_a0):gbg_a0 = gbg_X
    gbg_c1 := class<abstract>(gbg_i0){gbg_N<override>:[int]gbg_p0(int) = map{}, gbg_W:gbg_p0([]gbg_c0)}
    gbg_B4(gbg_X:[]gbg_c0):[]gbg_c0 = for (gbg_Y : gbg_X) { gbg_Y }

# Generated program 18:133
gbg_g133 := module:
    gbg_F2(gbg_X:u where u:subtype(gbg_a0)):gbg_a0 = gbg_X
    gbg_i0 := interface{gbg_V(gbg_X:gbg_c1):gbg_c1}
    gbg_c2 := class<abstract>(gbg_i0){gbg_V<override>(gbg_X:gbg_c1):gbg_c1 = gbg_X, gbg_M(gbg_X:gbg_a0):gbg_a0, gbg_N:gbg_c2}
    gbg_B2(gbg_X:?int, gbg_D:int):int = gbg_X? or gbg_D
    gbg_p1(t:type) := class<abstract>{gbg_V:gbg_a0, gbg_W(gbg_X:gbg_c2):gbg_c2 = gbg_X, gbg_M:t}
    gbg_F1(gbg_X:gbg_c0):gbg_c0 = gbg_X.gbg_N
    gbg_B3(gbg_X:gbg_c1, gbg_Y:gbg_i0):[]gbg_i0 = array{gbg_X, gbg_Y}
    gbg_D3:?tuple(gbg_c0, gbg_c0) = false
    gbg_a0 := gbg_c2
    gbg_O1(gbg_X:gbg_p0(gbg_c1)):int = 1
    gbg_O1(gbg_X:int):int = 2
    gbg_B1(gbg_X:gbg_p0(gbg_c1), gbg_Y:int):int = gbg_O1(gbg_X) + gbg_O1(gbg_Y)
    gbg_F0(gbg_X:gbg_p1(gbg_c1)):gbg_p1(gbg_c1) = gbg_X
    gbg_c0 := class{gbg_N:gbg_c0, gbg_M(gbg_X:gbg_c1):gbg_c1 = gbg_X}
    gbg_c1 := class<castable>(gbg_p0([]int), gbg_i0){gbg_V<override>(gbg_X:gbg_c1):gbg_c1 = gbg_X}
    gbg_B0(gbg_X:[]?gbg_c0):[]gbg_c0 = for (gbg_Y : gbg_X, gbg_Z := gbg_Y?) { gbg_Z }
    gbg_p0(t:type) := class{gbg_W:gbg_a0, gbg_N:int}

# Generated program 18:134
gbg_g134 := module:
    gbg_c1 := class<castable>{gbg_V:gbg_i2}
    gbg_B2(gbg_X:gbg_i1):gbg_c3 = gbg_c3{gbg_V := gbg_X}
    gbg_p0(t:type) := class{gbg_W:gbg_a1}
    gbg_c0 := class{gbg_W:gbg_c0}
    gbg_a1 := gbg_c1
    gbg_B0(gbg_X:[]gbg_c0):[]gbg_c0 = for (gbg_Y : gbg_X) { gbg_Y }
    gbg_B1(gbg_X:?int):??int = option{gbg_X}
    gbg_i2 := interface{gbg_W(gbg_X:gbg_i2):gbg_i2}
    gbg_a0 := gbg_p0(gbg_c3)
    gbg_F0(gbg_X:gbg_q0(gbg_i1), gbg_Y:gbg_i2):gbg_i2 = gbg_X.gbg_W(gbg_Y)
    gbg_q0(t:type) := interface(gbg_i2){}
    gbg_i0 := interface(gbg_i2){gbg_M(gbg_X:int):int, gbg_V(gbg_X:gbg_c2):gbg_c2}
    gbg_c2 := class{gbg_N(gbg_X:[]int):[]int = gbg_X}
    gbg_i1 := interface{gbg_N(gbg_X:?gbg_c0):?gbg_c0}
    gbg_p1(t:type) := class<unique>(gbg_c3){gbg_W<override>(gbg_X:gbg_c0):gbg_c0 = gbg_X, gbg_V<override>:gbg_i1}
    gbg_B4():gbg_c2 = gbg_c2{}
    gbg_c3 := class{gbg_V:gbg_i1, gbg_W(gbg_X:gbg_c0):gbg_c0 = gbg_X}
    gbg_B3(gbg_X:[]logic, gbg_Y:logic):[]logic = for (gbg_Z : gbg_X, gbg_Z = gbg_Y) { gbg_Z }

# Generated program 18:135
gbg_g135 := module:
    gbg_F1(gbg_X:gbg_p0(gbg_c0)):gbg_c0 = gbg_X.gbg_N
    gbg_F0(gbg_X:gbg_p0(gbg_c0)):gbg_p0(gbg_c0) = gbg_X
    gbg_s0 := struct{gbg_X:[]int}
    gbg_q0(t:type) := interface{}
    gbg_c0 := class{gbg_M(gbg_X:int):int = gbg_X, gbg_V(gbg_X:[]gbg_c0):[]gbg_c0 = gbg_X, gbg_N:gbg_c0}
    gbg_B0(gbg_X:gbg_c0):gbg_c0 = gbg_c0{gbg_N := gbg_X}
    gbg_B1(gbg_X:gbg_c0):gbg_c0 = gbg_c0{gbg_N := gbg_X}
    gbg_p0(t:type) := class<unique>(gbg_c0){gbg_V<override>(gbg_X:[]gbg_c0):[]gbg_c0 = gbg_X, gbg_M<override>(gbg_X:int):int = gbg_X}
    gbg_p1(t:type) := class(gbg_c0){gbg_V<override>(gbg_X:[]gbg_c0):[]gbg_c0 = gbg_X}

# Generated program 18:136
gbg_g136 := module:
    gbg_F3(gbg_X:u where u:subtype(gbg_c1)):gbg_c1 = gbg_X
    gbg_p0(t:type) := class(gbg_i0){}
    gbg_a1 := gbg_p0(gbg_c2)
    gbg_B1(gbg_X:[]gbg_c1, gbg_Y:[]gbg_c1):[]gbg_c1 = gbg_X + gbg_Y
    gbg_F1(gbg_X:gbg_i1, gbg_Y:gbg_a1):any = gbg_Y
    gbg_B0(gbg_X:[int]int):[]int = for (gbg_K -> gbg_V : gbg_X) { gbg_V }
    gbg_q1(t:type) := interface(gbg_i1){}
    gbg_i0 := interface{gbg_N:[]int = array{}, gbg_V:gbg_c2}
    gbg_F0(gbg_X:[]gbg_q0(gbg_c1), gbg_Y:[]gbg_q0(gbg_c1)):[]any = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_c2 := class<abstract>{}
    gbg_c0 := class<castable>(gbg_c2){gbg_M(gbg_X:gbg_c2):gbg_c2 = gbg_X, gbg_W(gbg_X:tuple(gbg_i0, gbg_c2)):tuple(gbg_i0, gbg_c2) = gbg_X, gbg_N(gbg_X:gbg_c1):gbg_c1 = gbg_X}
    gbg_c1 := class<final>{}
    gbg_q0(t:type) := interface(gbg_i0){gbg_W(gbg_X:t):t}
    gbg_F2(gbg_X:?gbg_i2):?gbg_i2 = gbg_X
    gbg_i1 := interface{gbg_M:gbg_a1, gbg_W:gbg_c0, gbg_N:gbg_c0}
    gbg_i2 := interface{gbg_V:gbg_c2}
    gbg_a0 := gbg_q0(gbg_i0)

# Generated program 18:137
gbg_g137 := module:
    gbg_p0(t:type) := class<unique>{gbg_W:gbg_c0}
    gbg_B0(gbg_X:gbg_c1):gbg_c1 = { gbg_Y:gbg_c1 = gbg_X; gbg_Y }
    gbg_F2(gbg_X:gbg_c1):gbg_c2 = gbg_X.gbg_W
    gbg_c0 := class(gbg_q1([int]gbg_c1)){gbg_V<override>(gbg_X:[int]gbg_c1):[int]gbg_c1 = gbg_X, gbg_M<override>(gbg_X:gbg_c2):gbg_c2 = gbg_X}
    gbg_D0:?int = false
    gbg_c2 := class{}
    gbg_s0 := struct{gbg_X:gbg_c0}
    gbg_q0(t:type) := interface(gbg_q1(gbg_c2)){}
    gbg_i0 := interface(gbg_q1(tuple(gbg_c0, gbg_s0))){}
    gbg_O1(gbg_X:gbg_p0(int)):int = 1
    gbg_O1(gbg_X:int):int = 2
    gbg_B1(gbg_X:gbg_p0(int), gbg_Y:int):int = gbg_O1(gbg_X) + gbg_O1(gbg_Y)
    gbg_B3(gbg_X:gbg_c2):gbg_c1 = gbg_c1{gbg_W := gbg_X}
    gbg_c1 := class<unique>{gbg_W:gbg_c2}
    gbg_F1(gbg_X:[int]gbg_p0(gbg_c2), gbg_Y:gbg_i0):gbg_q1(tuple(gbg_c0, gbg_s0)) = gbg_Y
    gbg_O2(gbg_X:gbg_q1(gbg_c2)):int = 1
    gbg_O2(gbg_X:int):int = 2
    gbg_B2(gbg_X:gbg_q1(gbg_c2), gbg_Y:int):int = gbg_O2(gbg_X) + gbg_O2(gbg_Y)
    gbg_q1(t:type) := interface{gbg_V(gbg_X:t):t, gbg_M(gbg_X:gbg_c2):gbg_c2}

# Generated program 18:78
gbg_g78 := module:
    gbg_B1(gbg_X:gbg_p0(gbg_p0(gbg_i0))):gbg_p0(gbg_p0(gbg_i0)) = { gbg_Y:gbg_p0(gbg_p0(gbg_i0)) = gbg_X; gbg_Y }
    gbg_i0 := interface{gbg_M(gbg_X:gbg_a0):gbg_a0, gbg_V:tuple(gbg_c1, gbg_c2)}
    gbg_c2 := class{gbg_M:int = 0, gbg_V:int = 0}
    gbg_q0(t:type) := interface{gbg_V:int, gbg_W:gbg_c2, gbg_M:gbg_c0}
    gbg_s0 := struct{gbg_X:int}
    gbg_c1 := class<final>{gbg_N(gbg_X:gbg_s0):gbg_s0 = gbg_X}
    gbg_a1 := gbg_c2
    gbg_a0 := int
    gbg_B2(gbg_X:gbg_c0):gbg_c0 = { var gbg_Y:gbg_c0 = gbg_X; set gbg_Y = gbg_X; gbg_Y }
    gbg_F0(gbg_X:gbg_p0(gbg_a0), gbg_Y:?int):?int = gbg_Y
    gbg_c0 := class<abstract>{gbg_W(gbg_X:gbg_c2):gbg_c2 = gbg_X, gbg_M:[int]int = map{}, gbg_N:[int][]gbg_c2 = map{}}
    gbg_O0(gbg_X:gbg_p0(int)):int = 1
    gbg_O0(gbg_X:gbg_p0(gbg_i0)):int = 2
    gbg_B0(gbg_X:gbg_p0(int)):int = gbg_O0(gbg_X)
    gbg_p0(t:type) := class{gbg_N:[int]t = map{}}
    gbg_i1 := interface(gbg_i0){}

# Generated program 18:79
gbg_g79 := module:
    gbg_i0 := interface{gbg_M(gbg_X:?gbg_i0):?gbg_i0}
    gbg_a0 := tuple(?int, gbg_q0(gbg_i0))
    gbg_D0:?gbg_c1 = false
    gbg_a1 := int
    gbg_D2:?gbg_p0(gbg_c0) = false
    gbg_B2(gbg_X:?gbg_p0(tuple(int, gbg_a0)), gbg_D:gbg_p0(tuple(int, gbg_a0))):gbg_p0(tuple(int, gbg_a0)) = if (gbg_Y := gbg_X?) then gbg_Y else gbg_D
    gbg_q0(t:type) := interface{gbg_N:gbg_c1}
    gbg_F3(gbg_X:gbg_a1):gbg_a1 = gbg_X
    gbg_p0(t:type) := class{gbg_W:t, gbg_N:t}
    gbg_B3(gbg_X:[int]gbg_q0(gbg_c0), gbg_K:int):?gbg_q0(gbg_c0) = { if (gbg_V := gbg_X[gbg_K]) then option{gbg_V} else false }
    gbg_c0 := class<final>(gbg_c1){}
    gbg_B1(gbg_X:[]gbg_p0(gbg_c1), gbg_Y:gbg_p0(gbg_c1)):[]gbg_p0(gbg_c1) = gbg_X + array{gbg_Y}
    gbg_F1(gbg_X:u where u:subtype(gbg_q0(?int))):gbg_q0(?int) = gbg_X
    gbg_c1 := class(gbg_p0(gbg_p0(int)), gbg_i0){gbg_W<override>:gbg_p0(int), gbg_M<override>(gbg_X:?gbg_i0):?gbg_i0 = gbg_X}
    gbg_B0(gbg_X:tuple(gbg_p0(int), gbg_c1)):gbg_p0(int) = gbg_X(0)

# Generated program 18:80
gbg_g80 := module:
    gbg_F0(gbg_X:gbg_c0, gbg_Y:[]gbg_a0):[]gbg_a0 = gbg_Y
    gbg_a0 := gbg_i0
    gbg_i0 := interface{gbg_N:gbg_c0, gbg_V:gbg_a0}
    gbg_B0(gbg_X:gbg_c0, gbg_Y:gbg_a0):tuple(gbg_c0, gbg_a0) = (gbg_X, gbg_Y)
    gbg_c2 := class<final>(gbg_i0){gbg_N<override>:gbg_c0}
    gbg_B1(gbg_X:[][]?int, gbg_Y:[]?int):[][]?int = gbg_X + array{gbg_Y}
    gbg_c1 := class(gbg_c0){gbg_M:gbg_c0, gbg_V:gbg_c1, gbg_N(gbg_X:gbg_c1):gbg_c1 = gbg_X}
    gbg_a1 := int
    gbg_c0 := class<abstract>{}

# Generated program 18:81
gbg_g81 := module:
    gbg_B0(gbg_X:?gbg_q0(gbg_p1(gbg_i2)), gbg_D:gbg_q0(gbg_p1(gbg_i2))):gbg_q0(gbg_p1(gbg_i2)) = gbg_X? or gbg_D
    gbg_B2(gbg_X:tuple([]gbg_i1, gbg_p0(gbg_p0(int)))):[]gbg_i1 = gbg_X(0)
    gbg_c0 := class<abstract>(gbg_p1(gbg_i2)){gbg_V<override>:gbg_s0}
    gbg_i0 := interface(gbg_q1([int]gbg_i0)){gbg_V:gbg_s0, gbg_W:gbg_s0}
    gbg_B1(gbg_X:gbg_i0, gbg_Y:gbg_i0, gbg_C:logic):gbg_i0 = if (gbg_C?) then gbg_X else gbg_Y
    gbg_u4 := union{gbg_A : ?int, gbg_B : logic, gbg_N : void}
    gbg_B4(gbg_X:gbg_u4):int =
        case (gbg_X):
            gbg_u4.gbg_A(gbg_Y : ?int) => 1
            gbg_u4.gbg_B(gbg_Z : logic) => 2
            gbg_u4.gbg_N() => 0
    gbg_M4(gbg_X:?int):gbg_u4 = gbg_u4.gbg_A(gbg_X)
    gbg_q1(t:type) := interface{gbg_M(gbg_X:int):int}
    gbg_i1 := interface(gbg_i0){}
    (gbg_X:gbg_q0([]int)).gbg_E3():gbg_q0([]int) = gbg_X
    gbg_B3(gbg_Y:gbg_q0([]int)):gbg_q0([]int) = gbg_Y.gbg_E3()
    gbg_F1(gbg_X:gbg_q0(gbg_i0)):gbg_s0 = gbg_X.gbg_V
    gbg_p0(t:type) := class(gbg_q1(gbg_p0(t))){gbg_M<override>(gbg_X:int):int = gbg_X}
    gbg_F0(gbg_X:gbg_i1):gbg_s0 = gbg_X.gbg_V
    gbg_i2 := interface(gbg_q1(gbg_i2)){}
    gbg_p1(t:type) := class<abstract>(gbg_i1){gbg_V<override>:gbg_s0}
    gbg_q0(t:type) := interface(gbg_i0){}
    gbg_s0 := struct{gbg_X:[]int}

# Generated program 18:83
gbg_g83 := module:
    gbg_i0 := interface{gbg_N(gbg_X:[]int):[]int}
    gbg_B3(gbg_X:[]type{_(:gbg_i0):[]gbg_c0}, gbg_N:int):[]type{_(:gbg_i0):[]gbg_c0} = for (gbg_I -> gbg_Y : gbg_X, gbg_I > gbg_N) { gbg_Y }
    gbg_c0 := class{gbg_M:tuple([]int, gbg_i0)}
    gbg_F1(gbg_X:gbg_a0):gbg_a0 = gbg_X
    gbg_F0(gbg_X:gbg_i0):gbg_i0 = gbg_X
    gbg_a0 := gbg_i0
    gbg_F2(gbg_X:[]int, gbg_Y:[]int):[]any = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_B1(gbg_X:?gbg_i0, gbg_D:gbg_i0):gbg_i0 = gbg_X? or gbg_D
    gbg_B2(gbg_X:tuple([]int, gbg_i0)):gbg_c0 = gbg_c0{gbg_M := gbg_X}
    gbg_u0 := union{gbg_A : []int, gbg_B : int, gbg_N : void}
    gbg_B0(gbg_X:gbg_u0):int =
        case (gbg_X):
            gbg_u0.gbg_A(gbg_Y : []int) => 1
            gbg_u0.gbg_B(gbg_Z : int) => 2
            gbg_u0.gbg_N() => 0
    gbg_M0(gbg_X:[]int):gbg_u0 = gbg_u0.gbg_A(gbg_X)

# Generated program 18:85
gbg_g85 := module:
    gbg_c0 := class{}
    gbg_B3(gbg_X:gbg_p0(gbg_c1), gbg_Y:gbg_p0(gbg_c1)):[]gbg_p0(gbg_c1) = array{gbg_X, gbg_Y}
    gbg_B2():gbg_c1 = gbg_c1{}
    gbg_c1 := class(gbg_p0(gbg_c1)){}
    gbg_p1(t:type) := class{gbg_W:gbg_c0, gbg_V(gbg_X:gbg_p1(t)):gbg_p1(t) = gbg_X}
    gbg_B0(gbg_X:[]gbg_c0):gbg_c1 = gbg_c1{gbg_W := gbg_X}
    gbg_F1(gbg_X:[int]gbg_c3):[int]gbg_c3 = gbg_X
    gbg_F0(gbg_X:gbg_c3):gbg_c0 = gbg_X.gbg_W
    gbg_c2 := class(gbg_c1){}
    gbg_B1(gbg_X:int, gbg_Y:int, gbg_C:logic):int = if (gbg_C?) then gbg_X else gbg_Y
    gbg_B4(gbg_X:tuple(gbg_c3, ?gbg_c0)):gbg_c3 = gbg_X(0)
    gbg_p0(t:type) := class<unique>{gbg_W:[]gbg_c0 = array{}, gbg_N(gbg_X:gbg_c3):gbg_c3 = gbg_X}
    gbg_c3 := class<final>(gbg_p1(gbg_c3)){}

# Generated program 18:86
gbg_g86 := module:
    gbg_c1 := class(gbg_c0){gbg_M<override>:int, gbg_W<override>(gbg_X:type{_(:gbg_c2):int}):type{_(:gbg_c2):int} = gbg_X}
    gbg_F2(gbg_X:[]int, gbg_Y:[]int):[]int = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_B0(gbg_X:[]?[]gbg_c2):[][]gbg_c2 = for (gbg_Y : gbg_X, gbg_Z := gbg_Y?) { gbg_Z }
    gbg_p0(t:type) := class<unique>(gbg_q0(gbg_c2)){gbg_M<override>:int = 0, gbg_W<override>(gbg_X:type{_(:gbg_c2):int}):type{_(:gbg_c2):int} = gbg_X}
    gbg_u1 := union{gbg_A : int, gbg_B : ?int, gbg_N : void}
    gbg_B1(gbg_X:gbg_u1):int =
        case (gbg_X):
            gbg_u1.gbg_A(gbg_Y : int) => 1
            gbg_u1.gbg_B(gbg_Z : ?int) => 2
            gbg_u1.gbg_N() => 0
    gbg_M1(gbg_X:int):gbg_u1 = gbg_u1.gbg_A(gbg_X)
    gbg_c2 := class<castable>(gbg_i0){}
    gbg_D1:?gbg_s0 = false
    gbg_c0 := class(gbg_p0(int), gbg_i0){gbg_M<override>:int = 0}
    gbg_D0:?gbg_p0(tuple(int, gbg_c2)) = false
    gbg_s0 := struct{gbg_X:int}
    gbg_q0(t:type) := interface{gbg_M:int = 0, gbg_W(gbg_X:type{_(:gbg_c2):int}):type{_(:gbg_c2):int}}
    gbg_B2(gbg_X:int):gbg_c1 = gbg_c1{gbg_M := gbg_X}
    gbg_i0 := interface{}

# Generated program 18:87
gbg_g87 := module:
    gbg_i0 := interface{}
    gbg_F1(gbg_X:gbg_i0):gbg_i0 = gbg_X
    gbg_i1 := interface(gbg_i2){gbg_N:tuple([int]gbg_i0, gbg_c2)}
    gbg_c2 := class<abstract>(gbg_c0, gbg_i0){gbg_V:gbg_c1, gbg_M:tuple(gbg_i0, gbg_c1), gbg_N(gbg_X:gbg_a0):gbg_a0 = gbg_X}
    gbg_c0 := class(gbg_i0){}
    gbg_c1 := class<final>(gbg_i0){gbg_V:gbg_c2, gbg_W:gbg_a0, gbg_N:gbg_c2}
    gbg_B1(gbg_X:[]logic, gbg_Y:logic):[]logic = for (gbg_Z : gbg_X, gbg_Z = gbg_Y) { gbg_Z }
    gbg_B0(gbg_X:gbg_c1):gbg_c1 = { var gbg_Y:gbg_c1 = gbg_X; set gbg_Y = gbg_X; gbg_Y }
    gbg_F2(gbg_X:int, gbg_Y:gbg_c2):gbg_c2 = gbg_Y
    gbg_F0(gbg_X:gbg_i0):gbg_i0 = gbg_X
    gbg_a0 := int
    gbg_i2 := interface(gbg_i0){gbg_M:gbg_i2}

# Generated program 18:88
gbg_g88 := module:
    gbg_c2 := class<abstract>(gbg_p0(tuple(int, gbg_i1)), gbg_i1){gbg_W<override>(gbg_X:?gbg_a1):?gbg_a1 = gbg_X}
    gbg_a1 := gbg_i0
    gbg_c3 := class(gbg_c0, gbg_i1){gbg_W<override>(gbg_X:gbg_c3):gbg_c3 = gbg_X}
    gbg_B0(gbg_X:[]gbg_p0(gbg_c1)):[]gbg_p0(gbg_c1) = for (gbg_Y : gbg_X) { gbg_Y }
    gbg_c1 := class{gbg_N:gbg_i1, gbg_W(gbg_X:?gbg_a1):?gbg_a1 = gbg_X, gbg_V:[]gbg_i0 = array{}}
    gbg_i1 := interface{}
    gbg_F1(gbg_X:gbg_c1):[]gbg_i0 = gbg_X.gbg_V
    gbg_c0 := class<abstract>(gbg_i1){gbg_W(gbg_X:gbg_c3):gbg_c3, gbg_V:gbg_p0(gbg_c3), gbg_N:gbg_c3}
    gbg_a0 := []int
    gbg_F0(gbg_X:gbg_c1, gbg_Y:[int]gbg_p0(gbg_c0)):any = gbg_Y
    gbg_i0 := interface(gbg_i1){gbg_V:int, gbg_N:?int}
    gbg_p0(t:type) := class(gbg_c1){gbg_N<override>:gbg_i1}
    (gbg_X:gbg_s0).gbg_E1():gbg_s0 = gbg_X
    gbg_B1(gbg_Y:gbg_s0):gbg_s0 = gbg_Y.gbg_E1()
    gbg_s0 := struct{gbg_X:int}

# Generated program 18:92
gbg_g92 := module:
    gbg_B4(gbg_X:gbg_c1):gbg_c2 = gbg_c2{gbg_V := gbg_X}
    gbg_i2 := interface{gbg_N(gbg_X:gbg_i1):gbg_i1}
    gbg_c0 := class<abstract>(gbg_i2){gbg_W(gbg_X:gbg_c0):gbg_c0 = gbg_X, gbg_N<override>(gbg_X:gbg_i1):gbg_i1 = gbg_X}
    gbg_B1(gbg_X:[]gbg_i2, gbg_Y:[]gbg_i2):[]gbg_i2 = gbg_X + gbg_Y
    gbg_F0(gbg_X:int):int = gbg_X
    gbg_B0(gbg_X:[int]gbg_c1, gbg_K:int):?gbg_c1 = { if (gbg_V := gbg_X[gbg_K]) then option{gbg_V} else false }
    gbg_s0 := struct{gbg_X:[]int}
    gbg_a0 := gbg_c1
    gbg_F1(gbg_X:u where u:subtype(int)):u = gbg_X
    gbg_i0 := interface(gbg_i1){}
    gbg_i1 := interface(gbg_i2){gbg_W(gbg_X:gbg_c0):gbg_c0, gbg_V:gbg_c1}
    gbg_B3(gbg_X:gbg_c1):gbg_c2 = gbg_c2{gbg_V := gbg_X}
    gbg_B2(gbg_X:gbg_i1):gbg_i1 = { var gbg_Y:gbg_i1 = gbg_X; set gbg_Y = gbg_X; gbg_Y }
    gbg_c1 := class(gbg_c0){gbg_W<override>(gbg_X:gbg_c0):gbg_c0 = gbg_X}
    gbg_c2 := class<unique>(gbg_i1){gbg_W<override>(gbg_X:gbg_c0):gbg_c0 = gbg_X, gbg_M(gbg_X:gbg_i0):gbg_i0 = gbg_X, gbg_N<override>(gbg_X:gbg_i1):gbg_i1 = gbg_X}

# Generated program 18:94
gbg_g94 := module:
    gbg_D0:?[]gbg_p0(gbg_c0) = false
    gbg_B3(gbg_X:gbg_c0, gbg_Y:[int]gbg_s0):[int]gbg_s0 = { gbg_L := gbg_X; gbg_L.gbg_W(gbg_Y) }
    gbg_B4(gbg_X:gbg_s0):gbg_c0 = gbg_c0{gbg_N := gbg_X}
    gbg_c0 := class<unique>(gbg_i0){gbg_N<override>:gbg_s0, gbg_V<override>(gbg_X:gbg_c1):gbg_c1 = gbg_X, gbg_M(gbg_X:gbg_p1(gbg_c0)):gbg_p1(gbg_c0) = gbg_X, gbg_W<override>(gbg_X:[int]gbg_s0):[int]gbg_s0 = gbg_X}
    gbg_O1(gbg_X:gbg_p0(logic)):int = 1
    gbg_O1(gbg_X:int):int = 2
    gbg_B1(gbg_X:gbg_p0(logic), gbg_Y:int):int = gbg_O1(gbg_X) + gbg_O1(gbg_Y)
    gbg_O2(gbg_X:gbg_p1(gbg_c1)):int = 1
    gbg_O2(gbg_X:int):int = 2
    gbg_B2(gbg_X:gbg_p1(gbg_c1), gbg_Y:int):int = gbg_O2(gbg_X) + gbg_O2(gbg_Y)
    gbg_p0(t:type) := class<abstract>{gbg_W:int, gbg_N(gbg_X:gbg_i0):gbg_i0 = gbg_X}
    gbg_c2 := class{}
    gbg_s0 := struct{gbg_X:gbg_c2}
    gbg_c1 := class{gbg_V:?gbg_c0 = false, gbg_W(gbg_X:gbg_s0):gbg_s0 = gbg_X}
    gbg_i0 := interface{gbg_V(gbg_X:gbg_c1):gbg_c1, gbg_N:gbg_s0, gbg_W(gbg_X:[int]gbg_s0):[int]gbg_s0}
    gbg_w0 := union{gbg_A : gbg_i0, gbg_B : [int]tuple(gbg_c0, gbg_c1)}
    gbg_M0(gbg_X:gbg_i0, gbg_Y:[int]tuple(gbg_c0, gbg_c1), gbg_C:logic):gbg_w0 = if (gbg_C?) then gbg_w0.gbg_A(gbg_X) else gbg_w0.gbg_B(gbg_Y)
    gbg_p1(t:type) := class{}

# Generated program 18:95
gbg_g95 := module:
    gbg_B3(gbg_X:[]?gbg_c2, gbg_Y:[]?gbg_c2):[]?gbg_c2 = gbg_X + gbg_Y
    gbg_D0:??int = false
    gbg_B2(gbg_X:gbg_c3, gbg_Y:gbg_a0):tuple(gbg_c3, gbg_a0) = (gbg_X, gbg_Y)
    gbg_a0 := ?int
    gbg_c2 := class<unique>(gbg_c0){gbg_V<override>:gbg_c2, gbg_N<override>(gbg_X:gbg_c2):gbg_c2 = gbg_X}
    gbg_c1 := class(gbg_c0){gbg_M<override>:gbg_c1, gbg_V<override>:gbg_c2}
    gbg_D2:?[]tuple(gbg_a0, gbg_c1) = false
    gbg_B4(gbg_X:[]gbg_c3, gbg_D:gbg_c3):gbg_c3 = { if (gbg_V := gbg_X[0]) then gbg_V else gbg_D }
    gbg_F1(gbg_X:gbg_c0):gbg_c1 = gbg_X.gbg_M
    gbg_c0 := class{gbg_N(gbg_X:gbg_c2):gbg_c2 = gbg_X, gbg_M:gbg_c1, gbg_V:gbg_c2}
    gbg_c3 := class<abstract>{}
    gbg_F3(gbg_X:gbg_c2):gbg_c2 = gbg_X.gbg_V
    gbg_B1(gbg_X:[]gbg_c1):[]gbg_c1 = for (gbg_Y : gbg_X) { gbg_Y.gbg_M }
    gbg_B0(gbg_X:gbg_c2):gbg_c2 = { var gbg_Y:gbg_c2 = gbg_X; set gbg_Y = gbg_X; gbg_Y }

# Generated program 18:97
gbg_g97 := module:
    gbg_F0(gbg_X:gbg_c0):any = gbg_X
    gbg_i2 := interface(gbg_q1(?int)){gbg_N:gbg_c0, gbg_W(gbg_X:int):int, gbg_V:[int]gbg_i1 = map{}}
    gbg_s0 := struct{gbg_X:int}
    gbg_B1(gbg_X:int):gbg_c0 = gbg_c0{gbg_N := gbg_X}
    gbg_q0(t:type) := interface(gbg_i2){}
    gbg_B0(gbg_X:tuple(gbg_i2, gbg_c0)):gbg_i2 = gbg_X(0)
    gbg_q1(t:type) := interface{}
    gbg_i0 := interface(gbg_i2, gbg_q1([]gbg_c0)){gbg_M:gbg_i2}
    gbg_i1 := interface(gbg_i2, gbg_q1(gbg_i2)){gbg_M:gbg_q1(?gbg_c0)}
    gbg_c0 := class<final>{gbg_N:int = 0, gbg_M(gbg_X:gbg_q1(gbg_i0)):gbg_q1(gbg_i0) = gbg_X, gbg_V(gbg_X:gbg_c0):gbg_c0 = gbg_X}

# Generated program 18:98
gbg_g98 := module:
    gbg_B2(gbg_X:[]gbg_a0, gbg_Y:[]gbg_a0):[]gbg_a0 = gbg_X + gbg_Y
    gbg_i1 := interface(gbg_i0){}
    gbg_s0 := struct{gbg_X:?int}
    gbg_q0(t:type) := interface(gbg_i0){}
    gbg_B0(gbg_X:[]gbg_p0(gbg_p0(int)), gbg_N:int):[]gbg_p0(gbg_p0(int)) = for (gbg_I -> gbg_Y : gbg_X, gbg_I > gbg_N) { gbg_Y }
    gbg_B1(gbg_X:gbg_p0(int)):gbg_c0 = { gbg_L := gbg_X.gbg_N; gbg_L }
    gbg_i0 := interface{gbg_M:gbg_s0, gbg_W:int, gbg_N:gbg_c0}
    gbg_a0 := gbg_i0
    gbg_F0(gbg_X:gbg_c0):gbg_c0 = gbg_X.gbg_N
    gbg_p0(t:type) := class<abstract>(gbg_i0){gbg_N<override>:gbg_c0, gbg_V:t, gbg_M<override>:gbg_s0}
    gbg_p1(t:type) := class{gbg_N(gbg_X:gbg_c0):gbg_c0 = gbg_X}
    gbg_c0 := class<final>(gbg_i0){gbg_W<override>:int = 0, gbg_V:gbg_s0, gbg_N<override>:gbg_c0}
    gbg_v3(t:type) := union{gbg_Some : t, gbg_None : void}
    gbg_B3(gbg_X:gbg_v3(int)):?int =
        case (gbg_X):
            gbg_v3(int).gbg_Some(gbg_Y : int) => option{gbg_Y}
            gbg_v3(int).gbg_None() => false
    gbg_M3(gbg_X:int):gbg_v3(int) = gbg_v3(int).gbg_Some(gbg_X)

# Generated program 18:99
gbg_g99 := module:
    gbg_c3 := class(gbg_i2){gbg_V<override>(gbg_X:gbg_c2):gbg_c2 = gbg_X}
    gbg_v1(t:type) := union{gbg_Some : t, gbg_None : void}
    gbg_B1(gbg_X:gbg_v1(int)):?int =
        case (gbg_X):
            gbg_v1(int).gbg_Some(gbg_Y : int) => option{gbg_Y}
            gbg_v1(int).gbg_None() => false
    gbg_M1(gbg_X:int):gbg_v1(int) = gbg_v1(int).gbg_Some(gbg_X)
    gbg_a1 := gbg_c1
    gbg_a0 := gbg_c2
    gbg_F0(gbg_X:u where u:subtype(??gbg_c2)):??gbg_c2 = gbg_X
    gbg_i2 := interface{gbg_M:gbg_c0, gbg_V(gbg_X:gbg_c2):gbg_c2}
    gbg_F2(gbg_X:u where u:subtype(gbg_c3)):any = gbg_X
    gbg_c0 := class<unique>(gbg_c1){gbg_N<override>:gbg_a0, gbg_V<override>(gbg_X:gbg_c2):gbg_c2 = gbg_X, gbg_W:?gbg_c0 = false}
    gbg_B0(gbg_X:tuple(gbg_a0, gbg_c0)):gbg_a0 = gbg_X(0)
    gbg_v3(t:type) := union{gbg_Some : t, gbg_None : void}
    gbg_M3(gbg_X:gbg_c2):gbg_v3(gbg_c2) = gbg_v3(gbg_c2).gbg_Some(gbg_X)
    gbg_c1 := class<abstract>(gbg_c2, gbg_i2){gbg_N:gbg_a0}
    gbg_p0(t:type) := class<unique>{gbg_M:gbg_c2, gbg_N:gbg_c2}
    gbg_F1(gbg_X:u where u:subtype(int)):u = gbg_X
    gbg_c2 := class<unique>{}
    gbg_i0 := interface(gbg_i2){}
    gbg_i1 := interface(gbg_i2){}
    gbg_B2():gbg_c2 = gbg_c2{}
    gbg_D3:??gbg_i1 = false

# Generated program 19:1
gbg_g1 := module:
    gbg_p1(t:type) := class<abstract>{gbg_V(gbg_X:int):int = gbg_X, gbg_N:gbg_p1(t)}
    gbg_B2(gbg_X:int):?int = option{gbg_X}
    gbg_p0(t:type) := class{}
    gbg_F2(gbg_X:gbg_c0):any = gbg_X
    gbg_F1(gbg_X:gbg_p1(?int), gbg_Y:int):int = gbg_X.gbg_V(gbg_Y)
    gbg_F0(gbg_X:[]?gbg_c0, gbg_Y:[]?gbg_c0):[]any = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_a0 := ??int
    gbg_O3(gbg_X:gbg_p1(int)):int = 1
    gbg_O3(gbg_X:int):int = 2
    gbg_B3(gbg_X:gbg_p1(int), gbg_Y:int):int = gbg_O3(gbg_X) + gbg_O3(gbg_Y)
    gbg_v1(t:type) := union{gbg_Some : t, gbg_None : void}
    gbg_B1(gbg_X:gbg_v1(logic)):?logic =
        case (gbg_X):
            gbg_v1(logic).gbg_Some(gbg_Y : logic) => option{gbg_Y}
            gbg_v1(logic).gbg_None() => false
    gbg_M1(gbg_X:logic):gbg_v1(logic) = gbg_v1(logic).gbg_Some(gbg_X)
    gbg_s0 := struct{gbg_X:gbg_c0}
    gbg_B0(gbg_X:int, gbg_Y:gbg_a0):tuple(int, gbg_a0) = (gbg_X, gbg_Y)
    gbg_c0 := class{gbg_M:int = 0, gbg_W:gbg_a0, gbg_N:tuple(tuple(gbg_c0, int), int)}

# Generated program 19:2
gbg_g2 := module:
    gbg_a0 := gbg_c1
    gbg_B1(gbg_X:gbg_c0):gbg_c1 = gbg_c1{gbg_N := gbg_X}
    gbg_c1 := class<final>(gbg_p0([int]gbg_c0)){gbg_M<override>:[int]gbg_c0 = map{}}
    gbg_p0(t:type) := class<unique>{gbg_M:t, gbg_N:gbg_c0}
    gbg_i0 := interface{gbg_M:gbg_q0(gbg_c1), gbg_N(gbg_X:gbg_c0):gbg_c0, gbg_V(gbg_X:gbg_i1):gbg_i1}
    gbg_B0():gbg_c2 = gbg_c2{}
    gbg_F2(gbg_X:gbg_i1):gbg_a0 = gbg_X.gbg_V
    gbg_c3 := class<castable>(gbg_q0(gbg_c1)){gbg_N:int = 0, gbg_M<override>(gbg_X:gbg_c1):gbg_c1 = gbg_X}
    gbg_p1(t:type) := class(gbg_c0){gbg_M<override>(gbg_X:gbg_c1):gbg_c1 = gbg_X}
    gbg_i1 := interface{gbg_M(gbg_X:gbg_q0(gbg_c2)):gbg_q0(gbg_c2), gbg_V:gbg_a0}
    gbg_c2 := class{gbg_N:[]gbg_s0 = array{}, gbg_W:[int]gbg_q0(gbg_c2) = map{}}
    gbg_F0(gbg_X:[]tuple(gbg_c3, gbg_i1), gbg_Y:[]tuple(gbg_c3, gbg_i1)):[]any = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_u2 := union{gbg_A : tuple(int, logic), gbg_B : ?int, gbg_N : void}
    gbg_B2(gbg_X:gbg_u2):int =
        case (gbg_X):
            gbg_u2.gbg_A(gbg_Y : tuple(int, logic)) => 1
            gbg_u2.gbg_B(gbg_Z : ?int) => 2
            gbg_u2.gbg_N() => 0
    gbg_M2(gbg_X:tuple(int, logic)):gbg_u2 = gbg_u2.gbg_A(gbg_X)
    gbg_q0(t:type) := interface{gbg_M(gbg_X:t):t}
    gbg_s0 := struct{gbg_X:gbg_c1}
    gbg_a1 := gbg_q0(gbg_c1)
    gbg_c0 := class<abstract>(gbg_q0(gbg_c1)){}
    gbg_F1(gbg_X:gbg_c3, gbg_Y:gbg_c1):gbg_c1 = gbg_X.gbg_M(gbg_Y)
    gbg_v3(t:type) := union{gbg_Some : t, gbg_None : void}
    gbg_B3(gbg_X:gbg_v3(logic)):?logic =
        case (gbg_X):
            gbg_v3(logic).gbg_Some(gbg_Y : logic) => option{gbg_Y}
            gbg_v3(logic).gbg_None() => false
    gbg_M3(gbg_X:logic):gbg_v3(logic) = gbg_v3(logic).gbg_Some(gbg_X)
    gbg_B4(gbg_X:int):gbg_c3 = gbg_c3{gbg_N := gbg_X}

# Generated program 19:3
gbg_g3 := module:
    gbg_p0(t:type) := class<unique>(gbg_p1([]gbg_c0)){}
    gbg_F2(gbg_X:u where u:subtype(tuple(gbg_a1, gbg_a1))):u = gbg_X
    gbg_B0(gbg_X:gbg_q1(?gbg_c0)):?gbg_q1(?gbg_c0) = option{gbg_X}
    gbg_B2(gbg_X:[int]gbg_p1(gbg_q0(gbg_a0))):[]gbg_p1(gbg_q0(gbg_a0)) = for (gbg_K -> gbg_V : gbg_X) { gbg_V }
    gbg_F1(gbg_X:int):any = gbg_X
    gbg_p1(t:type) := class(gbg_q1(?gbg_i0)){gbg_M(gbg_X:gbg_c0):gbg_c0 = gbg_X, gbg_W(gbg_X:gbg_a0):gbg_a0 = gbg_X, gbg_N(gbg_X:gbg_c0):gbg_c0 = gbg_X}
    gbg_O4(gbg_X:gbg_q0(logic)):int = 1
    gbg_O4(gbg_X:int):int = 2
    gbg_B4(gbg_X:gbg_q0(logic), gbg_Y:int):int = gbg_O4(gbg_X) + gbg_O4(gbg_Y)
    gbg_i0 := interface{gbg_M:gbg_p1([int]gbg_c0), gbg_W(gbg_X:type{_(:gbg_i0):gbg_a1}):type{_(:gbg_i0):gbg_a1}}
    gbg_c0 := class(gbg_p1(int), gbg_q1(gbg_q1(gbg_c0))){gbg_W<override>(gbg_X:gbg_a0):gbg_a0 = gbg_X, gbg_V:gbg_c0, gbg_N<override>(gbg_X:gbg_c0):gbg_c0 = gbg_X}
    gbg_q1(t:type) := interface{}
    gbg_B3(gbg_X:[][]gbg_a0, gbg_N:int):[][]gbg_a0 = for (gbg_I -> gbg_Y : gbg_X, gbg_I > gbg_N) { gbg_Y }
    gbg_a1 := int
    gbg_q0(t:type) := interface{}
    gbg_B1(gbg_X:[]gbg_q0(gbg_p1(gbg_a1)), gbg_Y:gbg_q0(gbg_p1(gbg_a1))):[]gbg_q0(gbg_p1(gbg_a1)) = gbg_X + array{gbg_Y}
    gbg_F0(gbg_X:[]int, gbg_Y:[]int):[]any = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_a0 := []gbg_i0

# Generated program 19:5
gbg_g5 := module:
    gbg_c0 := class<unique>{gbg_W:gbg_i0, gbg_N:int = 0, gbg_M:[int]gbg_c0 = map{}}
    gbg_a1 := [int]gbg_c0
    gbg_a0 := ?gbg_c0
    gbg_F2(gbg_X:int):any = gbg_X
    gbg_i0 := interface{gbg_W(gbg_X:gbg_a1):gbg_a1, gbg_V(gbg_X:gbg_i0):gbg_i0}
    gbg_D0:?[int]int = false
    gbg_B1(gbg_X:tuple(gbg_a1, tuple(int, int))):gbg_a1 = gbg_X(0)
    gbg_B0(gbg_X:[]gbg_i0, gbg_Y:gbg_i0):[]gbg_i0 = for (gbg_Z : gbg_X) { gbg_Z.gbg_V(gbg_Y) }
    gbg_D1:?gbg_a0 = false

# Generated program 19:6
gbg_g6 := module:
    gbg_i0 := interface{}
    gbg_a0 := int
    gbg_F2(gbg_X:int):int = gbg_X
    gbg_c0 := class<final>{gbg_V(gbg_X:[int]gbg_a1):[int]gbg_a1 = gbg_X, gbg_N(gbg_X:?gbg_i0):?gbg_i0 = gbg_X, gbg_M(gbg_X:gbg_a1):gbg_a1 = gbg_X}
    gbg_B1(gbg_X:int):?int = option{gbg_X}
    gbg_B0(gbg_X:[]gbg_i0, gbg_Y:[]gbg_i0):[]gbg_i0 = gbg_X + gbg_Y
    gbg_F3(gbg_X:gbg_c0):any = gbg_X
    gbg_F1(gbg_X:u where u:subtype(?int)):?int = gbg_X
    gbg_a1 := int
    gbg_i1 := interface{gbg_V(gbg_X:int):int}
    gbg_p1(t:type) := class<unique>(gbg_p0(int), gbg_i1){gbg_V<override>(gbg_X:int):int = gbg_X}
    gbg_p0(t:type) := class<unique>{gbg_M(gbg_X:int):int = gbg_X}
    gbg_F0(gbg_X:?gbg_i0):any = gbg_X

# Generated program 19:10
gbg_g10 := module:
    gbg_i0 := interface(gbg_i1){gbg_V(gbg_X:int):int, gbg_M(gbg_X:?int):?int}
    gbg_B3(gbg_X:[]int, gbg_N:int):[]int = for (gbg_I -> gbg_Y : gbg_X, gbg_I > gbg_N) { gbg_Y }
    gbg_a0 := int
    gbg_B0(gbg_X:gbg_c0):gbg_c1 = gbg_c1{gbg_W := gbg_X}
    gbg_F0(gbg_X:gbg_i0, gbg_Y:gbg_i1):gbg_i1 = gbg_Y
    gbg_B2(gbg_X:[]int, gbg_Y:int):[]int = for (gbg_Z : gbg_X, gbg_Z = gbg_Y) { gbg_Z }
    gbg_c1 := class{gbg_W:gbg_c0}
    gbg_c0 := class(gbg_c1){gbg_M(gbg_X:gbg_c1):gbg_c1 = gbg_X}
    gbg_B1(gbg_X:gbg_c0):gbg_c0 = gbg_c0{gbg_W := gbg_X}
    gbg_B4(gbg_X:[]int, gbg_N:int):[]int = for (gbg_I -> gbg_Y : gbg_X, gbg_I > gbg_N) { gbg_Y }
    gbg_i1 := interface{gbg_N:gbg_a0}
    gbg_p0(t:type) := class<abstract>(gbg_c0){}

# Generated program 19:11
gbg_g11 := module:
    gbg_i2 := interface{gbg_N(gbg_X:?gbg_a0):?gbg_a0, gbg_V:tuple(gbg_i1, gbg_i2)}
    gbg_B1(gbg_X:[]gbg_i0, gbg_D:gbg_i0):gbg_i0 = { if (gbg_V := gbg_X[0]) then gbg_V else gbg_D }
    gbg_c1 := class(gbg_i0){gbg_M<override>:[]gbg_a0 = array{}, gbg_W(gbg_X:?gbg_a0):?gbg_a0 = gbg_X, gbg_N<override>(gbg_X:?gbg_a0):?gbg_a0 = gbg_X}
    gbg_D2:?gbg_c0 = false
    gbg_s0 := struct{gbg_X:int}
    gbg_B3(gbg_X:?gbg_i1):??gbg_i1 = option{gbg_X}
    gbg_F1(gbg_X:[][int][int]gbg_i1, gbg_Y:[][int][int]gbg_i1):[][int][int]gbg_i1 = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_i1 := interface{gbg_M(gbg_X:[int]gbg_i1):[int]gbg_i1}
    gbg_c0 := class<abstract>{gbg_M(gbg_X:[]gbg_i2):[]gbg_i2 = gbg_X}
    gbg_i0 := interface(gbg_i2){gbg_M:[]gbg_a0}
    gbg_B0(gbg_X:[int]gbg_i2):[]gbg_i2 = for (gbg_K -> gbg_V : gbg_X) { gbg_V }
    gbg_a0 := int
    gbg_B2(gbg_X:gbg_c0):gbg_c0 = { var gbg_Y:gbg_c0 = gbg_X; set gbg_Y = gbg_X; gbg_Y }
    gbg_F0(gbg_X:gbg_i2, gbg_Y:?gbg_a0):?gbg_a0 = gbg_X.gbg_N(gbg_Y)

# Generated program 19:13
gbg_g13 := module:
    gbg_q1(t:type) := interface(gbg_i1){}
    gbg_B0(gbg_X:[]gbg_q0(int)):[]gbg_c0 = for (gbg_Y : gbg_X) { gbg_Y.gbg_M }
    gbg_c0 := class<abstract>{}
    gbg_c1 := class<final>{gbg_N:int = 0}
    gbg_F0(gbg_X:gbg_q0([]gbg_c3)):gbg_c0 = gbg_X.gbg_M
    gbg_B1(gbg_X:tuple(int, gbg_c0)):int = gbg_X(0)
    gbg_c2 := class<abstract>(gbg_q0(tuple(gbg_c1, gbg_c1))){}
    gbg_B2(gbg_X:[]gbg_q0(gbg_a0)):[]gbg_i1 = for (gbg_Y : gbg_X) { gbg_Y.gbg_V }
    gbg_i0 := interface(gbg_q0(gbg_c1)){gbg_W(gbg_X:gbg_c3):gbg_c3}
    gbg_F1(gbg_X:gbg_c2):gbg_c2 = gbg_X
    gbg_s0 := struct{gbg_X:gbg_c1}
    gbg_c3 := class<abstract>(gbg_c2){gbg_W:gbg_a0, gbg_V<override>:gbg_i1, gbg_M<override>:gbg_c0}
    gbg_D2:?int = false
    gbg_q0(t:type) := interface(gbg_i1){}
    gbg_a0 := ?gbg_c1
    gbg_i1 := interface{gbg_N:gbg_c1, gbg_V:gbg_i1, gbg_M:gbg_c0}

# Generated program 19:15
gbg_g15 := module:
    gbg_D0:?gbg_p0(gbg_p0(gbg_i0)) = false
    gbg_p0(t:type) := class{}
    gbg_F1(gbg_X:u where u:subtype(int)):int = gbg_X
    gbg_i0 := interface{gbg_V:gbg_p0(?gbg_a0), gbg_M:?[]gbg_a0}
    gbg_v2(t:type) := union{gbg_Some : t, gbg_None : void}
    gbg_M2(gbg_X:int):gbg_v2(int) = gbg_v2(int).gbg_Some(gbg_X)
    gbg_B1(gbg_X:gbg_c0):gbg_c0 = { gbg_Y:gbg_c0 = gbg_X; gbg_Y }
    gbg_a0 := gbg_p0(?gbg_c0)
    gbg_c0 := class(gbg_i0){}
    gbg_q0(t:type) := interface(gbg_i0){gbg_N:gbg_c0}
    gbg_B0(gbg_X:gbg_i0):?[]gbg_a0 = { gbg_L := gbg_X.gbg_M; gbg_L }

# Generated program 19:16
gbg_g16 := module:
    gbg_s0 := struct{gbg_X:?int}
    gbg_q0(t:type) := interface(gbg_q1(gbg_q1(t))){gbg_W(gbg_X:t):t, gbg_N:gbg_i0, gbg_M(gbg_X:[]gbg_a0):[]gbg_a0}
    gbg_i0 := interface(gbg_i1){gbg_M:gbg_p1(gbg_a0), gbg_W(gbg_X:gbg_a0):gbg_a0}
    gbg_p0(t:type) := class<abstract>(gbg_p1(gbg_p1(t)), gbg_q1(gbg_q1(t))){gbg_W:gbg_i1}
    gbg_p1(t:type) := class<unique>(gbg_c0){gbg_N<override>:gbg_c0}
    gbg_F1(gbg_X:gbg_q0(gbg_i0)):gbg_q0(gbg_i0) = gbg_X
    gbg_a0 := gbg_c0
    gbg_u1 := union{gbg_A : int, gbg_B : logic, gbg_N : void}
    gbg_B1(gbg_X:gbg_u1):int =
        case (gbg_X):
            gbg_u1.gbg_A(gbg_Y : int) => 1
            gbg_u1.gbg_B(gbg_Z : logic) => 2
            gbg_u1.gbg_N() => 0
    gbg_M1(gbg_X:int):gbg_u1 = gbg_u1.gbg_A(gbg_X)
    gbg_B0(gbg_X:gbg_i1):gbg_i1 = { var gbg_Y:gbg_i1 = gbg_X; set gbg_Y = gbg_X; gbg_Y }
    gbg_c0 := class{gbg_N:gbg_c0}
    gbg_B2(gbg_X:gbg_p0(gbg_p1(gbg_c0))):?gbg_p0(gbg_p1(gbg_c0)) = option{gbg_X}
    gbg_a1 := int
    gbg_q1(t:type) := interface{}
    gbg_i1 := interface{gbg_V:tuple([]gbg_c0, int)}
    gbg_F0(gbg_X:[]tuple(gbg_i0, gbg_a1), gbg_Y:[]tuple(gbg_i0, gbg_a1)):[]any = if (gbg_Y.Length > 0) then gbg_X else gbg_Y

# Generated program 19:17
gbg_g17 := module:
    gbg_B0(gbg_X:[]?gbg_c1):[]gbg_c1 = for (gbg_Y : gbg_X, gbg_Z := gbg_Y?) { gbg_Z }
    gbg_B3(gbg_X:[]gbg_c0, gbg_Y:[]gbg_c0, gbg_C:logic):[]gbg_c0 = if (gbg_C?) then gbg_X else gbg_Y
    gbg_c0 := class<final>{gbg_W(gbg_X:gbg_c1):gbg_c1 = gbg_X}
    gbg_B1(gbg_X:[]gbg_c1, gbg_N:int):[]gbg_c1 = for (gbg_I -> gbg_Y : gbg_X, gbg_I > gbg_N) { gbg_Y }
    gbg_i0 := interface{gbg_V(gbg_X:gbg_c1):gbg_c1, gbg_W:int = 0}
    gbg_F0(gbg_X:gbg_a0, gbg_Y:gbg_a1):gbg_a1 = gbg_Y
    gbg_c1 := class<unique>{gbg_V:tuple(tuple(gbg_i0, gbg_i0), int), gbg_N:gbg_i0}
    gbg_B2(gbg_X:int, gbg_Y:int, gbg_C:logic):int = if (gbg_C?) then gbg_X else gbg_Y
    gbg_a0 := tuple(tuple(gbg_c1, int), tuple(gbg_c1, int))
    gbg_a1 := gbg_c1

# Generated program 19:18
gbg_g18 := module:
    gbg_B2(gbg_X:[]gbg_a0, gbg_Y:[]gbg_a0):[]gbg_a0 = gbg_X + gbg_Y
    gbg_B4(gbg_X:gbg_s0):gbg_c3 = gbg_c3{gbg_W := gbg_X}
    gbg_F2(gbg_X:gbg_i0, gbg_Y:gbg_c2):gbg_c2 = gbg_X.gbg_N(gbg_Y)
    gbg_q0(t:type) := interface(gbg_i0){}
    gbg_i0 := interface(gbg_i1){gbg_V(gbg_X:int):int, gbg_M:gbg_i0}
    gbg_c1 := class{gbg_M(gbg_X:gbg_i1):gbg_i1 = gbg_X, gbg_N:int = 0, gbg_W(gbg_X:gbg_c1):gbg_c1 = gbg_X}
    gbg_B1(gbg_X:gbg_s0):gbg_c3 = gbg_c3{gbg_W := gbg_X}
    gbg_a0 := gbg_q0(gbg_i0)
    gbg_D0:?gbg_s0 = false
    gbg_B3(gbg_X:gbg_c2):?gbg_c0 = { if (gbg_Y := gbg_c0[gbg_X]) then option{gbg_Y} else false }
    gbg_F1(gbg_X:gbg_c0, gbg_Y:gbg_i0):gbg_i0 = gbg_X.gbg_V(gbg_Y)
    gbg_c0 := class<castable>(gbg_c2){gbg_V<override>(gbg_X:gbg_i0):gbg_i0 = gbg_X}
    gbg_B0(gbg_X:[]gbg_c3, gbg_N:int):[]gbg_c3 = for (gbg_I -> gbg_Y : gbg_X, gbg_I > gbg_N) { gbg_Y }
    gbg_c2 := class{gbg_M(gbg_X:gbg_c2):gbg_c2 = gbg_X, gbg_V(gbg_X:gbg_i0):gbg_i0 = gbg_X}
    gbg_s0 := struct{gbg_X:gbg_c2}
    gbg_i1 := interface{gbg_N(gbg_X:gbg_c2):gbg_c2}
    gbg_c3 := class(gbg_c0){gbg_M<override>(gbg_X:gbg_c2):gbg_c2 = gbg_X, gbg_W:gbg_s0, gbg_V<override>(gbg_X:gbg_i0):gbg_i0 = gbg_X}

# Generated program 19:19
gbg_g19 := module:
    gbg_F1(gbg_X:[][int]?gbg_i0, gbg_Y:[][int]?gbg_i0):[]any = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_c1 := class<castable>(gbg_p0([]gbg_c0), gbg_i0){}
    gbg_B2(gbg_X:[int]gbg_c1):[]gbg_c1 = for (gbg_K -> gbg_V : gbg_X) { gbg_V }
    gbg_c0 := class<abstract>(gbg_i0){}
    gbg_i0 := interface{}
    gbg_p0(t:type) := class<abstract>{gbg_V:gbg_p0(t), gbg_N(gbg_X:tuple(t, t)):tuple(t, t) = gbg_X, gbg_W:[int]int = map{}}
    gbg_B1(gbg_X:gbg_p0([]gbg_c0)):gbg_c1 = gbg_c1{gbg_V := gbg_X}
    gbg_F0(gbg_X:gbg_p0([]gbg_c0)):[int]int = gbg_X.gbg_W
    gbg_B0(gbg_X:[int][int]gbg_p0(gbg_s0)):[][int]gbg_p0(gbg_s0) = for (gbg_K -> gbg_V : gbg_X) { gbg_V }
    gbg_s0 := struct{gbg_X:gbg_c0}

# Generated program 19:21
gbg_g21 := module:
    gbg_F1(gbg_X:int):any = gbg_X
    gbg_B1(gbg_X:[]int, gbg_Y:int):[]int = for (gbg_Z : gbg_X, gbg_Z = gbg_Y) { gbg_Z }
    gbg_F0(gbg_X:gbg_i0):int = gbg_X.gbg_W
    gbg_i1 := interface{gbg_V:gbg_i2, gbg_M:gbg_c0, gbg_N:int}
    gbg_p0(t:type) := class<unique>(gbg_i1){gbg_W(gbg_X:tuple(int, t)):tuple(int, t) = gbg_X, gbg_N<override>:int = 0}
    gbg_B2(gbg_X:[int]gbg_i0, gbg_K:int):?gbg_i0 = { if (gbg_V := gbg_X[gbg_K]) then option{gbg_V} else false }
    gbg_i2 := interface(gbg_i0){}
    gbg_F3(gbg_X:[]gbg_a0, gbg_Y:[]gbg_a0):[]gbg_a0 = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_a0 := int
    gbg_B0(gbg_X:[int]int, gbg_K:int):?int = { if (gbg_V := gbg_X[gbg_K]) then option{gbg_V} else false }
    gbg_u3 := union{gbg_A : []int, gbg_B : tuple(int, logic), gbg_N : void}
    gbg_B3(gbg_X:gbg_u3):int =
        case (gbg_X):
            gbg_u3.gbg_A(gbg_Y : []int) => 1
            gbg_u3.gbg_B(gbg_Z : tuple(int, logic)) => 2
            gbg_u3.gbg_N() => 0
    gbg_M3(gbg_X:[]int):gbg_u3 = gbg_u3.gbg_A(gbg_X)
    gbg_c0 := class(gbg_i1){gbg_W:int, gbg_M<override>:gbg_c0}
    gbg_F2(gbg_X:[]int, gbg_Y:[]int):[]any = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_B4(gbg_X:gbg_c0):int = { gbg_L := gbg_X.gbg_N; gbg_L }
    gbg_i0 := interface(gbg_i1){gbg_W:int}

# Generated program 19:24
gbg_g24 := module:
    gbg_a1 := int
    gbg_p0(t:type) := class(gbg_i0){gbg_M<override>:?gbg_q0([]gbg_c1) = false, gbg_W<override>:gbg_c2, gbg_N<override>:[]gbg_c1 = array{}}
    gbg_F0(gbg_X:gbg_c2):gbg_c0 = gbg_X
    gbg_q0(t:type) := interface{gbg_M:?gbg_q0(t), gbg_N:t, gbg_W:gbg_c2}
    gbg_F2(gbg_X:tuple(gbg_a0, gbg_c0)):tuple(gbg_a0, gbg_c0) = gbg_X
    gbg_F1(gbg_X:gbg_c0):gbg_q0(gbg_c2) = gbg_X.gbg_W
    gbg_c1 := class<unique>{gbg_M(gbg_X:gbg_c2):gbg_c2 = gbg_X, gbg_W:gbg_q0(gbg_c2)}
    gbg_B1(gbg_X:?gbg_a0, gbg_D:gbg_a0):gbg_a0 = gbg_X? or gbg_D
    gbg_i0 := interface(gbg_q0([]gbg_c1)){gbg_V:gbg_a1}
    gbg_c2 := class(gbg_c0){gbg_M<override>(gbg_X:gbg_c2):gbg_c2 = gbg_X, gbg_N<override>:gbg_c0}
    gbg_c0 := class(gbg_c1){gbg_N:gbg_c0}
    gbg_a0 := []gbg_c1
    gbg_B0(gbg_X:[]gbg_c2):[]gbg_c2 = for (gbg_Y : gbg_X) { gbg_Y }

# Generated program 19:25
gbg_g25 := module:
    gbg_p0(t:type) := class<unique>{gbg_N(gbg_X:tuple(t, gbg_c0)):tuple(t, gbg_c0) = gbg_X, gbg_M(gbg_X:gbg_p0(t)):gbg_p0(t) = gbg_X, gbg_V:type{_(:t):gbg_p0(t)}}
    gbg_B2(gbg_X:?gbg_p0(gbg_p0(gbg_c0)), gbg_D:gbg_p0(gbg_p0(gbg_c0))):gbg_p0(gbg_p0(gbg_c0)) = if (gbg_Y := gbg_X?) then gbg_Y else gbg_D
    gbg_B1(gbg_X:gbg_p1(gbg_p1(gbg_c0))):gbg_p1(gbg_p1(gbg_c0)) = { gbg_Y:gbg_p1(gbg_p1(gbg_c0)) = gbg_X; gbg_Y }
    (gbg_X:gbg_p1(gbg_p0(int))).gbg_E0():gbg_p1(gbg_p0(int)) = gbg_X
    gbg_B0(gbg_Y:gbg_p1(gbg_p0(int))):gbg_p1(gbg_p0(int)) = gbg_Y.gbg_E0()
    gbg_c0 := class{}
    gbg_F2(gbg_X:gbg_p0(tuple(int, gbg_c0))):gbg_p0(tuple(int, gbg_c0)) = gbg_X
    gbg_F1(gbg_X:[]type{_(:gbg_c0):int}):any = gbg_X
    gbg_p1(t:type) := class<unique>{gbg_V:t, gbg_N(gbg_X:gbg_p1(t)):gbg_p1(t) = gbg_X, gbg_M:t}
    gbg_F0(gbg_X:gbg_p1(int)):any = gbg_X
    gbg_i0 := interface{gbg_M:int = 0, gbg_V(gbg_X:int):int}
    gbg_B4():gbg_c0 = gbg_c0{}
    gbg_B3(gbg_X:?gbg_p1(gbg_p0(gbg_c0)), gbg_D:gbg_p1(gbg_p0(gbg_c0))):gbg_p1(gbg_p0(gbg_c0)) = if (gbg_Y := gbg_X?) then gbg_Y else gbg_D

# Generated program 19:27
gbg_g27 := module:
    gbg_c1 := class(gbg_p0(gbg_c0)){gbg_N<override>(gbg_X:gbg_c0):gbg_c0 = gbg_X, gbg_V<override>(gbg_X:int):int = gbg_X, gbg_M<override>:gbg_c0}
    gbg_F0(gbg_X:gbg_c1):gbg_c0 = gbg_X.gbg_M
    gbg_a0 := type{_(:tuple(gbg_c1, int)):gbg_i0}
    gbg_B0(gbg_X:tuple([int]gbg_p0(gbg_i0), []int)):[int]gbg_p0(gbg_i0) = gbg_X(0)
    gbg_i0 := interface{gbg_W:tuple(gbg_i0, [int]gbg_c1), gbg_V(gbg_X:int):int, gbg_N(gbg_X:gbg_c0):gbg_c0}
    gbg_F2(gbg_X:gbg_p0(gbg_p0(gbg_i0)), gbg_Y:int):int = gbg_X.gbg_V(gbg_Y)
    gbg_B1(gbg_X:int):gbg_c0 = gbg_c0{gbg_W := gbg_X}
    gbg_D1:?int = false
    gbg_p0(t:type) := class<unique>(gbg_i0){gbg_M:t, gbg_V<override>(gbg_X:int):int = gbg_X, gbg_N<override>(gbg_X:gbg_c0):gbg_c0 = gbg_X}
    gbg_F3(gbg_X:[]gbg_c0):[]gbg_c0 = gbg_X
    gbg_c0 := class<unique>{gbg_N(gbg_X:?gbg_a0):?gbg_a0 = gbg_X, gbg_W:int = 0}

# Generated program 19:28
gbg_g28 := module:
    gbg_p1(t:type) := class(gbg_p0(gbg_s0)){gbg_W:gbg_a0, gbg_N<override>:int}
    gbg_v1(t:type) := union{gbg_Some : t, gbg_None : void}
    gbg_M1(gbg_X:gbg_p1(?gbg_c0)):gbg_v1(gbg_p1(?gbg_c0)) = gbg_v1(gbg_p1(?gbg_c0)).gbg_Some(gbg_X)
    gbg_B0(gbg_X:gbg_a0):?gbg_a0 = option{gbg_X}
    gbg_F1(gbg_X:u where u:subtype(gbg_p1([int]gbg_s0))):u = gbg_X
    gbg_a0 := int
    gbg_s0 := struct{gbg_X:?int}
    gbg_c0 := class<abstract>{gbg_V(gbg_X:tuple(int, gbg_c0)):tuple(int, gbg_c0), gbg_N:[int][]int = map{}, gbg_W:gbg_a0}
    gbg_F0(gbg_X:?gbg_p0(gbg_s0)):?gbg_p0(gbg_s0) = gbg_X
    gbg_p0(t:type) := class{gbg_V:t, gbg_M:tuple(int, tuple(t, int)), gbg_N:int = 0}
    gbg_O2(gbg_X:gbg_p0(int)):int = 1
    gbg_O2(gbg_X:gbg_p0([]int)):int = 2
    gbg_B2(gbg_X:gbg_p0(int)):int = gbg_O2(gbg_X)
    gbg_F2(gbg_X:[]int, gbg_Y:[]int):[]any = if (gbg_Y.Length > 0) then gbg_X else gbg_Y

# Generated program 19:29
gbg_g29 := module:
    gbg_i1 := interface(gbg_q0(int)){}
    gbg_p0(t:type) := class{gbg_V:t}
    gbg_c3 := class(gbg_c1){gbg_N:gbg_c2}
    gbg_O2(gbg_X:gbg_p0(gbg_c0)):int = 1
    gbg_O2(gbg_X:int):int = 2
    gbg_B2(gbg_X:gbg_p0(gbg_c0), gbg_Y:int):int = gbg_O2(gbg_X) + gbg_O2(gbg_Y)
    gbg_c1 := class{}
    gbg_B1(gbg_X:gbg_i1):gbg_i1 = { gbg_Y:gbg_i1 = gbg_X; gbg_Y }
    gbg_a0 := gbg_q0(gbg_c3)
    gbg_F0(gbg_X:int):int = gbg_X
    gbg_c2 := class(gbg_i0){gbg_M:int = 0, gbg_N<override>:int = 0}
    gbg_B3(gbg_X:[]gbg_a0, gbg_Y:gbg_a0):[]gbg_a0 = gbg_X + array{gbg_Y}
    gbg_B4(gbg_X:gbg_c2):gbg_c3 = gbg_c3{gbg_N := gbg_X}
    gbg_s0 := struct{gbg_X:int}
    gbg_q0(t:type) := interface{}
    gbg_B0(gbg_X:[]gbg_q0([]gbg_c1), gbg_D:gbg_q0([]gbg_c1)):gbg_q0([]gbg_c1) = { if (gbg_V := gbg_X[0]) then gbg_V else gbg_D }
    gbg_i0 := interface(gbg_q0(gbg_a0)){gbg_W:gbg_c0, gbg_N:int = 0}
    gbg_c0 := class(gbg_c2){gbg_N<override>:int = 0, gbg_V(gbg_X:gbg_c2):gbg_c2 = gbg_X}

# Generated program 19:30
gbg_g30 := module:
    gbg_c0 := class<unique>(gbg_q0(gbg_p0(gbg_a0))){gbg_N<override>(gbg_X:gbg_c1):gbg_c1 = gbg_X, gbg_M(gbg_X:gbg_p1(gbg_i1)):gbg_p1(gbg_i1) = gbg_X, gbg_W<override>(gbg_X:gbg_c2):gbg_c2 = gbg_X, gbg_V<override>(gbg_X:int):int = gbg_X}
    gbg_B2():gbg_c1 = gbg_c1{}
    gbg_c2 := class(gbg_i1){gbg_W<override>(gbg_X:gbg_c2):gbg_c2 = gbg_X, gbg_V<override>(gbg_X:int):int = gbg_X, gbg_N<override>(gbg_X:gbg_c1):gbg_c1 = gbg_X}
    gbg_i1 := interface{gbg_W(gbg_X:gbg_c2):gbg_c2, gbg_V(gbg_X:int):int, gbg_N(gbg_X:gbg_c1):gbg_c1}
    gbg_c1 := class<unique>(gbg_i0){gbg_M<override>(gbg_X:gbg_a0):gbg_a0 = gbg_X, gbg_W<override>(gbg_X:gbg_c2):gbg_c2 = gbg_X, gbg_V<override>(gbg_X:int):int = gbg_X, gbg_N<override>(gbg_X:gbg_c1):gbg_c1 = gbg_X}
    gbg_B1(gbg_X:gbg_c0, gbg_Y:tuple(gbg_c1, tuple(gbg_i0, int))):tuple(gbg_c0, tuple(gbg_c1, tuple(gbg_i0, int))) = (gbg_X, gbg_Y)
    gbg_q0(t:type) := interface(gbg_i1, gbg_i2){}
    gbg_p1(t:type) := class<unique>(gbg_i2, gbg_i0){gbg_M<override>(gbg_X:gbg_a0):gbg_a0 = gbg_X, gbg_W<override>(gbg_X:gbg_c2):gbg_c2 = gbg_X, gbg_V<override>(gbg_X:int):int = gbg_X, gbg_N<override>(gbg_X:gbg_c1):gbg_c1 = gbg_X}
    gbg_i2 := interface{}
    gbg_p0(t:type) := class<abstract>(gbg_i2){gbg_N(gbg_X:gbg_a0):gbg_a0 = gbg_X}
    gbg_i0 := interface(gbg_i2, gbg_i1){gbg_M(gbg_X:gbg_a0):gbg_a0}
    gbg_a0 := gbg_c2
    gbg_B0():gbg_c2 = gbg_c2{}
    gbg_F0(gbg_X:u where u:subtype(int)):u = gbg_X

# Generated program 19:31
gbg_g31 := module:
    gbg_c1 := class<final>(gbg_c0){gbg_N(gbg_X:?gbg_c0):?gbg_c0 = gbg_X}
    gbg_B1(gbg_X:[][int][int]gbg_c0, gbg_Y:[int][int]gbg_c0):[][int][int]gbg_c0 = gbg_X + array{gbg_Y}
    gbg_B0():gbg_c2 = gbg_c2{}
    gbg_D1:?gbg_s0 = false
    gbg_i0 := interface{gbg_V(gbg_X:gbg_i0):gbg_i0}
    gbg_B3(gbg_X:gbg_s0):?gbg_s0 = option{gbg_X}
    gbg_c0 := class<unique>(gbg_i0){gbg_W:gbg_c2, gbg_V<override>(gbg_X:gbg_i0):gbg_i0 = gbg_X}
    gbg_B2(gbg_X:gbg_c2):?gbg_c2 = { if (gbg_Y := gbg_c2[gbg_X]) then option{gbg_Y} else false }
    gbg_F0(gbg_X:u where u:subtype(gbg_c2)):gbg_c2 = gbg_X
    gbg_s0 := struct{gbg_X:gbg_c0}
    gbg_F2(gbg_X:u where u:subtype(?int)):?int = gbg_X
    gbg_c2 := class<castable>(gbg_i0){gbg_M(gbg_X:gbg_c1):gbg_c1 = gbg_X, gbg_V<override>(gbg_X:gbg_i0):gbg_i0 = gbg_X}

# Generated program 19:32
gbg_g32 := module:
    gbg_B2(gbg_X:gbg_i1):gbg_i1 = { gbg_Y:gbg_i1 = gbg_X; gbg_Y }
    gbg_F0(gbg_X:[]gbg_i1, gbg_Y:[]gbg_i1):[]any = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_a0 := gbg_p0(gbg_i2)
    gbg_B0(gbg_X:?gbg_c2, gbg_D:gbg_c2):gbg_c2 = if (gbg_Y := gbg_X?) then gbg_Y else gbg_D
    gbg_B1(gbg_X:gbg_c0):gbg_c1 = gbg_c1{gbg_M := gbg_X}
    gbg_c0 := class{gbg_N(gbg_X:gbg_c0):gbg_c0 = gbg_X, gbg_W(gbg_X:gbg_c0):gbg_c0 = gbg_X, gbg_M:gbg_c0}
    gbg_c2 := class<final>{gbg_N(gbg_X:gbg_c1):gbg_c1 = gbg_X, gbg_W:type{_(:[int]gbg_i2):gbg_c0}, gbg_V:[][int]gbg_a1 = array{}}
    gbg_p1(t:type) := class<unique>(gbg_c1){gbg_N<override>(gbg_X:gbg_c0):gbg_c0 = gbg_X, gbg_V(gbg_X:gbg_i2):gbg_i2 = gbg_X, gbg_M<override>:gbg_c0}
    gbg_i2 := interface{gbg_N(gbg_X:gbg_p0(gbg_i1)):gbg_p0(gbg_i1), gbg_W(gbg_X:[int]gbg_a1):[int]gbg_a1, gbg_V(gbg_X:gbg_i1):gbg_i1}
    gbg_c1 := class(gbg_c0){}
    gbg_q0(t:type) := interface(gbg_i0){}
    gbg_a1 := int
    gbg_i0 := interface{}
    gbg_p0(t:type) := class(gbg_c0){}
    gbg_i1 := interface(gbg_i0){gbg_V(gbg_X:int):int, gbg_M(gbg_X:gbg_c0):gbg_c0}

# Generated program 19:33
gbg_g33 := module:
    gbg_s0 := struct{gbg_X:gbg_c0}
    gbg_p1(t:type) := class<abstract>(gbg_i0){gbg_W(gbg_X:gbg_i0):gbg_i0 = gbg_X}
    gbg_a0 := gbg_c0
    gbg_B2(gbg_X:[int]gbg_c0, gbg_K:int):?gbg_c0 = { if (gbg_V := gbg_X[gbg_K]) then option{gbg_V} else false }
    gbg_F1(gbg_X:[][]gbg_a0, gbg_Y:[][]gbg_a0):[][]gbg_a0 = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_B1(gbg_X:[]int, gbg_Y:int):[]int = gbg_X + array{gbg_Y}
    gbg_p0(t:type) := class(gbg_i0){gbg_N<override>(gbg_X:[]gbg_s0):[]gbg_s0 = gbg_X}
    gbg_i0 := interface{gbg_N(gbg_X:[]gbg_s0):[]gbg_s0}
    gbg_c0 := class<abstract>(gbg_i0){}
    gbg_B0(gbg_X:[]tuple(gbg_i0, [int]gbg_c0), gbg_N:int):[]tuple(gbg_i0, [int]gbg_c0) = for (gbg_I -> gbg_Y : gbg_X, gbg_I > gbg_N) { gbg_Y }
    gbg_D0:?gbg_p0(int) = false
    gbg_v3(t:type) := union{gbg_Some : t, gbg_None : void}
    gbg_B3(gbg_X:gbg_v3(tuple(int, logic))):?tuple(int, logic) =
        case (gbg_X):
            gbg_v3(tuple(int, logic)).gbg_Some(gbg_Y : tuple(int, logic)) => option{gbg_Y}
            gbg_v3(tuple(int, logic)).gbg_None() => false
    gbg_M3(gbg_X:tuple(int, logic)):gbg_v3(tuple(int, logic)) = gbg_v3(tuple(int, logic)).gbg_Some(gbg_X)

# Generated program 19:35
gbg_g35 := module:
    gbg_B0(gbg_X:[]gbg_c0, gbg_N:int):[]gbg_c0 = for (gbg_I -> gbg_Y : gbg_X, gbg_I > gbg_N) { gbg_Y }
    gbg_a0 := int
    gbg_B3(gbg_X:[]gbg_c1, gbg_N:int):[]gbg_c1 = for (gbg_I -> gbg_Y : gbg_X, gbg_I > gbg_N) { gbg_Y }
    gbg_B1(gbg_X:gbg_c1, gbg_Y:gbg_c1):[]gbg_c1 = array{gbg_X, gbg_Y}
    gbg_F1(gbg_X:[int]gbg_c1, gbg_Y:tuple(?gbg_a0, int)):tuple(?gbg_a0, int) = gbg_Y
    gbg_c1 := class<unique>{gbg_W:gbg_c1, gbg_M:int, gbg_N:gbg_c0}
    gbg_F0(gbg_X:[int]int, gbg_Y:tuple(gbg_a0, type{_(:gbg_c0):int})):tuple(gbg_a0, type{_(:gbg_c0):int}) = gbg_Y
    gbg_F2(gbg_X:[]int, gbg_Y:[]int):[]any = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_c0 := class{}
    gbg_F3(gbg_X:[]gbg_a0, gbg_Y:[]gbg_a0):[]any = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_B2(gbg_X:[int]gbg_c0, gbg_Y:gbg_a0):tuple([int]gbg_c0, gbg_a0) = (gbg_X, gbg_Y)

# Generated program 19:37
gbg_g37 := module:
    gbg_F0(gbg_X:gbg_c3, gbg_Y:gbg_c0):gbg_c0 = gbg_X.gbg_N(gbg_Y)
    gbg_c0 := class(gbg_c3){gbg_V(gbg_X:[]gbg_c0):[]gbg_c0 = gbg_X, gbg_M(gbg_X:gbg_c3):gbg_c3 = gbg_X}
    gbg_i0 := interface(gbg_q1([int]gbg_c1)){gbg_M:tuple(gbg_q0(int), gbg_i1)}
    gbg_q1(t:type) := interface(gbg_q0(t)){}
    gbg_c3 := class{gbg_N(gbg_X:gbg_c0):gbg_c0 = gbg_X}
    gbg_c2 := class(gbg_c0){gbg_W:gbg_c2}
    gbg_i1 := interface(gbg_q0(gbg_c2)){}
    gbg_O2(gbg_X:gbg_q0(gbg_c1)):int = 1
    gbg_O2(gbg_X:int):int = 2
    gbg_B2(gbg_X:gbg_q0(gbg_c1), gbg_Y:int):int = gbg_O2(gbg_X) + gbg_O2(gbg_Y)
    gbg_B1(gbg_X:gbg_i0):?gbg_i0 = option{gbg_X}
    gbg_c1 := class(gbg_c3){gbg_W:[]gbg_c1 = array{}, gbg_M:gbg_c2}
    gbg_B0(gbg_X:gbg_c2):gbg_c2 = { gbg_L := gbg_X.gbg_W; gbg_L }
    gbg_q0(t:type) := interface{gbg_V(gbg_X:gbg_c2):gbg_c2, gbg_W(gbg_X:gbg_c1):gbg_c1, gbg_N:gbg_c0}

# Generated program 19:38
gbg_g38 := module:
    gbg_F0(gbg_X:gbg_i2):gbg_i1 = gbg_X.gbg_W
    gbg_a1 := [int]int
    gbg_F2(gbg_X:[int]gbg_q0(gbg_i0), gbg_Y:gbg_a1):any = gbg_Y
    gbg_c2 := class<abstract>(gbg_i0){gbg_M:gbg_c2, gbg_N<override>(gbg_X:gbg_c2):gbg_c2 = gbg_X, gbg_V:gbg_c2}
    gbg_c0 := class<castable>(gbg_c2){}
    gbg_i0 := interface{gbg_N(gbg_X:gbg_c2):gbg_c2}
    gbg_i1 := interface{}
    gbg_i2 := interface(gbg_i0){gbg_M(gbg_X:gbg_a0):gbg_a0, gbg_W:gbg_i1}
    gbg_B1(gbg_X:tuple(gbg_c0, gbg_c1)):gbg_c0 = gbg_X(0)
    gbg_a0 := int
    gbg_c1 := class<abstract>(gbg_c2){gbg_V<override>:gbg_c2, gbg_M<override>:gbg_c2}
    gbg_B0(gbg_X:gbg_i0, gbg_Y:gbg_i0, gbg_C:logic):gbg_i0 = if (gbg_C?) then gbg_X else gbg_Y
    gbg_q0(t:type) := interface(gbg_i1, gbg_i0){gbg_V:gbg_a0, gbg_M:int = 0, gbg_W(gbg_X:[]gbg_c1):[]gbg_c1}
    gbg_F1(gbg_X:tuple(int, gbg_c2)):tuple(int, gbg_c2) = gbg_X
    gbg_F3(gbg_X:[]gbg_a1, gbg_Y:[]gbg_a1):[]gbg_a1 = if (gbg_Y.Length > 0) then gbg_X else gbg_Y

# Generated program 19:39
gbg_g39 := module:
    gbg_F0(gbg_X:gbg_c2, gbg_Y:gbg_p0(gbg_q1(gbg_c3))):gbg_p0(gbg_q1(gbg_c3)) = gbg_Y
    gbg_c2 := class<final>(gbg_p1(gbg_c2), gbg_q1(int)){}
    gbg_p0(t:type) := class(gbg_c1){gbg_V(gbg_X:[]gbg_c3):[]gbg_c3 = gbg_X, gbg_W<override>(gbg_X:gbg_p1(gbg_c0)):gbg_p1(gbg_c0) = gbg_X, gbg_M<override>:gbg_c0}
    gbg_F2(gbg_X:u where u:subtype(int)):int = gbg_X
    gbg_q0(t:type) := interface(gbg_q1(t)){}
    gbg_F1(gbg_X:gbg_p0(gbg_p1(gbg_c2)), gbg_Y:gbg_c0):gbg_c1 = gbg_Y
    gbg_B0():gbg_c3 = gbg_c3{}
    gbg_q1(t:type) := interface{gbg_W:int}
    gbg_c0 := class(gbg_c1){gbg_W<override>(gbg_X:gbg_p1(gbg_c0)):gbg_p1(gbg_c0) = gbg_X}
    gbg_p1(t:type) := class{gbg_V(gbg_X:gbg_c0):gbg_c0 = gbg_X, gbg_M:t}
    gbg_c3 := class<final>(gbg_q1(int)){gbg_N(gbg_X:type{_(:gbg_c3):gbg_c2}):type{_(:gbg_c3):gbg_c2} = gbg_X, gbg_M(gbg_X:tuple(gbg_c0, gbg_c1)):tuple(gbg_c0, gbg_c1) = gbg_X, gbg_W<override>:int = 0}
    gbg_B2(gbg_X:gbg_c0):gbg_c0 = gbg_c0{gbg_M := gbg_X}
    gbg_i0 := interface{gbg_N:gbg_q0([int]int), gbg_W:gbg_q1(gbg_c1), gbg_M(gbg_X:int):int}
    gbg_c1 := class<abstract>(gbg_i1){gbg_N<override>(gbg_X:gbg_p1(gbg_c0)):gbg_p1(gbg_c0) = gbg_X}
    gbg_F3(gbg_X:type{_(:gbg_p0(gbg_c1)):gbg_c2}, gbg_Y:gbg_q0(gbg_c0)):gbg_q0(gbg_c0) = gbg_Y
    gbg_a0 := gbg_i1
    gbg_i1 := interface{gbg_N(gbg_X:gbg_p1(gbg_c0)):gbg_p1(gbg_c0), gbg_W(gbg_X:gbg_p1(gbg_c0)):gbg_p1(gbg_c0), gbg_M:gbg_c0}
    gbg_B1(gbg_X:gbg_c3):int = { gbg_L := gbg_X.gbg_W; gbg_L }

# Generated program 19:42
gbg_g42 := module:
    gbg_c0 := class<unique>(gbg_c1, gbg_i0){gbg_V<override>(gbg_X:[int]gbg_c1):[int]gbg_c1 = gbg_X, gbg_W<override>:gbg_i2}
    gbg_p0(t:type) := class<abstract>(gbg_c1){gbg_V<override>(gbg_X:[int]gbg_c1):[int]gbg_c1 = gbg_X}
    gbg_c1 := class{gbg_V(gbg_X:[int]gbg_c1):[int]gbg_c1 = gbg_X}
    gbg_i0 := interface{gbg_W:gbg_i2}
    gbg_B1(gbg_X:[]tuple(gbg_q0(gbg_i1), gbg_c0), gbg_N:int):[]tuple(gbg_q0(gbg_i1), gbg_c0) = for (gbg_I -> gbg_Y : gbg_X, gbg_I > gbg_N) { gbg_Y }
    gbg_B2(gbg_X:[]tuple(gbg_c0, ?int), gbg_Y:tuple(gbg_c0, ?int)):[]tuple(gbg_c0, ?int) = gbg_X + array{gbg_Y}
    gbg_F0(gbg_X:gbg_p1([]gbg_c0), gbg_Y:[int]gbg_c1):[int]gbg_c1 = gbg_X.gbg_V(gbg_Y)
    gbg_B0(gbg_X:gbg_c0, gbg_Y:gbg_c1):[]gbg_c1 = array{gbg_X, gbg_Y}
    gbg_p1(t:type) := class<unique>(gbg_c1, gbg_q0(t)){gbg_N<override>:[int][]gbg_i1 = map{}, gbg_W(gbg_X:gbg_i0):gbg_i0 = gbg_X}
    gbg_B4(gbg_X:[]?[int]gbg_c0):[][int]gbg_c0 = for (gbg_Y : gbg_X, gbg_Z := gbg_Y?) { gbg_Z }
    gbg_s0 := struct{gbg_X:[]int}
    gbg_a0 := gbg_p1(gbg_c1)
    gbg_i1 := interface{gbg_N:gbg_i2, gbg_W:gbg_a0, gbg_V(gbg_X:tuple(gbg_i1, gbg_a0)):tuple(gbg_i1, gbg_a0)}
    gbg_i2 := interface(gbg_q0(gbg_i0), gbg_i0){gbg_M:int = 0}
    gbg_B3(gbg_X:?gbg_s0, gbg_D:gbg_s0):gbg_s0 = if (gbg_Y := gbg_X?) then gbg_Y else gbg_D
    gbg_q0(t:type) := interface{gbg_N:[int][]gbg_i1 = map{}}

# Generated program 19:43
gbg_g43 := module:
    gbg_B0(gbg_X:[]gbg_i0):[]gbg_i0 = for (gbg_Y : gbg_X) { gbg_Y }
    gbg_B3(gbg_X:gbg_c1):gbg_c1 = gbg_c1{gbg_M := gbg_X}
    (gbg_X:gbg_c0).gbg_E1():gbg_c0 = gbg_X
    gbg_B1(gbg_Y:gbg_c0):gbg_c0 = gbg_Y.gbg_E1()
    gbg_c0 := class<castable>{gbg_W:gbg_a0, gbg_V:gbg_q0(gbg_q0(gbg_a1)), gbg_M:gbg_c2}
    gbg_B2(gbg_X:[int]gbg_p1(gbg_c3)):[]gbg_p1(gbg_c3) = for (gbg_K -> gbg_V : gbg_X) { gbg_V }
    gbg_c2 := class(gbg_q0(gbg_c1)){gbg_N:int = 0, gbg_M:gbg_c1}
    gbg_c1 := class(gbg_c2, gbg_i0, gbg_q0([int]gbg_a1)){gbg_N<override>:int = 0, gbg_W(gbg_X:int):int = gbg_X, gbg_V(gbg_X:gbg_a0):gbg_a0 = gbg_X}
    gbg_F1(gbg_X:u where u:subtype(gbg_q0(gbg_c3))):u = gbg_X
    gbg_c3 := class(gbg_c0){gbg_V<override>:gbg_q0(gbg_q0(gbg_a1))}
    gbg_F2(gbg_X:[]tuple(tuple(gbg_c3, gbg_a1), int), gbg_Y:[]tuple(tuple(gbg_c3, gbg_a1), int)):[]tuple(tuple(gbg_c3, gbg_a1), int) = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_p1(t:type) := class{gbg_W:gbg_i0, gbg_V:gbg_p1(t)}
    gbg_a0 := gbg_p0([]gbg_c1)
    gbg_i0 := interface{}
    gbg_q0(t:type) := interface{}
    gbg_a1 := gbg_p1(tuple(gbg_c0, gbg_c0))
    gbg_F0(gbg_X:gbg_q0(gbg_p0(gbg_i0)), gbg_Y:[][int]gbg_i0):[][int]gbg_i0 = gbg_Y
    gbg_p0(t:type) := class<abstract>(gbg_c1, gbg_q0([]t), gbg_i0){gbg_N<override>:int}

# Generated program 19:46
gbg_g46 := module:
    gbg_B2(gbg_X:?gbg_c0, gbg_D:gbg_c0):gbg_c0 = if (gbg_Y := gbg_X?) then gbg_Y else gbg_D
    gbg_i0 := interface{}
    gbg_F2(gbg_X:gbg_q0(gbg_c2), gbg_Y:gbg_c2):gbg_c2 = gbg_X.gbg_N(gbg_Y)
    gbg_q0(t:type) := interface(gbg_i1){gbg_N(gbg_X:gbg_c2):gbg_c2, gbg_V:[int]t}
    gbg_a0 := gbg_q0(gbg_c0)
    gbg_i1 := interface{}
    gbg_B1(gbg_X:gbg_c1):gbg_c1 = { var gbg_Y:gbg_c1 = gbg_X; set gbg_Y = gbg_X; gbg_Y }
    gbg_u0 := union{gbg_A : gbg_c0, gbg_B : int, gbg_N : void}
    gbg_B0(gbg_X:gbg_u0):int =
        case (gbg_X):
            gbg_u0.gbg_A(gbg_Y : gbg_c0) => 1
            gbg_u0.gbg_B(gbg_Z : int) => 2
            gbg_u0.gbg_N() => 0
    gbg_M0(gbg_X:gbg_c0):gbg_u0 = gbg_u0.gbg_A(gbg_X)
    gbg_c2 := class<castable>(gbg_i1){gbg_N:gbg_c2, gbg_W:?[int]gbg_c0 = false, gbg_V:type{_(:[]gbg_c1):gbg_i1}}
    gbg_F1(gbg_X:gbg_c2):gbg_c2 = gbg_X.gbg_N
    gbg_c1 := class(gbg_c2){}
    gbg_c0 := class<unique>(gbg_i0, gbg_i1){gbg_N:gbg_c0}
    gbg_F0(gbg_X:[]gbg_i0, gbg_Y:[]gbg_i0):[]gbg_i0 = if (gbg_Y.Length > 0) then gbg_X else gbg_Y

# Generated program 19:47
gbg_g47 := module:
    gbg_i1 := interface{gbg_M:int, gbg_W:gbg_i2, gbg_V(gbg_X:?int):?int}
    gbg_F0(gbg_X:[][int]gbg_q0(gbg_i0), gbg_Y:[][int]gbg_q0(gbg_i0)):[]any = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_c0 := class{gbg_W:gbg_a0, gbg_N:gbg_a0, gbg_M:gbg_i1}
    gbg_a0 := [int]gbg_q0(gbg_i0)
    gbg_i0 := interface{gbg_V:gbg_i0}
    gbg_q0(t:type) := interface{gbg_V(gbg_X:gbg_i1):gbg_i1}
    gbg_B0(gbg_X:[]type{_(:gbg_c1):gbg_i1}):[]type{_(:gbg_c1):gbg_i1} = { gbg_Y:[]type{_(:gbg_c1):gbg_i1} = gbg_X; gbg_Y }
    gbg_B1(gbg_X:[int]int):[]int = for (gbg_K -> gbg_V : gbg_X) { gbg_V }
    gbg_i2 := interface(gbg_i0){gbg_N:gbg_c1}
    gbg_c1 := class<unique>{gbg_N:[]gbg_i1 = array{}, gbg_V:int}
    gbg_s0 := struct{gbg_X:gbg_c0}

# Generated program 19:48
gbg_g48 := module:
    gbg_c1 := class(gbg_p1([]gbg_c0)){gbg_W<override>(gbg_X:[]gbg_c0):[]gbg_c0 = gbg_X}
    gbg_s0 := struct{gbg_X:gbg_c3}
    gbg_F0(gbg_X:gbg_p0(tuple(gbg_a0, gbg_c0)), gbg_Y:gbg_c1):gbg_c1 = gbg_X.gbg_W(gbg_Y)
    gbg_B1(gbg_X:gbg_c1):gbg_c2 = gbg_c2{gbg_V := gbg_X}
    gbg_O0(gbg_X:gbg_p1(logic)):int = 1
    gbg_O0(gbg_X:gbg_p1(int)):int = 2
    gbg_B0(gbg_X:gbg_p1(logic)):int = gbg_O0(gbg_X)
    gbg_c3 := class<castable>(gbg_c2){gbg_N:gbg_p1(gbg_c0), gbg_M:gbg_c2, gbg_V<override>:gbg_c1}
    gbg_p0(t:type) := class<unique>(gbg_p1(gbg_c1)){}
    gbg_F1(gbg_X:[]gbg_a1, gbg_Y:[]gbg_a1):[]gbg_a1 = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_c0 := class(gbg_p1(gbg_a1)){gbg_M:gbg_p1(gbg_c1)}
    gbg_a0 := gbg_c3
    gbg_c2 := class(gbg_p0(int)){gbg_V:gbg_c1}
    gbg_a1 := gbg_p0(gbg_s0)
    gbg_p1(t:type) := class{gbg_W(gbg_X:t):t = gbg_X}

# Generated program 19:49
gbg_g49 := module:
    gbg_c2 := class(gbg_c1){gbg_V(gbg_X:gbg_c1):gbg_c1 = gbg_X, gbg_N:gbg_c0}
    gbg_q0(t:type) := interface{}
    gbg_c3 := class<castable>(gbg_q0(gbg_c1)){gbg_W:gbg_q0(gbg_c1)}
    gbg_p1(t:type) := class<unique>(gbg_q0([int]gbg_c0)){}
    gbg_F0(gbg_X:[]gbg_q0(gbg_c0), gbg_Y:[]gbg_q0(gbg_c0)):[]any = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_a1 := [int]gbg_p0(gbg_c0)
    gbg_B1(gbg_X:gbg_c3):gbg_c3 = { gbg_Y:gbg_c3 = gbg_X; gbg_Y }
    (gbg_X:gbg_c3).gbg_E3():gbg_c3 = gbg_X
    gbg_B3(gbg_Y:gbg_c3):gbg_c3 = gbg_Y.gbg_E3()
    gbg_u0 := union{gbg_A : tuple(int, logic), gbg_B : ?int, gbg_N : void}
    gbg_B0(gbg_X:gbg_u0):int =
        case (gbg_X):
            gbg_u0.gbg_A(gbg_Y : tuple(int, logic)) => 1
            gbg_u0.gbg_B(gbg_Z : ?int) => 2
            gbg_u0.gbg_N() => 0
    gbg_M0(gbg_X:tuple(int, logic)):gbg_u0 = gbg_u0.gbg_A(gbg_X)
    gbg_B2(gbg_X:[][]gbg_c1, gbg_Y:[][]gbg_c1):[][]gbg_c1 = gbg_X + gbg_Y
    gbg_c0 := class<unique>(gbg_p0(gbg_q0(gbg_a1)), gbg_q0(gbg_c3)){gbg_N:[int]gbg_q0(int) = map{}}
    gbg_p0(t:type) := class<unique>{gbg_W:t}
    gbg_a0 := gbg_c2
    gbg_c1 := class<castable>{}

# Generated program 19:50
gbg_g50 := module:
    gbg_c0 := class<castable>(gbg_p0(gbg_c1)){gbg_N<override>:gbg_p0(gbg_c1), gbg_M:tuple(gbg_a0, tuple(gbg_c1, int))}
    gbg_u2 := union{gbg_A : tuple(int, logic), gbg_B : []int, gbg_N : void}
    gbg_B2(gbg_X:gbg_u2):int =
        case (gbg_X):
            gbg_u2.gbg_A(gbg_Y : tuple(int, logic)) => 1
            gbg_u2.gbg_B(gbg_Z : []int) => 2
            gbg_u2.gbg_N() => 0
    gbg_M2(gbg_X:tuple(int, logic)):gbg_u2 = gbg_u2.gbg_A(gbg_X)
    gbg_a0 := tuple(gbg_c1, int)
    gbg_c1 := class{gbg_V:[int]gbg_c1 = map{}, gbg_M:int = 0, gbg_W(gbg_X:int):int = gbg_X}
    gbg_F0(gbg_X:u where u:subtype([int]gbg_c0)):u = gbg_X
    gbg_p0(t:type) := class<unique>{gbg_N:gbg_p0(t)}
    gbg_F2(gbg_X:gbg_c1, gbg_Y:int):int = gbg_X.gbg_W(gbg_Y)
    gbg_v0(t:type) := union{gbg_Some : t, gbg_None : void}
    gbg_M0(gbg_X:[int][int]gbg_a0):gbg_v0([int][int]gbg_a0) = gbg_v0([int][int]gbg_a0).gbg_Some(gbg_X)
    gbg_B1(gbg_X:[]gbg_c0):[]gbg_p0(gbg_c1) = for (gbg_Y : gbg_X) { gbg_Y.gbg_N }
    gbg_F1(gbg_X:gbg_a0):gbg_a0 = gbg_X

# Generated program 19:52
gbg_g52 := module:
    gbg_i0 := interface{}
    gbg_F1(gbg_X:gbg_c1, gbg_Y:[]gbg_p0(gbg_c0)):[]gbg_p0(gbg_c0) = gbg_Y
    gbg_F0(gbg_X:[]int, gbg_Y:[]int):[]int = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_p0(t:type) := class<unique>(gbg_i1, gbg_i0){gbg_M<override>:int, gbg_W:gbg_p0(t), gbg_V:gbg_p0(t)}
    gbg_p1(t:type) := class(gbg_c2){gbg_N(gbg_X:gbg_p0(gbg_i1)):gbg_p0(gbg_i1) = gbg_X}
    gbg_c1 := class(gbg_c0){gbg_N<override>:gbg_i0, gbg_M<override>:int = 0}
    gbg_i1 := interface(gbg_i0){gbg_M:int, gbg_N:gbg_i0}
    gbg_c0 := class<castable>(gbg_p0([int]int)){gbg_V<override>:gbg_p0([int]int)}
    gbg_B1(gbg_X:[int]int):[]int = for (gbg_K -> gbg_V : gbg_X) { gbg_V }
    (gbg_X:tuple(gbg_i0, int)).gbg_E0():tuple(gbg_i0, int) = gbg_X
    gbg_B0(gbg_Y:tuple(gbg_i0, int)):tuple(gbg_i0, int) = gbg_Y.gbg_E0()
    gbg_F3(gbg_X:gbg_c1):int = gbg_X.gbg_M
    gbg_D2:??tuple(gbg_c2, gbg_i0) = false
    gbg_q0(t:type) := interface{gbg_M(gbg_X:gbg_c2):gbg_c2, gbg_N(gbg_X:gbg_q0(t)):gbg_q0(t), gbg_V(gbg_X:[int]gbg_c0):[int]gbg_c0}
    gbg_s0 := struct{gbg_X:gbg_c2}
    gbg_c2 := class{}

# Generated program 19:53
gbg_g53 := module:
    gbg_F0(gbg_X:gbg_p0(gbg_p0(gbg_c0))):gbg_p0(gbg_p0(gbg_c0)) = gbg_X
    gbg_B3(gbg_X:[]logic, gbg_Y:logic):[]logic = for (gbg_Z : gbg_X, gbg_Z = gbg_Y) { gbg_Z }
    (gbg_X:gbg_i0).gbg_E0():gbg_i0 = gbg_X
    gbg_B0(gbg_Y:gbg_i0):gbg_i0 = gbg_Y.gbg_E0()
    gbg_i1 := interface{gbg_V(gbg_X:[]int):[]int}
    gbg_B4(gbg_X:[int]?[int]gbg_i1):[]?[int]gbg_i1 = for (gbg_K -> gbg_V : gbg_X) { gbg_V }
    gbg_c0 := class<castable>(gbg_i1){gbg_V<override>(gbg_X:[]int):[]int = gbg_X}
    gbg_B2(gbg_X:[][]gbg_p0(gbg_c0), gbg_Y:[][]gbg_p0(gbg_c0)):[][]gbg_p0(gbg_c0) = gbg_X + gbg_Y
    gbg_F1(gbg_X:gbg_c0):gbg_i1 = gbg_X
    gbg_i0 := interface{gbg_V:gbg_p0(?int), gbg_N:gbg_i0}
    gbg_B1(gbg_X:tuple(gbg_p0(int), gbg_p0(gbg_i1)), gbg_Y:tuple(gbg_p0(int), gbg_p0(gbg_i1))):[]tuple(gbg_p0(int), gbg_p0(gbg_i1)) = array{gbg_X, gbg_Y}
    gbg_p0(t:type) := class<abstract>{gbg_V(gbg_X:t):t = gbg_X}

# Generated program 19:54
gbg_g54 := module:
    gbg_F1(gbg_X:tuple(gbg_c0, gbg_c1)):tuple(gbg_c0, gbg_c1) = gbg_X
    gbg_c0 := class{}
    gbg_c1 := class<final>{gbg_N:gbg_p0(gbg_c1)}
    gbg_B3(gbg_X:gbg_c2, gbg_Y:gbg_c2, gbg_C:logic):gbg_c2 = if (gbg_C?) then gbg_X else gbg_Y
    gbg_a1 := gbg_c1
    gbg_v4(t:type) := union{gbg_Some : t, gbg_None : void}
    gbg_M4(gbg_X:[]gbg_c3):gbg_v4([]gbg_c3) = gbg_v4([]gbg_c3).gbg_Some(gbg_X)
    gbg_B1(gbg_X:gbg_p0(gbg_c1)):gbg_c1 = gbg_c1{gbg_N := gbg_X}
    gbg_p0(t:type) := class{gbg_N(gbg_X:int):int = gbg_X, gbg_V(gbg_X:gbg_c1):gbg_c1 = gbg_X}
    gbg_B2(gbg_X:gbg_p0(gbg_c1)):gbg_c1 = gbg_c1{gbg_N := gbg_X}
    gbg_c3 := class{gbg_W(gbg_X:gbg_p0(gbg_c2)):gbg_p0(gbg_c2) = gbg_X, gbg_V:gbg_c3}
    gbg_F2(gbg_X:[int]gbg_c3):any = gbg_X
    gbg_B0(gbg_X:[]gbg_p0(gbg_c0), gbg_Y:gbg_a1):tuple([]gbg_p0(gbg_c0), gbg_a1) = (gbg_X, gbg_Y)
    gbg_c2 := class(gbg_c0){}
    gbg_a0 := gbg_c2
    gbg_F0(gbg_X:[]gbg_c2, gbg_Y:[]gbg_c2):[]any = if (gbg_Y.Length > 0) then gbg_X else gbg_Y

# Generated program 19:56
gbg_g56 := module:
    (gbg_X:gbg_p1(gbg_p1(gbg_c0))).gbg_E4():gbg_p1(gbg_p1(gbg_c0)) = gbg_X
    gbg_B4(gbg_Y:gbg_p1(gbg_p1(gbg_c0))):gbg_p1(gbg_p1(gbg_c0)) = gbg_Y.gbg_E4()
    gbg_i0 := interface(gbg_q0(gbg_c0)){gbg_M:int}
    gbg_F2(gbg_X:[]gbg_q1([int]gbg_c0), gbg_Y:[]gbg_q1([int]gbg_c0)):[]any = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_F1(gbg_X:gbg_c0):gbg_q0([int]gbg_c0) = gbg_X.gbg_W
    gbg_D0:?gbg_q0(tuple(gbg_i0, gbg_i0)) = false
    gbg_q1(t:type) := interface(gbg_q0(t), gbg_i0){}
    gbg_B1(gbg_X:[int]gbg_q0(gbg_p1(int))):[]gbg_q0(gbg_p1(int)) = for (gbg_K -> gbg_V : gbg_X) { gbg_V }
    gbg_B2(gbg_X:[]gbg_q0([int]int)):[]gbg_q0([int]int) = for (gbg_Y : gbg_X) { gbg_Y }
    gbg_q0(t:type) := interface{}
    gbg_B0(gbg_X:[][]gbg_i0):?[][]gbg_i0 = option{gbg_X}
    gbg_p0(t:type) := class(gbg_q0(gbg_q0(t))){gbg_V:type{_(:gbg_p0(t)):tuple(gbg_i0, t)}, gbg_W:gbg_q0(t)}
    gbg_p1(t:type) := class<unique>{gbg_W:?tuple(t, t) = false}
    gbg_B3(gbg_X:[]gbg_c0, gbg_Y:gbg_c0):[]gbg_c0 = gbg_X + array{gbg_Y}
    gbg_c0 := class(gbg_p0([int]gbg_c0), gbg_q0(gbg_p0(int))){}

# Generated program 19:59
gbg_g59 := module:
    gbg_B1(gbg_X:gbg_c3, gbg_Y:gbg_c3, gbg_C:logic):gbg_c3 = if (gbg_C?) then gbg_X else gbg_Y
    gbg_B3(gbg_X:[]gbg_a0, gbg_D:gbg_a0):gbg_a0 = { if (gbg_V := gbg_X[0]) then gbg_V else gbg_D }
    gbg_a0 := [int]gbg_c3
    gbg_B0(gbg_X:tuple(?gbg_a1, gbg_c2)):gbg_c2 = gbg_c2{gbg_V := gbg_X}
    gbg_i0 := interface{gbg_V(gbg_X:tuple(gbg_c2, gbg_c3)):tuple(gbg_c2, gbg_c3)}
    gbg_a1 := gbg_c3
    gbg_B2(gbg_X:[]int, gbg_Y:int):[]int = gbg_X + array{gbg_Y}
    gbg_c0 := class(gbg_i0){gbg_W:int = 0, gbg_M(gbg_X:gbg_i0):gbg_i0 = gbg_X, gbg_V<override>(gbg_X:tuple(gbg_c2, gbg_c3)):tuple(gbg_c2, gbg_c3) = gbg_X}
    gbg_c1 := class{gbg_V(gbg_X:gbg_c3):gbg_c3 = gbg_X, gbg_N(gbg_X:gbg_c2):gbg_c2 = gbg_X}
    gbg_F1(gbg_X:gbg_c0):int = gbg_X.gbg_W
    gbg_F0(gbg_X:tuple(tuple(gbg_c0, gbg_c3), ?gbg_a1), gbg_Y:gbg_c0):any = gbg_Y
    gbg_c3 := class(gbg_i0){gbg_V<override>(gbg_X:tuple(gbg_c2, gbg_c3)):tuple(gbg_c2, gbg_c3) = gbg_X, gbg_W:int = 0}
    gbg_c2 := class{gbg_V:tuple(?gbg_a1, gbg_c2)}
    gbg_B4(gbg_X:[int]gbg_c0, gbg_Y:gbg_c3):tuple([int]gbg_c0, gbg_c3) = (gbg_X, gbg_Y)

# Generated program 19:62
gbg_g62 := module:
    gbg_F0(gbg_X:int):any = gbg_X
    gbg_D1:?tuple(tuple(int, gbg_c0), [int]gbg_a0) = false
    (gbg_X:[]gbg_p0(gbg_c0)).gbg_E1():[]gbg_p0(gbg_c0) = gbg_X
    gbg_B1(gbg_Y:[]gbg_p0(gbg_c0)):[]gbg_p0(gbg_c0) = gbg_Y.gbg_E1()
    gbg_p0(t:type) := class<unique>{gbg_M(gbg_X:gbg_c0):gbg_c0 = gbg_X, gbg_N:t}
    gbg_c0 := class<abstract>(gbg_p0(gbg_p1(gbg_c0))){gbg_V(gbg_X:?int):?int = gbg_X}
    gbg_B0(gbg_X:?gbg_p0(gbg_p1(int)), gbg_D:gbg_p0(gbg_p1(int))):gbg_p0(gbg_p1(int)) = if (gbg_Y := gbg_X?) then gbg_Y else gbg_D
    gbg_p1(t:type) := class<abstract>{gbg_N(gbg_X:t):t = gbg_X, gbg_M(gbg_X:gbg_p1(t)):gbg_p1(t) = gbg_X, gbg_V(gbg_X:?t):?t = gbg_X}
    gbg_a0 := ?gbg_p0(gbg_c0)
    gbg_a1 := gbg_c0
    gbg_B2(gbg_X:[int]gbg_p1(gbg_c0), gbg_Y:gbg_c0):tuple([int]gbg_p1(gbg_c0), gbg_c0) = (gbg_X, gbg_Y)

# Generated program 19:63
gbg_g63 := module:
    gbg_s0 := struct{gbg_X:?int}
    gbg_B3(gbg_X:tuple(int, gbg_i0)):int = gbg_X(0)
    gbg_D0:?gbg_i2 = false
    gbg_B0(gbg_X:[int]gbg_c0):[]gbg_c0 = for (gbg_K -> gbg_V : gbg_X) { gbg_V }
    gbg_B2(gbg_X:?tuple([]gbg_c0, ?gbg_c0), gbg_D:tuple([]gbg_c0, ?gbg_c0)):tuple([]gbg_c0, ?gbg_c0) = gbg_X? or gbg_D
    gbg_a0 := [int]int
    gbg_i0 := interface{gbg_V:[]gbg_i1, gbg_W:gbg_i1}
    gbg_F1(gbg_X:gbg_s0, gbg_Y:gbg_c0):gbg_c0 = gbg_Y
    gbg_a1 := gbg_i1
    gbg_i2 := interface{gbg_W:gbg_i1, gbg_N:gbg_c0, gbg_M:type{_(:gbg_c0):gbg_i1}}
    gbg_i1 := interface(gbg_i0){}
    gbg_B1(gbg_X:?int, gbg_D:int):int = gbg_X? or gbg_D
    gbg_F2(gbg_X:[]int, gbg_Y:[]int):[]int = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_D3:?gbg_a0 = false
    gbg_c0 := class{}

# Generated program 19:64
gbg_g64 := module:
    gbg_c1 := class<final>{gbg_V:gbg_c2, gbg_N(gbg_X:gbg_i1):gbg_i1 = gbg_X, gbg_W:gbg_c2}
    gbg_F1(gbg_X:gbg_c0):gbg_p1(gbg_i0) = gbg_X
    gbg_F0(gbg_X:[int]gbg_c0, gbg_Y:gbg_i0):gbg_i0 = gbg_Y
    gbg_c2 := class<castable>(gbg_i2){gbg_V(gbg_X:gbg_c0):gbg_c0 = gbg_X, gbg_M<override>:gbg_s0}
    gbg_p1(t:type) := class<abstract>(gbg_i1){gbg_N<override>:int = 0}
    gbg_B1(gbg_X:gbg_c1):gbg_c2 = { gbg_L := gbg_X.gbg_W; gbg_L }
    gbg_p0(t:type) := class<abstract>{gbg_W(gbg_X:gbg_p0(t)):gbg_p0(t) = gbg_X, gbg_V:gbg_c2}
    gbg_i1 := interface(gbg_i2){}
    gbg_c0 := class<castable>(gbg_p1(gbg_i0)){gbg_M<override>:gbg_s0, gbg_N<override>:int}
    gbg_i0 := interface(gbg_i1){gbg_V:gbg_p1(gbg_c2)}
    gbg_F3(gbg_X:gbg_c1):gbg_c2 = gbg_X.gbg_V
    gbg_O3(gbg_X:gbg_p0(gbg_c0)):int = 1
    gbg_O3(gbg_X:int):int = 2
    gbg_B3(gbg_X:gbg_p0(gbg_c0), gbg_Y:int):int = gbg_O3(gbg_X) + gbg_O3(gbg_Y)
    gbg_i2 := interface{gbg_W:gbg_i0, gbg_N:int = 0, gbg_M:gbg_s0}
    gbg_B0(gbg_X:?gbg_p1(tuple(gbg_i0, gbg_i0)), gbg_D:gbg_p1(tuple(gbg_i0, gbg_i0))):gbg_p1(tuple(gbg_i0, gbg_i0)) = if (gbg_Y := gbg_X?) then gbg_Y else gbg_D
    gbg_B2(gbg_X:gbg_c0):?gbg_c2 = { if (gbg_Y := gbg_c2[gbg_X]) then option{gbg_Y} else false }
    gbg_s0 := struct{gbg_X:gbg_c1}
    gbg_F2(gbg_X:gbg_c1, gbg_Y:gbg_p1(?int)):gbg_p1(?int) = gbg_Y

# Generated program 19:65
gbg_g65 := module:
    gbg_a0 := gbg_s0
    gbg_s0 := struct{gbg_X:gbg_c0}
    gbg_a1 := int
    gbg_F1(gbg_X:int):int = gbg_X
    gbg_F0(gbg_X:[]int):any = gbg_X
    gbg_B0(gbg_X:int, gbg_Y:int, gbg_C:logic):int = if (gbg_C?) then gbg_X else gbg_Y
    gbg_B1(gbg_X:[]gbg_s0, gbg_Y:[]gbg_s0):[]gbg_s0 = gbg_X + gbg_Y
    gbg_F3(gbg_X:[]gbg_s0, gbg_Y:[]gbg_s0):[]gbg_s0 = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_c0 := class(gbg_q0(gbg_c0)){gbg_M(gbg_X:gbg_a0):gbg_a0 = gbg_X, gbg_V:gbg_c0, gbg_W(gbg_X:gbg_q0(int)):gbg_q0(int) = gbg_X}
    gbg_q0(t:type) := interface{}
    gbg_F2(gbg_X:u where u:subtype([]gbg_a1)):u = gbg_X

# Generated program 19:69
gbg_g69 := module:
    gbg_i0 := interface{gbg_V:gbg_a0, gbg_M:gbg_s0, gbg_W:[int]gbg_c0 = map{}}
    gbg_a1 := gbg_c0
    gbg_B1(gbg_X:[]int, gbg_Y:int):[]int = gbg_X + array{gbg_Y}
    gbg_B4(gbg_X:gbg_i0):gbg_a0 = { gbg_L := gbg_X.gbg_V; gbg_L }
    gbg_B2(gbg_X:gbg_c0):gbg_c0 = { var gbg_Y:gbg_c0 = gbg_X; set gbg_Y = gbg_X; gbg_Y }
    gbg_B3(gbg_X:gbg_i0):gbg_a0 = { gbg_L := gbg_X.gbg_V; gbg_L }
    gbg_c0 := class{}
    gbg_s0 := struct{gbg_X:int}
    gbg_F0(gbg_X:gbg_a1):any = gbg_X
    gbg_a0 := tuple([int]gbg_c0, tuple(gbg_s0, int))
    gbg_B0(gbg_X:?gbg_a0, gbg_D:gbg_a0):gbg_a0 = gbg_X? or gbg_D

# Generated program 19:71
gbg_g71 := module:
    gbg_i0 := interface{gbg_W:gbg_c0, gbg_V:gbg_c2}
    gbg_a0 := gbg_c1
    gbg_c2 := class(gbg_i0){}
    gbg_B2(gbg_X:gbg_c2, gbg_Y:gbg_c2):tuple(gbg_c2, gbg_c2) = (gbg_X, gbg_Y)
    gbg_F0(gbg_X:[]gbg_a0, gbg_Y:[]gbg_a0):[]gbg_a0 = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_B1(gbg_X:[]?gbg_c2):?[]?gbg_c2 = option{gbg_X}
    gbg_B0(gbg_X:[]gbg_c2, gbg_D:gbg_c2):gbg_c2 = { if (gbg_V := gbg_X[0]) then gbg_V else gbg_D }
    gbg_c1 := class<castable>(gbg_i0){}
    gbg_c0 := class<abstract>(gbg_c1){gbg_V<override>:gbg_c2, gbg_M:tuple(gbg_i0, gbg_i1), gbg_W<override>:gbg_c0}
    gbg_B3(gbg_X:int):int = { var gbg_Y:int = gbg_X; set gbg_Y = gbg_X; gbg_Y }
    gbg_i1 := interface{gbg_W:gbg_c0}

# Generated program 19:72
gbg_g72 := module:
    gbg_c2 := class{gbg_W:gbg_c0}
    gbg_F0(gbg_X:gbg_c2):gbg_c0 = gbg_X.gbg_W
    gbg_i1 := interface{gbg_N:[]gbg_q0(gbg_c0), gbg_M(gbg_X:gbg_i0):gbg_i0}
    gbg_B2(gbg_X:gbg_i0):[]gbg_q0(gbg_c0) = { gbg_L := gbg_X.gbg_N; gbg_L }
    gbg_F1(gbg_X:gbg_c0, gbg_Y:gbg_c2):any = gbg_Y
    gbg_B0(gbg_X:[]tuple(gbg_c2, ?gbg_c0)):[]tuple(gbg_c2, ?gbg_c0) = for (gbg_Y : gbg_X) { gbg_Y }
    gbg_i0 := interface(gbg_i1){gbg_W:gbg_i1}
    gbg_v1(t:type) := union{gbg_Some : t, gbg_None : void}
    gbg_M1(gbg_X:?gbg_c1):gbg_v1(?gbg_c1) = gbg_v1(?gbg_c1).gbg_Some(gbg_X)
    gbg_q0(t:type) := interface{}
    gbg_c1 := class<castable>{gbg_V(gbg_X:gbg_i1):gbg_i1 = gbg_X, gbg_M:gbg_c0}
    gbg_F2(gbg_X:u where u:subtype(gbg_c0)):any = gbg_X
    gbg_B3(gbg_X:[]gbg_i0, gbg_Y:gbg_i0):[]gbg_i0 = gbg_X + array{gbg_Y}
    gbg_c0 := class<abstract>(gbg_c2, gbg_i1){gbg_W<override>:gbg_c0}

# Generated program 19:73
gbg_g73 := module:
    gbg_c0 := class<abstract>{}
    gbg_F1(gbg_X:gbg_q0(gbg_i0)):gbg_q0(gbg_i0) = gbg_X
    gbg_B1(gbg_X:gbg_c0, gbg_Y:gbg_c0):[]gbg_c0 = array{gbg_X, gbg_Y}
    (gbg_X:[]gbg_c0).gbg_E2():[]gbg_c0 = gbg_X
    gbg_B2(gbg_Y:[]gbg_c0):[]gbg_c0 = gbg_Y.gbg_E2()
    gbg_a0 := gbg_q0([]gbg_c0)
    gbg_i2 := interface(gbg_i1, gbg_q0(?int)){gbg_V:?gbg_a1}
    gbg_F0(gbg_X:gbg_i2):?gbg_a1 = gbg_X.gbg_V
    gbg_F3(gbg_X:[]gbg_c0, gbg_Y:[]gbg_c0):[]any = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_i1 := interface{gbg_N:int, gbg_W(gbg_X:int):int, gbg_M:gbg_i2}
    gbg_F2(gbg_X:[]gbg_a1, gbg_Y:[]gbg_a1):[]any = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_i0 := interface(gbg_q0([int]gbg_a0)){}
    gbg_B0(gbg_X:[]gbg_i2):[]gbg_q0(?int) = for (gbg_Y : gbg_X) { gbg_Y }
    gbg_a1 := gbg_q0(gbg_c0)
    gbg_q0(t:type) := interface{}

# Generated program 19:74
gbg_g74 := module:
    gbg_s0 := struct{gbg_X:?int}
    gbg_F0(gbg_X:[]gbg_p1(gbg_a1), gbg_Y:[]gbg_p1(gbg_a1)):[]gbg_p1(gbg_a1) = if (gbg_Y.Length > 0) then gbg_X else gbg_Y
    gbg_c1 := class{}
    gbg_i0 := interface{gbg_W:int}
    gbg_p1(t:type) := class<abstract>{gbg_W(gbg_X:gbg_s0):gbg_s0, gbg_M:type{_(:int):int}}
    gbg_i2 := interface{gbg_V(gbg_X:gbg_a1):gbg_a1, gbg_M(gbg_X:gbg_c1):gbg_c1, gbg_N:gbg_i1}
    gbg_a0 := gbg_c1
    gbg_i1 := interface(gbg_i2, gbg_i0){}
    gbg_a1 := gbg_i0
    gbg_p0(t:type) := class(gbg_c1, gbg_i2){gbg_V<override>(gbg_X:gbg_a1):gbg_a1 = gbg_X, gbg_M<override>(gbg_X:gbg_c1):gbg_c1 = gbg_X}
    gbg_B1(gbg_X:?gbg_c1, gbg_D:gbg_c1):gbg_c1 = gbg_X? or gbg_D
    gbg_c0 := class<unique>(gbg_p0([]gbg_c1), gbg_i0){gbg_V<override>(gbg_X:gbg_a1):gbg_a1 = gbg_X}
    gbg_B0(gbg_X:tuple(gbg_s0, int)):gbg_s0 = gbg_X(0)

# Generated program 19:75
gbg_g75 := module:
    gbg_q0(t:type) := interface(gbg_i0){gbg_M:[int]gbg_i2 = map{}, gbg_V:gbg_a0}
    gbg_i2 := interface{gbg_V(gbg_X:gbg_a0):gbg_a0, gbg_M:gbg_a0}
    gbg_B0(gbg_X:[]gbg_c0, gbg_Y:[]gbg_c0):[]gbg_c0 = gbg_X + gbg_Y
    gbg_a0 := int
    gbg_F2(gbg_X:[int]int, gbg_Y:gbg_i1):any = gbg_Y
    gbg_i1 := interface{gbg_W:gbg_q1(int), gbg_M:int, gbg_N:[int]gbg_a1}
    gbg_q1(t:type) := interface(gbg_i0){gbg_W:gbg_c0}
    gbg_c0 := class<unique>(gbg_i0){gbg_W:?gbg_a0 = false, gbg_N<override>:gbg_i1}
    gbg_B1(gbg_X:gbg_i1):gbg_c0 = gbg_c0{gbg_N := gbg_X}
    gbg_D1:?gbg_q0(gbg_i1) = false
    gbg_i0 := interface{gbg_N:gbg_i1}
    gbg_F3(gbg_X:gbg_a1, gbg_Y:gbg_q1(gbg_i0)):gbg_q1(gbg_i0) = gbg_Y
    gbg_a1 := gbg_c0
    gbg_w2 := union{gbg_A : gbg_c0, gbg_B : int}
    gbg_M2(gbg_X:gbg_c0, gbg_Y:int, gbg_C:logic):gbg_w2 = if (gbg_C?) then gbg_w2.gbg_A(gbg_X) else gbg_w2.gbg_B(gbg_Y)
    gbg_D0:?gbg_q0(gbg_c0) = false
    gbg_B3(gbg_X:[]gbg_c0, gbg_Y:gbg_c0):[]gbg_c0 = for (gbg_Z : gbg_X, gbg_Z = gbg_Y) { gbg_Z }
    gbg_s0 := struct{gbg_X:gbg_c0}

# Generated program 19:76
gbg_g76 := module:
    gbg_D0:?int = false
    gbg_a1 := int
    gbg_c1 := class<castable>(gbg_p0(gbg_i1)){gbg_N:[]?gbg_c1 = array{}, gbg_M:int = 0}
    gbg_u0 := union{gbg_A : int, gbg_B : []int, gbg_N : void}
    gbg_B0(gbg_X:gbg_u0):int =
        case (gbg_X):
            gbg_u0.gbg_A(gbg_Y : int) => 1
            gbg_u0.gbg_B(gbg_Z : []int) => 2
            gbg_u0.gbg_N() => 0
    gbg_M0(gbg_X:int):gbg_u0 = gbg_u0.gbg_A(gbg_X)
    gbg_a0 := gbg_c1
    gbg_c0 := class(gbg_p0([int]gbg_c0)){gbg_N:gbg_a1}
    gbg_w1 := union{gbg_A : int, gbg_B : gbg_p0(gbg_q1(int))}
    gbg_M1(gbg_X:int, gbg_Y:gbg_p0(gbg_q1(int)), gbg_C:logic):gbg_w1 = if (gbg_C?) then gbg_w1.gbg_A(gbg_X) else gbg_w1.gbg_B(gbg_Y)
    gbg_O3(gbg_X:gbg_p0(gbg_c1)):int = 1
    gbg_O3(gbg_X:int):int = 2
    gbg_B3(gbg_X:gbg_p0(gbg_c1), gbg_Y:int):int = gbg_O3(gbg_X) + gbg_O3(gbg_Y)
    gbg_p1(t:type) := class<abstract>(gbg_p0(gbg_p1(t))){gbg_N:gbg_q0(gbg_p1(t)), gbg_M:int = 0}
    gbg_i0 := interface{gbg_V:[int]gbg_a1}
    gbg_q0(t:type) := interface{gbg_M:gbg_p0(gbg_c0), gbg_V(gbg_X:gbg_q0(t)):gbg_q0(t)}
    gbg_p0(t:type) := class<abstract>(gbg_i0){}
    gbg_i1 := interface(gbg_q0(gbg_q0(int))){}
    gbg_q1(t:type) := interface{}
    gbg_B2(gbg_X:[int]gbg_q0([]int), gbg_K:int):?gbg_q0([]int) = { if (gbg_V := gbg_X[gbg_K]) then option{gbg_V} else false }
