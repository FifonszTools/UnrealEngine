# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Programs of a random generator, valid on both sides: declarations that name each other, with functions whose bodies construct the classes, index arrays and maps, unwrap options with a default, filter by equality, call extension methods and methods of the elements, and join two values.

# Generated program 18:2
gbf_g2 := module:
    gbf_c0 := class<final>(gbf_i0){gbf_V:[]?gbf_c0 = array{}, gbf_W<override>:[]tuple(gbf_c0, gbf_i0) = array{}}
    gbf_c2 := class<abstract>(gbf_p0(gbf_c1)){gbf_N:gbf_i1, gbf_V<override>:int}
    gbf_B3(gbf_X:[int]gbf_c2):[]gbf_c2 = for (gbf_K -> gbf_V : gbf_X) { gbf_V }
    gbf_F1(gbf_X:gbf_c1, gbf_Y:?gbf_c1):?gbf_c1 = gbf_Y
    gbf_F2(gbf_X:gbf_c1):int = gbf_X.gbf_V
    gbf_c1 := class<final>(gbf_p0(gbf_c0)){gbf_M<override>(gbf_X:[]gbf_c0):[]gbf_c0 = gbf_X, gbf_V<override>:int = 0, gbf_W<override>(gbf_X:int):int = gbf_X}
    gbf_s0 := struct{gbf_X:[]int}
    gbf_i0 := interface{gbf_W:[]tuple(gbf_c0, gbf_i0), gbf_M:gbf_c1, gbf_N:tuple(?gbf_c0, tuple(gbf_c0, gbf_i1))}
    gbf_p0(t:type) := class<abstract>{gbf_W(gbf_X:int):int = gbf_X, gbf_V:int, gbf_M(gbf_X:[]t):[]t = gbf_X}
    gbf_i1 := interface(gbf_i0){}
    gbf_B0(gbf_X:gbf_c0):[]?gbf_c0 = { gbf_L := gbf_X.gbf_V; gbf_L }
    gbf_F0(gbf_X:gbf_i1):gbf_i0 = gbf_X
    gbf_B2():gbf_c1 = gbf_c1{}
    gbf_B1(gbf_X:tuple(gbf_c2, gbf_c1)):gbf_c2 = gbf_X(0)

# Generated program 18:5
gbf_g5 := module:
    gbf_c0 := class<abstract>(gbf_i1){gbf_W(gbf_X:gbf_c3):gbf_c3 = gbf_X}
    gbf_a0 := [int]gbf_p1(gbf_c3)
    gbf_B4(gbf_X:gbf_a0):gbf_c1 = gbf_c1{gbf_V := gbf_X}
    gbf_c2 := class{gbf_W(gbf_X:gbf_i1):gbf_i1 = gbf_X, gbf_V:gbf_a0}
    gbf_p0(t:type) := class<abstract>(gbf_c2){gbf_M(gbf_X:gbf_s0):gbf_s0 = gbf_X}
    gbf_F0(gbf_X:[]gbf_c0, gbf_Y:[]gbf_c0):[]any = if (gbf_Y.Length > 0) then gbf_X else gbf_Y
    gbf_i0 := interface(gbf_i1){gbf_N(gbf_X:gbf_i1):gbf_i1, gbf_V:gbf_p0(gbf_p1(gbf_c1)), gbf_W:gbf_c1}
    gbf_i1 := interface{}
    gbf_O0(gbf_X:gbf_p0(gbf_c0)):int = 1
    gbf_O0(gbf_X:int):int = 2
    gbf_B0(gbf_X:gbf_p0(gbf_c0), gbf_Y:int):int = gbf_O0(gbf_X) + gbf_O0(gbf_Y)
    gbf_c3 := class<final>{gbf_N(gbf_X:gbf_c0):gbf_c0 = gbf_X, gbf_W:gbf_s0}
    gbf_s0 := struct{gbf_X:gbf_c1}
    gbf_B3(gbf_X:[int]gbf_a0):[]gbf_a0 = for (gbf_K -> gbf_V : gbf_X) { gbf_V }
    gbf_B1(gbf_X:[]gbf_p0(gbf_i1)):[]gbf_a0 = for (gbf_Y : gbf_X) { gbf_Y.gbf_V }
    gbf_p1(t:type) := class<unique>(gbf_c2){gbf_M:gbf_c0, gbf_N(gbf_X:gbf_c2):gbf_c2 = gbf_X}
    gbf_F1(gbf_X:[]gbf_c0, gbf_Y:[]gbf_c0):[]gbf_c0 = if (gbf_Y.Length > 0) then gbf_X else gbf_Y
    gbf_B2(gbf_X:gbf_a0):gbf_c2 = gbf_c2{gbf_V := gbf_X}
    gbf_c1 := class<final>(gbf_c2){gbf_W<override>(gbf_X:gbf_i1):gbf_i1 = gbf_X}

# Generated program 18:7
gbf_g7 := module:
    gbf_F1(gbf_X:int):int = gbf_X
    gbf_B2(gbf_X:[int]int, gbf_K:int):?int = { if (gbf_V := gbf_X[gbf_K]) then option{gbf_V} else false }
    gbf_B3(gbf_X:tuple(gbf_a0, int)):tuple(gbf_a0, int) = { var gbf_Y:tuple(gbf_a0, int) = gbf_X; set gbf_Y = gbf_X; gbf_Y }
    gbf_i0 := interface(gbf_i1){gbf_N:gbf_s0, gbf_M:gbf_a0, gbf_W:gbf_c0}
    gbf_B0(gbf_X:[][int]int):[][int]int = { var gbf_Y:[][int]int = gbf_X; set gbf_Y = gbf_X; gbf_Y }
    gbf_F0(gbf_X:gbf_i1, gbf_Y:?gbf_i2):?gbf_i2 = gbf_X.gbf_V(gbf_Y)
    gbf_c0 := class<castable>{}
    gbf_i2 := interface(gbf_i1){gbf_M:gbf_c0, gbf_N:gbf_a0}
    gbf_i1 := interface{gbf_V(gbf_X:?gbf_i2):?gbf_i2}
    gbf_s0 := struct{gbf_X:[]int}
    gbf_B1(gbf_X:gbf_c0):gbf_c0 = { var gbf_Y:gbf_c0 = gbf_X; set gbf_Y = gbf_X; gbf_Y }
    gbf_a0 := gbf_s0

# Generated program 18:8
gbf_g8 := module:
    gbf_B1(gbf_X:[][int][int]gbf_c0, gbf_Y:[int][int]gbf_c0):[][int][int]gbf_c0 = gbf_X + array{gbf_Y}
    gbf_D0:?gbf_q0(gbf_s0) = false
    gbf_B0(gbf_X:?type{_(:gbf_s0):gbf_s0}, gbf_D:type{_(:gbf_s0):gbf_s0}):type{_(:gbf_s0):gbf_s0} = gbf_X? or gbf_D
    gbf_s0 := struct{gbf_X:?int}
    gbf_q1(t:type) := interface{gbf_M(gbf_X:?int):?int}
    gbf_F2(gbf_X:gbf_q0([]gbf_c0)):gbf_q0([]gbf_c0) = gbf_X
    gbf_F1(gbf_X:[]gbf_q0(gbf_c0), gbf_Y:[]gbf_q0(gbf_c0)):[]any = if (gbf_Y.Length > 0) then gbf_X else gbf_Y
    gbf_c0 := class<abstract>{gbf_N(gbf_X:tuple(gbf_c0, gbf_c0)):tuple(gbf_c0, gbf_c0) = gbf_X, gbf_W(gbf_X:gbf_c0):gbf_c0, gbf_M(gbf_X:[]int):[]int = gbf_X}
    gbf_q0(t:type) := interface{gbf_N:t, gbf_W:t}
    gbf_F3(gbf_X:gbf_s0):gbf_s0 = gbf_X

# Generated program 18:10
gbf_g10 := module:
    gbf_q0(t:type) := interface{}
    gbf_F0(gbf_X:gbf_s0):any = gbf_X
    gbf_s0 := struct{gbf_X:int}
    gbf_v2(t:type) := union{gbf_Some : t, gbf_None : void}
    gbf_B2(gbf_X:gbf_v2(int)):?int =
        case (gbf_X):
            gbf_v2(int).gbf_Some(gbf_Y : int) => option{gbf_Y}
            gbf_v2(int).gbf_None() => false
    gbf_M2(gbf_X:int):gbf_v2(int) = gbf_v2(int).gbf_Some(gbf_X)
    gbf_a1 := gbf_i0
    gbf_F2(gbf_X:gbf_i0):gbf_i0 = gbf_X
    gbf_p0(t:type) := class<unique>{}
    gbf_c0 := class<final>(gbf_p0(tuple(gbf_s0, gbf_a1)), gbf_q0(gbf_i0)){gbf_V:gbf_c0}
    gbf_F1(gbf_X:gbf_a1):any = gbf_X
    gbf_i0 := interface(gbf_q0(gbf_q0(gbf_i0))){gbf_W:gbf_c0, gbf_N:?int, gbf_M:gbf_q0(gbf_a0)}
    gbf_B1(gbf_X:[int]tuple(gbf_i0, gbf_c0)):[]tuple(gbf_i0, gbf_c0) = for (gbf_K -> gbf_V : gbf_X) { gbf_V }
    gbf_B0(gbf_X:gbf_c0):gbf_c0 = gbf_c0{gbf_V := gbf_X}
    gbf_a0 := int

# Generated program 18:11
gbf_g11 := module:
    gbf_B0(gbf_X:?gbf_p1(tuple(gbf_c0, int)), gbf_D:gbf_p1(tuple(gbf_c0, int))):gbf_p1(tuple(gbf_c0, int)) = if (gbf_Y := gbf_X?) then gbf_Y else gbf_D
    gbf_q0(t:type) := interface{gbf_M(gbf_X:int):int}
    gbf_c0 := class<unique>{}
    gbf_p0(t:type) := class(gbf_p1(gbf_p1(gbf_c0))){gbf_M<override>(gbf_X:int):int = gbf_X}
    gbf_B2():gbf_c0 = gbf_c0{}
    gbf_F0(gbf_X:[]gbf_p0(int), gbf_Y:[]gbf_p0(int)):[]gbf_p0(int) = if (gbf_Y.Length > 0) then gbf_X else gbf_Y
    gbf_p1(t:type) := class(gbf_c0, gbf_q0(t)){gbf_N:[int]int = map{}, gbf_V(gbf_X:type{_(:gbf_c0):gbf_c0}):type{_(:gbf_c0):gbf_c0} = gbf_X, gbf_M<override>(gbf_X:int):int = gbf_X}
    gbf_B1(gbf_X:int, gbf_Y:int):[]int = array{gbf_X, gbf_Y}

# Generated program 18:12
gbf_g12 := module:
    gbf_D2:?type{_(:?int):gbf_c0} = false
    gbf_p0(t:type) := class(gbf_i1){gbf_V:gbf_c1, gbf_N(gbf_X:?gbf_c1):?gbf_c1 = gbf_X}
    gbf_c0 := class{}
    gbf_a0 := gbf_i0
    gbf_F0(gbf_X:int):any = gbf_X
    gbf_i0 := interface(gbf_i1){}
    gbf_F3(gbf_X:?int):?int = gbf_X
    gbf_i1 := interface{}
    gbf_F1(gbf_X:[]int, gbf_Y:[]int):[]int = if (gbf_Y.Length > 0) then gbf_X else gbf_Y
    gbf_B1():gbf_c0 = gbf_c0{}
    (gbf_X:gbf_c0).gbf_E0():gbf_c0 = gbf_X
    gbf_B0(gbf_Y:gbf_c0):gbf_c0 = gbf_Y.gbf_E0()
    gbf_c1 := class{gbf_N:gbf_a0, gbf_M:[]gbf_c0 = array{}}

# Generated program 18:14
gbf_g14 := module:
    gbf_i1 := interface{gbf_N:tuple(gbf_c0, gbf_c2), gbf_V:gbf_c2, gbf_W:gbf_i1}
    gbf_D0:?int = false
    gbf_v1(t:type) := union{gbf_Some : t, gbf_None : void}
    gbf_B1(gbf_X:gbf_v1(logic)):?logic =
        case (gbf_X):
            gbf_v1(logic).gbf_Some(gbf_Y : logic) => option{gbf_Y}
            gbf_v1(logic).gbf_None() => false
    gbf_M1(gbf_X:logic):gbf_v1(logic) = gbf_v1(logic).gbf_Some(gbf_X)
    gbf_B4(gbf_X:gbf_c0, gbf_Y:gbf_p0(gbf_c2), gbf_C:logic):gbf_p0(gbf_c2) = if (gbf_C?) then gbf_X else gbf_Y
    gbf_i0 := interface{gbf_V(gbf_X:gbf_q0(gbf_c2)):gbf_q0(gbf_c2)}
    gbf_a0 := gbf_i0
    gbf_B0(gbf_X:gbf_c0):tuple(gbf_c0, gbf_c2) = { gbf_L := gbf_X.gbf_N; gbf_L }
    gbf_c1 := class{gbf_V:gbf_c0, gbf_M:type{_(:gbf_c0):gbf_c2}, gbf_W:gbf_c2}
    gbf_p0(t:type) := class<abstract>(gbf_q0([int]t)){gbf_M:gbf_c1}
    gbf_c0 := class<abstract>(gbf_p0(gbf_c2)){gbf_M<override>:gbf_c1, gbf_W<override>:gbf_i1, gbf_N<override>:tuple(gbf_c0, gbf_c2)}
    gbf_B2(gbf_X:[]gbf_q0(gbf_c0)):[]gbf_c2 = for (gbf_Y : gbf_X) { gbf_Y.gbf_V }
    gbf_c2 := class(gbf_i1){gbf_M(gbf_X:[int]gbf_c1):[int]gbf_c1 = gbf_X, gbf_N<override>:tuple(gbf_c0, gbf_c2)}
    gbf_B3(gbf_X:gbf_a0, gbf_Y:gbf_a0, gbf_C:logic):gbf_a0 = if (gbf_C?) then gbf_X else gbf_Y
    gbf_q0(t:type) := interface(gbf_i1){}

# Generated program 18:15
gbf_g15 := module:
    gbf_O1(gbf_X:gbf_p1(gbf_c1)):int = 1
    gbf_O1(gbf_X:int):int = 2
    gbf_B1(gbf_X:gbf_p1(gbf_c1), gbf_Y:int):int = gbf_O1(gbf_X) + gbf_O1(gbf_Y)
    gbf_s0 := struct{gbf_X:gbf_c3}
    gbf_c3 := class{gbf_V:gbf_c3}
    gbf_c1 := class<abstract>(gbf_c3){gbf_N(gbf_X:gbf_c2):gbf_c2 = gbf_X, gbf_M:gbf_i1, gbf_V<override>:gbf_c3}
    gbf_p0(t:type) := class(gbf_q1(gbf_c0)){}
    gbf_p1(t:type) := class<abstract>(gbf_c3){}
    gbf_u2 := union{gbf_A : []int, gbf_B : []int, gbf_N : void}
    gbf_B2(gbf_X:gbf_u2):int =
        case (gbf_X):
            gbf_u2.gbf_A(gbf_Y : []int) => 1
            gbf_u2.gbf_B(gbf_Z : []int) => 2
            gbf_u2.gbf_N() => 0
    gbf_M2(gbf_X:[]int):gbf_u2 = gbf_u2.gbf_A(gbf_X)
    gbf_a1 := int
    gbf_i0 := interface{gbf_M:gbf_c2, gbf_W:gbf_a1, gbf_V:int = 0}
    gbf_B0(gbf_X:[]gbf_s0, gbf_Y:[]gbf_s0):[][]gbf_s0 = array{gbf_X, gbf_Y}
    gbf_F1(gbf_X:gbf_a0, gbf_Y:?gbf_s0):?gbf_s0 = gbf_Y
    gbf_D2:?gbf_s0 = false
    gbf_i1 := interface{gbf_N:gbf_c2, gbf_W:int, gbf_V(gbf_X:int):int}
    gbf_c0 := class(gbf_p0(gbf_c3), gbf_q0(gbf_p1(int)), gbf_q1(int)){gbf_N<override>:gbf_i0, gbf_W:[int][int]gbf_s0 = map{}}
    gbf_a0 := gbf_s0
    gbf_B3(gbf_X:gbf_c2):gbf_c2 = gbf_c2{gbf_W := gbf_X}
    gbf_q1(t:type) := interface{}
    gbf_q0(t:type) := interface(gbf_q1(?gbf_i0)){gbf_M:gbf_c1, gbf_V:gbf_c3, gbf_N:gbf_i0}
    gbf_c2 := class<castable>{gbf_N:[int]gbf_c0 = map{}, gbf_W:gbf_c2}
    gbf_F0(gbf_X:u where u:subtype([int]gbf_q1(gbf_s0))):[int]gbf_q1(gbf_s0) = gbf_X

# Generated program 18:16
gbf_g16 := module:
    gbf_F0(gbf_X:?gbf_c1, gbf_Y:tuple(tuple(gbf_c3, gbf_c1), [int]gbf_c2)):tuple(tuple(gbf_c3, gbf_c1), [int]gbf_c2) = gbf_Y
    gbf_c2 := class<final>{}
    gbf_B3(gbf_X:tuple(gbf_c0, int)):gbf_c1 = gbf_c1{gbf_M := gbf_X}
    gbf_s0 := struct{gbf_X:gbf_c2}
    gbf_B0(gbf_X:[]tuple(gbf_c0, gbf_c3), gbf_N:int):[]tuple(gbf_c0, gbf_c3) = for (gbf_I -> gbf_Y : gbf_X, gbf_I > gbf_N) { gbf_Y }
    gbf_c3 := class<final>{gbf_W(gbf_X:int):int = gbf_X, gbf_V(gbf_X:?int):?int = gbf_X}
    gbf_B2(gbf_X:[]gbf_c3):[]gbf_c3 = { var gbf_Y:[]gbf_c3 = gbf_X; set gbf_Y = gbf_X; gbf_Y }
    gbf_c0 := class<castable>{gbf_M:gbf_s0}
    gbf_F3(gbf_X:tuple(gbf_s0, gbf_c1), gbf_Y:?tuple(gbf_s0, gbf_c2)):?tuple(gbf_s0, gbf_c2) = gbf_Y
    gbf_F2(gbf_X:[]gbf_c0, gbf_Y:[]gbf_c0):[]gbf_c0 = if (gbf_Y.Length > 0) then gbf_X else gbf_Y
    gbf_F1(gbf_X:gbf_c3, gbf_Y:int):int = gbf_X.gbf_W(gbf_Y)
    gbf_c1 := class<unique>{gbf_M:tuple(gbf_c0, int), gbf_V(gbf_X:gbf_c3):gbf_c3 = gbf_X, gbf_W(gbf_X:gbf_c0):gbf_c0 = gbf_X}
    gbf_B1():gbf_c3 = gbf_c3{}

# Generated program 18:17
gbf_g17 := module:
    gbf_a0 := tuple(gbf_c0, gbf_s0)
    gbf_B3(gbf_X:??[]int, gbf_D:?[]int):?[]int = if (gbf_Y := gbf_X?) then gbf_Y else gbf_D
    gbf_i0 := interface{}
    gbf_u1 := union{gbf_A : logic, gbf_B : []int, gbf_N : void}
    gbf_B1(gbf_X:gbf_u1):int =
        case (gbf_X):
            gbf_u1.gbf_A(gbf_Y : logic) => 1
            gbf_u1.gbf_B(gbf_Z : []int) => 2
            gbf_u1.gbf_N() => 0
    gbf_M1(gbf_X:logic):gbf_u1 = gbf_u1.gbf_A(gbf_X)
    gbf_B2(gbf_X:int):int = { gbf_Y:int = gbf_X; gbf_Y }
    gbf_s0 := struct{gbf_X:[]int}
    gbf_D0:?[int]tuple(gbf_i0, int) = false
    gbf_B0(gbf_X:gbf_a0):gbf_a0 = { gbf_Y:gbf_a0 = gbf_X; gbf_Y }
    gbf_c0 := class<unique>(gbf_i0){}

# Generated program 18:18
gbf_g18 := module:
    gbf_B1(gbf_X:[]gbf_c2, gbf_Y:gbf_c0):[]gbf_c0 = for (gbf_Z : gbf_X) { gbf_Z.gbf_N(gbf_Y) }
    gbf_p0(t:type) := class<abstract>{}
    gbf_D0:?gbf_c2 = false
    gbf_i1 := interface{gbf_V:?int, gbf_W:int}
    gbf_B0(gbf_X:gbf_c2):int = { gbf_L := gbf_X.gbf_W; gbf_L }
    gbf_B3(gbf_X:[]gbf_i1):[]int = for (gbf_Y : gbf_X) { gbf_Y.gbf_W }
    gbf_c1 := class{gbf_M(gbf_X:gbf_q0(gbf_c2)):gbf_q0(gbf_c2) = gbf_X, gbf_W(gbf_X:gbf_c0):gbf_c0 = gbf_X, gbf_N:[]int = array{}}
    gbf_c2 := class(gbf_q0(gbf_i1)){gbf_N<override>(gbf_X:gbf_c0):gbf_c0 = gbf_X}
    gbf_B4(gbf_X:?gbf_p0(gbf_c0), gbf_D:gbf_p0(gbf_c0)):gbf_p0(gbf_c0) = gbf_X? or gbf_D
    gbf_F2(gbf_X:[]gbf_p0(gbf_s0), gbf_Y:[]gbf_p0(gbf_s0)):[]any = if (gbf_Y.Length > 0) then gbf_X else gbf_Y
    gbf_i0 := interface{gbf_N:gbf_c2}
    gbf_B2(gbf_X:[]gbf_c1, gbf_N:int):[]gbf_c1 = for (gbf_I -> gbf_Y : gbf_X, gbf_I > gbf_N) { gbf_Y }
    gbf_q0(t:type) := interface(gbf_i1){gbf_N(gbf_X:gbf_c0):gbf_c0}
    gbf_F1(gbf_X:gbf_c2):?int = gbf_X.gbf_V
    gbf_c0 := class<castable>(gbf_p0(gbf_c1)){}
    gbf_s0 := struct{gbf_X:int}

# Generated program 18:20
gbf_g20 := module:
    gbf_i1 := interface{gbf_V:int, gbf_W(gbf_X:int):int, gbf_N:gbf_p0([]gbf_i1)}
    gbf_F0(gbf_X:[]gbf_i1, gbf_Y:[]gbf_i1):[]any = if (gbf_Y.Length > 0) then gbf_X else gbf_Y
    gbf_i0 := interface{gbf_W(gbf_X:gbf_c0):gbf_c0, gbf_M:gbf_c0, gbf_N(gbf_X:gbf_c0):gbf_c0}
    gbf_B0(gbf_X:gbf_q0(gbf_p0(int)), gbf_Y:int):tuple(gbf_q0(gbf_p0(int)), int) = (gbf_X, gbf_Y)
    gbf_B4(gbf_X:[]??gbf_c0, gbf_Y:[]??gbf_c0):[]??gbf_c0 = gbf_X + gbf_Y
    gbf_q0(t:type) := interface(gbf_i1){}
    gbf_B2(gbf_X:gbf_p1(gbf_q0(int))):gbf_c0 = { gbf_L := gbf_X.gbf_M; gbf_L }
    gbf_p1(t:type) := class(gbf_p0([int]gbf_c0), gbf_i0){gbf_M<override>:gbf_c0, gbf_N<override>(gbf_X:gbf_c0):gbf_c0 = gbf_X, gbf_W<override>(gbf_X:gbf_c0):gbf_c0 = gbf_X}
    gbf_c0 := class(gbf_p1(gbf_i0)){gbf_M<override>:gbf_c0, gbf_N<override>(gbf_X:gbf_c0):gbf_c0 = gbf_X}
    gbf_F1(gbf_X:gbf_c0, gbf_Y:gbf_q0(gbf_i0)):any = gbf_Y
    gbf_w1 := union{gbf_A : [int][int]int, gbf_B : gbf_c0}
    gbf_M1(gbf_X:[int][int]int, gbf_Y:gbf_c0, gbf_C:logic):gbf_w1 = if (gbf_C?) then gbf_w1.gbf_A(gbf_X) else gbf_w1.gbf_B(gbf_Y)
    gbf_B3(gbf_X:?int, gbf_D:int):int = gbf_X? or gbf_D
    gbf_F2(gbf_X:gbf_p1(tuple(gbf_c0, gbf_i1))):gbf_p1(tuple(gbf_c0, gbf_i1)) = gbf_X
    gbf_p0(t:type) := class<abstract>{}

# Generated program 18:21
gbf_g21 := module:
    gbf_q1(t:type) := interface(gbf_q0(?gbf_c1)){}
    gbf_a0 := gbf_q0(gbf_c2)
    gbf_q0(t:type) := interface(gbf_i1){gbf_M:gbf_c0}
    gbf_i0 := interface{gbf_W:tuple(gbf_i0, tuple(gbf_c2, gbf_c2))}
    gbf_i1 := interface(gbf_i0){}
    gbf_F2(gbf_X:gbf_q1(gbf_q1(gbf_i0)), gbf_Y:gbf_a0):gbf_a0 = gbf_Y
    gbf_F1(gbf_X:gbf_c0, gbf_Y:[int]gbf_c1):[int]gbf_c1 = gbf_Y
    gbf_c2 := class<unique>(gbf_i1){}
    gbf_c0 := class<unique>(gbf_c2){gbf_M(gbf_X:gbf_i1):gbf_i1 = gbf_X, gbf_V:gbf_a0}
    gbf_F0(gbf_X:gbf_i0, gbf_Y:gbf_i0):any = gbf_Y
    (gbf_X:int).gbf_E0():int = gbf_X
    gbf_B0(gbf_Y:int):int = gbf_Y.gbf_E0()
    gbf_B1(gbf_X:gbf_i1):?gbf_i1 = option{gbf_X}
    gbf_F3(gbf_X:u where u:subtype(gbf_a0)):any = gbf_X
    gbf_c1 := class(gbf_i0){}
    gbf_B2(gbf_X:[int]gbf_q0(gbf_i1)):[]gbf_q0(gbf_i1) = for (gbf_K -> gbf_V : gbf_X) { gbf_V }

# Generated program 18:23
gbf_g23 := module:
    gbf_B2(gbf_X:[]logic, gbf_Y:logic):[]logic = for (gbf_Z : gbf_X, gbf_Z = gbf_Y) { gbf_Z }
    gbf_c3 := class<castable>(gbf_c2){}
    gbf_c0 := class<abstract>{gbf_N(gbf_X:gbf_c1):gbf_c1}
    gbf_B0():gbf_c1 = gbf_c1{}
    gbf_c1 := class{gbf_M:?gbf_s0 = false}
    gbf_F2(gbf_X:gbf_c2, gbf_Y:gbf_a0):gbf_a0 = gbf_Y
    gbf_B1(gbf_X:?tuple([int]gbf_c1, ?gbf_c1), gbf_D:tuple([int]gbf_c1, ?gbf_c1)):tuple([int]gbf_c1, ?gbf_c1) = gbf_X? or gbf_D
    gbf_a0 := gbf_q0(int)
    gbf_q0(t:type) := interface{gbf_V:int}
    gbf_F3(gbf_X:gbf_s0):any = gbf_X
    gbf_c2 := class(gbf_c0){gbf_N<override>(gbf_X:gbf_c1):gbf_c1 = gbf_X}
    gbf_D0:?gbf_s0 = false
    gbf_F1(gbf_X:gbf_c3, gbf_Y:gbf_c2):gbf_c0 = gbf_Y
    gbf_s0 := struct{gbf_X:gbf_c1}

# Generated program 18:24
gbf_g24 := module:
    gbf_F0(gbf_X:u where u:subtype(tuple(gbf_p1(gbf_c0), tuple(int, int)))):any = gbf_X
    gbf_q0(t:type) := interface{gbf_M(gbf_X:t):t}
    gbf_B2(gbf_X:[]int, gbf_D:int):int = { if (gbf_V := gbf_X[0]) then gbf_V else gbf_D }
    gbf_F2(gbf_X:gbf_p1(gbf_q0(int))):gbf_p1(gbf_q0(int)) = gbf_X
    gbf_c0 := class{gbf_V:int = 0, gbf_M(gbf_X:gbf_c0):gbf_c0 = gbf_X, gbf_W(gbf_X:tuple(int, int)):tuple(int, int) = gbf_X}
    gbf_p1(t:type) := class<unique>{gbf_V(gbf_X:gbf_p1(t)):gbf_p1(t) = gbf_X}
    gbf_p0(t:type) := class(gbf_c0){gbf_N:tuple(tuple(t, t), gbf_p0(t))}
    gbf_v0(t:type) := union{gbf_Some : t, gbf_None : void}
    gbf_B0(gbf_X:gbf_v0([]int)):?[]int =
        case (gbf_X):
            gbf_v0([]int).gbf_Some(gbf_Y : []int) => option{gbf_Y}
            gbf_v0([]int).gbf_None() => false
    gbf_M0(gbf_X:[]int):gbf_v0([]int) = gbf_v0([]int).gbf_Some(gbf_X)
    gbf_u1 := union{gbf_A : logic, gbf_B : []int, gbf_N : void}
    gbf_B1(gbf_X:gbf_u1):int =
        case (gbf_X):
            gbf_u1.gbf_A(gbf_Y : logic) => 1
            gbf_u1.gbf_B(gbf_Z : []int) => 2
            gbf_u1.gbf_N() => 0
    gbf_M1(gbf_X:logic):gbf_u1 = gbf_u1.gbf_A(gbf_X)
    gbf_F1(gbf_X:gbf_q0(?gbf_c0)):any = gbf_X

# Generated program 18:25
gbf_g25 := module:
    gbf_B0(gbf_X:?int, gbf_D:int):int = gbf_X? or gbf_D
    gbf_q0(t:type) := interface{}
    gbf_q1(t:type) := interface(gbf_q0(t)){gbf_V:gbf_q1(t), gbf_N:t, gbf_M(gbf_X:t):t}
    gbf_p1(t:type) := class(gbf_c1, gbf_q0(gbf_c1)){}
    gbf_p0(t:type) := class<unique>(gbf_q0(gbf_c0)){gbf_N:t}
    gbf_F2(gbf_X:tuple(gbf_c1, int)):tuple(gbf_c1, int) = gbf_X
    gbf_c1 := class<abstract>(gbf_c0, gbf_q0(gbf_c0)){gbf_W(gbf_X:tuple(gbf_c1, gbf_a0)):tuple(gbf_c1, gbf_a0) = gbf_X}
    gbf_F0(gbf_X:gbf_q1(int)):any = gbf_X
    gbf_F1(gbf_X:[]gbf_p1(gbf_c1), gbf_Y:[]gbf_p1(gbf_c1)):[]gbf_p1(gbf_c1) = if (gbf_Y.Length > 0) then gbf_X else gbf_Y
    gbf_c0 := class<castable>{gbf_M(gbf_X:int):int = gbf_X}
    gbf_a0 := gbf_c1
    gbf_B1(gbf_X:[int]gbf_q1(int)):[]gbf_q1(int) = for (gbf_K -> gbf_V : gbf_X) { gbf_V }

# Generated program 18:28
gbf_g28 := module:
    gbf_i0 := interface{gbf_V:gbf_c0, gbf_N:gbf_a0}
    gbf_F2(gbf_X:gbf_c0):any = gbf_X
    gbf_B0(gbf_X:[int]tuple(int, gbf_c1), gbf_K:int):?tuple(int, gbf_c1) = { if (gbf_V := gbf_X[gbf_K]) then option{gbf_V} else false }
    gbf_p0(t:type) := class<abstract>(gbf_i0){gbf_N<override>:gbf_a0, gbf_M(gbf_X:gbf_c1):gbf_c1}
    gbf_c0 := class<unique>{gbf_V(gbf_X:[]gbf_c0):[]gbf_c0 = gbf_X, gbf_W:[int]gbf_c1 = map{}}
    gbf_c1 := class(gbf_i0){gbf_M:gbf_c0, gbf_V<override>:gbf_c0}
    gbf_F0(gbf_X:gbf_c0):gbf_c0 = gbf_X
    gbf_a0 := [int]tuple(gbf_i0, gbf_s0)
    gbf_F1(gbf_X:tuple(gbf_p0(gbf_i0), gbf_c0)):any = gbf_X
    gbf_B1(gbf_X:?gbf_c1):?gbf_c1 = { gbf_Y:?gbf_c1 = gbf_X; gbf_Y }
    gbf_a1 := gbf_p0(gbf_p0(gbf_s0))
    gbf_s0 := struct{gbf_X:gbf_c1}

# Generated program 18:29
gbf_g29 := module:
    gbf_c1 := class{}
    gbf_q0(t:type) := interface{gbf_V:gbf_c1, gbf_N:int = 0, gbf_M:int}
    gbf_F3(gbf_X:[]gbf_a0, gbf_Y:[]gbf_a0):[]gbf_a0 = if (gbf_Y.Length > 0) then gbf_X else gbf_Y
    gbf_c2 := class<abstract>{gbf_W(gbf_X:int):int = gbf_X}
    gbf_c0 := class{gbf_N:gbf_a0}
    gbf_q1(t:type) := interface(gbf_q0([int]t)){gbf_W:tuple(gbf_c2, gbf_s0)}
    gbf_F2(gbf_X:gbf_c2):gbf_c2 = gbf_X
    gbf_s0 := struct{gbf_X:?int}
    gbf_F0(gbf_X:[]gbf_q0(int), gbf_Y:[]gbf_q0(int)):[]gbf_q0(int) = if (gbf_Y.Length > 0) then gbf_X else gbf_Y
    gbf_F1(gbf_X:gbf_s0):gbf_s0 = gbf_X
    gbf_B1(gbf_X:int):?int = option{gbf_X}
    gbf_B2(gbf_X:[][int]gbf_q1(gbf_c3), gbf_Y:[int]gbf_q1(gbf_c3)):[][int]gbf_q1(gbf_c3) = gbf_X + array{gbf_Y}
    gbf_c3 := class{gbf_N:gbf_c0, gbf_W(gbf_X:gbf_c0):gbf_c0 = gbf_X, gbf_M:gbf_c0}
    gbf_B0(gbf_X:[]tuple(gbf_q1(gbf_c3), gbf_q1(gbf_c3)), gbf_Y:tuple(gbf_q1(gbf_c3), gbf_q1(gbf_c3))):[]tuple(gbf_q1(gbf_c3), gbf_q1(gbf_c3)) = gbf_X + array{gbf_Y}
    gbf_a0 := int

# Generated program 18:30
gbf_g30 := module:
    gbf_i0 := interface{gbf_V:tuple(gbf_c0, gbf_p0(gbf_s0)), gbf_W(gbf_X:gbf_i2):gbf_i2}
    gbf_q0(t:type) := interface(gbf_i2){gbf_W:gbf_c0, gbf_M:gbf_q0(t), gbf_N:int}
    gbf_F3(gbf_X:gbf_i0):gbf_i0 = gbf_X
    gbf_i2 := interface{}
    gbf_B0(gbf_X:[]tuple(gbf_p0(gbf_a0), ?int), gbf_N:int):[]tuple(gbf_p0(gbf_a0), ?int) = for (gbf_I -> gbf_Y : gbf_X, gbf_I > gbf_N) { gbf_Y }
    gbf_c0 := class(gbf_i1){gbf_W<override>(gbf_X:gbf_i2):gbf_i2 = gbf_X}
    gbf_i1 := interface(gbf_i2, gbf_i0){}
    gbf_p1(t:type) := class<unique>(gbf_i0){gbf_M:[int]t = map{}, gbf_W<override>(gbf_X:gbf_i2):gbf_i2 = gbf_X}
    gbf_F0(gbf_X:[]gbf_c0, gbf_Y:[]gbf_c0):[]gbf_c0 = if (gbf_Y.Length > 0) then gbf_X else gbf_Y
    gbf_v2(t:type) := union{gbf_Some : t, gbf_None : void}
    gbf_M2(gbf_X:gbf_p0(gbf_s0)):gbf_v2(gbf_p0(gbf_s0)) = gbf_v2(gbf_p0(gbf_s0)).gbf_Some(gbf_X)
    gbf_B1(gbf_X:[]gbf_a0, gbf_Y:[]gbf_a0):[]gbf_a0 = gbf_X + gbf_Y
    gbf_D1:?gbf_p1(gbf_p0(gbf_i0)) = false
    gbf_a0 := gbf_q0([]int)
    gbf_F2(gbf_X:gbf_i1, gbf_Y:int):int = gbf_Y
    gbf_p0(t:type) := class(gbf_i2){gbf_N:gbf_p0(t), gbf_V:int = 0, gbf_W:gbf_c0}
    gbf_s0 := struct{gbf_X:?int}

# Generated program 18:31
gbf_g31 := module:
    gbf_F2(gbf_X:type{_(:[]gbf_c1):gbf_c0}):type{_(:[]gbf_c1):gbf_c0} = gbf_X
    gbf_B1(gbf_X:gbf_c0):gbf_c0 = gbf_c0{gbf_W := gbf_X}
    gbf_c1 := class<abstract>(gbf_c0){gbf_M(gbf_X:[]int):[]int, gbf_V<override>(gbf_X:gbf_c1):gbf_c1 = gbf_X, gbf_W<override>:gbf_c0}
    (gbf_X:gbf_q0(int)).gbf_E0():gbf_q0(int) = gbf_X
    gbf_B0(gbf_Y:gbf_q0(int)):gbf_q0(int) = gbf_Y.gbf_E0()
    gbf_B2(gbf_X:[][int]tuple(gbf_c0, gbf_c1), gbf_N:int):[][int]tuple(gbf_c0, gbf_c1) = for (gbf_I -> gbf_Y : gbf_X, gbf_I > gbf_N) { gbf_Y }
    gbf_F3(gbf_X:u where u:subtype(tuple(int, gbf_c1))):u = gbf_X
    gbf_c0 := class<unique>{gbf_N(gbf_X:int):int = gbf_X, gbf_V(gbf_X:gbf_c1):gbf_c1 = gbf_X, gbf_W:gbf_c0}
    gbf_q0(t:type) := interface{gbf_M(gbf_X:gbf_c0):gbf_c0}
    gbf_F1(gbf_X:tuple(int, gbf_q0(int))):any = gbf_X
    gbf_F0(gbf_X:[]gbf_c1, gbf_Y:[]gbf_c1):[]gbf_c1 = if (gbf_Y.Length > 0) then gbf_X else gbf_Y

# Generated program 18:34
gbf_g34 := module:
    gbf_q1(t:type) := interface(gbf_i0){}
    gbf_q0(t:type) := interface{gbf_M(gbf_X:gbf_c3):gbf_c3, gbf_V(gbf_X:gbf_q0(t)):gbf_q0(t), gbf_N(gbf_X:[]gbf_c2):[]gbf_c2}
    gbf_c1 := class<final>(gbf_i0){gbf_M:gbf_a0, gbf_W<override>:gbf_c1, gbf_V(gbf_X:gbf_c3):gbf_c3 = gbf_X}
    gbf_B0(gbf_X:[int]int, gbf_K:int):?int = { if (gbf_V := gbf_X[gbf_K]) then option{gbf_V} else false }
    gbf_B1(gbf_X:[]gbf_p1(gbf_q0(gbf_c2)), gbf_Y:gbf_p1(gbf_q0(gbf_c2))):[]gbf_p1(gbf_q0(gbf_c2)) = gbf_X + array{gbf_Y}
    gbf_i0 := interface{gbf_W:gbf_c1, gbf_N:gbf_c3}
    gbf_D1:?tuple(gbf_c2, [int]gbf_c2) = false
    gbf_B2(gbf_X:gbf_a0, gbf_Y:gbf_a0):[]gbf_a0 = array{gbf_X, gbf_Y}
    gbf_p1(t:type) := class<abstract>{gbf_V:gbf_i0}
    gbf_a0 := gbf_p1(gbf_c0)
    gbf_c3 := class(gbf_c0){gbf_M<override>(gbf_X:gbf_c3):gbf_c3 = gbf_X, gbf_W(gbf_X:gbf_q0(gbf_a0)):gbf_q0(gbf_a0) = gbf_X, gbf_N<override>(gbf_X:[]gbf_c2):[]gbf_c2 = gbf_X}
    gbf_F0(gbf_X:gbf_p0([]gbf_i0), gbf_Y:?gbf_c3):?gbf_c3 = gbf_X.gbf_M(gbf_Y)
    gbf_c2 := class<final>(gbf_q1(gbf_c2)){}
    gbf_p0(t:type) := class{gbf_N:t, gbf_M(gbf_X:?gbf_c3):?gbf_c3 = gbf_X}
    gbf_c0 := class(gbf_q0(gbf_c2)){gbf_M<override>(gbf_X:gbf_c3):gbf_c3 = gbf_X, gbf_V<override>(gbf_X:gbf_q0(gbf_c2)):gbf_q0(gbf_c2) = gbf_X, gbf_N<override>(gbf_X:[]gbf_c2):[]gbf_c2 = gbf_X}

# Generated program 18:36
gbf_g36 := module:
    gbf_F1(gbf_X:[int][int]int):[int][int]int = gbf_X
    gbf_B2(gbf_X:[]gbf_c1, gbf_Y:[]gbf_c1):[]gbf_c1 = gbf_X + gbf_Y
    gbf_B1(gbf_X:[int]gbf_s0):[]gbf_s0 = for (gbf_K -> gbf_V : gbf_X) { gbf_V }
    gbf_F2(gbf_X:u where u:subtype(gbf_c1)):u = gbf_X
    gbf_D0:?gbf_p0(gbf_c1) = false
    gbf_a0 := gbf_c0
    gbf_B0(gbf_X:[]?gbf_c2):[]gbf_c2 = for (gbf_Y : gbf_X, gbf_Z := gbf_Y?) { gbf_Z }
    gbf_c2 := class<castable>{gbf_M:gbf_c1, gbf_V:int}
    gbf_p0(t:type) := class<unique>{gbf_W:gbf_c1, gbf_V:gbf_p0(t)}
    gbf_s0 := struct{gbf_X:[]int}
    gbf_c0 := class{gbf_W(gbf_X:gbf_c2):gbf_c2 = gbf_X}
    gbf_c1 := class{}

# Generated program 18:38
gbf_g38 := module:
    gbf_w1 := union{gbf_A : gbf_p1(gbf_c1), gbf_B : gbf_p0([]gbf_c3)}
    gbf_M1(gbf_X:gbf_p1(gbf_c1), gbf_Y:gbf_p0([]gbf_c3), gbf_C:logic):gbf_w1 = if (gbf_C?) then gbf_w1.gbf_A(gbf_X) else gbf_w1.gbf_B(gbf_Y)
    gbf_i0 := interface{gbf_M:int}
    gbf_F0(gbf_X:tuple(gbf_p1(gbf_i0), gbf_c1), gbf_Y:gbf_p0(gbf_c3)):any = gbf_Y
    gbf_c3 := class<castable>(gbf_c1){gbf_M<override>:int = 0, gbf_N:gbf_c1}
    gbf_c1 := class<unique>(gbf_i0){gbf_W:gbf_c1}
    gbf_p1(t:type) := class(gbf_i0){}
    gbf_F2(gbf_X:[]gbf_p0(tuple(gbf_c3, int)), gbf_Y:[]gbf_p0(tuple(gbf_c3, int))):[]gbf_p0(tuple(gbf_c3, int)) = if (gbf_Y.Length > 0) then gbf_X else gbf_Y
    gbf_F1(gbf_X:gbf_i0):gbf_i0 = gbf_X
    gbf_B0(gbf_X:?gbf_p1(gbf_p1(gbf_i0)), gbf_D:gbf_p1(gbf_p1(gbf_i0))):gbf_p1(gbf_p1(gbf_i0)) = if (gbf_Y := gbf_X?) then gbf_Y else gbf_D
    gbf_c2 := class<unique>(gbf_i0){gbf_V:tuple(tuple(gbf_c2, int), gbf_c3), gbf_W(gbf_X:[int]gbf_c0):[int]gbf_c0 = gbf_X, gbf_N(gbf_X:int):int = gbf_X}
    gbf_c0 := class<final>(gbf_p1(gbf_c1)){}
    gbf_p0(t:type) := class(gbf_c2){}

# Generated program 18:40
gbf_g40 := module:
    gbf_B0(gbf_X:?gbf_c1, gbf_D:gbf_c1):gbf_c1 = gbf_X? or gbf_D
    gbf_c0 := class(gbf_c3){}
    gbf_F0(gbf_X:[]gbf_p1(gbf_p0(gbf_c2)), gbf_Y:[]gbf_p1(gbf_p0(gbf_c2))):[]any = if (gbf_Y.Length > 0) then gbf_X else gbf_Y
    gbf_p0(t:type) := class{gbf_W:[int]gbf_p1(int) = map{}, gbf_N(gbf_X:gbf_c1):gbf_c1 = gbf_X, gbf_V(gbf_X:gbf_p1(gbf_c1)):gbf_p1(gbf_c1) = gbf_X}
    gbf_c2 := class<unique>{gbf_M:gbf_c3, gbf_N(gbf_X:gbf_c1):gbf_c1 = gbf_X}
    gbf_F2(gbf_X:[][int][int]gbf_c1, gbf_Y:[][int][int]gbf_c1):[]any = if (gbf_Y.Length > 0) then gbf_X else gbf_Y
    gbf_F1(gbf_X:gbf_c3):gbf_c3 = gbf_X
    gbf_D3:?gbf_c0 = false
    gbf_v1(t:type) := union{gbf_Some : t, gbf_None : void}
    gbf_B1(gbf_X:gbf_v1(logic)):?logic =
        case (gbf_X):
            gbf_v1(logic).gbf_Some(gbf_Y : logic) => option{gbf_Y}
            gbf_v1(logic).gbf_None() => false
    gbf_M1(gbf_X:logic):gbf_v1(logic) = gbf_v1(logic).gbf_Some(gbf_X)
    gbf_B3(gbf_X:[]int, gbf_Y:int):[]int = for (gbf_Z : gbf_X, gbf_Z = gbf_Y) { gbf_Z }
    gbf_B4(gbf_X:gbf_c3):gbf_c2 = gbf_c2{gbf_M := gbf_X}
    gbf_c3 := class(gbf_c2){gbf_V(gbf_X:gbf_c0):gbf_c0 = gbf_X, gbf_M<override>:gbf_c3, gbf_W:gbf_p1(int)}
    gbf_c1 := class{gbf_N(gbf_X:gbf_a0):gbf_a0 = gbf_X}
    gbf_a0 := gbf_c3
    gbf_B2():gbf_c1 = gbf_c1{}
    gbf_s0 := struct{gbf_X:?int}
    gbf_p1(t:type) := class<unique>{gbf_N:gbf_p1(t), gbf_W(gbf_X:gbf_s0):gbf_s0 = gbf_X, gbf_M(gbf_X:gbf_c3):gbf_c3 = gbf_X}

# Generated program 18:42
gbf_g42 := module:
    gbf_c2 := class<abstract>{gbf_M(gbf_X:gbf_c2):gbf_c2, gbf_V:gbf_c1, gbf_W(gbf_X:gbf_c0):gbf_c0 = gbf_X}
    gbf_q0(t:type) := interface{}
    gbf_c3 := class{gbf_N(gbf_X:gbf_c0):gbf_c0 = gbf_X, gbf_W:?gbf_c2 = false}
    gbf_q1(t:type) := interface{gbf_M:gbf_p1(gbf_q1(t)), gbf_W:gbf_q0(gbf_p0(gbf_c1))}
    gbf_F0(gbf_X:[]gbf_c3, gbf_Y:[]gbf_c3):[]gbf_c3 = if (gbf_Y.Length > 0) then gbf_X else gbf_Y
    gbf_a1 := gbf_c0
    gbf_F1(gbf_X:u where u:subtype([]gbf_i0)):u = gbf_X
    gbf_p1(t:type) := class<abstract>(gbf_c3){gbf_W<override>:?gbf_c2 = false}
    gbf_a0 := [int]gbf_p0(gbf_c3)
    gbf_p0(t:type) := class<abstract>{gbf_N(gbf_X:gbf_c0):gbf_c0}
    gbf_F2(gbf_X:gbf_c3, gbf_Y:gbf_q1(gbf_c2)):any = gbf_Y
    gbf_c1 := class(gbf_p0(tuple(gbf_c1, gbf_c0))){gbf_N<override>(gbf_X:gbf_c0):gbf_c0 = gbf_X}
    gbf_i0 := interface(gbf_q1(gbf_q0(gbf_c1)), gbf_q0([]gbf_c2)){gbf_N(gbf_X:gbf_c3):gbf_c3}
    gbf_B1(gbf_X:?[int]gbf_c2, gbf_D:[int]gbf_c2):[int]gbf_c2 = gbf_X? or gbf_D
    gbf_s0 := struct{gbf_X:gbf_c0}
    gbf_c0 := class<abstract>{gbf_M(gbf_X:gbf_a1):gbf_a1 = gbf_X, gbf_V:[]gbf_c0 = array{}, gbf_N:gbf_c0}
    gbf_O0(gbf_X:gbf_q1(gbf_c3)):int = 1
    gbf_O0(gbf_X:int):int = 2
    gbf_B0(gbf_X:gbf_q1(gbf_c3), gbf_Y:int):int = gbf_O0(gbf_X) + gbf_O0(gbf_Y)

# Generated program 18:43
gbf_g43 := module:
    gbf_B0(gbf_X:?gbf_c1, gbf_D:gbf_c1):gbf_c1 = gbf_X? or gbf_D
    gbf_B3(gbf_X:gbf_i0):gbf_i0 = { var gbf_Y:gbf_i0 = gbf_X; set gbf_Y = gbf_X; gbf_Y }
    gbf_v1(t:type) := union{gbf_Some : t, gbf_None : void}
    gbf_B1(gbf_X:gbf_v1([]int)):?[]int =
        case (gbf_X):
            gbf_v1([]int).gbf_Some(gbf_Y : []int) => option{gbf_Y}
            gbf_v1([]int).gbf_None() => false
    gbf_M1(gbf_X:[]int):gbf_v1([]int) = gbf_v1([]int).gbf_Some(gbf_X)
    gbf_i0 := interface{gbf_N(gbf_X:[]int):[]int}
    gbf_s0 := struct{gbf_X:int}
    gbf_F1(gbf_X:gbf_c1):gbf_c1 = gbf_X
    gbf_B2(gbf_X:[][]gbf_c0, gbf_N:int):[][]gbf_c0 = for (gbf_I -> gbf_Y : gbf_X, gbf_I > gbf_N) { gbf_Y }
    gbf_c0 := class<final>{gbf_N(gbf_X:tuple(int, int)):tuple(int, int) = gbf_X, gbf_M(gbf_X:int):int = gbf_X}
    gbf_F0(gbf_X:gbf_i0, gbf_Y:[]int):[]int = gbf_X.gbf_N(gbf_Y)
    gbf_c1 := class{gbf_M:gbf_s0, gbf_N:[int]gbf_s0 = map{}}

# Generated program 18:44
gbf_g44 := module:
    gbf_B0(gbf_X:gbf_c0, gbf_Y:gbf_q0(gbf_c0)):[]gbf_q0(gbf_c0) = array{gbf_X, gbf_Y}
    gbf_B2(gbf_X:gbf_c0, gbf_Y:gbf_q0(gbf_c0)):[]gbf_q0(gbf_c0) = array{gbf_X, gbf_Y}
    gbf_c3 := class<unique>(gbf_q0(gbf_c0)){gbf_M(gbf_X:gbf_c2):gbf_c2 = gbf_X}
    gbf_c1 := class<final>(gbf_c0){}
    gbf_c0 := class<castable>(gbf_q0(gbf_c0)){gbf_W(gbf_X:gbf_c3):gbf_c3 = gbf_X, gbf_V(gbf_X:gbf_q0(gbf_c0)):gbf_q0(gbf_c0) = gbf_X}
    gbf_q0(t:type) := interface{}
    gbf_F0(gbf_X:gbf_c1, gbf_Y:gbf_c0):gbf_c0 = gbf_Y
    gbf_c2 := class<final>{gbf_N:gbf_c0, gbf_W:gbf_c0, gbf_M(gbf_X:type{_(:int):gbf_c1}):type{_(:int):gbf_c1} = gbf_X}
    gbf_B1(gbf_X:?int, gbf_D:int):int = if (gbf_Y := gbf_X?) then gbf_Y else gbf_D
    gbf_q1(t:type) := interface{gbf_M:gbf_c0, gbf_W(gbf_X:[]int):[]int}

# Generated program 18:45
gbf_g45 := module:
    gbf_F1(gbf_X:[]gbf_p1(gbf_i1)):any = gbf_X
    gbf_c1 := class(gbf_p0(?gbf_c0)){gbf_W<override>(gbf_X:int):int = gbf_X}
    gbf_F0(gbf_X:[]int, gbf_Y:[]int):[]int = if (gbf_Y.Length > 0) then gbf_X else gbf_Y
    gbf_q0(t:type) := interface(gbf_q1([]int)){}
    gbf_a0 := gbf_i1
    gbf_p1(t:type) := class{gbf_M(gbf_X:gbf_c3):gbf_c3 = gbf_X, gbf_V:gbf_c3}
    gbf_p0(t:type) := class<abstract>(gbf_c2){}
    gbf_c2 := class(gbf_c0){gbf_M(gbf_X:gbf_i1):gbf_i1 = gbf_X, gbf_W<override>(gbf_X:int):int = gbf_X, gbf_N(gbf_X:gbf_c1):gbf_c1 = gbf_X}
    gbf_i1 := interface{gbf_W(gbf_X:gbf_a0):gbf_a0, gbf_N:gbf_i1, gbf_M(gbf_X:gbf_a0):gbf_a0}
    gbf_i0 := interface{gbf_V:gbf_c1, gbf_M:gbf_i0, gbf_W:gbf_p0(gbf_c1)}
    gbf_B1():gbf_c0 = gbf_c0{}
    gbf_F2(gbf_X:gbf_i2, gbf_Y:gbf_c2):gbf_c2 = gbf_Y
    gbf_c3 := class<final>{}
    gbf_c0 := class{gbf_W(gbf_X:int):int = gbf_X}
    gbf_q1(t:type) := interface{gbf_W(gbf_X:[]gbf_c2):[]gbf_c2}
    gbf_i2 := interface(gbf_q1(int)){gbf_M:int, gbf_N:gbf_i2, gbf_V:gbf_c2}
    gbf_B0(gbf_X:tuple(tuple(gbf_c0, gbf_c1), gbf_i1), gbf_Y:tuple(tuple(gbf_c0, gbf_c1), gbf_i1)):[]tuple(tuple(gbf_c0, gbf_c1), gbf_i1) = array{gbf_X, gbf_Y}

# Generated program 18:46
gbf_g46 := module:
    gbf_c3 := class<unique>(gbf_i1, gbf_i0){gbf_V<override>(gbf_X:gbf_c3):gbf_c3 = gbf_X}
    gbf_F0(gbf_X:gbf_p0([int]gbf_c2), gbf_Y:gbf_c3):gbf_c3 = gbf_X.gbf_V(gbf_Y)
    gbf_B1(gbf_X:[int]gbf_a0, gbf_K:int):?gbf_a0 = { if (gbf_V := gbf_X[gbf_K]) then option{gbf_V} else false }
    gbf_F3(gbf_X:[]int, gbf_Y:[]int):[]any = if (gbf_Y.Length > 0) then gbf_X else gbf_Y
    gbf_a1 := gbf_c3
    gbf_p0(t:type) := class<unique>(gbf_c2, gbf_i0, gbf_i1){gbf_V<override>(gbf_X:gbf_c3):gbf_c3 = gbf_X, gbf_W<override>:gbf_a0}
    gbf_F2(gbf_X:gbf_c1, gbf_Y:?gbf_i1):?gbf_i1 = gbf_X.gbf_N(gbf_Y)
    gbf_v0(t:type) := union{gbf_Some : t, gbf_None : void}
    gbf_B0(gbf_X:gbf_v0(int)):?int =
        case (gbf_X):
            gbf_v0(int).gbf_Some(gbf_Y : int) => option{gbf_Y}
            gbf_v0(int).gbf_None() => false
    gbf_M0(gbf_X:int):gbf_v0(int) = gbf_v0(int).gbf_Some(gbf_X)
    gbf_c2 := class{}
    gbf_i1 := interface{gbf_V(gbf_X:gbf_c3):gbf_c3, gbf_W:gbf_a0}
    gbf_a0 := gbf_c1
    gbf_F1(gbf_X:int):int = gbf_X
    gbf_i0 := interface{}
    gbf_c1 := class(gbf_c2, gbf_i0, gbf_i1){gbf_M(gbf_X:gbf_c3):gbf_c3 = gbf_X, gbf_W<override>:gbf_a0, gbf_N(gbf_X:?gbf_i1):?gbf_i1 = gbf_X, gbf_V<override>(gbf_X:gbf_c3):gbf_c3 = gbf_X}
    gbf_c0 := class<castable>(gbf_c3){gbf_N:gbf_c0, gbf_W<override>:gbf_a0, gbf_M:gbf_c2}

# Generated program 18:49
gbf_g49 := module:
    gbf_i1 := interface{gbf_N(gbf_X:gbf_s0):gbf_s0, gbf_V:gbf_i1, gbf_W:gbf_i2}
    gbf_F0(gbf_X:[]gbf_i2, gbf_Y:[]gbf_i2):[]any = if (gbf_Y.Length > 0) then gbf_X else gbf_Y
    gbf_s0 := struct{gbf_X:[]int}
    gbf_i0 := interface{gbf_V(gbf_X:gbf_i1):gbf_i1}
    gbf_F1(gbf_X:gbf_q0(?gbf_a0), gbf_Y:gbf_i1):gbf_i1 = gbf_X.gbf_M(gbf_Y)
    gbf_a0 := gbf_c0
    gbf_q0(t:type) := interface(gbf_i2){gbf_W:t, gbf_M(gbf_X:gbf_i1):gbf_i1}
    gbf_w1 := union{gbf_A : gbf_i2, gbf_B : tuple(gbf_s0, gbf_c0)}
    gbf_M1(gbf_X:gbf_i2, gbf_Y:tuple(gbf_s0, gbf_c0), gbf_C:logic):gbf_w1 = if (gbf_C?) then gbf_w1.gbf_A(gbf_X) else gbf_w1.gbf_B(gbf_Y)
    gbf_u0 := union{gbf_A : tuple(int, logic), gbf_B : tuple(int, logic), gbf_N : void}
    gbf_B0(gbf_X:gbf_u0):int =
        case (gbf_X):
            gbf_u0.gbf_A(gbf_Y : tuple(int, logic)) => 1
            gbf_u0.gbf_B(gbf_Z : tuple(int, logic)) => 2
            gbf_u0.gbf_N() => 0
    gbf_M0(gbf_X:tuple(int, logic)):gbf_u0 = gbf_u0.gbf_A(gbf_X)
    gbf_B2(gbf_X:?int, gbf_D:int):int = if (gbf_Y := gbf_X?) then gbf_Y else gbf_D
    gbf_i2 := interface(gbf_i0){}
    gbf_c0 := class<castable>(gbf_i0){gbf_V<override>(gbf_X:gbf_i1):gbf_i1 = gbf_X, gbf_N(gbf_X:gbf_c0):gbf_c0 = gbf_X, gbf_M(gbf_X:gbf_a0):gbf_a0 = gbf_X}

# Generated program 18:50
gbf_g50 := module:
    gbf_F0(gbf_X:[]int, gbf_Y:[]int):[]any = if (gbf_Y.Length > 0) then gbf_X else gbf_Y
    gbf_c2 := class<castable>(gbf_i1){gbf_N<override>(gbf_X:gbf_s0):gbf_s0 = gbf_X, gbf_W<override>(gbf_X:gbf_c0):gbf_c0 = gbf_X}
    gbf_c0 := class(gbf_c1){}
    gbf_u2 := union{gbf_A : int, gbf_B : int, gbf_N : void}
    gbf_B2(gbf_X:gbf_u2):int =
        case (gbf_X):
            gbf_u2.gbf_A(gbf_Y : int) => 1
            gbf_u2.gbf_B(gbf_Z : int) => 2
            gbf_u2.gbf_N() => 0
    gbf_M2(gbf_X:int):gbf_u2 = gbf_u2.gbf_A(gbf_X)
    gbf_s0 := struct{gbf_X:gbf_c1}
    gbf_B0(gbf_X:[]gbf_s0, gbf_Y:gbf_s0):[]gbf_s0 = gbf_X + array{gbf_Y}
    gbf_i1 := interface{gbf_W(gbf_X:gbf_c0):gbf_c0, gbf_N(gbf_X:gbf_s0):gbf_s0}
    gbf_c1 := class{gbf_N:gbf_c1, gbf_V(gbf_X:?gbf_c1):?gbf_c1 = gbf_X}
    gbf_i2 := interface(gbf_i1){gbf_V:?int = false}
    gbf_B1(gbf_X:int, gbf_Y:int):[]int = array{gbf_X, gbf_Y}
    gbf_i0 := interface{gbf_V(gbf_X:gbf_i0):gbf_i0, gbf_W:gbf_c0}

# Generated program 18:51
gbf_g51 := module:
    gbf_c0 := class<final>(gbf_c2){}
    gbf_p0(t:type) := class<abstract>(gbf_p1(t)){gbf_N<override>(gbf_X:t):t = gbf_X, gbf_M<override>(gbf_X:t):t = gbf_X}
    gbf_p1(t:type) := class<abstract>{gbf_W(gbf_X:[int]gbf_c1):[int]gbf_c1 = gbf_X, gbf_M(gbf_X:t):t = gbf_X, gbf_N(gbf_X:t):t}
    gbf_c1 := class<abstract>(gbf_c2){gbf_M<override>:int, gbf_W:?gbf_c2 = false, gbf_N<override>(gbf_X:int):int = gbf_X}
    gbf_B0(gbf_X:gbf_c0, gbf_Y:gbf_c2):[]gbf_c2 = array{gbf_X, gbf_Y}
    gbf_a0 := gbf_p0(gbf_p0(gbf_c0))
    gbf_B1(gbf_X:gbf_p0(tuple(gbf_c1, gbf_c2))):?gbf_p0(tuple(gbf_c1, gbf_c2)) = option{gbf_X}
    gbf_c2 := class{gbf_N(gbf_X:int):int = gbf_X, gbf_M:int}
    gbf_a1 := gbf_p1(gbf_p0(int))
    gbf_F0(gbf_X:tuple(gbf_a1, gbf_p0(gbf_c1))):any = gbf_X

# Generated program 18:52
gbf_g52 := module:
    gbf_q0(t:type) := interface{gbf_M:int, gbf_W(gbf_X:int):int, gbf_V:type{_(:?gbf_c1):gbf_q0(t)}}
    gbf_p1(t:type) := class<unique>(gbf_c0){}
    gbf_c2 := class(gbf_p1(int)){gbf_M:int = 0, gbf_W:?gbf_c0 = false}
    gbf_B1(gbf_X:[]?gbf_p1(gbf_c2)):[]gbf_p1(gbf_c2) = for (gbf_Y : gbf_X, gbf_Z := gbf_Y?) { gbf_Z }
    gbf_p0(t:type) := class<abstract>{gbf_N:int = 0}
    gbf_B2(gbf_X:gbf_p1(gbf_p1(gbf_c1)), gbf_Y:gbf_p1(gbf_p1(gbf_c1)), gbf_C:logic):gbf_p1(gbf_p1(gbf_c1)) = if (gbf_C?) then gbf_X else gbf_Y
    gbf_c1 := class<final>{gbf_W(gbf_X:gbf_s0):gbf_s0 = gbf_X}
    gbf_F0(gbf_X:u where u:subtype(gbf_p1(int))):gbf_p1(int) = gbf_X
    gbf_s0 := struct{gbf_X:gbf_c1}
    gbf_B0(gbf_X:?gbf_c0):gbf_c2 = gbf_c2{gbf_W := gbf_X}
    gbf_B3(gbf_X:[int]gbf_s0, gbf_K:int):?gbf_s0 = { if (gbf_V := gbf_X[gbf_K]) then option{gbf_V} else false }
    gbf_a0 := gbf_c2
    gbf_c0 := class{}

# Generated program 18:53
gbf_g53 := module:
    gbf_p0(t:type) := class<abstract>{}
    gbf_a0 := gbf_p0(gbf_p0(gbf_c0))
    gbf_D2:??gbf_a0 = false
    gbf_B0(gbf_X:gbf_q0(gbf_p0(int))):gbf_q0(gbf_p0(int)) = { var gbf_Y:gbf_q0(gbf_p0(int)) = gbf_X; set gbf_Y = gbf_X; gbf_Y }
    gbf_i0 := interface{}
    gbf_F1(gbf_X:gbf_p1(gbf_a0), gbf_Y:gbf_i0):any = gbf_Y
    gbf_F0(gbf_X:gbf_q0(gbf_p0(int))):gbf_q0(gbf_p0(int)) = gbf_X
    (gbf_X:gbf_q0(gbf_c0)).gbf_E1():gbf_q0(gbf_c0) = gbf_X
    gbf_B1(gbf_Y:gbf_q0(gbf_c0)):gbf_q0(gbf_c0) = gbf_Y.gbf_E1()
    gbf_p1(t:type) := class<unique>{gbf_M(gbf_X:t):t = gbf_X, gbf_W:gbf_q0(t)}
    gbf_c0 := class{gbf_W(gbf_X:int):int = gbf_X, gbf_V:gbf_a0}
    gbf_q0(t:type) := interface{gbf_V:tuple(gbf_q0(t), int)}

# Generated program 18:56
gbf_g56 := module:
    gbf_c0 := class{}
    gbf_F2(gbf_X:gbf_c2, gbf_Y:gbf_i0):gbf_i0 = gbf_Y
    gbf_B0(gbf_X:[]int, gbf_Y:[]int):[]int = gbf_X + gbf_Y
    gbf_q0(t:type) := interface(gbf_i0){gbf_W(gbf_X:t):t}
    gbf_i1 := interface{gbf_V(gbf_X:tuple(gbf_c1, gbf_i0)):tuple(gbf_c1, gbf_i0), gbf_M(gbf_X:gbf_i1):gbf_i1, gbf_N:gbf_c2}
    gbf_p1(t:type) := class<abstract>(gbf_p0(int)){gbf_W:[]int = array{}, gbf_M(gbf_X:gbf_a0):gbf_a0 = gbf_X}
    gbf_F0(gbf_X:gbf_c2, gbf_Y:gbf_a0):gbf_a0 = gbf_X.gbf_M(gbf_Y)
    gbf_i0 := interface(gbf_i1){}
    gbf_B1():gbf_c2 = gbf_c2{}
    gbf_p0(t:type) := class{}
    gbf_s0 := struct{gbf_X:gbf_c2}
    gbf_q1(t:type) := interface{}
    gbf_c2 := class(gbf_p1(gbf_p0(gbf_i0))){gbf_M<override>(gbf_X:gbf_a0):gbf_a0 = gbf_X}
    gbf_F3(gbf_X:u where u:subtype(gbf_q0(?gbf_c2))):u = gbf_X
    gbf_F1(gbf_X:tuple(gbf_c1, gbf_a0)):any = gbf_X
    gbf_a1 := gbf_p1(gbf_c0)
    gbf_a0 := ?gbf_q0(gbf_c1)
    gbf_c1 := class(gbf_q0(gbf_i1)){gbf_M<override>(gbf_X:gbf_i1):gbf_i1 = gbf_X, gbf_W<override>(gbf_X:gbf_i1):gbf_i1 = gbf_X, gbf_V<override>(gbf_X:tuple(gbf_c1, gbf_i0)):tuple(gbf_c1, gbf_i0) = gbf_X}

# Generated program 18:57
gbf_g57 := module:
    gbf_a0 := tuple(int, []gbf_c3)
    gbf_c1 := class{gbf_V:gbf_a0, gbf_W:?int = false, gbf_N:gbf_c1}
    gbf_F2(gbf_X:?gbf_c1):?gbf_c1 = gbf_X
    gbf_B4(gbf_X:[]gbf_c1, gbf_D:gbf_c1):gbf_c1 = { if (gbf_V := gbf_X[0]) then gbf_V else gbf_D }
    gbf_u1 := union{gbf_A : []int, gbf_B : logic, gbf_N : void}
    gbf_B1(gbf_X:gbf_u1):int =
        case (gbf_X):
            gbf_u1.gbf_A(gbf_Y : []int) => 1
            gbf_u1.gbf_B(gbf_Z : logic) => 2
            gbf_u1.gbf_N() => 0
    gbf_M1(gbf_X:[]int):gbf_u1 = gbf_u1.gbf_A(gbf_X)
    gbf_B2(gbf_X:gbf_c0, gbf_Y:?gbf_c2):?gbf_c2 = { gbf_L := gbf_X; gbf_L.gbf_W(gbf_Y) }
    gbf_F0(gbf_X:[]gbf_c2, gbf_Y:[]gbf_c2):[]any = if (gbf_Y.Length > 0) then gbf_X else gbf_Y
    gbf_D3:?gbf_c2 = false
    gbf_F1(gbf_X:[][int]gbf_a0, gbf_Y:[][int]gbf_a0):[][int]gbf_a0 = if (gbf_Y.Length > 0) then gbf_X else gbf_Y
    gbf_c3 := class<castable>{gbf_W(gbf_X:?gbf_c2):?gbf_c2 = gbf_X, gbf_V(gbf_X:gbf_c0):gbf_c0 = gbf_X}
    gbf_c0 := class<abstract>(gbf_c3){gbf_W<override>(gbf_X:?gbf_c2):?gbf_c2 = gbf_X, gbf_M(gbf_X:?gbf_a0):?gbf_a0 = gbf_X}
    gbf_c2 := class<final>(gbf_c1){gbf_N<override>:gbf_c1, gbf_V<override>:gbf_a0}
    gbf_B0():gbf_c3 = gbf_c3{}
    gbf_B3(gbf_X:[]int, gbf_N:int):[]int = for (gbf_I -> gbf_Y : gbf_X, gbf_I > gbf_N) { gbf_Y }

# Generated program 18:58
gbf_g58 := module:
    gbf_w2 := union{gbf_A : int, gbf_B : gbf_c0}
    gbf_M2(gbf_X:int, gbf_Y:gbf_c0, gbf_C:logic):gbf_w2 = if (gbf_C?) then gbf_w2.gbf_A(gbf_X) else gbf_w2.gbf_B(gbf_Y)
    gbf_B0(gbf_X:[]gbf_c1):[]gbf_c1 = for (gbf_Y : gbf_X) { gbf_Y }
    gbf_q0(t:type) := interface{gbf_V:gbf_c0, gbf_M:gbf_q0(t)}
    gbf_c2 := class<abstract>(gbf_c3){gbf_V<override>:int = 0, gbf_M<override>(gbf_X:tuple(int, gbf_c0)):tuple(int, gbf_c0) = gbf_X}
    gbf_O1(gbf_X:gbf_q0(int)):int = 1
    gbf_O1(gbf_X:int):int = 2
    gbf_B1(gbf_X:gbf_q0(int), gbf_Y:int):int = gbf_O1(gbf_X) + gbf_O1(gbf_Y)
    gbf_c3 := class<abstract>{gbf_N:int = 0, gbf_M(gbf_X:tuple(int, gbf_c0)):tuple(int, gbf_c0) = gbf_X, gbf_V:int = 0}
    gbf_s0 := struct{gbf_X:?int}
    gbf_F2(gbf_X:int):int = gbf_X
    gbf_c1 := class{gbf_N:gbf_c2, gbf_V:gbf_c2}
    gbf_D1:?gbf_s0 = false
    gbf_B3(gbf_X:[]int):[]int = for (gbf_Y : gbf_X) { gbf_Y }
    gbf_B4(gbf_X:[]gbf_c3):[]int = for (gbf_Y : gbf_X) { gbf_Y.gbf_N }
    gbf_F0(gbf_X:gbf_c2):int = gbf_X.gbf_V
    gbf_c0 := class<castable>(gbf_c3){gbf_V<override>:int = 0, gbf_M<override>(gbf_X:tuple(int, gbf_c0)):tuple(int, gbf_c0) = gbf_X}
    gbf_q1(t:type) := interface{gbf_V(gbf_X:gbf_c0):gbf_c0}

# Generated program 18:59
gbf_g59 := module:
    gbf_F0(gbf_X:gbf_c0):gbf_c0 = gbf_X
    gbf_p1(t:type) := class(gbf_q0(t)){gbf_N:gbf_c2, gbf_V<override>(gbf_X:gbf_c2):gbf_c2 = gbf_X, gbf_M<override>(gbf_X:gbf_a1):gbf_a1 = gbf_X}
    gbf_F1(gbf_X:tuple(gbf_c0, gbf_a0)):any = gbf_X
    gbf_B0():gbf_c1 = gbf_c1{}
    gbf_c3 := class(gbf_c0){gbf_W<override>(gbf_X:gbf_a0):gbf_a0 = gbf_X, gbf_V<override>:gbf_c2}
    gbf_c1 := class{gbf_M(gbf_X:gbf_p0(int)):gbf_p0(int) = gbf_X, gbf_W(gbf_X:tuple(gbf_c3, gbf_c1)):tuple(gbf_c3, gbf_c1) = gbf_X}
    gbf_a1 := gbf_c3
    gbf_F2(gbf_X:gbf_q0(gbf_p1(gbf_c3))):gbf_q0(gbf_p1(gbf_c3)) = gbf_X
    gbf_a0 := int
    gbf_c2 := class{gbf_N:gbf_c0}
    gbf_c0 := class<castable>{gbf_V:gbf_c2, gbf_W(gbf_X:gbf_a0):gbf_a0 = gbf_X}
    gbf_p0(t:type) := class{gbf_W(gbf_X:[int]gbf_a0):[int]gbf_a0 = gbf_X}
    gbf_B1(gbf_X:?gbf_c3, gbf_D:gbf_c3):gbf_c3 = if (gbf_Y := gbf_X?) then gbf_Y else gbf_D
    gbf_q0(t:type) := interface{gbf_V(gbf_X:gbf_c2):gbf_c2, gbf_W:gbf_c0, gbf_M(gbf_X:gbf_a1):gbf_a1}

# Generated program 18:60
gbf_g60 := module:
    gbf_F1(gbf_X:gbf_c3):gbf_c0 = gbf_X.gbf_N
    gbf_F0(gbf_X:gbf_s0):any = gbf_X
    gbf_c3 := class<castable>(gbf_c1, gbf_q0(tuple(gbf_i1, gbf_c1))){gbf_V:gbf_c2, gbf_N:gbf_c0, gbf_M<override>:gbf_c3}
    gbf_i1 := interface(gbf_i0, gbf_q0(int)){gbf_M(gbf_X:gbf_s0):gbf_s0, gbf_V(gbf_X:gbf_c3):gbf_c3, gbf_N:gbf_c2}
    gbf_c1 := class{gbf_M:gbf_c3}
    gbf_a0 := tuple(?gbf_c3, gbf_c2)
    gbf_q0(t:type) := interface{}
    gbf_a1 := gbf_c2
    gbf_F3(gbf_X:u where u:subtype([]gbf_a0)):[]gbf_a0 = gbf_X
    gbf_c0 := class<castable>(gbf_c1, gbf_i0){gbf_W(gbf_X:gbf_c2):gbf_c2 = gbf_X, gbf_V(gbf_X:gbf_q0(int)):gbf_q0(int) = gbf_X, gbf_M<override>:gbf_c3}
    gbf_B2(gbf_X:gbf_c3):gbf_c3 = { gbf_Y:gbf_c3 = gbf_X; gbf_Y }
    gbf_s0 := struct{gbf_X:gbf_c3}
    gbf_B1(gbf_X:gbf_c3):gbf_c1 = gbf_c1{gbf_M := gbf_X}
    gbf_i0 := interface(gbf_q0(gbf_i1)){}
    gbf_u3 := union{gbf_A : gbf_c2, gbf_B : []int, gbf_N : void}
    gbf_B3(gbf_X:gbf_u3):int =
        case (gbf_X):
            gbf_u3.gbf_A(gbf_Y : gbf_c2) => 1
            gbf_u3.gbf_B(gbf_Z : []int) => 2
            gbf_u3.gbf_N() => 0
    gbf_M3(gbf_X:gbf_c2):gbf_u3 = gbf_u3.gbf_A(gbf_X)
    gbf_F2(gbf_X:gbf_c1, gbf_Y:int):any = gbf_Y
    gbf_c2 := class<unique>(gbf_c3, gbf_i0){gbf_N<override>:gbf_c0}
    gbf_B0(gbf_X:int, gbf_Y:int, gbf_C:logic):int = if (gbf_C?) then gbf_X else gbf_Y

# Generated program 18:61
gbf_g61 := module:
    gbf_p1(t:type) := class<abstract>{}
    gbf_p0(t:type) := class{gbf_W:gbf_s0, gbf_V:[int]gbf_s0 = map{}}
    gbf_F1(gbf_X:?gbf_a0):?gbf_a0 = gbf_X
    gbf_v3(t:type) := union{gbf_Some : t, gbf_None : void}
    gbf_M3(gbf_X:?int):gbf_v3(?int) = gbf_v3(?int).gbf_Some(gbf_X)
    gbf_D0:?gbf_s0 = false
    gbf_B0(gbf_X:?gbf_a0, gbf_Y:?gbf_a0):[]?gbf_a0 = array{gbf_X, gbf_Y}
    gbf_c1 := class<abstract>{}
    gbf_F2(gbf_X:?int):?int = gbf_X
    gbf_q0(t:type) := interface{gbf_V(gbf_X:[int]gbf_s0):[int]gbf_s0, gbf_M:t, gbf_N(gbf_X:gbf_i0):gbf_i0}
    gbf_O1(gbf_X:gbf_p1(int)):int = 1
    gbf_O1(gbf_X:int):int = 2
    gbf_B1(gbf_X:gbf_p1(int), gbf_Y:int):int = gbf_O1(gbf_X) + gbf_O1(gbf_Y)
    gbf_i0 := interface(gbf_q0(?gbf_s0)){}
    gbf_s0 := struct{gbf_X:gbf_c0}
    gbf_c0 := class{gbf_W:gbf_p0(gbf_p1(gbf_c0)), gbf_V(gbf_X:gbf_i0):gbf_i0 = gbf_X, gbf_N:gbf_p1(tuple(gbf_c0, gbf_c0))}
    gbf_B2(gbf_X:gbf_p0(gbf_c1), gbf_Y:gbf_p0(gbf_c1)):[]gbf_p0(gbf_c1) = array{gbf_X, gbf_Y}
    gbf_D3:?gbf_s0 = false
    gbf_a0 := gbf_c1
    gbf_a1 := ?gbf_i0

# Generated program 18:64
gbf_g64 := module:
    gbf_c3 := class{}
    gbf_B1(gbf_X:[]gbf_i0, gbf_D:gbf_i0):gbf_i0 = { if (gbf_V := gbf_X[0]) then gbf_V else gbf_D }
    gbf_F1(gbf_X:tuple(int, gbf_c3)):any = gbf_X
    gbf_B0(gbf_X:[]gbf_c3, gbf_Y:[]gbf_c3):[]gbf_c3 = gbf_X + gbf_Y
    gbf_F0(gbf_X:gbf_c0, gbf_Y:?[]gbf_c3):?[]gbf_c3 = gbf_Y
    gbf_F2(gbf_X:[]?int, gbf_Y:gbf_c0):gbf_c0 = gbf_Y
    gbf_i1 := interface(gbf_i0){}
    gbf_a0 := gbf_c2
    gbf_a1 := int
    gbf_i0 := interface{}
    gbf_c2 := class(gbf_i1, gbf_i0){}
    gbf_c0 := class<unique>{gbf_M:gbf_i1, gbf_V(gbf_X:tuple(gbf_c0, gbf_a0)):tuple(gbf_c0, gbf_a0) = gbf_X}
    gbf_c1 := class(gbf_c0, gbf_i0){gbf_V<override>(gbf_X:tuple(gbf_c0, gbf_a0)):tuple(gbf_c0, gbf_a0) = gbf_X, gbf_M<override>:gbf_i1, gbf_N(gbf_X:gbf_c2):gbf_c2 = gbf_X}
    gbf_F3(gbf_X:gbf_c1, gbf_Y:gbf_c2):gbf_i1 = gbf_Y

# Generated program 18:65
gbf_g65 := module:
    gbf_B1(gbf_X:[int]int):[int]int = { gbf_Y:[int]int = gbf_X; gbf_Y }
    gbf_F1(gbf_X:gbf_i1):gbf_i1 = gbf_X
    gbf_i1 := interface{gbf_N(gbf_X:gbf_c0):gbf_c0}
    gbf_s0 := struct{gbf_X:?int}
    gbf_B2():gbf_c0 = gbf_c0{}
    gbf_i0 := interface(gbf_q0(?gbf_i0)){}
    gbf_q0(t:type) := interface(gbf_q1(t)){gbf_M(gbf_X:gbf_q1(t)):gbf_q1(t), gbf_W:gbf_c0}
    gbf_c0 := class{gbf_M(gbf_X:int):int = gbf_X}
    gbf_F2(gbf_X:gbf_c0, gbf_Y:gbf_c0):gbf_c0 = gbf_Y
    gbf_F0(gbf_X:gbf_q1(gbf_q1(gbf_s0))):any = gbf_X
    gbf_B0(gbf_X:gbf_c0, gbf_Y:gbf_i1):tuple(gbf_c0, gbf_i1) = (gbf_X, gbf_Y)
    gbf_a0 := int
    gbf_q1(t:type) := interface(gbf_i1){}

# Generated program 18:66
gbf_g66 := module:
    gbf_i0 := interface(gbf_q0(gbf_c2)){gbf_V:gbf_c2}
    gbf_F0(gbf_X:gbf_c2):gbf_c2 = gbf_X.gbf_V
    gbf_q0(t:type) := interface{gbf_W(gbf_X:gbf_c2):gbf_c2, gbf_M:gbf_c2}
    gbf_c1 := class<unique>(gbf_q0(gbf_c1)){gbf_W<override>(gbf_X:gbf_c2):gbf_c2 = gbf_X, gbf_M<override>:gbf_c2, gbf_N:gbf_c1}
    gbf_c2 := class{gbf_N:gbf_c1, gbf_W:gbf_c1, gbf_V:gbf_c2}
    gbf_u2 := union{gbf_A : logic, gbf_B : gbf_c1, gbf_N : void}
    gbf_B2(gbf_X:gbf_u2):int =
        case (gbf_X):
            gbf_u2.gbf_A(gbf_Y : logic) => 1
            gbf_u2.gbf_B(gbf_Z : gbf_c1) => 2
            gbf_u2.gbf_N() => 0
    gbf_M2(gbf_X:logic):gbf_u2 = gbf_u2.gbf_A(gbf_X)
    gbf_F3(gbf_X:gbf_c2):gbf_c2 = gbf_X.gbf_V
    gbf_D2:??gbf_i0 = false
    gbf_B0(gbf_X:?gbf_c0):??gbf_c0 = option{gbf_X}
    gbf_F1(gbf_X:int):any = gbf_X
    gbf_c0 := class(gbf_c2){}
    gbf_s0 := struct{gbf_X:?int}
    gbf_B1(gbf_X:gbf_c1):gbf_c1 = { gbf_L := gbf_X.gbf_N; gbf_L }

# Generated program 18:68
gbf_g68 := module:
    gbf_B3(gbf_X:[]?gbf_p0(gbf_c0)):[]gbf_p0(gbf_c0) = for (gbf_Y : gbf_X, gbf_Z := gbf_Y?) { gbf_Z }
    gbf_s0 := struct{gbf_X:gbf_c0}
    gbf_B0(gbf_X:[]int):[]int = for (gbf_Y : gbf_X) { gbf_Y }
    gbf_F1(gbf_X:[int]int):[int]int = gbf_X
    gbf_p0(t:type) := class(gbf_i0){gbf_W(gbf_X:int):int = gbf_X}
    gbf_w1 := union{gbf_A : gbf_c0, gbf_B : ?gbf_s0}
    gbf_M1(gbf_X:gbf_c0, gbf_Y:?gbf_s0, gbf_C:logic):gbf_w1 = if (gbf_C?) then gbf_w1.gbf_A(gbf_X) else gbf_w1.gbf_B(gbf_Y)
    gbf_B4(gbf_X:tuple(gbf_c0, int)):gbf_c0 = gbf_X(0)
    gbf_F2(gbf_X:gbf_c0, gbf_Y:gbf_p0(gbf_i0)):gbf_p0(gbf_i0) = gbf_Y
    gbf_i0 := interface{gbf_V:[int]tuple(gbf_s0, gbf_c0)}
    gbf_B2(gbf_X:gbf_p0([int]gbf_c0), gbf_Y:int):int = { gbf_L := gbf_X; gbf_L.gbf_W(gbf_Y) }
    gbf_D0:?tuple(?int, gbf_i0) = false
    gbf_c0 := class<abstract>{}

# Generated program 18:69
gbf_g69 := module:
    gbf_s0 := struct{gbf_X:gbf_c2}
    gbf_p0(t:type) := class(gbf_i0){gbf_M<override>(gbf_X:gbf_i0):gbf_i0 = gbf_X, gbf_V:gbf_a0, gbf_W<override>(gbf_X:[int]gbf_i0):[int]gbf_i0 = gbf_X, gbf_N<override>(gbf_X:int):int = gbf_X}
    gbf_c0 := class(gbf_i0){gbf_N<override>(gbf_X:int):int = gbf_X, gbf_W<override>(gbf_X:[int]gbf_i0):[int]gbf_i0 = gbf_X, gbf_M<override>(gbf_X:gbf_i0):gbf_i0 = gbf_X}
    gbf_a0 := gbf_c2
    gbf_F1(gbf_X:[]gbf_p0(gbf_i0)):[]gbf_p0(gbf_i0) = gbf_X
    gbf_F0(gbf_X:gbf_c1, gbf_Y:gbf_c1):gbf_c1 = gbf_Y
    gbf_c2 := class<castable>(gbf_p0(gbf_c1)){}
    gbf_c1 := class<final>{}
    gbf_v1(t:type) := union{gbf_Some : t, gbf_None : void}
    gbf_B1(gbf_X:gbf_v1(tuple(int, logic))):?tuple(int, logic) =
        case (gbf_X):
            gbf_v1(tuple(int, logic)).gbf_Some(gbf_Y : tuple(int, logic)) => option{gbf_Y}
            gbf_v1(tuple(int, logic)).gbf_None() => false
    gbf_M1(gbf_X:tuple(int, logic)):gbf_v1(tuple(int, logic)) = gbf_v1(tuple(int, logic)).gbf_Some(gbf_X)
    (gbf_X:[]gbf_s0).gbf_E3():[]gbf_s0 = gbf_X
    gbf_B3(gbf_Y:[]gbf_s0):[]gbf_s0 = gbf_Y.gbf_E3()
    gbf_i0 := interface{gbf_W(gbf_X:[int]gbf_i0):[int]gbf_i0, gbf_N(gbf_X:int):int, gbf_M(gbf_X:gbf_i0):gbf_i0}
    gbf_a1 := ?int
    gbf_B0(gbf_X:gbf_c2):gbf_a0 = { gbf_L := gbf_X.gbf_V; gbf_L }
    gbf_B2():gbf_c1 = gbf_c1{}

# Generated program 18:71
gbf_g71 := module:
    gbf_a0 := gbf_c1
    gbf_c2 := class{gbf_V:gbf_a1, gbf_M(gbf_X:gbf_c2):gbf_c2 = gbf_X}
    gbf_v0(t:type) := union{gbf_Some : t, gbf_None : void}
    gbf_M0(gbf_X:[int]int):gbf_v0([int]int) = gbf_v0([int]int).gbf_Some(gbf_X)
    gbf_c3 := class<abstract>(gbf_c2){gbf_V<override>:gbf_a1, gbf_W:int = 0}
    gbf_a1 := gbf_c3
    gbf_B2(gbf_X:gbf_c3):gbf_a1 = { gbf_L := gbf_X.gbf_V; gbf_L }
    gbf_c1 := class<unique>{gbf_V:gbf_c1, gbf_W(gbf_X:gbf_a1):gbf_a1 = gbf_X}
    gbf_c0 := class(gbf_q0(?gbf_c1)){gbf_N<override>:int = 0, gbf_M<override>(gbf_X:gbf_c3):gbf_c3 = gbf_X}
    gbf_F0(gbf_X:int, gbf_Y:gbf_c0):gbf_c0 = gbf_Y
    gbf_q0(t:type) := interface{gbf_N:int, gbf_M(gbf_X:gbf_c3):gbf_c3}
    gbf_B1(gbf_X:[]gbf_c0, gbf_Y:gbf_c0):[]gbf_c0 = gbf_X + array{gbf_Y}

# Generated program 18:72
gbf_g72 := module:
    gbf_c3 := class(gbf_c1){}
    gbf_i0 := interface{gbf_M(gbf_X:gbf_a0):gbf_a0, gbf_N(gbf_X:?gbf_c1):?gbf_c1, gbf_W(gbf_X:[int]gbf_c1):[int]gbf_c1}
    gbf_i1 := interface(gbf_i2, gbf_i0){}
    gbf_a0 := gbf_i1
    gbf_i2 := interface{}
    gbf_c1 := class(gbf_i0, gbf_i2){gbf_M<override>(gbf_X:gbf_a0):gbf_a0 = gbf_X, gbf_N<override>(gbf_X:?gbf_c1):?gbf_c1 = gbf_X, gbf_W<override>(gbf_X:[int]gbf_c1):[int]gbf_c1 = gbf_X}
    gbf_c2 := class<abstract>{gbf_W:gbf_c2, gbf_N(gbf_X:gbf_c2):gbf_c2 = gbf_X, gbf_M(gbf_X:gbf_c0):gbf_c0}
    gbf_B0(gbf_X:int):int = { var gbf_Y:int = gbf_X; set gbf_Y = gbf_X; gbf_Y }
    gbf_F0(gbf_X:gbf_c2, gbf_Y:gbf_c2):gbf_c2 = gbf_X.gbf_N(gbf_Y)
    gbf_B1(gbf_X:[int]gbf_c2, gbf_K:int):?gbf_c2 = { if (gbf_V := gbf_X[gbf_K]) then option{gbf_V} else false }
    gbf_s0 := struct{gbf_X:int}
    gbf_B2(gbf_X:[]gbf_c2, gbf_N:int):[]gbf_c2 = for (gbf_I -> gbf_Y : gbf_X, gbf_I > gbf_N) { gbf_Y }
    gbf_c0 := class(gbf_c2){gbf_V(gbf_X:gbf_c0):gbf_c0 = gbf_X, gbf_M<override>(gbf_X:gbf_c0):gbf_c0 = gbf_X}

# Generated program 18:73
gbf_g73 := module:
    gbf_D2:?[]?gbf_a0 = false
    gbf_B1():gbf_c1 = gbf_c1{}
    gbf_a0 := gbf_c0
    gbf_B0(gbf_X:[][int][int]gbf_c0, gbf_Y:[int][int]gbf_c0):[][int][int]gbf_c0 = gbf_X + array{gbf_Y}
    gbf_D1:?gbf_c1 = false
    gbf_s0 := struct{gbf_X:int}
    gbf_B2(gbf_X:[]gbf_a0):[]gbf_a0 = for (gbf_Y : gbf_X) { gbf_Y }
    gbf_F0(gbf_X:gbf_c0):gbf_c0 = gbf_X.gbf_N
    gbf_c0 := class<final>{gbf_N:gbf_c0, gbf_W:gbf_s0}
    gbf_B3(gbf_X:?[]gbf_c1, gbf_D:[]gbf_c1):[]gbf_c1 = if (gbf_Y := gbf_X?) then gbf_Y else gbf_D
    gbf_c1 := class{}
