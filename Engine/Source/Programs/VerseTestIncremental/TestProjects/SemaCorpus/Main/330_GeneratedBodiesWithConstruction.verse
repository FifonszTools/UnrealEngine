# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Programs of a random generator, valid on both sides: declarations that name each other, with functions whose bodies construct the classes, index arrays and maps, unwrap options with a default, filter by equality, call extension methods and methods of the elements, and join two values.

# Generated program 17:1
gbd_g1 := module:
    gbd_s0 := struct{gbd_X:int}
    gbd_c3 := class<final>{gbd_V:gbd_c3, gbd_N:gbd_c1}
    gbd_c1 := class<castable>{gbd_M:gbd_c2}
    gbd_q0(t:type) := interface{gbd_W(gbd_X:int):int, gbd_M(gbd_X:gbd_i1):gbd_i1, gbd_N(gbd_X:gbd_c3):gbd_c3}
    gbd_v3(t:type) := union{gbd_Some : t, gbd_None : void}
    gbd_M3(gbd_X:int):gbd_v3(int) = gbd_v3(int).gbd_Some(gbd_X)
    gbd_c0 := class<unique>(gbd_q0(gbd_c0)){gbd_V:tuple(gbd_i1, gbd_i1), gbd_N<override>(gbd_X:gbd_c3):gbd_c3 = gbd_X, gbd_M<override>(gbd_X:gbd_i1):gbd_i1 = gbd_X, gbd_W<override>(gbd_X:int):int = gbd_X}
    gbd_B0(gbd_X:[]gbd_c0, gbd_Y:gbd_c0):[]gbd_c0 = for (gbd_Z : gbd_X, gbd_Z = gbd_Y) { gbd_Z }
    gbd_F0(gbd_X:[]int, gbd_Y:[]int):[]int = if (gbd_Y.Length > 0) then gbd_X else gbd_Y
    gbd_i0 := interface{gbd_M:[]int, gbd_W:gbd_p0(gbd_c0), gbd_V:gbd_p0(gbd_c2)}
    gbd_i1 := interface{}
    gbd_p0(t:type) := class<unique>{gbd_W(gbd_X:?gbd_c0):?gbd_c0 = gbd_X}
    gbd_c2 := class<unique>(gbd_c1){gbd_V:gbd_c0, gbd_M<override>:gbd_c2, gbd_N(gbd_X:gbd_c2):gbd_c2 = gbd_X}
    gbd_v1(t:type) := union{gbd_Some : t, gbd_None : void}
    gbd_B1(gbd_X:gbd_v1(tuple(int, logic))):?tuple(int, logic) =
        case (gbd_X):
            gbd_v1(tuple(int, logic)).gbd_Some(gbd_Y : tuple(int, logic)) => option{gbd_Y}
            gbd_v1(tuple(int, logic)).gbd_None() => false
    gbd_M1(gbd_X:tuple(int, logic)):gbd_v1(tuple(int, logic)) = gbd_v1(tuple(int, logic)).gbd_Some(gbd_X)
    gbd_B2(gbd_X:gbd_c2):gbd_c1 = gbd_c1{gbd_M := gbd_X}
    gbd_F1(gbd_X:gbd_p0(gbd_i1)):gbd_p0(gbd_i1) = gbd_X

# Generated program 17:2
gbd_g2 := module:
    gbd_c2 := class<castable>{gbd_W:gbd_p0(gbd_c3), gbd_V:gbd_c2, gbd_M:gbd_a1}
    gbd_D0:?gbd_c0 = false
    gbd_c0 := class<castable>{}
    gbd_u2 := union{gbd_A : ?int, gbd_B : logic, gbd_N : void}
    gbd_B2(gbd_X:gbd_u2):int =
        case (gbd_X):
            gbd_u2.gbd_A(gbd_Y : ?int) => 1
            gbd_u2.gbd_B(gbd_Z : logic) => 2
            gbd_u2.gbd_N() => 0
    gbd_M2(gbd_X:?int):gbd_u2 = gbd_u2.gbd_A(gbd_X)
    gbd_v3(t:type) := union{gbd_Some : t, gbd_None : void}
    gbd_B3(gbd_X:gbd_v3(tuple(int, logic))):?tuple(int, logic) =
        case (gbd_X):
            gbd_v3(tuple(int, logic)).gbd_Some(gbd_Y : tuple(int, logic)) => option{gbd_Y}
            gbd_v3(tuple(int, logic)).gbd_None() => false
    gbd_M3(gbd_X:tuple(int, logic)):gbd_v3(tuple(int, logic)) = gbd_v3(tuple(int, logic)).gbd_Some(gbd_X)
    gbd_p0(t:type) := class<unique>{gbd_V:?gbd_c0 = false}
    gbd_a1 := gbd_c0
    gbd_a0 := gbd_c0
    gbd_B0(gbd_X:[]?gbd_c3):[]gbd_c3 = for (gbd_Y : gbd_X, gbd_Z := gbd_Y?) { gbd_Z }
    gbd_c1 := class<abstract>{gbd_W(gbd_X:gbd_c3):gbd_c3 = gbd_X, gbd_N(gbd_X:gbd_p0(int)):gbd_p0(int) = gbd_X}
    gbd_c3 := class<abstract>(gbd_c0){}
    gbd_B1(gbd_X:?int):?int = { var gbd_Y:?int = gbd_X; set gbd_Y = gbd_X; gbd_Y }

# Generated program 17:3
gbd_g3 := module:
    gbd_B0(gbd_X:[int]gbd_c0, gbd_K:int):?gbd_c0 = { if (gbd_V := gbd_X[gbd_K]) then option{gbd_V} else false }
    gbd_O2(gbd_X:gbd_p0(int)):int = 1
    gbd_O2(gbd_X:int):int = 2
    gbd_B2(gbd_X:gbd_p0(int), gbd_Y:int):int = gbd_O2(gbd_X) + gbd_O2(gbd_Y)
    gbd_i1 := interface(gbd_q0(type{_(:gbd_c0):gbd_c1})){gbd_M:gbd_p0(gbd_q1(int))}
    gbd_a0 := tuple(int, gbd_q1(gbd_c1))
    gbd_v4(t:type) := union{gbd_Some : t, gbd_None : void}
    gbd_B4(gbd_X:gbd_v4(tuple(int, logic))):?tuple(int, logic) =
        case (gbd_X):
            gbd_v4(tuple(int, logic)).gbd_Some(gbd_Y : tuple(int, logic)) => option{gbd_Y}
            gbd_v4(tuple(int, logic)).gbd_None() => false
    gbd_M4(gbd_X:tuple(int, logic)):gbd_v4(tuple(int, logic)) = gbd_v4(tuple(int, logic)).gbd_Some(gbd_X)
    gbd_c1 := class(gbd_q1(gbd_i1)){gbd_V<override>:gbd_a1}
    gbd_a1 := int
    gbd_c0 := class{gbd_M:gbd_i0, gbd_N(gbd_X:type{_(:int):gbd_c0}):type{_(:int):gbd_c0} = gbd_X, gbd_W(gbd_X:gbd_q1(int)):gbd_q1(int) = gbd_X}
    gbd_i0 := interface{gbd_V:gbd_c0}
    gbd_q1(t:type) := interface{gbd_V:gbd_a1}
    gbd_B1(gbd_X:gbd_i1, gbd_Y:gbd_c0):tuple(gbd_i1, gbd_c0) = (gbd_X, gbd_Y)
    gbd_q0(t:type) := interface(gbd_q1(gbd_i1)){gbd_N:gbd_q0(t), gbd_W:gbd_a0}
    gbd_F0(gbd_X:u where u:subtype(gbd_a1)):gbd_a1 = gbd_X
    gbd_p0(t:type) := class{gbd_M:gbd_p0(t), gbd_N:[]int = array{}}
    gbd_B3(gbd_X:[]gbd_q1(gbd_q1(gbd_a1))):[]gbd_a1 = for (gbd_Y : gbd_X) { gbd_Y.gbd_V }

# Generated program 17:4
gbd_g4 := module:
    gbd_p1(t:type) := class<unique>(gbd_q0(gbd_c3)){}
    gbd_p0(t:type) := class<abstract>{gbd_V:gbd_c2, gbd_W(gbd_X:gbd_q0(gbd_c2)):gbd_q0(gbd_c2) = gbd_X}
    gbd_i0 := interface(gbd_q1(gbd_p0(gbd_c2)), gbd_q0(gbd_p1(gbd_a1))){gbd_M(gbd_X:gbd_c2):gbd_c2, gbd_V(gbd_X:gbd_c3):gbd_c3}
    gbd_F1(gbd_X:u where u:subtype(int)):u = gbd_X
    gbd_B0(gbd_X:[]?gbd_c3):[]gbd_c3 = for (gbd_Y : gbd_X, gbd_Z := gbd_Y?) { gbd_Z }
    gbd_B3():gbd_c0 = gbd_c0{}
    gbd_a0 := gbd_q0(gbd_c2)
    gbd_c2 := class<final>(gbd_q0(gbd_c3)){gbd_M:?int = false, gbd_V:gbd_c1, gbd_N(gbd_X:gbd_q0(int)):gbd_q0(int) = gbd_X}
    gbd_D0:?gbd_q1(type{_(:gbd_a1):gbd_i0}) = false
    gbd_F2(gbd_X:u where u:subtype(gbd_q1(gbd_c0))):u = gbd_X
    gbd_c0 := class{gbd_M(gbd_X:gbd_p1(gbd_c3)):gbd_p1(gbd_c3) = gbd_X}
    gbd_c3 := class<final>{}
    gbd_c1 := class(gbd_p1(gbd_q0(gbd_i0)), gbd_q0(gbd_c0)){gbd_M(gbd_X:gbd_c3):gbd_c3 = gbd_X, gbd_V:gbd_c2, gbd_W(gbd_X:gbd_c2):gbd_c2 = gbd_X}
    gbd_q0(t:type) := interface{}
    gbd_F3(gbd_X:[]gbd_p1(gbd_c1)):any = gbd_X
    gbd_B2(gbd_X:gbd_q0(gbd_c3), gbd_Y:gbd_q0(gbd_c3), gbd_C:logic):gbd_q0(gbd_c3) = if (gbd_C?) then gbd_X else gbd_Y
    gbd_a1 := gbd_i0
    gbd_B1(gbd_X:gbd_c2):gbd_c1 = gbd_c1{gbd_V := gbd_X}
    gbd_q1(t:type) := interface(gbd_q0(gbd_a0)){}

# Generated program 17:7
gbd_g7 := module:
    gbd_D3:?gbd_c1 = false
    gbd_F2(gbd_X:gbd_c0, gbd_Y:gbd_c2):gbd_c2 = gbd_Y
    gbd_a0 := gbd_c1
    gbd_i2 := interface(gbd_i0){gbd_M:?gbd_c1, gbd_W(gbd_X:gbd_i0):gbd_i0, gbd_N:gbd_i1}
    gbd_c2 := class{}
    gbd_B0(gbd_X:[int]gbd_i1, gbd_K:int):?gbd_i1 = { if (gbd_V := gbd_X[gbd_K]) then option{gbd_V} else false }
    gbd_D0:?gbd_c1 = false
    gbd_q0(t:type) := interface(gbd_i0){gbd_V:int = 0}
    gbd_w1 := union{gbd_A : gbd_q0(gbd_q0(int)), gbd_B : ?gbd_c3}
    gbd_M1(gbd_X:gbd_q0(gbd_q0(int)), gbd_Y:?gbd_c3, gbd_C:logic):gbd_w1 = if (gbd_C?) then gbd_w1.gbd_A(gbd_X) else gbd_w1.gbd_B(gbd_Y)
    gbd_F1(gbd_X:tuple(gbd_c1, gbd_c1)):any = gbd_X
    gbd_s0 := struct{gbd_X:?int}
    gbd_c3 := class(gbd_c2){gbd_W:gbd_i2}
    gbd_i0 := interface{}
    gbd_c1 := class<unique>(gbd_c2){}
    gbd_c0 := class<unique>(gbd_c3, gbd_i1){}
    gbd_i1 := interface(gbd_i0){}

# Generated program 17:8
gbd_g8 := module:
    gbd_B1(gbd_X:[]int, gbd_Y:[]int):[]int = gbd_X + gbd_Y
    gbd_i1 := interface{gbd_W(gbd_X:tuple(int, gbd_i0)):tuple(int, gbd_i0), gbd_V(gbd_X:gbd_a0):gbd_a0}
    gbd_c0 := class<final>{}
    gbd_a0 := [int][int]gbd_c0
    gbd_i2 := interface(gbd_q0(int)){}
    gbd_F0(gbd_X:gbd_c0):any = gbd_X
    gbd_F1(gbd_X:?gbd_i0):?gbd_i0 = gbd_X
    gbd_i0 := interface{gbd_M:?gbd_q0(gbd_a0) = false, gbd_N:gbd_q0([]int)}
    gbd_B0(gbd_X:gbd_i1, gbd_Y:gbd_a0):gbd_a0 = { gbd_L := gbd_X; gbd_L.gbd_V(gbd_Y) }
    gbd_B2(gbd_X:[]gbd_q0(type{_(:gbd_i2):gbd_i1}), gbd_Y:?gbd_c0):[]?gbd_c0 = for (gbd_Z : gbd_X) { gbd_Z.gbd_W(gbd_Y) }
    gbd_q0(t:type) := interface{gbd_W(gbd_X:?gbd_c0):?gbd_c0, gbd_V:gbd_q0(t), gbd_M:gbd_i1}
    gbd_F2(gbd_X:[]gbd_q0(int), gbd_Y:int):int = gbd_Y
    gbd_B3(gbd_X:[]gbd_q0(gbd_c0), gbd_Y:[]gbd_q0(gbd_c0)):[]gbd_q0(gbd_c0) = gbd_X + gbd_Y

# Generated program 17:10
gbd_g10 := module:
    gbd_B1(gbd_X:[]int):[]int = for (gbd_Y : gbd_X) { gbd_Y }
    gbd_B2(gbd_X:[int]gbd_i1, gbd_K:int):?gbd_i1 = { if (gbd_V := gbd_X[gbd_K]) then option{gbd_V} else false }
    gbd_a0 := gbd_i1
    gbd_B0(gbd_X:?[int]int, gbd_Y:?[int]int):[]?[int]int = array{gbd_X, gbd_Y}
    gbd_q1(t:type) := interface{gbd_V:gbd_c0, gbd_N(gbd_X:gbd_i1):gbd_i1}
    gbd_F0(gbd_X:u where u:subtype(gbd_c0)):gbd_c0 = gbd_X
    gbd_D1:?gbd_i0 = false
    gbd_c0 := class(gbd_i0){gbd_V<override>:gbd_i0, gbd_W<override>(gbd_X:gbd_c0):gbd_c0 = gbd_X}
    gbd_i0 := interface{gbd_M:gbd_a0, gbd_W(gbd_X:gbd_c0):gbd_c0, gbd_V:gbd_i0}
    gbd_q0(t:type) := interface(gbd_q1(gbd_c0)){}
    gbd_i1 := interface(gbd_q1(?gbd_a0)){gbd_M(gbd_X:type{_(:int):gbd_i1}):type{_(:int):gbd_i1}}

# Generated program 17:11
gbd_g11 := module:
    gbd_a1 := [int][int]gbd_c2
    gbd_p0(t:type) := class{gbd_M:t, gbd_V(gbd_X:?t):?t = gbd_X, gbd_W(gbd_X:t):t = gbd_X}
    gbd_i1 := interface(gbd_i0){gbd_W(gbd_X:type{_(:gbd_c0):int}):type{_(:gbd_c0):int}}
    gbd_B3(gbd_X:gbd_c1):gbd_c0 = gbd_c0{gbd_V := gbd_X}
    gbd_c1 := class(gbd_i1){gbd_V<override>:gbd_c1, gbd_M<override>:int = 0, gbd_W<override>(gbd_X:type{_(:gbd_c0):int}):type{_(:gbd_c0):int} = gbd_X}
    (gbd_X:gbd_a1).gbd_E0():gbd_a1 = gbd_X
    gbd_B0(gbd_Y:gbd_a1):gbd_a1 = gbd_Y.gbd_E0()
    gbd_i0 := interface{gbd_M:int, gbd_N:[int]tuple(gbd_a0, int) = map{}, gbd_V:gbd_c1}
    gbd_B1(gbd_X:[]logic, gbd_Y:logic):[]logic = for (gbd_Z : gbd_X, gbd_Z = gbd_Y) { gbd_Z }
    gbd_F0(gbd_X:gbd_a0):gbd_a0 = gbd_X
    gbd_c0 := class(gbd_i1){gbd_N<override>:[int]tuple(gbd_a0, int) = map{}, gbd_M<override>:int = 0, gbd_W<override>(gbd_X:type{_(:gbd_c0):int}):type{_(:gbd_c0):int} = gbd_X}
    gbd_c2 := class<final>(gbd_i0){gbd_V<override>:gbd_c1, gbd_W:?gbd_a1 = false}
    gbd_B2(gbd_X:gbd_c0, gbd_Y:gbd_i1):[]gbd_i1 = array{gbd_X, gbd_Y}
    gbd_a0 := int

# Generated program 17:13
gbd_g13 := module:
    gbd_B4(gbd_X:gbd_c0):[int][int]gbd_s0 = { gbd_L := gbd_X.gbd_N; gbd_L }
    gbd_p0(t:type) := class<abstract>(gbd_c0){}
    gbd_B0(gbd_X:int, gbd_Y:int):[]int = array{gbd_X, gbd_Y}
    gbd_F0(gbd_X:[int]gbd_c0, gbd_Y:int):int = gbd_Y
    gbd_i0 := interface{gbd_M:int = 0}
    gbd_B2(gbd_X:gbd_s0, gbd_Y:gbd_s0):[]gbd_s0 = array{gbd_X, gbd_Y}
    gbd_i1 := interface{gbd_N(gbd_X:?gbd_i1):?gbd_i1, gbd_M:[int]gbd_i0, gbd_W:gbd_i1}
    gbd_B1(gbd_X:?gbd_p0([int]gbd_s0), gbd_D:gbd_p0([int]gbd_s0)):gbd_p0([int]gbd_s0) = if (gbd_Y := gbd_X?) then gbd_Y else gbd_D
    gbd_B3(gbd_X:[]int, gbd_Y:int):[]int = for (gbd_Z : gbd_X, gbd_Z = gbd_Y) { gbd_Z }
    gbd_s0 := struct{gbd_X:gbd_c0}
    gbd_c0 := class<unique>{gbd_N:[int][int]gbd_s0 = map{}, gbd_W(gbd_X:int):int = gbd_X, gbd_M(gbd_X:type{_(:int):int}):type{_(:int):int} = gbd_X}

# Generated program 17:15
gbd_g15 := module:
    gbd_c0 := class(gbd_i0){gbd_W:gbd_q0(?gbd_c0), gbd_M:?[]int = false, gbd_N:tuple(int, []gbd_i1)}
    gbd_i0 := interface{}
    gbd_u1 := union{gbd_A : int, gbd_B : logic, gbd_N : void}
    gbd_B1(gbd_X:gbd_u1):int =
        case (gbd_X):
            gbd_u1.gbd_A(gbd_Y : int) => 1
            gbd_u1.gbd_B(gbd_Z : logic) => 2
            gbd_u1.gbd_N() => 0
    gbd_M1(gbd_X:int):gbd_u1 = gbd_u1.gbd_A(gbd_X)
    gbd_i1 := interface{gbd_N(gbd_X:gbd_i1):gbd_i1, gbd_V(gbd_X:int):int}
    gbd_B0(gbd_X:gbd_i0, gbd_Y:gbd_a0):tuple(gbd_i0, gbd_a0) = (gbd_X, gbd_Y)
    gbd_F0(gbd_X:gbd_s0, gbd_Y:gbd_i1):any = gbd_Y
    gbd_a0 := int
    gbd_B3(gbd_X:[int]gbd_q0([]gbd_a0), gbd_K:int):?gbd_q0([]gbd_a0) = { if (gbd_V := gbd_X[gbd_K]) then option{gbd_V} else false }
    gbd_s0 := struct{gbd_X:int}
    gbd_q0(t:type) := interface{}
    gbd_B2(gbd_X:[]?[]gbd_s0):[]?[]gbd_s0 = for (gbd_Y : gbd_X) { gbd_Y }

# Generated program 17:16
gbd_g16 := module:
    gbd_F3(gbd_X:gbd_p0(gbd_c0)):any = gbd_X
    gbd_B0(gbd_X:[]gbd_c0, gbd_Y:gbd_c0):[]gbd_c0 = for (gbd_Z : gbd_X, gbd_Z = gbd_Y) { gbd_Z }
    gbd_F2(gbd_X:[int][int]gbd_c0, gbd_Y:tuple([]gbd_c0, int)):tuple([]gbd_c0, int) = gbd_Y
    gbd_D1:?[int]gbd_i0 = false
    gbd_a1 := ?tuple(gbd_c0, gbd_c0)
    gbd_a0 := int
    gbd_p0(t:type) := class<unique>{gbd_M(gbd_X:gbd_p0(t)):gbd_p0(t) = gbd_X, gbd_V:int = 0, gbd_W:int = 0}
    gbd_B1(gbd_X:tuple([int]gbd_c0, gbd_a0)):tuple([int]gbd_c0, gbd_a0) = { gbd_Y:tuple([int]gbd_c0, gbd_a0) = gbd_X; gbd_Y }
    gbd_i0 := interface{}
    gbd_F0(gbd_X:[]gbd_a1, gbd_Y:[]gbd_a1):[]any = if (gbd_Y.Length > 0) then gbd_X else gbd_Y
    gbd_c0 := class<unique>{gbd_M:gbd_a1, gbd_V(gbd_X:gbd_p0(gbd_c0)):gbd_p0(gbd_c0) = gbd_X, gbd_N(gbd_X:?gbd_i0):?gbd_i0 = gbd_X}

# Generated program 17:17
gbd_g17 := module:
    gbd_p0(t:type) := class(gbd_q0(int)){gbd_N(gbd_X:gbd_c0):gbd_c0 = gbd_X, gbd_M:gbd_i0}
    gbd_i0 := interface{gbd_M:gbd_c2, gbd_V(gbd_X:gbd_c3):gbd_c3}
    gbd_B4(gbd_X:[]tuple(gbd_p0(gbd_c2), gbd_c1)):[]tuple(gbd_p0(gbd_c2), gbd_c1) = for (gbd_Y : gbd_X) { gbd_Y }
    gbd_c0 := class<abstract>(gbd_i1){gbd_W<override>(gbd_X:gbd_c0):gbd_c0 = gbd_X, gbd_V<override>:gbd_c1}
    gbd_c2 := class<final>{gbd_V:gbd_c1, gbd_W:gbd_c3}
    gbd_q0(t:type) := interface{gbd_W:[int]tuple(int, gbd_i0)}
    gbd_F1(gbd_X:gbd_c2):any = gbd_X
    gbd_c1 := class<unique>(gbd_i0){gbd_W(gbd_X:[int]gbd_c0):[int]gbd_c0 = gbd_X, gbd_M<override>:gbd_c2, gbd_V<override>(gbd_X:gbd_c3):gbd_c3 = gbd_X}
    gbd_p1(t:type) := class(gbd_c3, gbd_q0(gbd_c3)){}
    gbd_B0(gbd_X:?gbd_p1(gbd_p0(gbd_i0)), gbd_D:gbd_p1(gbd_p0(gbd_i0))):gbd_p1(gbd_p0(gbd_i0)) = if (gbd_Y := gbd_X?) then gbd_Y else gbd_D
    gbd_i1 := interface{gbd_V:gbd_c1, gbd_W(gbd_X:gbd_c0):gbd_c0, gbd_N:gbd_q0(gbd_i1)}
    gbd_w3 := union{gbd_A : gbd_c1, gbd_B : gbd_q0(gbd_c1)}
    gbd_M3(gbd_X:gbd_c1, gbd_Y:gbd_q0(gbd_c1), gbd_C:logic):gbd_w3 = if (gbd_C?) then gbd_w3.gbd_A(gbd_X) else gbd_w3.gbd_B(gbd_Y)
    gbd_B1(gbd_X:gbd_c3):gbd_c3 = { gbd_Y:gbd_c3 = gbd_X; gbd_Y }
    gbd_B2(gbd_X:[]gbd_p1(gbd_p1(int))):[]gbd_i1 = for (gbd_Y : gbd_X) { gbd_Y.gbd_M }
    gbd_c3 := class{gbd_M:gbd_i1}
    gbd_F0(gbd_X:u where u:subtype(??gbd_i1)):??gbd_i1 = gbd_X

# Generated program 17:21
gbd_g21 := module:
    gbd_c0 := class(gbd_c1, gbd_i0){gbd_V<override>:gbd_c2, gbd_W<override>(gbd_X:gbd_c0):gbd_c0 = gbd_X}
    gbd_q0(t:type) := interface(gbd_i1){gbd_M(gbd_X:tuple(gbd_a0, gbd_a0)):tuple(gbd_a0, gbd_a0), gbd_N(gbd_X:gbd_q0(t)):gbd_q0(t)}
    gbd_p0(t:type) := class{gbd_W:int = 0, gbd_N(gbd_X:int):int = gbd_X}
    gbd_B2(gbd_X:[]gbd_p0(?gbd_i1), gbd_Y:[]gbd_p0(?gbd_i1)):[]gbd_p0(?gbd_i1) = gbd_X + gbd_Y
    gbd_F0(gbd_X:gbd_c1):any = gbd_X
    gbd_i1 := interface(gbd_i0){gbd_W:gbd_c2}
    gbd_B0(gbd_X:?gbd_a0, gbd_D:gbd_a0):gbd_a0 = gbd_X? or gbd_D
    gbd_p1(t:type) := class(gbd_p0([int]gbd_i0), gbd_i0){gbd_W<override>:int, gbd_V(gbd_X:gbd_p0(int)):gbd_p0(int) = gbd_X}
    gbd_a0 := gbd_p1(gbd_p1(int))
    gbd_v1(t:type) := union{gbd_Some : t, gbd_None : void}
    gbd_M1(gbd_X:[]tuple(gbd_a1, gbd_c0)):gbd_v1([]tuple(gbd_a1, gbd_c0)) = gbd_v1([]tuple(gbd_a1, gbd_c0)).gbd_Some(gbd_X)
    gbd_i0 := interface{}
    gbd_c2 := class<final>(gbd_c1){gbd_M:gbd_c2, gbd_N<override>:gbd_a1, gbd_V<override>:gbd_c2}
    gbd_a1 := [int]gbd_c1
    gbd_c1 := class<unique>{gbd_V:gbd_c2, gbd_N:gbd_a1, gbd_W(gbd_X:gbd_c0):gbd_c0 = gbd_X}

# Generated program 17:22
gbd_g22 := module:
    gbd_F0(gbd_X:gbd_c0):int = gbd_X.gbd_M
    gbd_B0(gbd_X:[int][]int):[][]int = for (gbd_K -> gbd_V : gbd_X) { gbd_V }
    gbd_p0(t:type) := class{gbd_W:t, gbd_M:[int]gbd_i0 = map{}, gbd_V:?tuple(gbd_i0, gbd_c0) = false}
    gbd_c0 := class<abstract>{gbd_W:[int]gbd_s0 = map{}, gbd_M:int, gbd_N:int = 0}
    gbd_B1(gbd_X:gbd_s0):gbd_s0 = { gbd_Y:gbd_s0 = gbd_X; gbd_Y }
    gbd_i0 := interface{gbd_N(gbd_X:gbd_i0):gbd_i0}
    gbd_B2(gbd_X:?gbd_i0, gbd_D:gbd_i0):gbd_i0 = if (gbd_Y := gbd_X?) then gbd_Y else gbd_D
    gbd_B3(gbd_X:gbd_c0):gbd_c0 = { var gbd_Y:gbd_c0 = gbd_X; set gbd_Y = gbd_X; gbd_Y }
    gbd_s0 := struct{gbd_X:[]int}

# Generated program 17:23
gbd_g23 := module:
    gbd_B0(gbd_X:[][int]gbd_c0):[][int]gbd_c0 = { gbd_Y:[][int]gbd_c0 = gbd_X; gbd_Y }
    gbd_F0(gbd_X:u where u:subtype(gbd_c0)):gbd_c0 = gbd_X
    gbd_c0 := class{gbd_N:[int][]gbd_c0 = map{}, gbd_M:gbd_i1, gbd_V(gbd_X:?gbd_c0):?gbd_c0 = gbd_X}
    gbd_B3(gbd_X:tuple(gbd_c0, gbd_i1)):gbd_c0 = gbd_X(0)
    gbd_p0(t:type) := class<unique>(gbd_c0){}
    gbd_B2(gbd_X:[int]gbd_c0):[int]gbd_c0 = { var gbd_Y:[int]gbd_c0 = gbd_X; set gbd_Y = gbd_X; gbd_Y }
    gbd_F1(gbd_X:gbd_i1):gbd_c0 = gbd_X.gbd_M
    gbd_B1(gbd_X:tuple(gbd_c0, [int]gbd_c0)):gbd_c0 = gbd_X(0)
    gbd_i1 := interface{gbd_M:gbd_c0}
    gbd_i0 := interface(gbd_i1){gbd_N:gbd_c0, gbd_W:gbd_c0, gbd_V:int = 0}

# Generated program 17:26
gbd_g26 := module:
    gbd_B2(gbd_X:int, gbd_Y:gbd_c1):tuple(int, gbd_c1) = (gbd_X, gbd_Y)
    gbd_c0 := class<castable>{gbd_W(gbd_X:gbd_p0(gbd_i2)):gbd_p0(gbd_i2) = gbd_X}
    gbd_a0 := gbd_q0(gbd_p0(gbd_c2))
    gbd_c2 := class(gbd_c0){gbd_N:[int]gbd_a0 = map{}, gbd_W<override>(gbd_X:gbd_p0(gbd_i2)):gbd_p0(gbd_i2) = gbd_X, gbd_V(gbd_X:gbd_c1):gbd_c1 = gbd_X}
    gbd_F2(gbd_X:gbd_i0):gbd_i0 = gbd_X
    gbd_D0:?[int]gbd_c2 = false
    gbd_c1 := class(gbd_i0){gbd_N:tuple(int, gbd_c0), gbd_V<override>:gbd_c1, gbd_W<override>(gbd_X:[]gbd_i1):[]gbd_i1 = gbd_X}
    gbd_B1(gbd_X:gbd_c1):gbd_c1 = { gbd_Y:gbd_c1 = gbd_X; gbd_Y }
    gbd_v3(t:type) := union{gbd_Some : t, gbd_None : void}
    gbd_M3(gbd_X:gbd_a0):gbd_v3(gbd_a0) = gbd_v3(gbd_a0).gbd_Some(gbd_X)
    gbd_B0(gbd_X:[]gbd_p0(gbd_i1)):[]gbd_c0 = for (gbd_Y : gbd_X) { gbd_Y.gbd_V }
    gbd_i1 := interface{gbd_W(gbd_X:gbd_p0(gbd_c1)):gbd_p0(gbd_c1), gbd_M:gbd_a0}
    gbd_q0(t:type) := interface{gbd_W(gbd_X:gbd_p0(gbd_i0)):gbd_p0(gbd_i0), gbd_M(gbd_X:gbd_p0(gbd_c2)):gbd_p0(gbd_c2), gbd_N(gbd_X:gbd_p0(gbd_i2)):gbd_p0(gbd_i2)}
    gbd_F1(gbd_X:gbd_c2, gbd_Y:gbd_c1):gbd_c1 = gbd_X.gbd_V(gbd_Y)
    gbd_i0 := interface{gbd_M:gbd_c0, gbd_V:gbd_c1, gbd_W(gbd_X:[]gbd_i1):[]gbd_i1}
    gbd_p0(t:type) := class{gbd_N:t, gbd_V:gbd_c0, gbd_M:t}
    gbd_i2 := interface(gbd_i0){}

# Generated program 17:27
gbd_g27 := module:
    gbd_a0 := tuple(gbd_c1, gbd_s0)
    gbd_F2(gbd_X:[]gbd_a0, gbd_Y:[]gbd_a0):[]gbd_a0 = if (gbd_Y.Length > 0) then gbd_X else gbd_Y
    gbd_B0(gbd_X:gbd_c0):gbd_c0 = { var gbd_Y:gbd_c0 = gbd_X; set gbd_Y = gbd_X; gbd_Y }
    gbd_q1(t:type) := interface{gbd_W:gbd_a1, gbd_N:gbd_q0(gbd_c0)}
    gbd_D0:?gbd_q1(gbd_c1) = false
    gbd_B1(gbd_X:int):gbd_c3 = gbd_c3{gbd_M := gbd_X}
    gbd_q0(t:type) := interface{gbd_W:gbd_c2, gbd_M(gbd_X:int):int, gbd_N:gbd_p0(tuple(gbd_c2, gbd_s0))}
    gbd_p0(t:type) := class<unique>(gbd_c2){gbd_V<override>(gbd_X:int):int = gbd_X}
    gbd_c1 := class<unique>{gbd_M:int = 0}
    gbd_B3(gbd_X:tuple(gbd_a1, [int]gbd_c1)):?tuple(gbd_a1, [int]gbd_c1) = option{gbd_X}
    gbd_F1(gbd_X:[int]gbd_s0, gbd_Y:gbd_q1(gbd_c0)):gbd_q1(gbd_c0) = gbd_Y
    gbd_c0 := class<castable>(gbd_c2){gbd_W<override>:gbd_c3, gbd_N:gbd_c3}
    gbd_s0 := struct{gbd_X:[]int}
    gbd_c2 := class(gbd_c1){gbd_W:gbd_c3, gbd_V(gbd_X:int):int = gbd_X}
    gbd_B2(gbd_X:?int, gbd_D:int):int = if (gbd_Y := gbd_X?) then gbd_Y else gbd_D
    gbd_B4(gbd_X:[int]gbd_p0(gbd_q0(gbd_a0))):[]gbd_p0(gbd_q0(gbd_a0)) = for (gbd_K -> gbd_V : gbd_X) { gbd_V }
    gbd_a1 := gbd_c2
    gbd_c3 := class<final>(gbd_c1){gbd_W:[int]gbd_c3 = map{}, gbd_V(gbd_X:gbd_c2):gbd_c2 = gbd_X, gbd_N(gbd_X:gbd_s0):gbd_s0 = gbd_X}

# Generated program 17:28
gbd_g28 := module:
    gbd_v0(t:type) := union{gbd_Some : t, gbd_None : void}
    gbd_B0(gbd_X:gbd_v0(int)):?int =
        case (gbd_X):
            gbd_v0(int).gbd_Some(gbd_Y : int) => option{gbd_Y}
            gbd_v0(int).gbd_None() => false
    gbd_M0(gbd_X:int):gbd_v0(int) = gbd_v0(int).gbd_Some(gbd_X)
    gbd_i0 := interface{gbd_V:gbd_c0, gbd_N(gbd_X:gbd_a0):gbd_a0, gbd_M:gbd_c0}
    gbd_D1:?type{_(:gbd_i0):gbd_q0(gbd_i1)} = false
    gbd_F0(gbd_X:gbd_p0(gbd_p0(gbd_c0)), gbd_Y:gbd_a0):gbd_a0 = gbd_X.gbd_N(gbd_Y)
    gbd_B1(gbd_X:gbd_q0(type{_(:gbd_a0):gbd_c0}), gbd_Y:gbd_c0):tuple(gbd_q0(type{_(:gbd_a0):gbd_c0}), gbd_c0) = (gbd_X, gbd_Y)
    gbd_i2 := interface(gbd_i0){}
    gbd_i1 := interface(gbd_i0){}
    gbd_p0(t:type) := class<unique>(gbd_i0){gbd_W(gbd_X:[int]gbd_c0):[int]gbd_c0 = gbd_X, gbd_N<override>(gbd_X:gbd_a0):gbd_a0 = gbd_X}
    gbd_F3(gbd_X:tuple(gbd_a0, gbd_p0(int))):tuple(gbd_a0, gbd_p0(int)) = gbd_X
    gbd_B3(gbd_X:?tuple(tuple(gbd_i0, gbd_c0), ?int), gbd_D:tuple(tuple(gbd_i0, gbd_c0), ?int)):tuple(tuple(gbd_i0, gbd_c0), ?int) = if (gbd_Y := gbd_X?) then gbd_Y else gbd_D
    gbd_F2(gbd_X:gbd_q0(tuple(gbd_a0, int))):any = gbd_X
    gbd_q0(t:type) := interface(gbd_i1){}
    gbd_a0 := ?gbd_q0(gbd_i2)
    gbd_c0 := class(gbd_i2){gbd_V<override>:gbd_c0, gbd_N<override>(gbd_X:gbd_a0):gbd_a0 = gbd_X}
    gbd_B2(gbd_X:int, gbd_Y:int, gbd_C:logic):int = if (gbd_C?) then gbd_X else gbd_Y

# Generated program 17:29
gbd_g29 := module:
    gbd_c2 := class<castable>(gbd_c0){gbd_W<override>(gbd_X:gbd_c0):gbd_c0 = gbd_X, gbd_M(gbd_X:gbd_c2):gbd_c2 = gbd_X, gbd_N:gbd_a0}
    gbd_i0 := interface{gbd_W:gbd_s0, gbd_V(gbd_X:gbd_i0):gbd_i0, gbd_N(gbd_X:gbd_c0):gbd_c0}
    gbd_B2(gbd_X:gbd_c2, gbd_Y:gbd_c2):[]gbd_c2 = array{gbd_X, gbd_Y}
    gbd_a0 := gbd_c2
    gbd_v0(t:type) := union{gbd_Some : t, gbd_None : void}
    gbd_B0(gbd_X:gbd_v0(logic)):?logic =
        case (gbd_X):
            gbd_v0(logic).gbd_Some(gbd_Y : logic) => option{gbd_Y}
            gbd_v0(logic).gbd_None() => false
    gbd_M0(gbd_X:logic):gbd_v0(logic) = gbd_v0(logic).gbd_Some(gbd_X)
    gbd_c1 := class<final>(gbd_i0){gbd_V<override>(gbd_X:gbd_i0):gbd_i0 = gbd_X, gbd_N<override>(gbd_X:gbd_c0):gbd_c0 = gbd_X}
    gbd_B1(gbd_X:int, gbd_Y:int):[]int = array{gbd_X, gbd_Y}
    gbd_F1(gbd_X:[][int]gbd_c2, gbd_Y:[][int]gbd_c2):[][int]gbd_c2 = if (gbd_Y.Length > 0) then gbd_X else gbd_Y
    gbd_F0(gbd_X:[]gbd_i0, gbd_Y:[]gbd_i0):[]any = if (gbd_Y.Length > 0) then gbd_X else gbd_Y
    gbd_c0 := class{gbd_W(gbd_X:gbd_c0):gbd_c0 = gbd_X}
    gbd_B3(gbd_X:[int]gbd_c0):[]gbd_c0 = for (gbd_K -> gbd_V : gbd_X) { gbd_V }
    gbd_s0 := struct{gbd_X:[]int}
    gbd_B4():gbd_c0 = gbd_c0{}
    gbd_q0(t:type) := interface{gbd_V:gbd_q0(t), gbd_W(gbd_X:gbd_c2):gbd_c2, gbd_N:gbd_q0(t)}

# Generated program 17:30
gbd_g30 := module:
    gbd_a1 := []gbd_c0
    gbd_c0 := class<abstract>(gbd_p0(gbd_c0)){gbd_M:gbd_c1, gbd_N<override>(gbd_X:int):int = gbd_X, gbd_W<override>(gbd_X:gbd_c2):gbd_c2 = gbd_X}
    gbd_F2(gbd_X:u where u:subtype(gbd_c2)):u = gbd_X
    gbd_F0(gbd_X:u where u:subtype([]gbd_q0(gbd_c1))):u = gbd_X
    gbd_q0(t:type) := interface{gbd_N(gbd_X:gbd_q0(t)):gbd_q0(t), gbd_V:gbd_c0}
    gbd_a0 := gbd_p0(tuple(int, gbd_c2))
    gbd_c2 := class<final>{}
    gbd_B0(gbd_X:?gbd_c2, gbd_D:gbd_c2):gbd_c2 = if (gbd_Y := gbd_X?) then gbd_Y else gbd_D
    gbd_B1(gbd_X:[]?gbd_c2):[]gbd_c2 = for (gbd_Y : gbd_X, gbd_Z := gbd_Y?) { gbd_Z }
    gbd_c1 := class<final>{gbd_M:gbd_c2}
    gbd_F1(gbd_X:gbd_c0, gbd_Y:int):int = gbd_X.gbd_N(gbd_Y)
    gbd_p0(t:type) := class<abstract>{gbd_N(gbd_X:int):int = gbd_X, gbd_W(gbd_X:gbd_c2):gbd_c2 = gbd_X}

# Generated program 17:32
gbd_g32 := module:
    gbd_c1 := class<unique>(gbd_p0(?gbd_a1)){gbd_M<override>(gbd_X:gbd_c1):gbd_c1 = gbd_X, gbd_N<override>(gbd_X:gbd_s0):gbd_s0 = gbd_X, gbd_W<override>:?gbd_c2 = false}
    gbd_O2(gbd_X:gbd_q0(gbd_c3)):int = 1
    gbd_O2(gbd_X:int):int = 2
    gbd_B2(gbd_X:gbd_q0(gbd_c3), gbd_Y:int):int = gbd_O2(gbd_X) + gbd_O2(gbd_Y)
    gbd_B0(gbd_X:[]gbd_c0):[]gbd_c0 = { var gbd_Y:[]gbd_c0 = gbd_X; set gbd_Y = gbd_X; gbd_Y }
    gbd_p0(t:type) := class(gbd_c2){gbd_M<override>(gbd_X:gbd_c1):gbd_c1 = gbd_X}
    gbd_q1(t:type) := interface(gbd_i1){gbd_V:?gbd_c2}
    gbd_F1(gbd_X:gbd_c0, gbd_Y:?int):?int = gbd_X.gbd_V(gbd_Y)
    gbd_c0 := class<final>{gbd_V(gbd_X:?int):?int = gbd_X}
    gbd_F0(gbd_X:gbd_q1(gbd_c0)):gbd_q1(gbd_c0) = gbd_X
    gbd_a0 := gbd_c3
    gbd_s0 := struct{gbd_X:gbd_c1}
    gbd_c3 := class<final>(gbd_q0(gbd_c0)){gbd_M:gbd_c3}
    gbd_i1 := interface{gbd_N(gbd_X:gbd_s0):gbd_s0, gbd_M(gbd_X:gbd_c1):gbd_c1, gbd_W:?gbd_c2}
    gbd_a1 := tuple(gbd_p0(gbd_c3), gbd_c1)
    gbd_i0 := interface{gbd_V:gbd_a1, gbd_N:gbd_q0(gbd_p0(gbd_i0)), gbd_M:gbd_c0}
    gbd_c2 := class<unique>(gbd_i1){gbd_N<override>(gbd_X:gbd_s0):gbd_s0 = gbd_X, gbd_M<override>(gbd_X:gbd_c1):gbd_c1 = gbd_X}
    gbd_B1(gbd_X:[]gbd_s0, gbd_Y:[]gbd_s0):[]gbd_s0 = gbd_X + gbd_Y
    gbd_q0(t:type) := interface{gbd_N:gbd_i0, gbd_W:[int]tuple(gbd_a0, gbd_c2) = map{}}

# Generated program 17:33
gbd_g33 := module:
    gbd_c1 := class{gbd_M(gbd_X:int):int = gbd_X}
    gbd_q1(t:type) := interface{gbd_N:int = 0, gbd_W(gbd_X:gbd_c2):gbd_c2}
    gbd_B3(gbd_X:?gbd_c1, gbd_D:gbd_c1):gbd_c1 = if (gbd_Y := gbd_X?) then gbd_Y else gbd_D
    gbd_w4 := union{gbd_A : gbd_c0, gbd_B : [int]int}
    gbd_M4(gbd_X:gbd_c0, gbd_Y:[int]int, gbd_C:logic):gbd_w4 = if (gbd_C?) then gbd_w4.gbd_A(gbd_X) else gbd_w4.gbd_B(gbd_Y)
    gbd_F1(gbd_X:tuple(gbd_q0(gbd_c3), gbd_i1), gbd_Y:int):int = gbd_Y
    gbd_B2(gbd_X:gbd_c1):gbd_c1 = { var gbd_Y:gbd_c1 = gbd_X; set gbd_Y = gbd_X; gbd_Y }
    gbd_B1(gbd_X:tuple(gbd_q0(gbd_c1), int), gbd_Y:gbd_c0):tuple(tuple(gbd_q0(gbd_c1), int), gbd_c0) = (gbd_X, gbd_Y)
    gbd_c3 := class(gbd_q1(gbd_c2)){gbd_W<override>(gbd_X:gbd_c2):gbd_c2 = gbd_X, gbd_N<override>:int = 0}
    gbd_q0(t:type) := interface(gbd_q1(t)){gbd_V:t}
    gbd_F0(gbd_X:gbd_q1(gbd_q0(gbd_c0))):gbd_q1(gbd_q0(gbd_c0)) = gbd_X
    gbd_u0 := union{gbd_A : int, gbd_B : logic, gbd_N : void}
    gbd_B0(gbd_X:gbd_u0):int =
        case (gbd_X):
            gbd_u0.gbd_A(gbd_Y : int) => 1
            gbd_u0.gbd_B(gbd_Z : logic) => 2
            gbd_u0.gbd_N() => 0
    gbd_M0(gbd_X:int):gbd_u0 = gbd_u0.gbd_A(gbd_X)
    gbd_i1 := interface(gbd_q1(tuple(gbd_c3, gbd_c0))){}
    gbd_c2 := class{gbd_V(gbd_X:tuple(gbd_c3, gbd_c3)):tuple(gbd_c3, gbd_c3) = gbd_X}
    gbd_c0 := class{gbd_W:[]int = array{}}
    gbd_i0 := interface(gbd_q0(int)){}

# Generated program 17:34
gbd_g34 := module:
    gbd_F1(gbd_X:u where u:subtype([]gbd_c2)):[]gbd_c2 = gbd_X
    gbd_c1 := class<abstract>{}
    gbd_i1 := interface(gbd_i0){gbd_V:gbd_c0}
    gbd_B2(gbd_X:[][]int, gbd_D:[]int):[]int = { if (gbd_V := gbd_X[0]) then gbd_V else gbd_D }
    gbd_c0 := class{gbd_W(gbd_X:[int]gbd_s0):[int]gbd_s0 = gbd_X, gbd_V(gbd_X:gbd_c2):gbd_c2 = gbd_X}
    gbd_F0(gbd_X:u where u:subtype(int)):int = gbd_X
    gbd_F2(gbd_X:u where u:subtype(gbd_c1)):u = gbd_X
    gbd_a0 := ?gbd_c0
    gbd_i2 := interface(gbd_i0){}
    gbd_a1 := gbd_i2
    gbd_B1(gbd_X:[int]gbd_c0, gbd_K:int):?gbd_c0 = { if (gbd_V := gbd_X[gbd_K]) then option{gbd_V} else false }
    gbd_B0(gbd_X:gbd_c0, gbd_Y:[int]gbd_s0):[int]gbd_s0 = { gbd_L := gbd_X; gbd_L.gbd_W(gbd_Y) }
    gbd_c2 := class<unique>(gbd_c1){}
    gbd_s0 := struct{gbd_X:gbd_c0}
    gbd_i0 := interface{gbd_W(gbd_X:int):int, gbd_M:gbd_c1, gbd_N:gbd_c1}

# Generated program 17:35
gbd_g35 := module:
    gbd_D3:?gbd_c1 = false
    gbd_c3 := class<final>(gbd_c2){}
    gbd_s0 := struct{gbd_X:?int}
    gbd_c0 := class<abstract>(gbd_c2, gbd_i1){gbd_V(gbd_X:[int]gbd_i0):[int]gbd_i0 = gbd_X, gbd_W(gbd_X:?gbd_c1):?gbd_c1, gbd_N:int = 0}
    gbd_i0 := interface{gbd_M:gbd_i1, gbd_W:?int}
    gbd_F1(gbd_X:gbd_i0):any = gbd_X
    gbd_F0(gbd_X:[]gbd_c2, gbd_Y:[]gbd_c2):[]any = if (gbd_Y.Length > 0) then gbd_X else gbd_Y
    gbd_c1 := class(gbd_c0, gbd_i1){gbd_M:gbd_i2, gbd_W<override>(gbd_X:?gbd_c1):?gbd_c1 = gbd_X}
    (gbd_X:gbd_c2).gbd_E0():gbd_c2 = gbd_X
    gbd_B0(gbd_Y:gbd_c2):gbd_c2 = gbd_Y.gbd_E0()
    gbd_i1 := interface{}
    gbd_B1(gbd_X:[]gbd_c1):[]gbd_i2 = for (gbd_Y : gbd_X) { gbd_Y.gbd_M }
    gbd_i2 := interface{gbd_M(gbd_X:[]gbd_i2):[]gbd_i2, gbd_V(gbd_X:gbd_c0):gbd_c0, gbd_W:gbd_c0}
    gbd_c2 := class{}
    gbd_F2(gbd_X:[][]gbd_i1, gbd_Y:[][]gbd_i1):[][]gbd_i1 = if (gbd_Y.Length > 0) then gbd_X else gbd_Y

# Generated program 17:36
gbd_g36 := module:
    gbd_i0 := interface{gbd_W:int = 0, gbd_N:gbd_i1}
    gbd_B1(gbd_X:gbd_c0, gbd_Y:gbd_c0):[]gbd_c0 = array{gbd_X, gbd_Y}
    gbd_p1(t:type) := class(gbd_c0){}
    gbd_c0 := class<unique>(gbd_i1){gbd_W(gbd_X:gbd_i0):gbd_i0 = gbd_X, gbd_V:int = 0}
    gbd_B2(gbd_X:?type{_(:gbd_c0):gbd_i1}, gbd_D:type{_(:gbd_c0):gbd_i1}):type{_(:gbd_c0):gbd_i1} = gbd_X? or gbd_D
    gbd_F0(gbd_X:int, gbd_Y:[]gbd_p0(gbd_c0)):[]gbd_p0(gbd_c0) = gbd_Y
    gbd_B0(gbd_X:gbd_c0):int = { gbd_L := gbd_X.gbd_V; gbd_L }
    gbd_F1(gbd_X:[][]type{_(:int):gbd_c0}, gbd_Y:[][]type{_(:int):gbd_c0}):[]any = if (gbd_Y.Length > 0) then gbd_X else gbd_Y
    gbd_O3(gbd_X:gbd_p1(int)):int = 1
    gbd_O3(gbd_X:int):int = 2
    gbd_B3(gbd_X:gbd_p1(int), gbd_Y:int):int = gbd_O3(gbd_X) + gbd_O3(gbd_Y)
    gbd_i1 := interface{gbd_N:gbd_c0}
    gbd_p0(t:type) := class<abstract>{gbd_W:tuple(?gbd_c0, gbd_p0(t)), gbd_V(gbd_X:t):t, gbd_N:gbd_i0}

# Generated program 17:38
gbd_g38 := module:
    gbd_i0 := interface{gbd_W(gbd_X:gbd_c1):gbd_c1}
    gbd_w3 := union{gbd_A : gbd_p0(gbd_c1), gbd_B : gbd_c1}
    gbd_M3(gbd_X:gbd_p0(gbd_c1), gbd_Y:gbd_c1, gbd_C:logic):gbd_w3 = if (gbd_C?) then gbd_w3.gbd_A(gbd_X) else gbd_w3.gbd_B(gbd_Y)
    gbd_F2(gbd_X:gbd_c0):gbd_c0 = gbd_X
    gbd_s0 := struct{gbd_X:[]int}
    gbd_F1(gbd_X:gbd_c0, gbd_Y:gbd_c1):gbd_c1 = gbd_X.gbd_N(gbd_Y)
    gbd_B1(gbd_X:[int]int, gbd_Y:[int]int):[][int]int = array{gbd_X, gbd_Y}
    gbd_q1(t:type) := interface(gbd_q0([int]gbd_c0)){}
    gbd_D0:?gbd_q1(gbd_q0(gbd_i2)) = false
    gbd_B2(gbd_X:tuple(gbd_a0, gbd_a1)):tuple(gbd_a0, gbd_a1) = { gbd_Y:tuple(gbd_a0, gbd_a1) = gbd_X; gbd_Y }
    gbd_i2 := interface(gbd_i0){}
    gbd_q0(t:type) := interface{}
    gbd_i1 := interface(gbd_q1(gbd_q0(int)), gbd_q0(gbd_a1)){gbd_N:?[int]int = false}
    gbd_c1 := class<castable>(gbd_q1(gbd_c1)){gbd_W(gbd_X:tuple(int, gbd_i2)):tuple(int, gbd_i2) = gbd_X, gbd_N:gbd_c0, gbd_V(gbd_X:gbd_q1(gbd_a0)):gbd_q1(gbd_a0) = gbd_X}
    gbd_a1 := ?gbd_s0
    gbd_v0(t:type) := union{gbd_Some : t, gbd_None : void}
    gbd_M0(gbd_X:gbd_i2):gbd_v0(gbd_i2) = gbd_v0(gbd_i2).gbd_Some(gbd_X)
    gbd_c0 := class<abstract>{gbd_N(gbd_X:gbd_c1):gbd_c1}
    gbd_p0(t:type) := class<abstract>(gbd_c0){gbd_W:gbd_q1(gbd_c1), gbd_V:gbd_p0(t)}
    gbd_a0 := int

# Generated program 17:39
gbd_g39 := module:
    gbd_c0 := class<unique>{gbd_N:gbd_a0, gbd_M(gbd_X:gbd_a0):gbd_a0 = gbd_X, gbd_V(gbd_X:gbd_a0):gbd_a0 = gbd_X}
    gbd_F2(gbd_X:?gbd_c0):?gbd_c0 = gbd_X
    gbd_B2(gbd_X:int):int = { gbd_Y:int = gbd_X; gbd_Y }
    gbd_u0 := union{gbd_A : gbd_c0, gbd_B : ?int, gbd_N : void}
    gbd_B0(gbd_X:gbd_u0):int =
        case (gbd_X):
            gbd_u0.gbd_A(gbd_Y : gbd_c0) => 1
            gbd_u0.gbd_B(gbd_Z : ?int) => 2
            gbd_u0.gbd_N() => 0
    gbd_M0(gbd_X:gbd_c0):gbd_u0 = gbd_u0.gbd_A(gbd_X)
    gbd_w3 := union{gbd_A : gbd_a0, gbd_B : int}
    gbd_M3(gbd_X:gbd_a0, gbd_Y:int, gbd_C:logic):gbd_w3 = if (gbd_C?) then gbd_w3.gbd_A(gbd_X) else gbd_w3.gbd_B(gbd_Y)
    gbd_F0(gbd_X:gbd_a0):any = gbd_X
    gbd_a1 := [int]int
    gbd_a0 := gbd_c1
    gbd_B1(gbd_X:tuple(tuple(gbd_c1, int), int)):tuple(gbd_c1, int) = gbd_X(0)
    gbd_c1 := class{gbd_M(gbd_X:gbd_a1):gbd_a1 = gbd_X, gbd_N:?int = false, gbd_W:[int]gbd_c0 = map{}}
    gbd_F1(gbd_X:[]gbd_c1, gbd_Y:[]gbd_c1):[]any = if (gbd_Y.Length > 0) then gbd_X else gbd_Y

# Generated program 17:42
gbd_g42 := module:
    gbd_c1 := class(gbd_p0(tuple(gbd_c2, gbd_c2))){gbd_N:gbd_a1}
    gbd_q1(t:type) := interface{gbd_W:int, gbd_N(gbd_X:gbd_c1):gbd_c1, gbd_V(gbd_X:type{_(:t):gbd_c0}):type{_(:t):gbd_c0}}
    gbd_q0(t:type) := interface{gbd_M(gbd_X:int):int, gbd_W(gbd_X:t):t}
    gbd_D1:?int = false
    gbd_B0(gbd_X:[]gbd_c1, gbd_Y:[]gbd_c1):[]gbd_c1 = gbd_X + gbd_Y
    gbd_D3:?gbd_c1 = false
    gbd_F0(gbd_X:gbd_c1):gbd_c1 = gbd_X
    gbd_c2 := class<unique>{gbd_N:gbd_a1}
    gbd_B1(gbd_X:[]gbd_c0, gbd_Y:gbd_c0):[]gbd_c0 = for (gbd_Z : gbd_X, gbd_Z = gbd_Y) { gbd_Z }
    gbd_a0 := gbd_c0
    gbd_c0 := class<unique>(gbd_p0(gbd_p0(int))){gbd_N:gbd_c1, gbd_M(gbd_X:gbd_c0):gbd_c0 = gbd_X, gbd_V:?[]gbd_c1 = false}
    gbd_F2(gbd_X:int):any = gbd_X
    gbd_a1 := ?gbd_p0(int)
    gbd_p0(t:type) := class{gbd_W:gbd_c2}

# Generated program 17:43
gbd_g43 := module:
    gbd_i1 := interface{gbd_M(gbd_X:?gbd_c0):?gbd_c0}
    gbd_c0 := class{gbd_W:gbd_c0, gbd_M:int = 0}
    gbd_B1(gbd_X:[]type{_(:gbd_i1):?gbd_c0}, gbd_Y:[]type{_(:gbd_i1):?gbd_c0}):[]type{_(:gbd_i1):?gbd_c0} = gbd_X + gbd_Y
    gbd_v0(t:type) := union{gbd_Some : t, gbd_None : void}
    gbd_B0(gbd_X:gbd_v0(tuple(int, logic))):?tuple(int, logic) =
        case (gbd_X):
            gbd_v0(tuple(int, logic)).gbd_Some(gbd_Y : tuple(int, logic)) => option{gbd_Y}
            gbd_v0(tuple(int, logic)).gbd_None() => false
    gbd_M0(gbd_X:tuple(int, logic)):gbd_v0(tuple(int, logic)) = gbd_v0(tuple(int, logic)).gbd_Some(gbd_X)
    gbd_i0 := interface(gbd_i1){gbd_V:int = 0, gbd_N(gbd_X:int):int}
    gbd_F0(gbd_X:int, gbd_Y:[][]gbd_c0):[][]gbd_c0 = gbd_Y
    gbd_u2 := union{gbd_A : ?int, gbd_B : tuple(int, logic), gbd_N : void}
    gbd_B2(gbd_X:gbd_u2):int =
        case (gbd_X):
            gbd_u2.gbd_A(gbd_Y : ?int) => 1
            gbd_u2.gbd_B(gbd_Z : tuple(int, logic)) => 2
            gbd_u2.gbd_N() => 0
    gbd_M2(gbd_X:?int):gbd_u2 = gbd_u2.gbd_A(gbd_X)
    gbd_B3(gbd_X:[][]tuple(gbd_c0, gbd_c0), gbd_D:[]tuple(gbd_c0, gbd_c0)):[]tuple(gbd_c0, gbd_c0) = { if (gbd_V := gbd_X[0]) then gbd_V else gbd_D }

# Generated program 17:44
gbd_g44 := module:
    gbd_B4(gbd_X:gbd_c0):gbd_c2 = gbd_c2{gbd_V := gbd_X}
    gbd_q0(t:type) := interface{gbd_M:gbd_q0(t), gbd_W(gbd_X:gbd_c1):gbd_c1}
    gbd_c0 := class{gbd_M:tuple(gbd_q0(gbd_c2), gbd_s0), gbd_W(gbd_X:int):int = gbd_X, gbd_N(gbd_X:gbd_c2):gbd_c2 = gbd_X}
    gbd_F0(gbd_X:gbd_i0, gbd_Y:?gbd_a0):?gbd_a0 = gbd_Y
    gbd_B1(gbd_X:[]logic, gbd_Y:logic):[]logic = for (gbd_Z : gbd_X, gbd_Z = gbd_Y) { gbd_Z }
    gbd_B0(gbd_X:gbd_c0):gbd_c2 = gbd_c2{gbd_V := gbd_X}
    gbd_F2(gbd_X:gbd_c2):gbd_c0 = gbd_X.gbd_V
    gbd_c1 := class{gbd_W(gbd_X:gbd_i1):gbd_i1 = gbd_X, gbd_N:tuple(gbd_s0, int)}
    gbd_a0 := gbd_s0
    gbd_i1 := interface(gbd_i0){}
    gbd_F1(gbd_X:u where u:subtype(gbd_c1)):gbd_c1 = gbd_X
    gbd_c2 := class{gbd_V:gbd_c0}
    gbd_F3(gbd_X:gbd_q0(gbd_q0(gbd_c0))):gbd_q0(gbd_q0(gbd_c0)) = gbd_X
    gbd_i0 := interface(gbd_q0(tuple(int, gbd_c1))){gbd_N:gbd_c2}
    gbd_B3(gbd_X:tuple(gbd_c2, gbd_c0)):gbd_c2 = gbd_X(0)
    gbd_B2(gbd_X:[]gbd_c2):[]gbd_c2 = for (gbd_Y : gbd_X) { gbd_Y }
    gbd_s0 := struct{gbd_X:?int}

# Generated program 17:46
gbd_g46 := module:
    gbd_p1(t:type) := class<abstract>(gbd_i0){gbd_N:gbd_p0(int), gbd_V<override>:gbd_c2}
    gbd_p0(t:type) := class(gbd_i0){gbd_V<override>:gbd_c2}
    gbd_O2(gbd_X:gbd_q1(gbd_c2)):int = 1
    gbd_O2(gbd_X:int):int = 2
    gbd_B2(gbd_X:gbd_q1(gbd_c2), gbd_Y:int):int = gbd_O2(gbd_X) + gbd_O2(gbd_Y)
    gbd_q0(t:type) := interface(gbd_i0){}
    gbd_s0 := struct{gbd_X:[]int}
    gbd_B0(gbd_X:[]?[]gbd_i0):[][]gbd_i0 = for (gbd_Y : gbd_X, gbd_Z := gbd_Y?) { gbd_Z }
    gbd_c1 := class<abstract>(gbd_i0){}
    gbd_c0 := class(gbd_p1(gbd_c0)){gbd_W<override>:gbd_c2, gbd_N<override>:gbd_p0(int), gbd_V<override>:gbd_c2}
    gbd_F0(gbd_X:gbd_i0):gbd_c2 = gbd_X.gbd_W
    gbd_i0 := interface{gbd_V:gbd_c2, gbd_W:gbd_c2}
    gbd_B3(gbd_X:gbd_p1(gbd_p1(int)), gbd_Y:gbd_p1(gbd_p1(int))):[]gbd_p1(gbd_p1(int)) = array{gbd_X, gbd_Y}
    gbd_O1(gbd_X:gbd_q0(gbd_c1)):int = 1
    gbd_O1(gbd_X:int):int = 2
    gbd_B1(gbd_X:gbd_q0(gbd_c1), gbd_Y:int):int = gbd_O1(gbd_X) + gbd_O1(gbd_Y)
    gbd_q1(t:type) := interface(gbd_i0){}
    gbd_c2 := class(gbd_i0){gbd_N(gbd_X:int):int = gbd_X}

# Generated program 17:47
gbd_g47 := module:
    gbd_i2 := interface(gbd_i1){gbd_N:gbd_c1, gbd_V(gbd_X:gbd_i0):gbd_i0}
    gbd_c2 := class(gbd_i1){gbd_V:gbd_p0(gbd_c1), gbd_W<override>(gbd_X:gbd_c2):gbd_c2 = gbd_X}
    gbd_F1(gbd_X:tuple(gbd_c1, gbd_c0)):tuple(gbd_c1, gbd_c0) = gbd_X
    gbd_p0(t:type) := class<unique>(gbd_i1){gbd_W<override>(gbd_X:gbd_c2):gbd_c2 = gbd_X}
    gbd_B0(gbd_X:gbd_p0(gbd_c1)):gbd_c1 = gbd_c1{gbd_V := gbd_X}
    gbd_B1(gbd_X:tuple(gbd_i2, gbd_p0(gbd_c1))):gbd_i2 = gbd_X(0)
    gbd_u2 := union{gbd_A : int, gbd_B : ?int, gbd_N : void}
    gbd_B2(gbd_X:gbd_u2):int =
        case (gbd_X):
            gbd_u2.gbd_A(gbd_Y : int) => 1
            gbd_u2.gbd_B(gbd_Z : ?int) => 2
            gbd_u2.gbd_N() => 0
    gbd_M2(gbd_X:int):gbd_u2 = gbd_u2.gbd_A(gbd_X)
    gbd_i1 := interface{gbd_W(gbd_X:gbd_c2):gbd_c2}
    gbd_a0 := int
    gbd_c3 := class(gbd_p0([int]gbd_c2)){gbd_V:int}
    gbd_c0 := class{gbd_N:gbd_c1, gbd_V(gbd_X:gbd_c0):gbd_c0 = gbd_X, gbd_W:gbd_c0}
    gbd_i0 := interface(gbd_i1){gbd_M:gbd_c0, gbd_V(gbd_X:gbd_i2):gbd_i2}
    gbd_c1 := class(gbd_c2){gbd_V<override>:gbd_p0(gbd_c1), gbd_W<override>(gbd_X:gbd_c2):gbd_c2 = gbd_X, gbd_N(gbd_X:[int]int):[int]int = gbd_X}
    gbd_F0(gbd_X:gbd_c0):gbd_c0 = gbd_X.gbd_W

# Generated program 17:48
gbd_g48 := module:
    gbd_c1 := class<abstract>{gbd_V:gbd_c0, gbd_M:gbd_c1, gbd_N:tuple(gbd_c2, gbd_a1)}
    gbd_q0(t:type) := interface{gbd_W:gbd_q0(t)}
    gbd_a0 := int
    gbd_c2 := class{}
    gbd_B1(gbd_X:?int, gbd_D:int):int = gbd_X? or gbd_D
    gbd_a1 := gbd_c2
    gbd_B0(gbd_X:tuple(int, gbd_c1)):int = gbd_X(0)
    gbd_c0 := class{gbd_W:[int]gbd_c2 = map{}, gbd_V:gbd_c2, gbd_N:tuple(gbd_c0, gbd_c0)}
    gbd_p1(t:type) := class<abstract>(gbd_c2){gbd_V:gbd_c1, gbd_M(gbd_X:gbd_p1(t)):gbd_p1(t) = gbd_X}
    gbd_F0(gbd_X:gbd_c2):gbd_c2 = gbd_X
    gbd_p0(t:type) := class(gbd_c2, gbd_q0(t)){gbd_W<override>:gbd_q0(t)}

# Generated program 17:50
gbd_g50 := module:
    gbd_F3(gbd_X:tuple(gbd_i0, gbd_c0), gbd_Y:gbd_c0):gbd_p1(gbd_p1(gbd_c0)) = gbd_Y
    gbd_B2(gbd_X:gbd_c0):?gbd_c0 = option{gbd_X}
    gbd_p1(t:type) := class{gbd_N:t}
    gbd_p0(t:type) := class<unique>(gbd_i0){gbd_V:t, gbd_W(gbd_X:t):t = gbd_X}
    gbd_F0(gbd_X:u where u:subtype(?gbd_p0(int))):any = gbd_X
    gbd_c0 := class(gbd_p1(gbd_p1(gbd_c0))){gbd_V:int = 0}
    gbd_B0(gbd_X:[]gbd_c1, gbd_Y:gbd_c1):[]gbd_c1 = gbd_X + array{gbd_Y}
    gbd_D1:?int = false
    gbd_F2(gbd_X:[]?type{_(:gbd_i0):int}, gbd_Y:[]?type{_(:gbd_i0):int}):[]any = if (gbd_Y.Length > 0) then gbd_X else gbd_Y
    gbd_i0 := interface{gbd_N:[int]gbd_c1 = map{}}
    gbd_B3(gbd_X:[]int, gbd_Y:int):[]int = for (gbd_Z : gbd_X, gbd_Z = gbd_Y) { gbd_Z }
    gbd_c1 := class<final>(gbd_i0){gbd_W:gbd_p1(gbd_c1), gbd_N<override>:[int]gbd_c1 = map{}}
    gbd_a0 := gbd_p0(int)
    gbd_B1(gbd_X:[]gbd_p1([]gbd_c0)):[]gbd_p1([]gbd_c0) = for (gbd_Y : gbd_X) { gbd_Y }

# Generated program 17:51
gbd_g51 := module:
    gbd_v2(t:type) := union{gbd_Some : t, gbd_None : void}
    gbd_B2(gbd_X:gbd_v2([]int)):?[]int =
        case (gbd_X):
            gbd_v2([]int).gbd_Some(gbd_Y : []int) => option{gbd_Y}
            gbd_v2([]int).gbd_None() => false
    gbd_M2(gbd_X:[]int):gbd_v2([]int) = gbd_v2([]int).gbd_Some(gbd_X)
    gbd_q0(t:type) := interface{gbd_M(gbd_X:int):int}
    gbd_w1 := union{gbd_A : gbd_c2, gbd_B : gbd_q0(int)}
    gbd_M1(gbd_X:gbd_c2, gbd_Y:gbd_q0(int), gbd_C:logic):gbd_w1 = if (gbd_C?) then gbd_w1.gbd_A(gbd_X) else gbd_w1.gbd_B(gbd_Y)
    gbd_c2 := class{}
    gbd_F1(gbd_X:gbd_p0(gbd_p0(gbd_c0))):gbd_c1 = gbd_X.gbd_M
    gbd_O0(gbd_X:gbd_q0(gbd_c2)):int = 1
    gbd_O0(gbd_X:int):int = 2
    gbd_B0(gbd_X:gbd_q0(gbd_c2), gbd_Y:int):int = gbd_O0(gbd_X) + gbd_O0(gbd_Y)
    gbd_c1 := class(gbd_q0(gbd_q0(int))){gbd_V:gbd_p0(gbd_i0), gbd_M<override>(gbd_X:int):int = gbd_X}
    gbd_p1(t:type) := class<unique>(gbd_q0(t)){gbd_M<override>(gbd_X:int):int = gbd_X}
    gbd_i0 := interface{gbd_W(gbd_X:gbd_c2):gbd_c2}
    gbd_O3(gbd_X:gbd_q0(gbd_c1)):int = 1
    gbd_O3(gbd_X:int):int = 2
    gbd_B3(gbd_X:gbd_q0(gbd_c1), gbd_Y:int):int = gbd_O3(gbd_X) + gbd_O3(gbd_Y)
    gbd_c0 := class<final>(gbd_p0([int]gbd_i0)){gbd_W<override>:[int]gbd_p0([int]gbd_i0) = map{}, gbd_N<override>(gbd_X:gbd_p0([int]gbd_i0)):gbd_p0([int]gbd_i0) = gbd_X, gbd_M<override>:gbd_c1}
    gbd_F0(gbd_X:gbd_c1):gbd_p0(gbd_i0) = gbd_X.gbd_V
    gbd_p0(t:type) := class(gbd_c2){gbd_M:gbd_c1, gbd_N(gbd_X:gbd_p0(t)):gbd_p0(t) = gbd_X, gbd_W:[int]gbd_p0(t) = map{}}

# Generated program 17:52
gbd_g52 := module:
    gbd_B0(gbd_X:gbd_c0):gbd_c0 = { gbd_Y:gbd_c0 = gbd_X; gbd_Y }
    gbd_i0 := interface{}
    gbd_s0 := struct{gbd_X:int}
    gbd_F0(gbd_X:gbd_c0):gbd_c0 = gbd_X
    gbd_a1 := gbd_c0
    gbd_a0 := gbd_c1
    gbd_c1 := class(gbd_c0){gbd_W<override>:gbd_i1}
    gbd_i1 := interface(gbd_i0){gbd_V(gbd_X:?gbd_a1):?gbd_a1}
    gbd_B2(gbd_X:[]gbd_i0, gbd_Y:[]gbd_i0):[]gbd_i0 = gbd_X + gbd_Y
    gbd_c0 := class{gbd_W:gbd_i1, gbd_N:gbd_c1, gbd_V:[]tuple(gbd_c1, gbd_i0) = array{}}
    gbd_B3(gbd_X:[int]gbd_a0, gbd_K:int):?gbd_a0 = { if (gbd_V := gbd_X[gbd_K]) then option{gbd_V} else false }
    gbd_B4(gbd_X:[]tuple(gbd_i1, gbd_i1), gbd_Y:[]tuple(gbd_i1, gbd_i1)):[][]tuple(gbd_i1, gbd_i1) = array{gbd_X, gbd_Y}
    gbd_w1 := union{gbd_A : int, gbd_B : tuple(gbd_a0, gbd_c0)}
    gbd_M1(gbd_X:int, gbd_Y:tuple(gbd_a0, gbd_c0), gbd_C:logic):gbd_w1 = if (gbd_C?) then gbd_w1.gbd_A(gbd_X) else gbd_w1.gbd_B(gbd_Y)

# Generated program 17:54
gbd_g54 := module:
    gbd_a0 := gbd_i0
    gbd_i0 := interface{}
    gbd_B1(gbd_X:gbd_i0, gbd_Y:int):tuple(gbd_i0, int) = (gbd_X, gbd_Y)
    gbd_a1 := gbd_i0
    (gbd_X:[]int).gbd_E3():[]int = gbd_X
    gbd_B3(gbd_Y:[]int):[]int = gbd_Y.gbd_E3()
    gbd_c1 := class<castable>(gbd_i0){gbd_M:gbd_c1, gbd_V(gbd_X:[]gbd_c0):[]gbd_c0 = gbd_X, gbd_W(gbd_X:int):int = gbd_X}
    gbd_c0 := class<castable>(gbd_c1){gbd_V<override>(gbd_X:[]gbd_c0):[]gbd_c0 = gbd_X, gbd_W<override>(gbd_X:int):int = gbd_X, gbd_N:gbd_c0}
    gbd_B2(gbd_X:[]int, gbd_Y:[]int):[]int = gbd_X + gbd_Y
    gbd_B4(gbd_X:?int, gbd_D:int):int = if (gbd_Y := gbd_X?) then gbd_Y else gbd_D
    gbd_B0(gbd_X:[]gbd_c0, gbd_Y:[]gbd_c0):[]gbd_c0 = gbd_X + gbd_Y
    gbd_F0(gbd_X:gbd_i0, gbd_Y:?gbd_a1):?gbd_a1 = gbd_Y

# Generated program 17:55
gbd_g55 := module:
    gbd_s0 := struct{gbd_X:gbd_c1}
    gbd_v0(t:type) := union{gbd_Some : t, gbd_None : void}
    gbd_M0(gbd_X:[int]gbd_p0(gbd_a0)):gbd_v0([int]gbd_p0(gbd_a0)) = gbd_v0([int]gbd_p0(gbd_a0)).gbd_Some(gbd_X)
    gbd_F1(gbd_X:u where u:subtype(gbd_c2)):gbd_c2 = gbd_X
    gbd_B2(gbd_X:tuple(int, gbd_a0)):?tuple(int, gbd_a0) = option{gbd_X}
    gbd_B1(gbd_X:[]gbd_c1, gbd_N:int):[]gbd_c1 = for (gbd_I -> gbd_Y : gbd_X, gbd_I > gbd_N) { gbd_Y }
    gbd_F2(gbd_X:gbd_c2):gbd_c0 = gbd_X.gbd_M
    gbd_q0(t:type) := interface(gbd_i0){}
    gbd_c1 := class<unique>(gbd_c2){gbd_V<override>:gbd_a0}
    gbd_c0 := class(gbd_c2){}
    gbd_F0(gbd_X:[]gbd_c2, gbd_Y:[]gbd_c2):[]any = if (gbd_Y.Length > 0) then gbd_X else gbd_Y
    gbd_B3(gbd_X:[]gbd_c0):[]gbd_a0 = for (gbd_Y : gbd_X) { gbd_Y.gbd_V }
    gbd_p0(t:type) := class(gbd_q0(gbd_c0)){gbd_W<override>(gbd_X:int):int = gbd_X, gbd_M:gbd_p0(t), gbd_V<override>:[int]gbd_c2 = map{}}
    gbd_B4(gbd_X:[]gbd_s0, gbd_N:int):[]gbd_s0 = for (gbd_I -> gbd_Y : gbd_X, gbd_I > gbd_N) { gbd_Y }
    gbd_D3:?gbd_c1 = false
    gbd_i0 := interface{gbd_V:[int]gbd_c2, gbd_W(gbd_X:int):int, gbd_N:gbd_c0}
    gbd_c2 := class{gbd_M:gbd_c0, gbd_V:gbd_a0}
    gbd_a0 := int

# Generated program 17:56
gbd_g56 := module:
    gbd_i0 := interface{gbd_V:int, gbd_N(gbd_X:[int]int):[int]int, gbd_W(gbd_X:gbd_s0):gbd_s0}
    gbd_F3(gbd_X:gbd_a1, gbd_Y:gbd_i0):any = gbd_Y
    gbd_B2(gbd_X:[]tuple(tuple(gbd_i0, gbd_a0), ?gbd_a1), gbd_D:tuple(tuple(gbd_i0, gbd_a0), ?gbd_a1)):tuple(tuple(gbd_i0, gbd_a0), ?gbd_a1) = { if (gbd_V := gbd_X[0]) then gbd_V else gbd_D }
    gbd_B0(gbd_X:[int][]int):[][]int = for (gbd_K -> gbd_V : gbd_X) { gbd_V }
    gbd_B1(gbd_X:?gbd_s0, gbd_D:gbd_s0):gbd_s0 = if (gbd_Y := gbd_X?) then gbd_Y else gbd_D
    gbd_F2(gbd_X:[][]gbd_c0, gbd_Y:[][]gbd_c0):[]any = if (gbd_Y.Length > 0) then gbd_X else gbd_Y
    gbd_F1(gbd_X:int):int = gbd_X
    gbd_F0(gbd_X:gbd_c0):gbd_c0 = gbd_X
    gbd_s0 := struct{gbd_X:[]int}
    gbd_a0 := gbd_c0
    gbd_c0 := class{gbd_N:int = 0, gbd_M:gbd_a1}
    gbd_B3(gbd_X:?gbd_s0, gbd_D:gbd_s0):gbd_s0 = if (gbd_Y := gbd_X?) then gbd_Y else gbd_D
    gbd_a1 := gbd_c0

# Generated program 17:57
gbd_g57 := module:
    gbd_c1 := class{gbd_M(gbd_X:gbd_c2):gbd_c2 = gbd_X, gbd_V(gbd_X:?int):?int = gbd_X, gbd_W:[int]gbd_c0 = map{}}
    gbd_B3(gbd_X:[]gbd_c1):[]gbd_c1 = for (gbd_Y : gbd_X) { gbd_Y }
    gbd_F0(gbd_X:gbd_c1, gbd_Y:gbd_c2):gbd_c2 = gbd_X.gbd_M(gbd_Y)
    gbd_B4():gbd_c1 = gbd_c1{}
    gbd_B1(gbd_X:[][]gbd_c1, gbd_Y:[][]gbd_c1):[][]gbd_c1 = gbd_X + gbd_Y
    gbd_c0 := class{gbd_V(gbd_X:gbd_c2):gbd_c2 = gbd_X}
    gbd_a0 := int
    gbd_B0(gbd_X:gbd_c2, gbd_Y:gbd_c2):tuple(gbd_c2, gbd_c2) = (gbd_X, gbd_Y)
    gbd_u2 := union{gbd_A : int, gbd_B : logic, gbd_N : void}
    gbd_B2(gbd_X:gbd_u2):int =
        case (gbd_X):
            gbd_u2.gbd_A(gbd_Y : int) => 1
            gbd_u2.gbd_B(gbd_Z : logic) => 2
            gbd_u2.gbd_N() => 0
    gbd_M2(gbd_X:int):gbd_u2 = gbd_u2.gbd_A(gbd_X)
    gbd_c2 := class<castable>(gbd_c0){gbd_M(gbd_X:tuple(gbd_c1, gbd_c2)):tuple(gbd_c1, gbd_c2) = gbd_X, gbd_V<override>(gbd_X:gbd_c2):gbd_c2 = gbd_X}

# Generated program 17:58
gbd_g58 := module:
    gbd_F1(gbd_X:gbd_q1(int)):any = gbd_X
    gbd_q1(t:type) := interface{gbd_N:[]gbd_q1(t) = array{}, gbd_W(gbd_X:gbd_c0):gbd_c0, gbd_V(gbd_X:int):int}
    gbd_B2(gbd_X:gbd_p0(gbd_p1(int)), gbd_Y:int):int = { gbd_L := gbd_X; gbd_L.gbd_V(gbd_Y) }
    gbd_B0(gbd_X:int, gbd_Y:gbd_q1(int)):tuple(int, gbd_q1(int)) = (gbd_X, gbd_Y)
    gbd_c0 := class(gbd_p1([]gbd_c0)){gbd_W:int = 0}
    gbd_B1(gbd_X:??gbd_q0(gbd_c0), gbd_D:?gbd_q0(gbd_c0)):?gbd_q0(gbd_c0) = if (gbd_Y := gbd_X?) then gbd_Y else gbd_D
    gbd_q0(t:type) := interface{}
    gbd_F0(gbd_X:gbd_p0(gbd_q0(int))):any = gbd_X
    gbd_p0(t:type) := class(gbd_q1(int)){gbd_N<override>:[]gbd_q1(int) = array{}, gbd_V<override>(gbd_X:int):int = gbd_X, gbd_M:gbd_p1(t), gbd_W<override>(gbd_X:gbd_c0):gbd_c0 = gbd_X}
    gbd_F2(gbd_X:[]gbd_q0(gbd_q1(gbd_c0)), gbd_Y:[]gbd_q0(gbd_q1(gbd_c0))):[]gbd_q0(gbd_q1(gbd_c0)) = if (gbd_Y.Length > 0) then gbd_X else gbd_Y
    gbd_p1(t:type) := class<abstract>{gbd_N:t, gbd_M:t}

# Generated program 17:59
gbd_g59 := module:
    gbd_B3(gbd_X:gbd_c1, gbd_Y:gbd_c1):[]gbd_c1 = array{gbd_X, gbd_Y}
    gbd_B0(gbd_X:[]gbd_c1, gbd_Y:gbd_c1):[]gbd_c1 = gbd_X + array{gbd_Y}
    gbd_c1 := class<abstract>{gbd_N(gbd_X:gbd_c0):gbd_c0 = gbd_X}
    gbd_B2(gbd_X:[]logic, gbd_Y:logic):[]logic = for (gbd_Z : gbd_X, gbd_Z = gbd_Y) { gbd_Z }
    gbd_F1(gbd_X:[]?int):[]?int = gbd_X
    gbd_v1(t:type) := union{gbd_Some : t, gbd_None : void}
    gbd_B1(gbd_X:gbd_v1(?int)):??int =
        case (gbd_X):
            gbd_v1(?int).gbd_Some(gbd_Y : ?int) => option{gbd_Y}
            gbd_v1(?int).gbd_None() => false
    gbd_M1(gbd_X:?int):gbd_v1(?int) = gbd_v1(?int).gbd_Some(gbd_X)
    gbd_F0(gbd_X:gbd_q0(tuple(gbd_c0, gbd_c0)), gbd_Y:gbd_s0):gbd_s0 = gbd_X.gbd_V(gbd_Y)
    gbd_s0 := struct{gbd_X:int}
    gbd_B4(gbd_X:?gbd_c1, gbd_D:gbd_c1):gbd_c1 = gbd_X? or gbd_D
    gbd_c0 := class{}
    gbd_q0(t:type) := interface{gbd_V(gbd_X:gbd_s0):gbd_s0}

# Generated program 17:63
gbd_g63 := module:
    gbd_i1 := interface(gbd_i0){gbd_W(gbd_X:gbd_c1):gbd_c1, gbd_M(gbd_X:gbd_p0(gbd_c0)):gbd_p0(gbd_c0)}
    gbd_B0(gbd_X:[int]gbd_c0, gbd_K:int):?gbd_c0 = { if (gbd_V := gbd_X[gbd_K]) then option{gbd_V} else false }
    gbd_s0 := struct{gbd_X:?int}
    gbd_F1(gbd_X:gbd_i1, gbd_Y:gbd_i0):gbd_i0 = gbd_Y
    gbd_c1 := class<abstract>(gbd_i0){gbd_V<override>:int = 0, gbd_M(gbd_X:gbd_c0):gbd_c0 = gbd_X, gbd_N<override>(gbd_X:int):int = gbd_X}
    gbd_F0(gbd_X:u where u:subtype(gbd_q0(gbd_p0(gbd_c1)))):any = gbd_X
    gbd_D3:?gbd_c0 = false
    gbd_i0 := interface{gbd_N(gbd_X:int):int, gbd_V:int}
    gbd_p0(t:type) := class{gbd_N:int = 0, gbd_M(gbd_X:gbd_c1):gbd_c1 = gbd_X}
    gbd_c0 := class(gbd_c1){gbd_N<override>(gbd_X:int):int = gbd_X}
    gbd_B1(gbd_X:[]int, gbd_Y:int):[]int = for (gbd_Z : gbd_X, gbd_Z = gbd_Y) { gbd_Z }
    gbd_F2(gbd_X:u where u:subtype(gbd_c1)):gbd_c1 = gbd_X
    gbd_B2(gbd_X:int):gbd_c0 = gbd_c0{gbd_V := gbd_X}
    gbd_q0(t:type) := interface(gbd_i1){}

# Generated program 17:64
gbd_g64 := module:
    gbd_c1 := class<final>(gbd_c0, gbd_q0(?int)){gbd_V<override>:gbd_c1}
    gbd_F3(gbd_X:gbd_c0):gbd_c0 = gbd_X
    gbd_B1(gbd_X:[]?tuple(gbd_q0(gbd_c1), gbd_c1)):[]tuple(gbd_q0(gbd_c1), gbd_c1) = for (gbd_Y : gbd_X, gbd_Z := gbd_Y?) { gbd_Z }
    gbd_O0(gbd_X:gbd_q1(gbd_c0)):int = 1
    gbd_O0(gbd_X:int):int = 2
    gbd_B0(gbd_X:gbd_q1(gbd_c0), gbd_Y:int):int = gbd_O0(gbd_X) + gbd_O0(gbd_Y)
    gbd_F2(gbd_X:u where u:subtype([int]gbd_q1(int))):u = gbd_X
    gbd_a1 := gbd_q1(int)
    gbd_q0(t:type) := interface{gbd_V:gbd_c1}
    gbd_c0 := class<abstract>{gbd_M:[int]gbd_c1 = map{}}
    gbd_F0(gbd_X:[][]gbd_c0, gbd_Y:[][]gbd_c0):[][]gbd_c0 = if (gbd_Y.Length > 0) then gbd_X else gbd_Y
    gbd_a0 := int
    gbd_q1(t:type) := interface(gbd_q0(gbd_c1)){gbd_W(gbd_X:t):t, gbd_M:gbd_q1(t)}
    gbd_F1(gbd_X:gbd_a1):any = gbd_X

# Generated program 17:65
gbd_g65 := module:
    gbd_F1(gbd_X:[]int, gbd_Y:[]int):[]any = if (gbd_Y.Length > 0) then gbd_X else gbd_Y
    gbd_B0(gbd_X:[]tuple(int, gbd_c0), gbd_D:tuple(int, gbd_c0)):tuple(int, gbd_c0) = { if (gbd_V := gbd_X[0]) then gbd_V else gbd_D }
    gbd_c0 := class<unique>{gbd_N:gbd_c2, gbd_V(gbd_X:gbd_c3):gbd_c3 = gbd_X}
    gbd_c2 := class<abstract>{gbd_N(gbd_X:[int]gbd_c0):[int]gbd_c0 = gbd_X, gbd_W(gbd_X:gbd_c2):gbd_c2}
    gbd_F0(gbd_X:int):int = gbd_X
    gbd_c3 := class(gbd_c2){gbd_N<override>(gbd_X:[int]gbd_c0):[int]gbd_c0 = gbd_X, gbd_W<override>(gbd_X:gbd_c2):gbd_c2 = gbd_X}
    gbd_B2(gbd_X:gbd_c2):gbd_c0 = gbd_c0{gbd_N := gbd_X}
    gbd_F2(gbd_X:gbd_c3, gbd_Y:gbd_c1):gbd_c1 = gbd_Y
    gbd_B4(gbd_X:gbd_c2, gbd_Y:[int]gbd_c0):[int]gbd_c0 = { gbd_L := gbd_X; gbd_L.gbd_N(gbd_Y) }
    gbd_c1 := class<unique>{}
    gbd_B3(gbd_X:[]gbd_c3):[]gbd_c3 = for (gbd_Y : gbd_X) { gbd_Y }
    gbd_B1(gbd_X:[]gbd_c3):[]gbd_c3 = for (gbd_Y : gbd_X) { gbd_Y }

# Generated program 17:68
gbd_g68 := module:
    gbd_B0(gbd_X:[]gbd_i0, gbd_Y:[]gbd_i0):[]gbd_i0 = gbd_X + gbd_Y
    gbd_F0(gbd_X:gbd_c0):gbd_c0 = gbd_X
    gbd_B2(gbd_X:?[int]gbd_a0, gbd_D:[int]gbd_a0):[int]gbd_a0 = if (gbd_Y := gbd_X?) then gbd_Y else gbd_D
    gbd_i0 := interface{gbd_V(gbd_X:int):int, gbd_W:gbd_a0, gbd_M:gbd_c1}
    gbd_i1 := interface{}
    (gbd_X:[]gbd_c0).gbd_E4():[]gbd_c0 = gbd_X
    gbd_B4(gbd_Y:[]gbd_c0):[]gbd_c0 = gbd_Y.gbd_E4()
    gbd_c3 := class<castable>{gbd_N:gbd_s0, gbd_V:?[]gbd_c3 = false, gbd_W:gbd_c3}
    gbd_c0 := class(gbd_c3){gbd_W<override>:gbd_c3}
    gbd_c1 := class{gbd_M:gbd_c1, gbd_N:gbd_c1, gbd_V:?gbd_c1 = false}
    gbd_c2 := class<unique>{gbd_V:gbd_c2, gbd_W(gbd_X:int):int = gbd_X}
    gbd_B1(gbd_X:[][int]tuple(gbd_c1, gbd_c2), gbd_D:[int]tuple(gbd_c1, gbd_c2)):[int]tuple(gbd_c1, gbd_c2) = { if (gbd_V := gbd_X[0]) then gbd_V else gbd_D }
    gbd_s0 := struct{gbd_X:gbd_c3}
    gbd_D1:?gbd_c3 = false
    gbd_a0 := gbd_s0
    gbd_B3(gbd_X:gbd_c2):gbd_c2 = gbd_c2{gbd_V := gbd_X}

# Generated program 17:70
gbd_g70 := module:
    gbd_B2(gbd_X:gbd_i1):gbd_c0 = gbd_c0{gbd_V := gbd_X}
    gbd_B3(gbd_X:gbd_i1):gbd_c0 = gbd_c0{gbd_V := gbd_X}
    gbd_a1 := gbd_c2
    gbd_F0(gbd_X:gbd_p0(?gbd_c1)):gbd_i1 = gbd_X.gbd_W
    gbd_F1(gbd_X:[]gbd_c1, gbd_Y:[]gbd_c1):[]gbd_c1 = if (gbd_Y.Length > 0) then gbd_X else gbd_Y
    gbd_a0 := gbd_i0
    gbd_F2(gbd_X:gbd_p0(gbd_i2)):int = gbd_X.gbd_M
    gbd_B1(gbd_X:[]?gbd_p0([int]gbd_c1)):[]gbd_p0([int]gbd_c1) = for (gbd_Y : gbd_X, gbd_Z := gbd_Y?) { gbd_Z }
    gbd_p0(t:type) := class<unique>{gbd_M:int = 0, gbd_W:gbd_i1, gbd_V:gbd_c1}
    gbd_F3(gbd_X:tuple(gbd_i0, gbd_a1), gbd_Y:?gbd_i0):?gbd_i0 = gbd_Y
    gbd_c0 := class<unique>{gbd_V:gbd_i1}
    gbd_i0 := interface(gbd_i2){gbd_N:tuple(gbd_c1, int)}
    gbd_p1(t:type) := class{}
    gbd_c1 := class<castable>(gbd_p1(gbd_a1)){gbd_M:gbd_p0([]gbd_c2), gbd_V:gbd_p1(gbd_c1)}
    gbd_u4 := union{gbd_A : []int, gbd_B : tuple(int, logic), gbd_N : void}
    gbd_B4(gbd_X:gbd_u4):int =
        case (gbd_X):
            gbd_u4.gbd_A(gbd_Y : []int) => 1
            gbd_u4.gbd_B(gbd_Z : tuple(int, logic)) => 2
            gbd_u4.gbd_N() => 0
    gbd_M4(gbd_X:[]int):gbd_u4 = gbd_u4.gbd_A(gbd_X)
    gbd_c2 := class<final>{}
    gbd_i1 := interface{gbd_W:gbd_c0}
    gbd_B0(gbd_X:[]gbd_i2, gbd_D:gbd_i2):gbd_i2 = { if (gbd_V := gbd_X[0]) then gbd_V else gbd_D }
    gbd_i2 := interface(gbd_i1){gbd_V(gbd_X:gbd_c0):gbd_c0}

# Generated program 17:71
gbd_g71 := module:
    gbd_B3(gbd_X:[]gbd_c2):[]gbd_p0(gbd_p0(gbd_s0)) = for (gbd_Y : gbd_X) { gbd_Y }
    gbd_B2(gbd_X:[]gbd_c2, gbd_Y:[int]gbd_c1):[][int]gbd_c1 = for (gbd_Z : gbd_X) { gbd_Z.gbd_W(gbd_Y) }
    gbd_B4(gbd_X:gbd_c2):?gbd_c2 = option{gbd_X}
    gbd_B1(gbd_X:[]gbd_c2, gbd_N:int):[]gbd_c2 = for (gbd_I -> gbd_Y : gbd_X, gbd_I > gbd_N) { gbd_Y }
    gbd_c0 := class<abstract>{}
    gbd_F0(gbd_X:[]gbd_a1, gbd_Y:[]gbd_a1):[]gbd_a1 = if (gbd_Y.Length > 0) then gbd_X else gbd_Y
    gbd_c1 := class<abstract>{gbd_V(gbd_X:gbd_c1):gbd_c1 = gbd_X}
    gbd_c2 := class(gbd_p0(gbd_p0(gbd_s0))){gbd_W(gbd_X:[int]gbd_c1):[int]gbd_c1 = gbd_X, gbd_M<override>(gbd_X:gbd_p0(gbd_p0(gbd_s0))):gbd_p0(gbd_p0(gbd_s0)) = gbd_X, gbd_V<override>:int = 0}
    gbd_a0 := int
    gbd_p0(t:type) := class{gbd_V:int = 0, gbd_M(gbd_X:gbd_p0(t)):gbd_p0(t) = gbd_X}
    gbd_a1 := [int]gbd_c0
    gbd_s0 := struct{gbd_X:int}
    gbd_B0(gbd_X:?gbd_s0, gbd_D:gbd_s0):gbd_s0 = gbd_X? or gbd_D

# Generated program 17:72
gbd_g72 := module:
    gbd_B2(gbd_X:[]tuple(gbd_c0, ?gbd_i0), gbd_D:tuple(gbd_c0, ?gbd_i0)):tuple(gbd_c0, ?gbd_i0) = { if (gbd_V := gbd_X[0]) then gbd_V else gbd_D }
    gbd_B0(gbd_X:gbd_p0(tuple(gbd_i0, gbd_a0))):gbd_a0 = { gbd_L := gbd_X.gbd_V; gbd_L }
    gbd_F2(gbd_X:?[]gbd_a0):?[]gbd_a0 = gbd_X
    gbd_B1(gbd_X:?gbd_s0, gbd_D:gbd_s0):gbd_s0 = if (gbd_Y := gbd_X?) then gbd_Y else gbd_D
    gbd_i1 := interface(gbd_i0){gbd_N(gbd_X:gbd_c0):gbd_c0}
    gbd_p0(t:type) := class<unique>(gbd_i0){gbd_N(gbd_X:gbd_c0):gbd_c0 = gbd_X, gbd_W<override>(gbd_X:?gbd_i1):?gbd_i1 = gbd_X}
    gbd_c0 := class<abstract>{gbd_M(gbd_X:gbd_i1):gbd_i1 = gbd_X, gbd_W:gbd_c0}
    gbd_s0 := struct{gbd_X:gbd_c0}
    gbd_i0 := interface{gbd_M:gbd_i0, gbd_W(gbd_X:?gbd_i1):?gbd_i1, gbd_V:gbd_a0}
    gbd_a0 := gbd_c0
    gbd_B3(gbd_X:?gbd_p0([]int), gbd_D:gbd_p0([]int)):gbd_p0([]int) = if (gbd_Y := gbd_X?) then gbd_Y else gbd_D
    gbd_F1(gbd_X:[int]gbd_s0):[int]gbd_s0 = gbd_X
    gbd_F3(gbd_X:[]?gbd_s0, gbd_Y:[]?gbd_s0):[]?gbd_s0 = if (gbd_Y.Length > 0) then gbd_X else gbd_Y
    gbd_D0:?gbd_p0(int) = false
