# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Programs of a random generator, valid on both sides: classes, interfaces, parametric classes and interfaces, aliases and structs that name each other, with functions whose bodies have locals, for with filters, case over unions, tuples, options, and overloads called with instances of parametric types.

# Generated program 16:1
gba_g1 := module:
    gba_F0(gba_X:[int]gba_c2):[int]gba_c2 = gba_X
    gba_q0(t:type) := interface{gba_V(gba_X:gba_i0):gba_i0}
    gba_F2(gba_X:gba_i2):gba_c1 = gba_X.gba_N
    gba_i1 := interface(gba_i0){gba_W(gba_X:?int):?int}
    gba_B0(gba_X:[int]gba_p0(tuple(gba_c0, gba_i2))):[]gba_p0(tuple(gba_c0, gba_i2)) = for (gba_K -> gba_V : gba_X) { gba_V }
    gba_c0 := class(gba_i0){gba_V<override>:[int]?gba_c1 = map{}, gba_M<override>(gba_X:gba_c1):gba_c1 = gba_X}
    gba_B1(gba_X:gba_i2, gba_Y:?gba_q0(gba_i2)):tuple(gba_i2, ?gba_q0(gba_i2)) = (gba_X, gba_Y)
    gba_p0(t:type) := class(gba_q0(gba_c0)){gba_M:int = 0, gba_V<override>(gba_X:gba_i0):gba_i0 = gba_X}
    gba_i0 := interface{gba_N:gba_c1, gba_V:[int]?gba_c1 = map{}, gba_M(gba_X:gba_c1):gba_c1}
    gba_F1(gba_X:gba_c2):[int]?gba_c1 = gba_X.gba_V
    gba_c2 := class(gba_c0){}
    gba_i2 := interface(gba_i0){gba_W:gba_c0}
    gba_c1 := class{}
    gba_a0 := gba_q0(gba_c0)

# Generated program 16:2
gba_g2 := module:
    gba_O1(gba_X:gba_p0(gba_c2)):int = 1
    gba_O1(gba_X:gba_p0(gba_c1)):int = 2
    gba_B1(gba_X:gba_p0(gba_c2)):int = gba_O1(gba_X)
    gba_p0(t:type) := class{gba_N(gba_X:t):t = gba_X}
    gba_c1 := class(gba_p0(gba_c1)){gba_V:gba_c2}
    gba_B0(gba_X:tuple(gba_p0(gba_q1(gba_i1)), gba_c1)):gba_p0(gba_q1(gba_i1)) = gba_X(0)
    gba_c0 := class{gba_M(gba_X:gba_c2):gba_c2 = gba_X, gba_N(gba_X:gba_c1):gba_c1 = gba_X, gba_W:gba_c2}
    gba_c2 := class(gba_i0){gba_V<override>(gba_X:gba_q0(gba_c2)):gba_q0(gba_c2) = gba_X, gba_N:gba_p0(gba_q0(gba_a0)), gba_W<override>:gba_c3, gba_M<override>(gba_X:tuple(gba_c1, gba_c1)):tuple(gba_c1, gba_c1) = gba_X}
    gba_q0(t:type) := interface{gba_V:gba_a0, gba_N(gba_X:?gba_c2):?gba_c2, gba_W(gba_X:int):int}
    gba_q1(t:type) := interface(gba_i0){gba_N(gba_X:gba_c1):gba_c1}
    gba_F0(gba_X:gba_a0, gba_Y:gba_c2):gba_i0 = gba_Y
    gba_i1 := interface(gba_q0(gba_c2)){gba_M(gba_X:gba_p0(gba_c3)):gba_p0(gba_c3)}
    gba_c3 := class(gba_c2){gba_M<override>(gba_X:tuple(gba_c1, gba_c1)):tuple(gba_c1, gba_c1) = gba_X, gba_V<override>(gba_X:gba_q0(gba_c2)):gba_q0(gba_c2) = gba_X}
    gba_D1:?tuple(gba_c0, gba_p0(gba_c1)) = false
    gba_i0 := interface{gba_M(gba_X:tuple(gba_c1, gba_c1)):tuple(gba_c1, gba_c1), gba_W:gba_c3, gba_V(gba_X:gba_q0(gba_c2)):gba_q0(gba_c2)}
    gba_a0 := int

# Generated program 16:3
gba_g3 := module:
    gba_s0 := struct{gba_X:[]int}
    gba_B3(gba_X:[]?int):[]int = for (gba_Y : gba_X, gba_Z := gba_Y?) { gba_Z }
    gba_q0(t:type) := interface{gba_N:int, gba_M:gba_c0}
    gba_B2(gba_X:[]gba_s0):[]gba_s0 = for (gba_Y : gba_X) { gba_Y }
    gba_B4(gba_X:int):?int = option{gba_X}
    gba_F0(gba_X:[]gba_c0, gba_Y:[]gba_c0):[]gba_c0 = if (gba_Y.Length > 0) then gba_X else gba_Y
    gba_B1(gba_X:[]?gba_s0):[]gba_s0 = for (gba_Y : gba_X, gba_Z := gba_Y?) { gba_Z }
    gba_c0 := class<abstract>(gba_q0(int)){gba_V(gba_X:int):int = gba_X}
    gba_B0(gba_X:?int, gba_D:int):int = if (gba_Y := gba_X?) then gba_Y else gba_D

# Generated program 16:4
gba_g4 := module:
    gba_a0 := tuple([int]gba_c0, tuple(gba_i1, int))
    gba_i0 := interface{gba_M:gba_i0, gba_W:gba_c0, gba_V(gba_X:gba_a0):gba_a0}
    gba_F1(gba_X:[]gba_c0, gba_Y:gba_c0):any = gba_Y
    gba_i1 := interface(gba_i0){}
    gba_a1 := int
    gba_v1(t:type) := union{gba_Some : t, gba_None : void}
    gba_B1(gba_X:gba_v1(int)):?int =
        case (gba_X):
            gba_v1(int).gba_Some(gba_Y : int) => option{gba_Y}
            gba_v1(int).gba_None() => false
    gba_M1(gba_X:int):gba_v1(int) = gba_v1(int).gba_Some(gba_X)
    gba_B0(gba_X:gba_a0):gba_a0 = { var gba_Y:gba_a0 = gba_X; set gba_Y = gba_X; gba_Y }
    gba_c0 := class<abstract>{}
    gba_F0(gba_X:gba_i0, gba_Y:int):int = gba_Y

# Generated program 16:6
gba_g6 := module:
    gba_s0 := struct{gba_X:?int}
    gba_B2(gba_X:[int]gba_i0):[]gba_i0 = for (gba_K -> gba_V : gba_X) { gba_V }
    gba_c0 := class<abstract>(gba_i1){}
    gba_B1(gba_X:[]type{_(:int):gba_i0}, gba_N:int):[]type{_(:int):gba_i0} = for (gba_I -> gba_Y : gba_X, gba_I > gba_N) { gba_Y }
    gba_B0(gba_X:tuple(?[int]gba_c1, gba_i1)):?[int]gba_c1 = gba_X(0)
    gba_i1 := interface(gba_i0){gba_W(gba_X:[]gba_c1):[]gba_c1, gba_N:gba_i0}
    gba_F0(gba_X:[]int, gba_Y:[]int):[]int = if (gba_Y.Length > 0) then gba_X else gba_Y
    gba_c1 := class<unique>(gba_i0){gba_N:gba_c1, gba_W:type{_(:gba_c0):tuple(gba_i0, gba_c0)}, gba_M(gba_X:int):int = gba_X}
    gba_i0 := interface{gba_V:int}

# Generated program 16:10
gba_g10 := module:
    gba_F0(gba_X:u where u:subtype(int)):u = gba_X
    gba_B3(gba_X:[]gba_s0):?[]gba_s0 = option{gba_X}
    gba_i0 := interface{gba_V(gba_X:?gba_c0):?gba_c0, gba_M:[]gba_c0, gba_N:tuple(int, int)}
    gba_B0(gba_X:gba_c0):[int]gba_a1 = { gba_L := gba_X.gba_W; gba_L }
    gba_a0 := [int]gba_s0
    gba_F1(gba_X:tuple(gba_c0, ?gba_i2)):tuple(gba_c0, ?gba_i2) = gba_X
    gba_i2 := interface{gba_M:gba_p0(gba_s0), gba_W(gba_X:gba_a1):gba_a1, gba_N:gba_c0}
    gba_i1 := interface{}
    gba_s0 := struct{gba_X:?int}
    gba_c0 := class<abstract>(gba_p0(gba_s0)){gba_W:[int]gba_a1 = map{}, gba_N<override>:tuple(int, int), gba_V<override>(gba_X:?gba_c0):?gba_c0 = gba_X}
    gba_B2(gba_X:gba_c0):gba_c0 = { gba_Y:gba_c0 = gba_X; gba_Y }
    gba_w1 := union{gba_A : gba_i1, gba_B : gba_a1}
    gba_M1(gba_X:gba_i1, gba_Y:gba_a1, gba_C:logic):gba_w1 = if (gba_C?) then gba_w1.gba_A(gba_X) else gba_w1.gba_B(gba_Y)
    gba_p0(t:type) := class(gba_i1, gba_i0){gba_M<override>:[]gba_c0 = array{}, gba_V<override>(gba_X:?gba_c0):?gba_c0 = gba_X}
    gba_a1 := [int]gba_c0

# Generated program 16:11
gba_g11 := module:
    gba_B1(gba_X:gba_i0):gba_i0 = { var gba_Y:gba_i0 = gba_X; set gba_Y = gba_X; gba_Y }
    gba_c1 := class(gba_c0){gba_V:gba_q0(gba_q0(gba_c0))}
    gba_F0(gba_X:gba_c1):gba_q0(gba_q0(gba_c0)) = gba_X.gba_V
    gba_q0(t:type) := interface{gba_W:[]gba_i1}
    gba_a1 := gba_i2
    gba_i2 := interface{gba_N(gba_X:gba_a1):gba_a1, gba_V(gba_X:gba_c1):gba_c1, gba_M:?gba_c0 = false}
    gba_c0 := class{}
    gba_p0(t:type) := class(gba_i2){gba_N<override>(gba_X:gba_a1):gba_a1 = gba_X, gba_V<override>(gba_X:gba_c1):gba_c1 = gba_X}
    gba_i0 := interface(gba_i1){}
    gba_a0 := gba_c0
    gba_B3(gba_X:gba_q0(?gba_a0), gba_Y:gba_c0):tuple(gba_q0(?gba_a0), gba_c0) = (gba_X, gba_Y)
    gba_B0(gba_X:gba_i1, gba_Y:gba_i1):[]gba_i1 = array{gba_X, gba_Y}
    gba_i1 := interface{gba_M(gba_X:tuple(gba_c0, gba_i1)):tuple(gba_c0, gba_i1)}
    gba_v2(t:type) := union{gba_Some : t, gba_None : void}
    gba_M2(gba_X:tuple(gba_c1, tuple(gba_c1, gba_i1))):gba_v2(tuple(gba_c1, tuple(gba_c1, gba_i1))) = gba_v2(tuple(gba_c1, tuple(gba_c1, gba_i1))).gba_Some(gba_X)

# Generated program 16:13
gba_g13 := module:
    gba_c1 := class(gba_i2){gba_M(gba_X:int):int = gba_X, gba_W<override>(gba_X:?gba_a1):?gba_a1 = gba_X}
    gba_c0 := class<castable>(gba_p0(gba_p0(gba_c2)), gba_i2){gba_V:gba_c0, gba_W<override>(gba_X:?gba_a1):?gba_a1 = gba_X}
    gba_D0:?gba_c3 = false
    gba_i2 := interface{gba_N:[][int]gba_c0 = array{}, gba_W(gba_X:?gba_a1):?gba_a1}
    gba_B2(gba_X:[]gba_p1(tuple(int, gba_c2))):[]gba_p1(tuple(int, gba_c2)) = for (gba_Y : gba_X) { gba_Y }
    gba_B0(gba_X:gba_c1):gba_c1 = { gba_Y:gba_c1 = gba_X; gba_Y }
    gba_i0 := interface(gba_i2){gba_V:gba_a0}
    gba_O1(gba_X:gba_p0(gba_c0)):int = 1
    gba_O1(gba_X:int):int = 2
    gba_B1(gba_X:gba_p0(gba_c0), gba_Y:int):int = gba_O1(gba_X) + gba_O1(gba_Y)
    gba_c3 := class<final>(gba_i0){gba_W<override>(gba_X:?gba_a1):?gba_a1 = gba_X, gba_N<override>:[][int]gba_c0 = array{}}
    gba_c2 := class{gba_W(gba_X:gba_p0(gba_a0)):gba_p0(gba_a0) = gba_X}
    gba_i1 := interface(gba_i0){gba_M:gba_c0}
    gba_p0(t:type) := class{}
    gba_p1(t:type) := class(gba_p0(gba_c3)){gba_M(gba_X:gba_c1):gba_c1 = gba_X, gba_N:t, gba_W:gba_p1(t)}
    gba_a0 := gba_c3
    gba_a1 := gba_c2

# Generated program 16:14
gba_g14 := module:
    gba_B0(gba_X:gba_c1, gba_Y:gba_c1):[]gba_c1 = array{gba_X, gba_Y}
    gba_O2(gba_X:gba_p1(int)):int = 1
    gba_O2(gba_X:int):int = 2
    gba_B2(gba_X:gba_p1(int), gba_Y:int):int = gba_O2(gba_X) + gba_O2(gba_Y)
    gba_c2 := class<unique>{gba_V:tuple(int, gba_a0), gba_N(gba_X:gba_c2):gba_c2 = gba_X, gba_W:gba_c3}
    gba_F0(gba_X:tuple(gba_c1, gba_c0)):tuple(gba_c1, gba_c0) = gba_X
    gba_c0 := class<final>{}
    gba_B1(gba_X:[]gba_c3):[]gba_q0(?gba_c0) = for (gba_Y : gba_X) { gba_Y.gba_M }
    gba_B3(gba_X:[]gba_c2):[]tuple(int, gba_a0) = for (gba_Y : gba_X) { gba_Y.gba_V }
    gba_a0 := gba_q0(int)
    gba_c1 := class(gba_p1(gba_c3)){gba_V:gba_p0(gba_c0), gba_M:gba_q0(?gba_c0)}
    gba_q0(t:type) := interface{}
    gba_p1(t:type) := class<abstract>{}
    gba_p0(t:type) := class(gba_p1(gba_c0)){}
    gba_c3 := class<final>(gba_c1){}

# Generated program 16:15
gba_g15 := module:
    gba_B4(gba_X:[int]gba_q0(gba_p0(gba_c0))):[]gba_q0(gba_p0(gba_c0)) = for (gba_K -> gba_V : gba_X) { gba_V }
    gba_O2(gba_X:gba_p0(gba_c3)):int = 1
    gba_O2(gba_X:gba_p0([]int)):int = 2
    gba_B2(gba_X:gba_p0(gba_c3)):int = gba_O2(gba_X)
    gba_B3(gba_X:gba_c3):?gba_c1 = { if (gba_Y := gba_c1[gba_X]) then option{gba_Y} else false }
    gba_c0 := class<castable>{gba_N(gba_X:int):int = gba_X, gba_V:gba_c2}
    gba_c3 := class{}
    gba_c2 := class{gba_W:gba_c0}
    gba_p0(t:type) := class<abstract>(gba_i0){gba_N(gba_X:t):t = gba_X}
    gba_B0(gba_X:[int]?gba_p0(gba_c3)):[]?gba_p0(gba_c3) = for (gba_K -> gba_V : gba_X) { gba_V }
    gba_q0(t:type) := interface{}
    gba_i0 := interface{}
    gba_c1 := class<castable>(gba_c2, gba_i0){gba_N:gba_c0, gba_W<override>:gba_c0, gba_V:gba_c0}
    gba_i1 := interface(gba_i0){gba_M(gba_X:[int]gba_c2):[int]gba_c2}
    gba_F0(gba_X:gba_p0(gba_c1), gba_Y:[int]gba_p0(gba_c1)):[int]gba_p0(gba_c1) = gba_Y
    gba_u1 := union{gba_A : ?int, gba_B : tuple(int, logic), gba_N : void}
    gba_B1(gba_X:gba_u1):int =
        case (gba_X):
            gba_u1.gba_A(gba_Y : ?int) => 1
            gba_u1.gba_B(gba_Z : tuple(int, logic)) => 2
            gba_u1.gba_N() => 0
    gba_M1(gba_X:?int):gba_u1 = gba_u1.gba_A(gba_X)

# Generated program 16:18
gba_g18 := module:
    gba_w1 := union{gba_A : gba_a1, gba_B : int}
    gba_M1(gba_X:gba_a1, gba_Y:int, gba_C:logic):gba_w1 = if (gba_C?) then gba_w1.gba_A(gba_X) else gba_w1.gba_B(gba_Y)
    gba_c1 := class<unique>{gba_W:gba_s0, gba_V(gba_X:int):int = gba_X, gba_M(gba_X:gba_i0):gba_i0 = gba_X}
    gba_F0(gba_X:[][][]gba_i0, gba_Y:[][][]gba_i0):[]any = if (gba_Y.Length > 0) then gba_X else gba_Y
    gba_B2(gba_X:[]gba_c1, gba_N:int):[]gba_c1 = for (gba_I -> gba_Y : gba_X, gba_I > gba_N) { gba_Y }
    gba_u3 := union{gba_A : tuple(int, logic), gba_B : logic, gba_N : void}
    gba_B3(gba_X:gba_u3):int =
        case (gba_X):
            gba_u3.gba_A(gba_Y : tuple(int, logic)) => 1
            gba_u3.gba_B(gba_Z : logic) => 2
            gba_u3.gba_N() => 0
    gba_M3(gba_X:tuple(int, logic)):gba_u3 = gba_u3.gba_A(gba_X)
    gba_F1(gba_X:[]gba_c1, gba_Y:[]gba_c1):[]gba_c1 = if (gba_Y.Length > 0) then gba_X else gba_Y
    gba_a1 := ?gba_s0
    gba_s0 := struct{gba_X:?int}
    gba_c0 := class(gba_c1){gba_M<override>(gba_X:gba_i0):gba_i0 = gba_X, gba_V<override>(gba_X:int):int = gba_X}
    gba_i0 := interface{gba_W(gba_X:gba_c0):gba_c0, gba_N(gba_X:gba_i0):gba_i0}
    gba_B0(gba_X:gba_a1):gba_a1 = { var gba_Y:gba_a1 = gba_X; set gba_Y = gba_X; gba_Y }
    gba_a0 := [][]gba_c1

# Generated program 16:25
gba_g25 := module:
    gba_B0(gba_X:[]gba_i0):[][]gba_c1 = for (gba_Y : gba_X) { gba_Y.gba_W }
    gba_F0(gba_X:[]gba_c0, gba_Y:?gba_c1):?gba_c1 = gba_Y
    gba_a1 := gba_c1
    gba_v2(t:type) := union{gba_Some : t, gba_None : void}
    gba_B2(gba_X:gba_v2(tuple(int, logic))):?tuple(int, logic) =
        case (gba_X):
            gba_v2(tuple(int, logic)).gba_Some(gba_Y : tuple(int, logic)) => option{gba_Y}
            gba_v2(tuple(int, logic)).gba_None() => false
    gba_M2(gba_X:tuple(int, logic)):gba_v2(tuple(int, logic)) = gba_v2(tuple(int, logic)).gba_Some(gba_X)
    gba_B3(gba_X:type{_(:?int):gba_c1}, gba_Y:gba_c1):tuple(type{_(:?int):gba_c1}, gba_c1) = (gba_X, gba_Y)
    gba_i0 := interface{gba_W:[]gba_c1 = array{}}
    gba_B1(gba_X:[]gba_c0, gba_N:int):[]gba_c0 = for (gba_I -> gba_Y : gba_X, gba_I > gba_N) { gba_Y }
    gba_B4(gba_X:[]gba_a0):?[]gba_a0 = option{gba_X}
    gba_a0 := gba_c1
    gba_c0 := class<final>{}
    gba_c1 := class<final>{gba_N(gba_X:gba_i0):gba_i0 = gba_X}

# Generated program 16:26
gba_g26 := module:
    gba_c0 := class<abstract>{}
    gba_a0 := gba_c0
    gba_q0(t:type) := interface{gba_M:tuple(gba_c0, gba_c0)}
    gba_p1(t:type) := class<unique>{gba_M:int = 0, gba_N:gba_i0, gba_V:gba_c0}
    gba_O0(gba_X:gba_p0(gba_c0)):int = 1
    gba_O0(gba_X:int):int = 2
    gba_B0(gba_X:gba_p0(gba_c0), gba_Y:int):int = gba_O0(gba_X) + gba_O0(gba_Y)
    gba_i0 := interface{gba_V:[int]gba_p1(gba_i0) = map{}, gba_N(gba_X:?gba_a0):?gba_a0, gba_W:tuple(tuple(gba_s0, gba_i0), tuple(gba_s0, gba_s0))}
    gba_F1(gba_X:u where u:subtype(gba_q0(gba_p1(int)))):any = gba_X
    gba_s0 := struct{gba_X:int}
    gba_B2(gba_X:gba_s0):?gba_s0 = option{gba_X}
    gba_B1(gba_X:gba_a0):?gba_a0 = option{gba_X}
    gba_p0(t:type) := class(gba_i0){gba_V<override>:[int]gba_p1(gba_i0) = map{}, gba_M(gba_X:t):t = gba_X, gba_W<override>:tuple(tuple(gba_s0, gba_i0), tuple(gba_s0, gba_s0)), gba_N<override>(gba_X:?gba_a0):?gba_a0 = gba_X}
    gba_F2(gba_X:gba_p1(tuple(int, int))):gba_p1(tuple(int, int)) = gba_X
    gba_D0:?gba_c0 = false

# Generated program 16:28
gba_g28 := module:
    gba_F1(gba_X:gba_p0(gba_c0)):any = gba_X
    gba_p1(t:type) := class<unique>(gba_p0([]int)){gba_W:gba_p0(gba_a0), gba_N<override>:gba_p0([]int), gba_V:gba_s0}
    gba_a0 := type{_(:gba_s0):tuple(gba_s0, gba_c0)}
    gba_B0(gba_X:[int]gba_p1(gba_i0)):[int]gba_p1(gba_i0) = { var gba_Y:[int]gba_p1(gba_i0) = gba_X; set gba_Y = gba_X; gba_Y }
    gba_p0(t:type) := class<unique>{gba_N:gba_p0(t)}
    gba_s0 := struct{gba_X:int}
    gba_i0 := interface(gba_q0(gba_q0(gba_s0))){gba_M:gba_p0(gba_c0)}
    gba_B1(gba_X:[int][]gba_c0):[][]gba_c0 = for (gba_K -> gba_V : gba_X) { gba_V }
    gba_F0(gba_X:[]gba_s0):any = gba_X
    gba_c0 := class{}
    gba_B2(gba_X:gba_i0):gba_i0 = { gba_Y:gba_i0 = gba_X; gba_Y }
    gba_q0(t:type) := interface{gba_V(gba_X:[int]int):[int]int, gba_N(gba_X:gba_p0(int)):gba_p0(int)}

# Generated program 16:30
gba_g30 := module:
    gba_i1 := interface{gba_M(gba_X:[]int):[]int, gba_V:gba_s0}
    gba_p1(t:type) := class{gba_M(gba_X:gba_q0(gba_s0)):gba_q0(gba_s0) = gba_X}
    gba_B2(gba_X:[]gba_p0(gba_i0)):[]int = for (gba_Y : gba_X) { gba_Y.gba_N }
    gba_D1:?type{_(:gba_i0):gba_i0} = false
    gba_c0 := class<castable>(gba_p0(int)){gba_N<override>:int = 0, gba_V<override>:gba_s0}
    gba_i2 := interface{}
    gba_O1(gba_X:gba_p0(gba_c0)):int = 1
    gba_O1(gba_X:int):int = 2
    gba_B1(gba_X:gba_p0(gba_c0), gba_Y:int):int = gba_O1(gba_X) + gba_O1(gba_Y)
    gba_s0 := struct{gba_X:?int}
    gba_F2(gba_X:gba_q0([]int), gba_Y:gba_p0([int]gba_c0)):gba_p0([int]gba_c0) = gba_Y
    gba_B0(gba_X:tuple(gba_p0(gba_c0), gba_p1(tuple(gba_i2, gba_i2)))):gba_p0(gba_c0) = gba_X(0)
    gba_B4(gba_X:?[]gba_p0(gba_i1), gba_D:[]gba_p0(gba_i1)):[]gba_p0(gba_i1) = if (gba_Y := gba_X?) then gba_Y else gba_D
    gba_F0(gba_X:gba_q0(gba_p0(gba_i1))):gba_q0(gba_p0(gba_i1)) = gba_X
    gba_q0(t:type) := interface(gba_i1){gba_N:gba_q0(t)}
    gba_p0(t:type) := class<unique>(gba_i2, gba_i1){gba_M<override>(gba_X:[]int):[]int = gba_X, gba_N:int = 0}
    gba_B3(gba_X:gba_c0, gba_Y:[]int):[]int = { gba_L := gba_X; gba_L.gba_M(gba_Y) }
    gba_i0 := interface{gba_N:gba_i1}

# Generated program 16:34
gba_g34 := module:
    gba_s0 := struct{gba_X:int}
    gba_B1(gba_X:gba_c0):gba_c0 = { gba_L := gba_X.gba_N; gba_L }
    gba_F1(gba_X:[int]int):[int]int = gba_X
    gba_q0(t:type) := interface{}
    gba_c1 := class(gba_q0(gba_q0(gba_c1))){gba_M(gba_X:gba_c0):gba_c0 = gba_X, gba_N:gba_c0, gba_W:tuple(?gba_c1, gba_q0(int))}
    gba_c0 := class<castable>{gba_M(gba_X:?gba_c0):?gba_c0 = gba_X, gba_N:gba_c0}
    gba_B0(gba_X:gba_s0, gba_Y:int):tuple(gba_s0, int) = (gba_X, gba_Y)
    gba_D0:??tuple(gba_c1, gba_c0) = false

# Generated program 16:37
gba_g37 := module:
    gba_B3(gba_X:[]tuple(?gba_c0, int), gba_N:int):[]tuple(?gba_c0, int) = for (gba_I -> gba_Y : gba_X, gba_I > gba_N) { gba_Y }
    gba_q1(t:type) := interface(gba_q0(gba_c0)){}
    gba_q0(t:type) := interface{}
    gba_O2(gba_X:gba_q1(logic)):int = 1
    gba_O2(gba_X:int):int = 2
    gba_B2(gba_X:gba_q1(logic), gba_Y:int):int = gba_O2(gba_X) + gba_O2(gba_Y)
    gba_c0 := class<final>(gba_q1(gba_q0(int))){gba_V:gba_q0([int]gba_c0), gba_M:gba_q1(gba_q0(gba_c0)), gba_W:gba_q0(gba_q1(int))}
    gba_B0(gba_X:gba_q1([int]gba_s0)):gba_q1([int]gba_s0) = { gba_Y:gba_q1([int]gba_s0) = gba_X; gba_Y }
    gba_D1:?gba_q1(?int) = false
    gba_B1(gba_X:[]?[]int):[][]int = for (gba_Y : gba_X, gba_Z := gba_Y?) { gba_Z }
    gba_F0(gba_X:int):int = gba_X
    gba_s0 := struct{gba_X:int}

# Generated program 16:38
gba_g38 := module:
    gba_O3(gba_X:gba_q1(gba_c1)):int = 1
    gba_O3(gba_X:int):int = 2
    gba_B3(gba_X:gba_q1(gba_c1), gba_Y:int):int = gba_O3(gba_X) + gba_O3(gba_Y)
    gba_F0(gba_X:gba_q0(int)):int = gba_X.gba_W
    gba_q1(t:type) := interface(gba_q0(gba_c1)){gba_V:gba_c2}
    gba_F1(gba_X:gba_q0(int), gba_Y:gba_c1):gba_c1 = gba_Y
    gba_B0(gba_X:[]gba_c2):[]int = for (gba_Y : gba_X) { gba_Y.gba_W }
    gba_c2 := class(gba_q0(gba_c2)){}
    gba_c1 := class<castable>(gba_q0(gba_c2)){gba_W<override>:int = 0}
    gba_B4(gba_X:[][]int, gba_N:int):[][]int = for (gba_I -> gba_Y : gba_X, gba_I > gba_N) { gba_Y }
    gba_B2(gba_X:gba_c0):?gba_c0 = option{gba_X}
    gba_B1(gba_X:gba_q0(gba_c0)):int = { gba_L := gba_X.gba_W; gba_L }
    gba_c0 := class(gba_c1){gba_W<override>:int, gba_N:[int]gba_q0(int) = map{}, gba_V(gba_X:gba_c1):gba_c1 = gba_X}
    gba_q0(t:type) := interface{gba_W:int = 0}

# Generated program 16:39
gba_g39 := module:
    gba_i1 := interface(gba_i0){gba_W:gba_i0, gba_N:gba_c0}
    gba_B2(gba_X:?gba_q0(gba_q0(gba_c0)), gba_D:gba_q0(gba_q0(gba_c0))):gba_q0(gba_q0(gba_c0)) = if (gba_Y := gba_X?) then gba_Y else gba_D
    gba_a0 := gba_i1
    gba_q0(t:type) := interface(gba_i0){}
    gba_v0(t:type) := union{gba_Some : t, gba_None : void}
    gba_B0(gba_X:gba_v0(?int)):??int =
        case (gba_X):
            gba_v0(?int).gba_Some(gba_Y : ?int) => option{gba_Y}
            gba_v0(?int).gba_None() => false
    gba_M0(gba_X:?int):gba_v0(?int) = gba_v0(?int).gba_Some(gba_X)
    gba_F0(gba_X:u where u:subtype(gba_c0)):u = gba_X
    gba_F1(gba_X:gba_c2, gba_Y:gba_c0):gba_c0 = gba_X.gba_M(gba_Y)
    gba_F2(gba_X:gba_c0, gba_Y:gba_c0):gba_c0 = gba_X.gba_V(gba_Y)
    gba_B1(gba_X:gba_i0, gba_Y:gba_i0):[]gba_i0 = array{gba_X, gba_Y}
    gba_i0 := interface{gba_V(gba_X:gba_c0):gba_c0, gba_M(gba_X:gba_c0):gba_c0}
    gba_c1 := class<abstract>{}
    gba_D3:?int = false
    gba_c0 := class<unique>(gba_c1, gba_q0(gba_c2)){gba_V<override>(gba_X:gba_c0):gba_c0 = gba_X, gba_M<override>(gba_X:gba_c0):gba_c0 = gba_X}
    gba_c2 := class(gba_q0(gba_i1)){gba_V<override>(gba_X:gba_c0):gba_c0 = gba_X, gba_M<override>(gba_X:gba_c0):gba_c0 = gba_X}

# Generated program 16:45
gba_g45 := module:
    gba_i0 := interface(gba_q0(gba_c2)){gba_W:gba_c2}
    gba_c1 := class(gba_i0){gba_W<override>:gba_c2}
    gba_F2(gba_X:u where u:subtype(gba_c2)):gba_c2 = gba_X
    gba_c0 := class<abstract>{}
    gba_a1 := ?gba_c3
    gba_c3 := class<final>(gba_q0(gba_a0)){gba_W:gba_q0(gba_a1), gba_V(gba_X:gba_q0(gba_a0)):gba_q0(gba_a0) = gba_X, gba_N(gba_X:gba_s0):gba_s0 = gba_X}
    gba_B0(gba_X:[]int, gba_Y:gba_c3):tuple([]int, gba_c3) = (gba_X, gba_Y)
    gba_s0 := struct{gba_X:gba_c0}
    gba_B1(gba_X:gba_c3, gba_Y:gba_c3):[]gba_c3 = array{gba_X, gba_Y}
    gba_F1(gba_X:gba_a0):gba_a0 = gba_X
    gba_a0 := gba_c3
    gba_q0(t:type) := interface{gba_M:gba_s0}
    gba_c2 := class<castable>(gba_i0){gba_W<override>:gba_c2, gba_V:gba_c0, gba_N(gba_X:tuple(gba_c0, gba_a0)):tuple(gba_c0, gba_a0) = gba_X}
    gba_F0(gba_X:u where u:subtype(gba_a1)):gba_a1 = gba_X
    gba_F3(gba_X:gba_c2):gba_c2 = gba_X.gba_W

# Generated program 16:47
gba_g47 := module:
    gba_q1(t:type) := interface(gba_q0(int)){}
    gba_B1(gba_X:?gba_c1, gba_D:gba_c1):gba_c1 = if (gba_Y := gba_X?) then gba_Y else gba_D
    gba_D0:?gba_q1(gba_p0(gba_c0)) = false
    gba_v2(t:type) := union{gba_Some : t, gba_None : void}
    gba_M2(gba_X:gba_q1(gba_c1)):gba_v2(gba_q1(gba_c1)) = gba_v2(gba_q1(gba_c1)).gba_Some(gba_X)
    gba_c0 := class(gba_q0(gba_q0(gba_c0))){gba_M(gba_X:gba_s0):gba_s0 = gba_X, gba_N:gba_q0(gba_c1), gba_V<override>(gba_X:gba_q0(gba_q0(gba_c0))):gba_q0(gba_q0(gba_c0)) = gba_X}
    gba_B3(gba_X:[]?[int]gba_s0):[][int]gba_s0 = for (gba_Y : gba_X, gba_Z := gba_Y?) { gba_Z }
    gba_s0 := struct{gba_X:int}
    gba_c1 := class<abstract>{}
    gba_w0 := union{gba_A : ?[]gba_c1, gba_B : gba_s0}
    gba_M0(gba_X:?[]gba_c1, gba_Y:gba_s0, gba_C:logic):gba_w0 = if (gba_C?) then gba_w0.gba_A(gba_X) else gba_w0.gba_B(gba_Y)
    gba_B4(gba_X:gba_c0, gba_Y:gba_q0(gba_q0(gba_c0))):[]gba_q0(gba_q0(gba_c0)) = array{gba_X, gba_Y}
    gba_p0(t:type) := class<unique>(gba_c1){gba_N:int = 0, gba_M(gba_X:t):t = gba_X, gba_W(gba_X:[int]t):[int]t = gba_X}
    gba_q0(t:type) := interface{gba_V(gba_X:gba_q0(t)):gba_q0(t)}

# Generated program 16:48
gba_g48 := module:
    gba_B2(gba_X:[]gba_q1(gba_c1), gba_N:int):[]gba_q1(gba_c1) = for (gba_I -> gba_Y : gba_X, gba_I > gba_N) { gba_Y }
    gba_c3 := class<abstract>{gba_W:[int]gba_c3 = map{}}
    gba_c0 := class{gba_N(gba_X:gba_c2):gba_c2 = gba_X}
    gba_F0(gba_X:u where u:subtype(gba_q0(tuple(gba_c0, gba_c2)))):u = gba_X
    gba_F2(gba_X:u where u:subtype(tuple(int, int))):u = gba_X
    gba_B1(gba_X:[]int, gba_N:int):[]int = for (gba_I -> gba_Y : gba_X, gba_I > gba_N) { gba_Y }
    gba_q0(t:type) := interface(gba_q1(t)){gba_V:int, gba_N:t}
    gba_c1 := class(gba_c2, gba_q1(int)){gba_V:[]gba_c2 = array{}}
    gba_s0 := struct{gba_X:?int}
    gba_q1(t:type) := interface{}
    gba_B0(gba_X:tuple(??gba_s0, [][int]gba_c2)):??gba_s0 = gba_X(0)
    gba_F1(gba_X:u where u:subtype(gba_q1(gba_q0(gba_c1)))):gba_q1(gba_q0(gba_c1)) = gba_X
    gba_c2 := class<abstract>{}

# Generated program 16:50
gba_g50 := module:
    gba_a1 := []int
    gba_a0 := gba_q0([int]gba_c0)
    gba_v1(t:type) := union{gba_Some : t, gba_None : void}
    gba_B1(gba_X:gba_v1(tuple(int, logic))):?tuple(int, logic) =
        case (gba_X):
            gba_v1(tuple(int, logic)).gba_Some(gba_Y : tuple(int, logic)) => option{gba_Y}
            gba_v1(tuple(int, logic)).gba_None() => false
    gba_M1(gba_X:tuple(int, logic)):gba_v1(tuple(int, logic)) = gba_v1(tuple(int, logic)).gba_Some(gba_X)
    gba_q0(t:type) := interface{}
    gba_F0(gba_X:int):int = gba_X
    gba_B0(gba_X:gba_c0):gba_c0 = { var gba_Y:gba_c0 = gba_X; set gba_Y = gba_X; gba_Y }
    gba_c0 := class<final>{gba_W:gba_c0, gba_M:gba_a0}
    gba_F1(gba_X:gba_c0):any = gba_X

# Generated program 16:51
gba_g51 := module:
    gba_B0(gba_X:[int]type{_(:[int]gba_c1):gba_c2}):[]type{_(:[int]gba_c1):gba_c2} = for (gba_K -> gba_V : gba_X) { gba_V }
    gba_c2 := class{gba_N(gba_X:[]gba_c0):[]gba_c0 = gba_X}
    gba_u3 := union{gba_A : logic, gba_B : logic, gba_N : void}
    gba_B3(gba_X:gba_u3):int =
        case (gba_X):
            gba_u3.gba_A(gba_Y : logic) => 1
            gba_u3.gba_B(gba_Z : logic) => 2
            gba_u3.gba_N() => 0
    gba_M3(gba_X:logic):gba_u3 = gba_u3.gba_A(gba_X)
    gba_c0 := class<abstract>(gba_i0, gba_i2){gba_V(gba_X:gba_i2):gba_i2 = gba_X, gba_N<override>(gba_X:gba_c1):gba_c1 = gba_X}
    gba_i0 := interface(gba_i2){gba_W:[]gba_c2, gba_N(gba_X:gba_c1):gba_c1}
    gba_F2(gba_X:gba_i0):gba_i0 = gba_X
    gba_B1(gba_X:[int][int]int):[][int]int = for (gba_K -> gba_V : gba_X) { gba_V }
    gba_F0(gba_X:gba_c0):gba_i0 = gba_X
    gba_F1(gba_X:gba_i2):gba_i2 = gba_X
    gba_F3(gba_X:[]gba_c2, gba_Y:[]gba_c2):[]any = if (gba_Y.Length > 0) then gba_X else gba_Y
    gba_v4(t:type) := union{gba_Some : t, gba_None : void}
    gba_M4(gba_X:gba_c2):gba_v4(gba_c2) = gba_v4(gba_c2).gba_Some(gba_X)
    gba_i1 := interface(gba_i2, gba_i0){gba_M:gba_i0, gba_V(gba_X:[int]gba_c2):[int]gba_c2}
    gba_w2 := union{gba_A : gba_c0, gba_B : int}
    gba_M2(gba_X:gba_c0, gba_Y:int, gba_C:logic):gba_w2 = if (gba_C?) then gba_w2.gba_A(gba_X) else gba_w2.gba_B(gba_Y)
    gba_c1 := class{gba_M:gba_i2}
    gba_i2 := interface{}

# Generated program 16:54
gba_g54 := module:
    gba_i1 := interface{}
    gba_B1(gba_X:tuple(gba_c3, gba_a0)):gba_c3 = gba_X(0)
    gba_c2 := class<final>(gba_p0(gba_c2), gba_i2){}
    gba_B2(gba_X:?gba_c2, gba_D:gba_c2):gba_c2 = if (gba_Y := gba_X?) then gba_Y else gba_D
    gba_B0(gba_X:[]gba_c0, gba_N:int):[]gba_c0 = for (gba_I -> gba_Y : gba_X, gba_I > gba_N) { gba_Y }
    gba_a0 := gba_c0
    gba_B3(gba_X:gba_c1):?gba_c1 = option{gba_X}
    gba_p0(t:type) := class<unique>{}
    gba_B4(gba_X:gba_p0(gba_p0(gba_c0))):gba_p0(gba_p0(gba_c0)) = { var gba_Y:gba_p0(gba_p0(gba_c0)) = gba_X; set gba_Y = gba_X; gba_Y }
    gba_F0(gba_X:gba_p0([]gba_c3), gba_Y:gba_p0(gba_p0(gba_c2))):gba_p0(gba_p0(gba_c2)) = gba_Y
    gba_i0 := interface(gba_i2){}
    gba_i2 := interface{}
    gba_c0 := class{}
    gba_c3 := class<abstract>{gba_M(gba_X:gba_c3):gba_c3 = gba_X, gba_N(gba_X:gba_c0):gba_c0 = gba_X, gba_W:gba_p0(gba_c2)}
    gba_c1 := class<final>(gba_p0(?gba_i1)){gba_V:gba_a0, gba_M(gba_X:gba_a0):gba_a0 = gba_X}

# Generated program 16:55
gba_g55 := module:
    gba_F0(gba_X:u where u:subtype([int]gba_c2)):[int]gba_c2 = gba_X
    gba_c2 := class{gba_N:gba_c1}
    gba_B1(gba_X:[]gba_c3):[]gba_c1 = for (gba_Y : gba_X) { gba_Y.gba_N }
    gba_a1 := gba_c0
    gba_F1(gba_X:gba_c0, gba_Y:gba_c3):gba_c3 = gba_X.gba_V(gba_Y)
    gba_B0(gba_X:[]gba_c0):[]gba_c2 = for (gba_Y : gba_X) { gba_Y }
    gba_F2(gba_X:int):any = gba_X
    gba_c3 := class{gba_N:gba_c1}
    gba_c0 := class(gba_c2){gba_V(gba_X:gba_c3):gba_c3 = gba_X, gba_N<override>:gba_c1, gba_W:gba_c3}
    gba_a0 := gba_c2
    gba_c1 := class(gba_c2){gba_M:int = 0, gba_V(gba_X:gba_c3):gba_c3 = gba_X, gba_N<override>:gba_c1}
    gba_F3(gba_X:u where u:subtype(gba_a1)):u = gba_X
    gba_s0 := struct{gba_X:?int}

# Generated program 16:58
gba_g58 := module:
    gba_s0 := struct{gba_X:[]int}
    gba_B1(gba_X:int):int = { gba_Y:int = gba_X; gba_Y }
    gba_v2(t:type) := union{gba_Some : t, gba_None : void}
    gba_B2(gba_X:gba_v2(?int)):??int =
        case (gba_X):
            gba_v2(?int).gba_Some(gba_Y : ?int) => option{gba_Y}
            gba_v2(?int).gba_None() => false
    gba_M2(gba_X:?int):gba_v2(?int) = gba_v2(?int).gba_Some(gba_X)
    gba_i0 := interface{gba_N:[int]?int = map{}, gba_M:[][]gba_i2, gba_W(gba_X:int):int}
    gba_i1 := interface(gba_i0){}
    gba_c1 := class<abstract>(gba_c0){gba_N(gba_X:gba_c1):gba_c1 = gba_X}
    gba_F0(gba_X:[]int, gba_Y:tuple(gba_i1, gba_c0)):any = gba_Y
    gba_c0 := class{gba_M(gba_X:gba_s0):gba_s0 = gba_X, gba_V:gba_i1, gba_W(gba_X:gba_c0):gba_c0 = gba_X}
    gba_v0(t:type) := union{gba_Some : t, gba_None : void}
    gba_B0(gba_X:gba_v0(tuple(int, logic))):?tuple(int, logic) =
        case (gba_X):
            gba_v0(tuple(int, logic)).gba_Some(gba_Y : tuple(int, logic)) => option{gba_Y}
            gba_v0(tuple(int, logic)).gba_None() => false
    gba_M0(gba_X:tuple(int, logic)):gba_v0(tuple(int, logic)) = gba_v0(tuple(int, logic)).gba_Some(gba_X)
    gba_i2 := interface(gba_i0){gba_V:int}

# Generated program 16:59
gba_g59 := module:
    gba_F3(gba_X:u where u:subtype(gba_i1)):u = gba_X
    gba_c1 := class<castable>(gba_c0, gba_i0){gba_N:?int = false, gba_W<override>(gba_X:gba_c0):gba_c0 = gba_X}
    gba_q1(t:type) := interface(gba_i0){}
    gba_i0 := interface{gba_W(gba_X:gba_c0):gba_c0, gba_V:gba_c0, gba_M:tuple(type{_(:gba_s0):int}, gba_i0)}
    gba_F1(gba_X:gba_q1(gba_s0), gba_Y:gba_i0):gba_i0 = gba_Y
    gba_s0 := struct{gba_X:?int}
    gba_F0(gba_X:gba_q1([]gba_c1)):gba_q1([]gba_c1) = gba_X
    gba_c0 := class<unique>{}
    gba_F2(gba_X:u where u:subtype(gba_i1)):gba_i1 = gba_X
    gba_i1 := interface(gba_q1(gba_q1(gba_c1))){}
    gba_B0(gba_X:gba_i0, gba_Y:gba_c0):gba_c0 = { gba_L := gba_X; gba_L.gba_W(gba_Y) }
    gba_q0(t:type) := interface(gba_i1){gba_N:int}
    gba_B1(gba_X:[][]tuple(int, gba_c0), gba_N:int):[][]tuple(int, gba_c0) = for (gba_I -> gba_Y : gba_X, gba_I > gba_N) { gba_Y }

# Generated program 16:61
gba_g61 := module:
    gba_c0 := class<castable>{}
    gba_c1 := class<unique>{gba_M(gba_X:[int]int):[int]int = gba_X, gba_W(gba_X:gba_c0):gba_c0 = gba_X, gba_N(gba_X:gba_c2):gba_c2 = gba_X}
    gba_B1(gba_X:int, gba_Y:int):[]int = array{gba_X, gba_Y}
    gba_B0(gba_X:[int]gba_c0):[]gba_c0 = for (gba_K -> gba_V : gba_X) { gba_V }
    gba_a0 := gba_c2
    gba_F0(gba_X:u where u:subtype(int)):any = gba_X
    gba_c2 := class(gba_c1){}
    gba_B2(gba_X:[int]int):[int]int = { var gba_Y:[int]int = gba_X; set gba_Y = gba_X; gba_Y }

# Generated program 16:63
gba_g63 := module:
    gba_c1 := class{gba_N:tuple(gba_q0(gba_c0), gba_c0), gba_M:tuple(gba_c1, gba_c1), gba_V(gba_X:gba_c0):gba_c0 = gba_X}
    gba_c0 := class<abstract>(gba_q0(int)){gba_N:gba_c0}
    gba_F1(gba_X:u where u:subtype(int)):u = gba_X
    gba_q0(t:type) := interface{gba_M:t}
    gba_i0 := interface(gba_q0(gba_c1)){gba_N:int = 0, gba_V(gba_X:gba_q1(gba_c0)):gba_q1(gba_c0)}
    gba_O1(gba_X:gba_p0(gba_c3)):int = 1
    gba_O1(gba_X:int):int = 2
    gba_B1(gba_X:gba_p0(gba_c3), gba_Y:int):int = gba_O1(gba_X) + gba_O1(gba_Y)
    gba_c3 := class<final>{gba_V(gba_X:gba_i0):gba_i0 = gba_X, gba_M(gba_X:gba_c0):gba_c0 = gba_X, gba_N:gba_c0}
    gba_p0(t:type) := class(gba_i0){gba_N<override>:int, gba_V<override>(gba_X:gba_q1(gba_c0)):gba_q1(gba_c0) = gba_X}
    gba_w2 := union{gba_A : gba_c0, gba_B : gba_i0}
    gba_M2(gba_X:gba_c0, gba_Y:gba_i0, gba_C:logic):gba_w2 = if (gba_C?) then gba_w2.gba_A(gba_X) else gba_w2.gba_B(gba_Y)
    gba_w0 := union{gba_A : gba_q1(gba_c3), gba_B : gba_c1}
    gba_M0(gba_X:gba_q1(gba_c3), gba_Y:gba_c1, gba_C:logic):gba_w0 = if (gba_C?) then gba_w0.gba_A(gba_X) else gba_w0.gba_B(gba_Y)
    gba_F0(gba_X:gba_p0(gba_q1(int))):gba_c1 = gba_X.gba_M
    gba_p1(t:type) := class<abstract>(gba_q0(gba_i0)){gba_W(gba_X:gba_c0):gba_c0 = gba_X, gba_M<override>:gba_i0, gba_V:?[]gba_c1 = false}
    gba_q1(t:type) := interface(gba_q0(t)){gba_V:gba_q1(t), gba_W:int}
    gba_c2 := class(gba_q0(gba_c0)){gba_W:gba_c1}
    gba_B3(gba_X:?gba_p0(gba_p0(gba_c0)), gba_D:gba_p0(gba_p0(gba_c0))):gba_p0(gba_p0(gba_c0)) = if (gba_Y := gba_X?) then gba_Y else gba_D

# Generated program 16:65
gba_g65 := module:
    gba_a0 := []gba_c1
    gba_w1 := union{gba_A : []gba_c1, gba_B : gba_c1}
    gba_M1(gba_X:[]gba_c1, gba_Y:gba_c1, gba_C:logic):gba_w1 = if (gba_C?) then gba_w1.gba_A(gba_X) else gba_w1.gba_B(gba_Y)
    gba_v2(t:type) := union{gba_Some : t, gba_None : void}
    gba_B2(gba_X:gba_v2([]int)):?[]int =
        case (gba_X):
            gba_v2([]int).gba_Some(gba_Y : []int) => option{gba_Y}
            gba_v2([]int).gba_None() => false
    gba_M2(gba_X:[]int):gba_v2([]int) = gba_v2([]int).gba_Some(gba_X)
    gba_c1 := class{}
    gba_F2(gba_X:[int][int]gba_c0):[int][int]gba_c0 = gba_X
    gba_F1(gba_X:?[]gba_c1):any = gba_X
    gba_c0 := class{}
    gba_v0(t:type) := union{gba_Some : t, gba_None : void}
    gba_M0(gba_X:gba_c0):gba_v0(gba_c0) = gba_v0(gba_c0).gba_Some(gba_X)
    gba_F0(gba_X:u where u:subtype([int]gba_c0)):[int]gba_c0 = gba_X

# Generated program 16:67
gba_g67 := module:
    gba_B2(gba_X:[]gba_c0, gba_N:int):[]gba_c0 = for (gba_I -> gba_Y : gba_X, gba_I > gba_N) { gba_Y }
    gba_p0(t:type) := class<unique>(gba_i2){}
    gba_B1(gba_X:gba_c1):gba_c1 = { gba_L := gba_X.gba_N; gba_L }
    gba_i2 := interface(gba_i0){gba_V:[int]gba_c0, gba_M:gba_i2}
    gba_F0(gba_X:[int]gba_c1, gba_Y:[]gba_s0):[]gba_s0 = gba_Y
    gba_v0(t:type) := union{gba_Some : t, gba_None : void}
    gba_B0(gba_X:gba_v0(?int)):??int =
        case (gba_X):
            gba_v0(?int).gba_Some(gba_Y : ?int) => option{gba_Y}
            gba_v0(?int).gba_None() => false
    gba_M0(gba_X:?int):gba_v0(?int) = gba_v0(?int).gba_Some(gba_X)
    gba_a0 := type{_(:int):int}
    gba_s0 := struct{gba_X:[]int}
    gba_c0 := class(gba_c1){gba_N<override>:gba_c1, gba_W<override>:gba_a0, gba_M:int}
    gba_a1 := gba_c1
    gba_c1 := class<unique>(gba_i0){gba_V:gba_a1, gba_N:gba_c1}
    gba_i0 := interface{gba_W:gba_a0}
    gba_i1 := interface{gba_N:gba_c1}
    gba_F2(gba_X:[]type{_(:gba_p0(gba_i2)):gba_p0(gba_c1)}, gba_Y:[]type{_(:gba_p0(gba_i2)):gba_p0(gba_c1)}):[]type{_(:gba_p0(gba_i2)):gba_p0(gba_c1)} = if (gba_Y.Length > 0) then gba_X else gba_Y
    gba_F1(gba_X:u where u:subtype([int]gba_c1)):[int]gba_c1 = gba_X

# Generated program 16:68
gba_g68 := module:
    gba_i0 := interface{gba_W:tuple([int]int, int)}
    gba_F0(gba_X:gba_q0(gba_p0(gba_c0))):gba_q0(gba_p0(gba_c0)) = gba_X
    gba_O1(gba_X:gba_p0(logic)):int = 1
    gba_O1(gba_X:int):int = 2
    gba_B1(gba_X:gba_p0(logic), gba_Y:int):int = gba_O1(gba_X) + gba_O1(gba_Y)
    gba_c0 := class<unique>{gba_N:int = 0}
    gba_p0(t:type) := class<unique>(gba_c0, gba_i0){gba_M:int = 0, gba_N<override>:int = 0, gba_V:t}
    gba_F1(gba_X:[]gba_c0, gba_Y:[]gba_c0):[]any = if (gba_Y.Length > 0) then gba_X else gba_Y
    gba_q0(t:type) := interface{gba_W:tuple(tuple(t, t), gba_q0(t)), gba_N:gba_p0(gba_p0(int))}
    gba_p1(t:type) := class(gba_p0([]t)){gba_N<override>:int = 0}
    gba_v0(t:type) := union{gba_Some : t, gba_None : void}
    gba_M0(gba_X:tuple(gba_p0(int), [int]int)):gba_v0(tuple(gba_p0(int), [int]int)) = gba_v0(tuple(gba_p0(int), [int]int)).gba_Some(gba_X)

# Generated program 16:71
gba_g71 := module:
    gba_c0 := class<unique>{gba_V:gba_i2, gba_M:gba_i1}
    gba_F1(gba_X:gba_p1(gba_p1(int)), gba_Y:int):int = gba_Y
    gba_p0(t:type) := class(gba_p1([int]t), gba_i0){gba_N<override>:gba_c0, gba_M<override>(gba_X:gba_c1):gba_c1 = gba_X, gba_V<override>(gba_X:gba_c0):gba_c0 = gba_X}
    gba_F2(gba_X:gba_p1(int)):any = gba_X
    gba_p1(t:type) := class{gba_W(gba_X:gba_i2):gba_i2 = gba_X, gba_V(gba_X:gba_c0):gba_c0 = gba_X}
    gba_F3(gba_X:u where u:subtype(gba_p0(gba_c0))):u = gba_X
    gba_u1 := union{gba_A : int, gba_B : int, gba_N : void}
    gba_B1(gba_X:gba_u1):int =
        case (gba_X):
            gba_u1.gba_A(gba_Y : int) => 1
            gba_u1.gba_B(gba_Z : int) => 2
            gba_u1.gba_N() => 0
    gba_M1(gba_X:int):gba_u1 = gba_u1.gba_A(gba_X)
    gba_F0(gba_X:gba_c0):gba_i1 = gba_X.gba_M
    gba_B0(gba_X:[]???gba_c1):[]??gba_c1 = for (gba_Y : gba_X, gba_Z := gba_Y?) { gba_Z }
    gba_i1 := interface{gba_W(gba_X:gba_c1):gba_c1, gba_N(gba_X:[]int):[]int}
    gba_i2 := interface(gba_i1){}
    gba_c1 := class{}
    gba_i0 := interface{gba_M(gba_X:gba_c1):gba_c1, gba_N:gba_c0}

# Generated program 16:73
gba_g73 := module:
    gba_i2 := interface(gba_q1(gba_c1), gba_i0){}
    gba_v0(t:type) := union{gba_Some : t, gba_None : void}
    gba_B0(gba_X:gba_v0(tuple(int, logic))):?tuple(int, logic) =
        case (gba_X):
            gba_v0(tuple(int, logic)).gba_Some(gba_Y : tuple(int, logic)) => option{gba_Y}
            gba_v0(tuple(int, logic)).gba_None() => false
    gba_M0(gba_X:tuple(int, logic)):gba_v0(tuple(int, logic)) = gba_v0(tuple(int, logic)).gba_Some(gba_X)
    gba_a1 := gba_c1
    gba_q0(t:type) := interface{gba_W(gba_X:gba_c1):gba_c1}
    gba_v2(t:type) := union{gba_Some : t, gba_None : void}
    gba_M2(gba_X:gba_q0(gba_q0(gba_c1))):gba_v2(gba_q0(gba_q0(gba_c1))) = gba_v2(gba_q0(gba_q0(gba_c1))).gba_Some(gba_X)
    gba_a0 := gba_c0
    gba_F0(gba_X:u where u:subtype(gba_s0)):gba_s0 = gba_X
    gba_c0 := class<abstract>(gba_q1(gba_s0)){}
    gba_c1 := class(gba_q1(gba_a0)){gba_W(gba_X:gba_i1):gba_i1 = gba_X, gba_M:int = 0}
    gba_B4(gba_X:[]gba_q1(gba_i1), gba_N:int):[]gba_q1(gba_i1) = for (gba_I -> gba_Y : gba_X, gba_I > gba_N) { gba_Y }
    gba_F2(gba_X:gba_q1(gba_c1)):gba_q1(gba_c1) = gba_X
    gba_i1 := interface{gba_W:int = 0, gba_N:gba_c1}
    gba_s0 := struct{gba_X:?int}
    gba_i0 := interface{gba_N:gba_c1}
    gba_O3(gba_X:gba_q0(int)):int = 1
    gba_O3(gba_X:int):int = 2
    gba_B3(gba_X:gba_q0(int), gba_Y:int):int = gba_O3(gba_X) + gba_O3(gba_Y)
    gba_p0(t:type) := class(gba_c0){}
    gba_B1(gba_X:[]gba_i2):[]gba_i2 = for (gba_Y : gba_X) { gba_Y }
    gba_F1(gba_X:[]?gba_a0, gba_Y:[]?gba_a0):[]any = if (gba_Y.Length > 0) then gba_X else gba_Y
    gba_q1(t:type) := interface{}

# Generated program 16:74
gba_g74 := module:
    gba_s0 := struct{gba_X:int}
    gba_v2(t:type) := union{gba_Some : t, gba_None : void}
    gba_M2(gba_X:gba_q0(?int)):gba_v2(gba_q0(?int)) = gba_v2(gba_q0(?int)).gba_Some(gba_X)
    gba_q1(t:type) := interface{gba_W(gba_X:gba_s0):gba_s0, gba_V:[]int = array{}}
    gba_c0 := class<abstract>{gba_N(gba_X:[int]gba_c0):[int]gba_c0 = gba_X, gba_M:gba_s0}
    gba_u1 := union{gba_A : []int, gba_B : tuple(int, logic), gba_N : void}
    gba_B1(gba_X:gba_u1):int =
        case (gba_X):
            gba_u1.gba_A(gba_Y : []int) => 1
            gba_u1.gba_B(gba_Z : tuple(int, logic)) => 2
            gba_u1.gba_N() => 0
    gba_M1(gba_X:[]int):gba_u1 = gba_u1.gba_A(gba_X)
    gba_q0(t:type) := interface{}
    gba_B0(gba_X:tuple(gba_c0, []int)):gba_c0 = gba_X(0)
    gba_F0(gba_X:gba_c0, gba_Y:[int]gba_c0):[int]gba_c0 = gba_X.gba_N(gba_Y)
    gba_B3(gba_X:[int]int):[]int = for (gba_K -> gba_V : gba_X) { gba_V }

# Generated program 16:77
gba_g77 := module:
    gba_F2(gba_X:int):int = gba_X
    gba_c0 := class<castable>{gba_W:gba_c0, gba_M(gba_X:[]gba_c0):[]gba_c0 = gba_X, gba_N:gba_i2}
    gba_i2 := interface{}
    gba_i0 := interface{gba_W(gba_X:gba_i2):gba_i2}
    gba_i1 := interface{gba_V(gba_X:gba_c0):gba_c0, gba_W:gba_c0}
    gba_B2(gba_X:gba_a0):gba_a0 = { gba_Y:gba_a0 = gba_X; gba_Y }
    gba_a1 := tuple(gba_c0, gba_i1)
    gba_F1(gba_X:u where u:subtype(gba_i0)):gba_i0 = gba_X
    gba_B1(gba_X:?gba_i2):??gba_i2 = option{gba_X}
    gba_B3(gba_X:[]??gba_a0):[]?gba_a0 = for (gba_Y : gba_X, gba_Z := gba_Y?) { gba_Z }
    gba_a0 := int
    gba_F3(gba_X:[]gba_c0, gba_Y:[]gba_c0):[]gba_c0 = if (gba_Y.Length > 0) then gba_X else gba_Y
    gba_F0(gba_X:gba_i2):gba_i2 = gba_X
    gba_B0(gba_X:[]gba_i1):[]gba_i1 = for (gba_Y : gba_X) { gba_Y }

# Generated program 16:78
gba_g78 := module:
    gba_c0 := class(gba_c2){gba_V<override>(gba_X:gba_a0):gba_a0 = gba_X}
    gba_c3 := class{gba_W:??gba_a0 = false, gba_V(gba_X:gba_a0):gba_a0 = gba_X, gba_N:int}
    gba_s0 := struct{gba_X:[]int}
    gba_c2 := class(gba_c3){gba_M:int = 0}
    gba_B0(gba_X:[int]gba_a0):[]gba_a0 = for (gba_K -> gba_V : gba_X) { gba_V }
    gba_a0 := gba_c3
    gba_F0(gba_X:gba_p1(gba_p1(gba_c2))):tuple(gba_c2, gba_c0) = gba_X.gba_V
    gba_B1(gba_X:tuple(gba_p1(gba_c0), int)):gba_p1(gba_c0) = gba_X(0)
    gba_F3(gba_X:[int]gba_c3):[int]gba_c3 = gba_X
    gba_p0(t:type) := class(gba_q0(gba_i0)){gba_M:t}
    gba_p1(t:type) := class(gba_q0(gba_c0)){gba_N:?t = false}
    gba_F2(gba_X:gba_s0):gba_s0 = gba_X
    gba_i0 := interface(gba_q0(gba_c0)){}
    gba_q0(t:type) := interface{gba_V:tuple(gba_c2, gba_c0)}
    gba_c1 := class<castable>(gba_c3){gba_N<override>:int}
    gba_F1(gba_X:gba_p1(gba_i0)):any = gba_X
