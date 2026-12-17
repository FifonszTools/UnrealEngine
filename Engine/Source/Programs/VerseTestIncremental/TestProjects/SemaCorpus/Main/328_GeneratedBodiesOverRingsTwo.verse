# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# More programs of a random generator, valid on both sides: declarations that name each other, with functions whose bodies have locals, for with filters, case over unions, tuples, options, and overloads called with instances of parametric types.

# Generated program 16:79
gbb_g79 := module:
    gbb_c1 := class{}
    gbb_B1(gbb_X:gbb_c3):?gbb_c3 = option{gbb_X}
    gbb_p0(t:type) := class(gbb_i0){gbb_M<override>:gbb_c3, gbb_W<override>:gbb_s0}
    gbb_a0 := [int]gbb_c2
    gbb_c3 := class(gbb_c1){}
    gbb_i0 := interface{gbb_M:gbb_c3, gbb_W:gbb_s0}
    gbb_a1 := gbb_c2
    gbb_O0(gbb_X:gbb_p0(gbb_c0)):int = 1
    gbb_O0(gbb_X:int):int = 2
    gbb_B0(gbb_X:gbb_p0(gbb_c0), gbb_Y:int):int = gbb_O0(gbb_X) + gbb_O0(gbb_Y)
    gbb_c0 := class<unique>(gbb_i0){gbb_M<override>:gbb_c3}
    gbb_s0 := struct{gbb_X:gbb_c3}
    gbb_F0(gbb_X:gbb_c1):gbb_c1 = gbb_X
    gbb_c2 := class<unique>(gbb_p0(gbb_p0(gbb_c3))){gbb_V:int = 0}
    gbb_F1(gbb_X:gbb_c2):gbb_c3 = gbb_X.gbb_M
    gbb_p1(t:type) := class(gbb_c1){}

# Generated program 16:80
gbb_g80 := module:
    gbb_B1(gbb_X:[int][]gbb_i0):[][]gbb_i0 = for (gbb_K -> gbb_V : gbb_X) { gbb_V }
    gbb_c0 := class<castable>{gbb_M(gbb_X:tuple(int, gbb_c1)):tuple(int, gbb_c1) = gbb_X, gbb_N:gbb_c0, gbb_W:gbb_i1}
    gbb_q0(t:type) := interface{}
    gbb_F1(gbb_X:gbb_p0(gbb_p0(gbb_c1))):any = gbb_X
    gbb_B0(gbb_X:gbb_p1(int)):gbb_p1(int) = { gbb_Y:gbb_p1(int) = gbb_X; gbb_Y }
    gbb_B3(gbb_X:[]?gbb_q0(gbb_c0)):[]gbb_q0(gbb_c0) = for (gbb_Y : gbb_X, gbb_Z := gbb_Y?) { gbb_Z }
    gbb_i1 := interface(gbb_q0(tuple(gbb_i0, int))){gbb_N:??gbb_c0, gbb_M:gbb_i0, gbb_W:[]int = array{}}
    gbb_p1(t:type) := class<unique>(gbb_i1, gbb_q0(t)){}
    gbb_p0(t:type) := class<unique>(gbb_q0([]t)){gbb_M:gbb_p0(t), gbb_W(gbb_X:t):t = gbb_X}
    gbb_F0(gbb_X:gbb_c1):[int]gbb_c1 = gbb_X.gbb_V
    gbb_i0 := interface{gbb_V(gbb_X:int):int}
    gbb_B2(gbb_X:gbb_q0(gbb_p1(gbb_c1))):?gbb_q0(gbb_p1(gbb_c1)) = option{gbb_X}
    gbb_c1 := class{gbb_V:[int]gbb_c1 = map{}}

# Generated program 16:82
gbb_g82 := module:
    gbb_F3(gbb_X:[int][]gbb_c0):[int][]gbb_c0 = gbb_X
    gbb_F0(gbb_X:[]gbb_i2, gbb_Y:[]gbb_i2):[]gbb_i2 = if (gbb_Y.Length > 0) then gbb_X else gbb_Y
    gbb_F2(gbb_X:[]int, gbb_Y:int):any = gbb_Y
    gbb_i0 := interface{}
    gbb_B1(gbb_X:[int]gbb_i2):[]gbb_i2 = for (gbb_K -> gbb_V : gbb_X) { gbb_V }
    gbb_F1(gbb_X:?gbb_s0):any = gbb_X
    gbb_i2 := interface(gbb_i0){}
    gbb_B0(gbb_X:[]gbb_c0):[][][]int = for (gbb_Y : gbb_X) { gbb_Y.gbb_N }
    gbb_i1 := interface{}
    gbb_s0 := struct{gbb_X:gbb_c0}
    gbb_c0 := class{gbb_N:[][]int = array{}}

# Generated program 16:83
gbb_g83 := module:
    gbb_v1(t:type) := union{gbb_Some : t, gbb_None : void}
    gbb_M1(gbb_X:gbb_i0):gbb_v1(gbb_i0) = gbb_v1(gbb_i0).gbb_Some(gbb_X)
    gbb_i0 := interface{gbb_M:gbb_i0}
    gbb_a0 := gbb_c1
    gbb_c1 := class{gbb_V:int = 0}
    gbb_B0(gbb_X:tuple([]gbb_c0, int)):[]gbb_c0 = gbb_X(0)
    gbb_c0 := class<castable>(gbb_c1){gbb_W:int = 0, gbb_N(gbb_X:gbb_a0):gbb_a0 = gbb_X}
    gbb_F0(gbb_X:[]?gbb_c1, gbb_Y:[]?gbb_c1):[]?gbb_c1 = if (gbb_Y.Length > 0) then gbb_X else gbb_Y

# Generated program 16:84
gbb_g84 := module:
    gbb_q0(t:type) := interface{gbb_N(gbb_X:gbb_i0):gbb_i0, gbb_W:gbb_q0(t)}
    gbb_c0 := class(gbb_i1){gbb_M<override>(gbb_X:gbb_c0):gbb_c0 = gbb_X}
    gbb_F0(gbb_X:int):any = gbb_X
    gbb_i0 := interface(gbb_q1(gbb_s0)){}
    gbb_i1 := interface{gbb_M(gbb_X:gbb_c0):gbb_c0, gbb_W:?gbb_q0(gbb_i1) = false}
    gbb_q1(t:type) := interface(gbb_q0(gbb_q1(t))){gbb_M:gbb_c0}
    gbb_B2(gbb_X:[int]gbb_i1, gbb_Y:gbb_p1(gbb_q0(int))):tuple([int]gbb_i1, gbb_p1(gbb_q0(int))) = (gbb_X, gbb_Y)
    gbb_O0(gbb_X:gbb_p0(int)):int = 1
    gbb_O0(gbb_X:int):int = 2
    gbb_B0(gbb_X:gbb_p0(int), gbb_Y:int):int = gbb_O0(gbb_X) + gbb_O0(gbb_Y)
    gbb_B1(gbb_X:tuple(gbb_p0(gbb_i0), [int]tuple(gbb_s0, gbb_i0))):gbb_p0(gbb_i0) = gbb_X(0)
    gbb_s0 := struct{gbb_X:?int}
    gbb_p0(t:type) := class(gbb_p1(gbb_q1(gbb_s0))){gbb_N:int = 0, gbb_V:t, gbb_W<override>:?gbb_q0(gbb_i1) = false}
    gbb_p1(t:type) := class(gbb_i1){gbb_W<override>:?gbb_q0(gbb_i1) = false, gbb_M<override>(gbb_X:gbb_c0):gbb_c0 = gbb_X}
    gbb_a0 := gbb_i1
    gbb_D1:?gbb_q0(gbb_p1(int)) = false

# Generated program 16:86
gbb_g86 := module:
    gbb_i1 := interface{gbb_W:gbb_i0, gbb_N:gbb_c3}
    gbb_B1(gbb_X:gbb_c3):gbb_c3 = { gbb_Y:gbb_c3 = gbb_X; gbb_Y }
    gbb_F0(gbb_X:[]gbb_c0, gbb_Y:[]gbb_c0):[]gbb_c3 = if (gbb_Y.Length > 0) then gbb_X else gbb_Y
    gbb_i0 := interface(gbb_q0(gbb_c3)){}
    gbb_s0 := struct{gbb_X:gbb_c2}
    gbb_c1 := class(gbb_i1){gbb_M:[]gbb_q0(gbb_c2) = array{}, gbb_N<override>:gbb_c3}
    gbb_q0(t:type) := interface(gbb_i1){gbb_V(gbb_X:gbb_i0):gbb_i0}
    gbb_c3 := class(gbb_q0(gbb_c2)){gbb_N<override>:gbb_c3, gbb_V<override>(gbb_X:gbb_i0):gbb_i0 = gbb_X}
    gbb_q1(t:type) := interface{gbb_V:gbb_c2, gbb_W(gbb_X:t):t}
    gbb_B0(gbb_X:gbb_q1(gbb_q1(gbb_s0))):gbb_c2 = { gbb_L := gbb_X.gbb_V; gbb_L }
    gbb_c0 := class(gbb_c3){gbb_W<override>:gbb_i0, gbb_V<override>(gbb_X:gbb_i0):gbb_i0 = gbb_X}
    gbb_i2 := interface{gbb_N(gbb_X:gbb_c1):gbb_c1, gbb_M(gbb_X:gbb_c1):gbb_c1}
    gbb_c2 := class<final>{gbb_N:gbb_i1, gbb_M:gbb_c0, gbb_V(gbb_X:int):int = gbb_X}

# Generated program 16:87
gbb_g87 := module:
    gbb_a1 := gbb_c1
    gbb_c3 := class<final>(gbb_c0, gbb_i0){gbb_W<override>:gbb_p1(gbb_c2)}
    gbb_c0 := class(gbb_c1){}
    gbb_B1(gbb_X:gbb_c2, gbb_Y:gbb_i0):[]gbb_i0 = array{gbb_X, gbb_Y}
    gbb_B3(gbb_X:[]gbb_c2):[]gbb_p1(gbb_c2) = for (gbb_Y : gbb_X) { gbb_Y.gbb_W }
    gbb_F0(gbb_X:gbb_p0(gbb_c1)):gbb_p0(gbb_c1) = gbb_X
    gbb_i0 := interface{gbb_W:gbb_p1(gbb_c2)}
    gbb_a0 := gbb_p1(gbb_c2)
    gbb_c1 := class<unique>{gbb_M(gbb_X:gbb_c0):gbb_c0 = gbb_X, gbb_V(gbb_X:gbb_i0):gbb_i0 = gbb_X}
    gbb_p1(t:type) := class{}
    gbb_p0(t:type) := class<unique>(gbb_c1){gbb_M<override>(gbb_X:gbb_c0):gbb_c0 = gbb_X, gbb_V<override>(gbb_X:gbb_i0):gbb_i0 = gbb_X, gbb_W(gbb_X:gbb_c2):gbb_c2 = gbb_X}
    gbb_c2 := class<unique>(gbb_c0, gbb_i0){gbb_V<override>(gbb_X:gbb_i0):gbb_i0 = gbb_X}
    gbb_B2(gbb_X:[]?gbb_c3):[]gbb_c3 = for (gbb_Y : gbb_X, gbb_Z := gbb_Y?) { gbb_Z }
    gbb_u0 := union{gbb_A : gbb_c1, gbb_B : logic, gbb_N : void}
    gbb_B0(gbb_X:gbb_u0):int =
        case (gbb_X):
            gbb_u0.gbb_A(gbb_Y : gbb_c1) => 1
            gbb_u0.gbb_B(gbb_Z : logic) => 2
            gbb_u0.gbb_N() => 0
    gbb_M0(gbb_X:gbb_c1):gbb_u0 = gbb_u0.gbb_A(gbb_X)
    gbb_s0 := struct{gbb_X:?int}

# Generated program 16:88
gbb_g88 := module:
    gbb_c0 := class<unique>{gbb_M(gbb_X:gbb_c0):gbb_c0 = gbb_X}
    gbb_q1(t:type) := interface(gbb_q0(gbb_c1)){gbb_W:[int]gbb_c0}
    gbb_B3(gbb_X:type{_(:?gbb_c1):gbb_c0}, gbb_Y:type{_(:?gbb_c1):gbb_c0}):[]type{_(:?gbb_c1):gbb_c0} = array{gbb_X, gbb_Y}
    gbb_B0(gbb_X:gbb_q1(gbb_q0(int))):?gbb_q1(gbb_q0(int)) = option{gbb_X}
    gbb_q0(t:type) := interface{gbb_M(gbb_X:int):int}
    gbb_B1(gbb_X:[int][int]gbb_q0(gbb_c0)):[][int]gbb_q0(gbb_c0) = for (gbb_K -> gbb_V : gbb_X) { gbb_V }
    gbb_F0(gbb_X:[]gbb_c0, gbb_Y:[]gbb_c0):[]any = if (gbb_Y.Length > 0) then gbb_X else gbb_Y
    gbb_B2(gbb_X:[]?gbb_c1):[]gbb_c1 = for (gbb_Y : gbb_X, gbb_Z := gbb_Y?) { gbb_Z }
    gbb_c1 := class<final>(gbb_q0(gbb_q0(gbb_c1))){gbb_M<override>(gbb_X:int):int = gbb_X}

# Generated program 16:89
gbb_g89 := module:
    gbb_F2(gbb_X:gbb_i0):gbb_q0(gbb_i1) = gbb_X
    gbb_i0 := interface(gbb_i1, gbb_q0(gbb_i1)){}
    gbb_c1 := class<final>{gbb_W:gbb_c1, gbb_V:gbb_i1}
    gbb_B1(gbb_X:gbb_i2):[int]gbb_i2 = { gbb_L := gbb_X.gbb_N; gbb_L }
    gbb_c0 := class{}
    gbb_a0 := gbb_c1
    gbb_B3(gbb_X:tuple(gbb_c0, int)):gbb_c0 = gbb_X(0)
    gbb_F1(gbb_X:gbb_c1):gbb_i1 = gbb_X.gbb_V
    gbb_F0(gbb_X:gbb_q0(tuple(gbb_c0, gbb_a0))):gbb_q0(tuple(gbb_c0, gbb_a0)) = gbb_X
    gbb_B0(gbb_X:tuple(gbb_c1, gbb_c0)):gbb_c1 = gbb_X(0)
    gbb_B4(gbb_X:gbb_c0):?gbb_c0 = option{gbb_X}
    gbb_i2 := interface(gbb_i1){gbb_M(gbb_X:gbb_q0(int)):gbb_q0(int), gbb_N:[int]gbb_i2, gbb_W:gbb_i1}
    gbb_i1 := interface(gbb_q0(?gbb_c1)){gbb_V(gbb_X:gbb_q0(gbb_i1)):gbb_q0(gbb_i1)}
    gbb_B2(gbb_X:[]?gbb_q0(gbb_i1)):[]gbb_q0(gbb_i1) = for (gbb_Y : gbb_X, gbb_Z := gbb_Y?) { gbb_Z }
    gbb_q0(t:type) := interface{}

# Generated program 16:90
gbb_g90 := module:
    gbb_a0 := gbb_c0
    gbb_F0(gbb_X:[]gbb_p0(gbb_c0)):[]gbb_p0(gbb_c0) = gbb_X
    gbb_B3(gbb_X:[]int, gbb_N:int):[]int = for (gbb_I -> gbb_Y : gbb_X, gbb_I > gbb_N) { gbb_Y }
    gbb_c1 := class<final>{gbb_N(gbb_X:gbb_c1):gbb_c1 = gbb_X, gbb_W(gbb_X:[int]gbb_a0):[int]gbb_a0 = gbb_X, gbb_M(gbb_X:int):int = gbb_X}
    gbb_a1 := gbb_p0(int)
    gbb_B2(gbb_X:?gbb_c0, gbb_D:gbb_c0):gbb_c0 = if (gbb_Y := gbb_X?) then gbb_Y else gbb_D
    gbb_p0(t:type) := class(gbb_c0){gbb_V:t, gbb_N(gbb_X:t):t = gbb_X}
    gbb_c0 := class<castable>{}
    gbb_B1(gbb_X:[]gbb_c0):[]gbb_c0 = for (gbb_Y : gbb_X) { gbb_Y }
    gbb_B0(gbb_X:?gbb_c0, gbb_D:gbb_c0):gbb_c0 = if (gbb_Y := gbb_X?) then gbb_Y else gbb_D

# Generated program 16:91
gbb_g91 := module:
    gbb_B0(gbb_X:gbb_q0(int)):gbb_q0(int) = { gbb_Y:gbb_q0(int) = gbb_X; gbb_Y }
    gbb_F1(gbb_X:gbb_a0):gbb_a0 = gbb_X
    gbb_p1(t:type) := class(gbb_p0(gbb_p1(t))){}
    gbb_p0(t:type) := class{gbb_M:int = 0, gbb_N:gbb_c3, gbb_V(gbb_X:?gbb_c3):?gbb_c3 = gbb_X}
    gbb_c0 := class(gbb_c3){gbb_N<override>:gbb_c3, gbb_M<override>:int}
    gbb_F0(gbb_X:[]gbb_c1, gbb_Y:[]gbb_c1):[]gbb_c1 = if (gbb_Y.Length > 0) then gbb_X else gbb_Y
    gbb_q0(t:type) := interface{gbb_M(gbb_X:t):t, gbb_V:t}
    gbb_i0 := interface{gbb_W:gbb_c0, gbb_N(gbb_X:gbb_c1):gbb_c1, gbb_V(gbb_X:gbb_c3):gbb_c3}
    gbb_c3 := class(gbb_p1(gbb_c3)){gbb_N<override>:gbb_c3, gbb_W(gbb_X:gbb_c0):gbb_c0 = gbb_X}
    gbb_c1 := class<abstract>(gbb_i0, gbb_i1){}
    gbb_c2 := class<final>(gbb_c3){}
    gbb_q1(t:type) := interface(gbb_i0){gbb_M(gbb_X:gbb_c0):gbb_c0}
    gbb_B1(gbb_X:tuple(gbb_c0, int)):gbb_c0 = gbb_X(0)
    gbb_B2(gbb_X:[]gbb_c3, gbb_N:int):[]gbb_c3 = for (gbb_I -> gbb_Y : gbb_X, gbb_I > gbb_N) { gbb_Y }
    gbb_a1 := []type{_(:gbb_c0):int}
    gbb_i1 := interface{}
    gbb_a0 := gbb_i1

# Generated program 16:92
gbb_g92 := module:
    gbb_D0:?int = false
    gbb_s0 := struct{gbb_X:gbb_c1}
    gbb_i1 := interface{gbb_N(gbb_X:gbb_i1):gbb_i1}
    gbb_v0(t:type) := union{gbb_Some : t, gbb_None : void}
    gbb_B0(gbb_X:gbb_v0(int)):?int =
        case (gbb_X):
            gbb_v0(int).gbb_Some(gbb_Y : int) => option{gbb_Y}
            gbb_v0(int).gbb_None() => false
    gbb_M0(gbb_X:int):gbb_v0(int) = gbb_v0(int).gbb_Some(gbb_X)
    gbb_i0 := interface(gbb_i1){gbb_W(gbb_X:gbb_c1):gbb_c1, gbb_V:[]int}
    gbb_B3(gbb_X:[]?gbb_c1):[]gbb_c1 = for (gbb_Y : gbb_X, gbb_Z := gbb_Y?) { gbb_Z }
    gbb_c0 := class<final>{gbb_M:tuple(int, gbb_i1)}
    gbb_B2(gbb_X:gbb_c1, gbb_Y:gbb_c1):[]gbb_c1 = array{gbb_X, gbb_Y}
    gbb_c1 := class<unique>{gbb_N:gbb_c0}
    gbb_B1(gbb_X:[]?gbb_i0):[]gbb_i0 = for (gbb_Y : gbb_X, gbb_Z := gbb_Y?) { gbb_Z }

# Generated program 16:93
gbb_g93 := module:
    gbb_c2 := class<unique>(gbb_i0){gbb_W<override>(gbb_X:gbb_c1):gbb_c1 = gbb_X, gbb_M:gbb_c2}
    gbb_c3 := class<castable>{gbb_W:gbb_c0, gbb_N(gbb_X:gbb_c0):gbb_c0 = gbb_X}
    gbb_F1(gbb_X:gbb_c0):gbb_c2 = gbb_X
    gbb_q0(t:type) := interface{gbb_W(gbb_X:t):t}
    gbb_F2(gbb_X:gbb_c2, gbb_Y:gbb_i0):any = gbb_Y
    gbb_i0 := interface{gbb_V:gbb_c3, gbb_W(gbb_X:gbb_c1):gbb_c1}
    gbb_c1 := class(gbb_c0){gbb_V<override>:gbb_c3, gbb_W<override>(gbb_X:gbb_c1):gbb_c1 = gbb_X, gbb_M<override>:gbb_c2}
    gbb_c0 := class(gbb_c2){gbb_M<override>:gbb_c2, gbb_W<override>(gbb_X:gbb_c1):gbb_c1 = gbb_X}
    gbb_p0(t:type) := class<abstract>(gbb_c1){gbb_N(gbb_X:[int]gbb_c1):[int]gbb_c1, gbb_V<override>:gbb_c3}
    gbb_u1 := union{gbb_A : logic, gbb_B : ?int, gbb_N : void}
    gbb_B1(gbb_X:gbb_u1):int =
        case (gbb_X):
            gbb_u1.gbb_A(gbb_Y : logic) => 1
            gbb_u1.gbb_B(gbb_Z : ?int) => 2
            gbb_u1.gbb_N() => 0
    gbb_M1(gbb_X:logic):gbb_u1 = gbb_u1.gbb_A(gbb_X)
    gbb_B2(gbb_X:[]gbb_c1):[]gbb_c1 = for (gbb_Y : gbb_X) { gbb_Y }
    gbb_F0(gbb_X:u where u:subtype(gbb_i0)):gbb_i0 = gbb_X
    gbb_O0(gbb_X:gbb_q0(gbb_c3)):int = 1
    gbb_O0(gbb_X:int):int = 2
    gbb_B0(gbb_X:gbb_q0(gbb_c3), gbb_Y:int):int = gbb_O0(gbb_X) + gbb_O0(gbb_Y)
    gbb_a0 := gbb_p0(gbb_c2)

# Generated program 16:94
gbb_g94 := module:
    gbb_F0(gbb_X:[]int, gbb_Y:[]int):[]any = if (gbb_Y.Length > 0) then gbb_X else gbb_Y
    gbb_p0(t:type) := class{}
    gbb_F1(gbb_X:[]gbb_c0, gbb_Y:[]gbb_c0):[]gbb_p0(gbb_c1) = if (gbb_Y.Length > 0) then gbb_X else gbb_Y
    gbb_u0 := union{gbb_A : gbb_c1, gbb_B : gbb_c1, gbb_N : void}
    gbb_B0(gbb_X:gbb_u0):int =
        case (gbb_X):
            gbb_u0.gbb_A(gbb_Y : gbb_c1) => 1
            gbb_u0.gbb_B(gbb_Z : gbb_c1) => 2
            gbb_u0.gbb_N() => 0
    gbb_M0(gbb_X:gbb_c1):gbb_u0 = gbb_u0.gbb_A(gbb_X)
    gbb_s0 := struct{gbb_X:int}
    gbb_B1(gbb_X:[]?gbb_c1):[]gbb_c1 = for (gbb_Y : gbb_X, gbb_Z := gbb_Y?) { gbb_Z }
    gbb_c0 := class(gbb_p0(gbb_c1)){}
    gbb_B2(gbb_X:gbb_c1):?gbb_c1 = option{gbb_X}
    gbb_c1 := class<unique>(gbb_p0(gbb_c1)){gbb_W(gbb_X:?gbb_c1):?gbb_c1 = gbb_X}

# Generated program 16:95
gbb_g95 := module:
    gbb_w0 := union{gbb_A : tuple([]gbb_a0, gbb_i0), gbb_B : gbb_a0}
    gbb_M0(gbb_X:tuple([]gbb_a0, gbb_i0), gbb_Y:gbb_a0, gbb_C:logic):gbb_w0 = if (gbb_C?) then gbb_w0.gbb_A(gbb_X) else gbb_w0.gbb_B(gbb_Y)
    gbb_p0(t:type) := class<unique>{}
    gbb_O1(gbb_X:gbb_q0(logic)):int = 1
    gbb_O1(gbb_X:int):int = 2
    gbb_B1(gbb_X:gbb_q0(logic), gbb_Y:int):int = gbb_O1(gbb_X) + gbb_O1(gbb_Y)
    gbb_a0 := gbb_c1
    gbb_i0 := interface{}
    gbb_B2(gbb_X:[int]??int):[]??int = for (gbb_K -> gbb_V : gbb_X) { gbb_V }
    gbb_F2(gbb_X:[int]gbb_i0, gbb_Y:gbb_c0):gbb_i0 = gbb_Y
    gbb_F1(gbb_X:u where u:subtype(gbb_i0)):gbb_i0 = gbb_X
    gbb_a1 := gbb_c1
    gbb_c1 := class{gbb_N:gbb_c0}
    gbb_F0(gbb_X:gbb_c0):gbb_c0 = gbb_X
    gbb_c0 := class(gbb_i0){gbb_W(gbb_X:gbb_c0):gbb_c0 = gbb_X}
    gbb_q0(t:type) := interface(gbb_i0){gbb_W:gbb_p0([int]gbb_a0), gbb_M:gbb_a1}

# Generated program 16:97
gbb_g97 := module:
    gbb_s0 := struct{gbb_X:gbb_c0}
    gbb_D0:?gbb_a1 = false
    gbb_p1(t:type) := class<unique>{}
    gbb_q0(t:type) := interface(gbb_q1(t)){}
    gbb_B0(gbb_X:gbb_q0(int)):gbb_i0 = { gbb_L := gbb_X.gbb_M; gbb_L }
    gbb_w1 := union{gbb_A : gbb_c0, gbb_B : gbb_a0}
    gbb_M1(gbb_X:gbb_c0, gbb_Y:gbb_a0, gbb_C:logic):gbb_w1 = if (gbb_C?) then gbb_w1.gbb_A(gbb_X) else gbb_w1.gbb_B(gbb_Y)
    gbb_q1(t:type) := interface(gbb_i0){gbb_W:gbb_c0}
    gbb_p0(t:type) := class<abstract>(gbb_i0){gbb_N:int, gbb_W:t, gbb_V<override>:[int][]gbb_i0 = map{}}
    gbb_i0 := interface{gbb_M:gbb_i0, gbb_V:[int][]gbb_i0}
    gbb_F1(gbb_X:gbb_a1, gbb_Y:int):int = gbb_Y
    gbb_v3(t:type) := union{gbb_Some : t, gbb_None : void}
    gbb_B3(gbb_X:gbb_v3([]int)):?[]int =
        case (gbb_X):
            gbb_v3([]int).gbb_Some(gbb_Y : []int) => option{gbb_Y}
            gbb_v3([]int).gbb_None() => false
    gbb_M3(gbb_X:[]int):gbb_v3([]int) = gbb_v3([]int).gbb_Some(gbb_X)
    gbb_O2(gbb_X:gbb_p1(gbb_c0)):int = 1
    gbb_O2(gbb_X:int):int = 2
    gbb_B2(gbb_X:gbb_p1(gbb_c0), gbb_Y:int):int = gbb_O2(gbb_X) + gbb_O2(gbb_Y)
    gbb_c0 := class<final>{}
    gbb_a1 := gbb_p1(int)
    gbb_a0 := tuple(gbb_p0(gbb_c0), gbb_q0(int))

# Generated program 16:98
gbb_g98 := module:
    gbb_c2 := class{}
    gbb_F2(gbb_X:gbb_c0, gbb_Y:int):int = gbb_Y
    gbb_v1(t:type) := union{gbb_Some : t, gbb_None : void}
    gbb_M1(gbb_X:tuple(gbb_c2, gbb_c2)):gbb_v1(tuple(gbb_c2, gbb_c2)) = gbb_v1(tuple(gbb_c2, gbb_c2)).gbb_Some(gbb_X)
    gbb_a1 := gbb_c0
    gbb_c0 := class<castable>{gbb_M(gbb_X:gbb_i0):gbb_i0 = gbb_X, gbb_V:gbb_i0, gbb_N:int = 0}
    gbb_i0 := interface{gbb_V(gbb_X:?int):?int}
    gbb_F1(gbb_X:tuple([int]gbb_i1, gbb_c1)):tuple([int]gbb_i1, gbb_c1) = gbb_X
    gbb_a0 := gbb_i1
    gbb_B2(gbb_X:[]int):[]int = for (gbb_Y : gbb_X) { gbb_Y }
    gbb_B0(gbb_X:[]gbb_c2, gbb_N:int):[]gbb_c2 = for (gbb_I -> gbb_Y : gbb_X, gbb_I > gbb_N) { gbb_Y }
    gbb_F0(gbb_X:gbb_i0):gbb_i0 = gbb_X
    gbb_c1 := class{gbb_V:tuple(gbb_a1, tuple(int, gbb_a0)), gbb_M:gbb_i1}
    gbb_i1 := interface(gbb_i0){gbb_W(gbb_X:gbb_i1):gbb_i1}

# Generated program 16:99
gbb_g99 := module:
    gbb_c0 := class<final>{}
    gbb_i0 := interface{gbb_M(gbb_X:[int]gbb_i0):[int]gbb_i0}
    gbb_v0(t:type) := union{gbb_Some : t, gbb_None : void}
    gbb_M0(gbb_X:[int]gbb_p0(int)):gbb_v0([int]gbb_p0(int)) = gbb_v0([int]gbb_p0(int)).gbb_Some(gbb_X)
    gbb_p0(t:type) := class<abstract>{gbb_N(gbb_X:t):t, gbb_M(gbb_X:t):t = gbb_X}
    gbb_F1(gbb_X:gbb_i0):any = gbb_X
    gbb_F0(gbb_X:gbb_i0, gbb_Y:[int]gbb_i0):[int]gbb_i0 = gbb_X.gbb_M(gbb_Y)
    gbb_B2(gbb_X:gbb_c0, gbb_Y:int):tuple(gbb_c0, int) = (gbb_X, gbb_Y)
    gbb_O1(gbb_X:gbb_p0(logic)):int = 1
    gbb_O1(gbb_X:gbb_p0(gbb_i0)):int = 2
    gbb_B1(gbb_X:gbb_p0(logic)):int = gbb_O1(gbb_X)

# Generated program 16:101
gbb_g101 := module:
    gbb_i1 := interface(gbb_q0(gbb_i1)){}
    gbb_p0(t:type) := class{gbb_N(gbb_X:int):int = gbb_X, gbb_M:gbb_i0, gbb_V(gbb_X:[]t):[]t = gbb_X}
    gbb_D1:?gbb_q0(tuple(gbb_c0, int)) = false
    gbb_w1 := union{gbb_A : int, gbb_B : gbb_q0(int)}
    gbb_M1(gbb_X:int, gbb_Y:gbb_q0(int), gbb_C:logic):gbb_w1 = if (gbb_C?) then gbb_w1.gbb_A(gbb_X) else gbb_w1.gbb_B(gbb_Y)
    gbb_q0(t:type) := interface{gbb_M(gbb_X:t):t, gbb_N(gbb_X:gbb_a1):gbb_a1}
    gbb_i0 := interface{gbb_M:tuple(int, gbb_a1), gbb_N:gbb_q0(int), gbb_W(gbb_X:gbb_a1):gbb_a1}
    gbb_O0(gbb_X:gbb_p0(int)):int = 1
    gbb_O0(gbb_X:int):int = 2
    gbb_B0(gbb_X:gbb_p0(int), gbb_Y:int):int = gbb_O0(gbb_X) + gbb_O0(gbb_Y)
    gbb_a0 := [int]gbb_c0
    gbb_F2(gbb_X:[]int, gbb_Y:[]int):[]any = if (gbb_Y.Length > 0) then gbb_X else gbb_Y
    gbb_F0(gbb_X:int):int = gbb_X
    gbb_a1 := gbb_c0
    gbb_c0 := class<castable>{gbb_N(gbb_X:gbb_q0(int)):gbb_q0(int) = gbb_X}

# Generated program 16:104
gbb_g104 := module:
    gbb_F1(gbb_X:u where u:subtype(int)):int = gbb_X
    gbb_F2(gbb_X:gbb_c1):gbb_c1 = gbb_X
    gbb_p0(t:type) := class(gbb_c1, gbb_i0){gbb_M<override>(gbb_X:gbb_c0):gbb_c0 = gbb_X}
    gbb_v3(t:type) := union{gbb_Some : t, gbb_None : void}
    gbb_B3(gbb_X:gbb_v3(tuple(int, logic))):?tuple(int, logic) =
        case (gbb_X):
            gbb_v3(tuple(int, logic)).gbb_Some(gbb_Y : tuple(int, logic)) => option{gbb_Y}
            gbb_v3(tuple(int, logic)).gbb_None() => false
    gbb_M3(gbb_X:tuple(int, logic)):gbb_v3(tuple(int, logic)) = gbb_v3(tuple(int, logic)).gbb_Some(gbb_X)
    gbb_s0 := struct{gbb_X:?int}
    gbb_B4(gbb_X:[]gbb_c2):[]gbb_c0 = for (gbb_Y : gbb_X) { gbb_Y.gbb_W }
    gbb_p1(t:type) := class(gbb_c2, gbb_i2){}
    gbb_c1 := class<castable>{}
    gbb_a0 := ?gbb_c0
    gbb_i2 := interface{gbb_N:gbb_c0}
    gbb_B2(gbb_X:tuple(gbb_p0(gbb_p1(gbb_c2)), gbb_p0(gbb_c0))):gbb_p0(gbb_p1(gbb_c2)) = gbb_X(0)
    gbb_i0 := interface{gbb_W:gbb_c0, gbb_V:gbb_c0, gbb_M(gbb_X:gbb_c0):gbb_c0}
    gbb_B1(gbb_X:[]?gbb_c2):[]gbb_c2 = for (gbb_Y : gbb_X, gbb_Z := gbb_Y?) { gbb_Z }
    gbb_O0(gbb_X:gbb_p1(gbb_c0)):int = 1
    gbb_O0(gbb_X:int):int = 2
    gbb_B0(gbb_X:gbb_p1(gbb_c0), gbb_Y:int):int = gbb_O0(gbb_X) + gbb_O0(gbb_Y)
    gbb_i1 := interface{gbb_N:gbb_p1(gbb_c1)}
    gbb_c2 := class(gbb_i0){gbb_V<override>:gbb_c0, gbb_M<override>(gbb_X:gbb_c0):gbb_c0 = gbb_X}
    gbb_F0(gbb_X:gbb_i0):gbb_c0 = gbb_X.gbb_W
    gbb_c0 := class<final>(gbb_p0(gbb_c1)){gbb_V<override>:gbb_c0, gbb_N(gbb_X:gbb_a0):gbb_a0 = gbb_X}

# Generated program 16:105
gbb_g105 := module:
    gbb_p1(t:type) := class(gbb_c0){gbb_M<override>:[]gbb_c1 = array{}, gbb_V:gbb_p1(t), gbb_N:int = 0}
    gbb_c0 := class{gbb_M:[]gbb_c1 = array{}}
    gbb_q1(t:type) := interface(gbb_q0(tuple(gbb_c1, gbb_s0))){gbb_V:t}
    gbb_s0 := struct{gbb_X:gbb_c0}
    gbb_c1 := class(gbb_q1(int)){gbb_N:?gbb_c0 = false, gbb_M(gbb_X:int):int = gbb_X}
    gbb_v0(t:type) := union{gbb_Some : t, gbb_None : void}
    gbb_M0(gbb_X:tuple(gbb_s0, gbb_p1(gbb_c1))):gbb_v0(tuple(gbb_s0, gbb_p1(gbb_c1))) = gbb_v0(tuple(gbb_s0, gbb_p1(gbb_c1))).gbb_Some(gbb_X)
    gbb_i0 := interface(gbb_q1(gbb_c2)){gbb_M:gbb_p0(gbb_q1(gbb_c1))}
    gbb_c3 := class<final>(gbb_q1(gbb_q0(gbb_c3))){gbb_W<override>:gbb_c1}
    gbb_F0(gbb_X:[int][int]gbb_s0):[int][int]gbb_s0 = gbb_X
    gbb_F1(gbb_X:gbb_q0(gbb_c1)):gbb_c1 = gbb_X.gbb_W
    gbb_c2 := class<abstract>(gbb_c0, gbb_q1(gbb_c0)){gbb_W<override>:gbb_c1, gbb_N:[int]gbb_c2 = map{}}
    gbb_q0(t:type) := interface{gbb_W:gbb_c1}
    gbb_p0(t:type) := class<abstract>{gbb_M:gbb_p0(t), gbb_V(gbb_X:gbb_c1):gbb_c1 = gbb_X}
    gbb_u1 := union{gbb_A : []int, gbb_B : logic, gbb_N : void}
    gbb_B1(gbb_X:gbb_u1):int =
        case (gbb_X):
            gbb_u1.gbb_A(gbb_Y : []int) => 1
            gbb_u1.gbb_B(gbb_Z : logic) => 2
            gbb_u1.gbb_N() => 0
    gbb_M1(gbb_X:[]int):gbb_u1 = gbb_u1.gbb_A(gbb_X)

# Generated program 16:106
gbb_g106 := module:
    gbb_s0 := struct{gbb_X:?int}
    gbb_F0(gbb_X:int):any = gbb_X
    gbb_B1(gbb_X:gbb_q0(gbb_i0)):?gbb_q0(gbb_i0) = option{gbb_X}
    gbb_B2(gbb_X:gbb_i1):gbb_i1 = { gbb_Y:gbb_i1 = gbb_X; gbb_Y }
    gbb_i0 := interface(gbb_i1){}
    gbb_B3(gbb_X:[]?[int]gbb_i1):[][int]gbb_i1 = for (gbb_Y : gbb_X, gbb_Z := gbb_Y?) { gbb_Z }
    gbb_q0(t:type) := interface{}
    gbb_F1(gbb_X:gbb_q0(gbb_q0(gbb_a0)), gbb_Y:gbb_i1):any = gbb_Y
    gbb_i1 := interface{gbb_M:tuple(gbb_a1, gbb_i0), gbb_N:gbb_c0}
    gbb_B0(gbb_X:gbb_c0, gbb_Y:gbb_i1, gbb_C:logic):gbb_i1 = if (gbb_C?) then gbb_X else gbb_Y
    gbb_a0 := gbb_c0
    gbb_c0 := class(gbb_i1){gbb_V:gbb_c0, gbb_N<override>:gbb_c0}
    gbb_v4(t:type) := union{gbb_Some : t, gbb_None : void}
    gbb_M4(gbb_X:int):gbb_v4(int) = gbb_v4(int).gbb_Some(gbb_X)
    gbb_a1 := gbb_c0

# Generated program 16:108
gbb_g108 := module:
    gbb_i1 := interface(gbb_i2){}
    gbb_p1(t:type) := class<unique>{gbb_N:int = 0, gbb_M(gbb_X:gbb_p1(t)):gbb_p1(t) = gbb_X}
    gbb_a0 := gbb_i0
    gbb_i0 := interface{}
    gbb_B1(gbb_X:[]gbb_c0):[]int = for (gbb_Y : gbb_X) { gbb_Y.gbb_M }
    gbb_c2 := class<unique>{gbb_V(gbb_X:gbb_i2):gbb_i2 = gbb_X, gbb_M:int = 0, gbb_W:gbb_a1}
    gbb_q0(t:type) := interface{gbb_N:t, gbb_W(gbb_X:?int):?int, gbb_V:t}
    gbb_B2(gbb_X:[]?gbb_c0):[]gbb_c0 = for (gbb_Y : gbb_X, gbb_Z := gbb_Y?) { gbb_Z }
    gbb_i2 := interface(gbb_i0, gbb_q0([int]gbb_a0)){}
    gbb_c0 := class<unique>(gbb_c2){}
    gbb_F0(gbb_X:int):any = gbb_X
    gbb_c1 := class{gbb_V:gbb_c2, gbb_N(gbb_X:gbb_c0):gbb_c0 = gbb_X}
    gbb_B0(gbb_X:tuple(tuple(gbb_p1(gbb_i2), gbb_c1), int)):tuple(gbb_p1(gbb_i2), gbb_c1) = gbb_X(0)
    gbb_a1 := gbb_i0
    gbb_p0(t:type) := class<unique>(gbb_p1(gbb_i2)){gbb_V(gbb_X:tuple(gbb_s0, gbb_c1)):tuple(gbb_s0, gbb_c1) = gbb_X}
    gbb_s0 := struct{gbb_X:[]int}

# Generated program 16:110
gbb_g110 := module:
    gbb_s0 := struct{gbb_X:?int}
    gbb_B0(gbb_X:gbb_i0):?gbb_i0 = option{gbb_X}
    gbb_F2(gbb_X:int):any = gbb_X
    gbb_F0(gbb_X:u where u:subtype(tuple(gbb_i1, int))):tuple(gbb_i1, int) = gbb_X
    gbb_F1(gbb_X:[]gbb_s0, gbb_Y:[]gbb_s0):[]any = if (gbb_Y.Length > 0) then gbb_X else gbb_Y
    gbb_c0 := class<unique>{gbb_W(gbb_X:[int]gbb_c0):[int]gbb_c0 = gbb_X, gbb_N:gbb_q0(gbb_c0)}
    gbb_q0(t:type) := interface(gbb_i0){}
    gbb_i0 := interface{}
    gbb_F3(gbb_X:[][int]gbb_c0):[][int]gbb_c0 = gbb_X
    gbb_i1 := interface(gbb_q0(gbb_c0)){gbb_W(gbb_X:gbb_s0):gbb_s0, gbb_M:tuple(gbb_q0(gbb_i1), gbb_q0(gbb_i0)), gbb_N:int}
    gbb_u1 := union{gbb_A : int, gbb_B : gbb_c0, gbb_N : void}
    gbb_B1(gbb_X:gbb_u1):int =
        case (gbb_X):
            gbb_u1.gbb_A(gbb_Y : int) => 1
            gbb_u1.gbb_B(gbb_Z : gbb_c0) => 2
            gbb_u1.gbb_N() => 0
    gbb_M1(gbb_X:int):gbb_u1 = gbb_u1.gbb_A(gbb_X)

# Generated program 16:112
gbb_g112 := module:
    gbb_O3(gbb_X:gbb_q0(gbb_c2)):int = 1
    gbb_O3(gbb_X:int):int = 2
    gbb_B3(gbb_X:gbb_q0(gbb_c2), gbb_Y:int):int = gbb_O3(gbb_X) + gbb_O3(gbb_Y)
    gbb_F0(gbb_X:gbb_c2, gbb_Y:[]gbb_c2):[]gbb_c2 = gbb_Y
    gbb_B1(gbb_X:[][]gbb_c1, gbb_N:int):[][]gbb_c1 = for (gbb_I -> gbb_Y : gbb_X, gbb_I > gbb_N) { gbb_Y }
    gbb_c2 := class{gbb_N(gbb_X:[]int):[]int = gbb_X, gbb_V:gbb_c0, gbb_M:gbb_a1}
    gbb_a0 := gbb_q0(gbb_q0(int))
    gbb_B2(gbb_X:[int]gbb_c1):[]gbb_c1 = for (gbb_K -> gbb_V : gbb_X) { gbb_V }
    gbb_c0 := class<castable>(gbb_c2, gbb_q0(gbb_a0)){}
    gbb_a1 := int
    gbb_B0(gbb_X:[]int):[]int = for (gbb_Y : gbb_X) { gbb_Y }
    gbb_c1 := class<final>{gbb_N(gbb_X:gbb_a0):gbb_a0 = gbb_X, gbb_W(gbb_X:?gbb_a0):?gbb_a0 = gbb_X}
    gbb_q0(t:type) := interface{}

# Generated program 16:116
gbb_g116 := module:
    gbb_q0(t:type) := interface(gbb_q1(int)){}
    gbb_B3(gbb_X:tuple(gbb_a0, gbb_c0)):gbb_a0 = gbb_X(0)
    gbb_v2(t:type) := union{gbb_Some : t, gbb_None : void}
    gbb_M2(gbb_X:[]int):gbb_v2([]int) = gbb_v2([]int).gbb_Some(gbb_X)
    gbb_F0(gbb_X:int):any = gbb_X
    gbb_w1 := union{gbb_A : gbb_c0, gbb_B : ?gbb_a0}
    gbb_M1(gbb_X:gbb_c0, gbb_Y:?gbb_a0, gbb_C:logic):gbb_w1 = if (gbb_C?) then gbb_w1.gbb_A(gbb_X) else gbb_w1.gbb_B(gbb_Y)
    gbb_c2 := class<abstract>{gbb_W:int, gbb_V:int = 0}
    gbb_w0 := union{gbb_A : tuple(gbb_q0(gbb_a0), gbb_c0), gbb_B : gbb_c0}
    gbb_M0(gbb_X:tuple(gbb_q0(gbb_a0), gbb_c0), gbb_Y:gbb_c0, gbb_C:logic):gbb_w0 = if (gbb_C?) then gbb_w0.gbb_A(gbb_X) else gbb_w0.gbb_B(gbb_Y)
    gbb_F1(gbb_X:[]gbb_c1, gbb_Y:[]gbb_c1):[]gbb_c1 = if (gbb_Y.Length > 0) then gbb_X else gbb_Y
    gbb_w4 := union{gbb_A : gbb_c1, gbb_B : gbb_c2}
    gbb_M4(gbb_X:gbb_c1, gbb_Y:gbb_c2, gbb_C:logic):gbb_w4 = if (gbb_C?) then gbb_w4.gbb_A(gbb_X) else gbb_w4.gbb_B(gbb_Y)
    gbb_c1 := class<final>(gbb_c2){gbb_M:gbb_q0([]gbb_c0), gbb_W<override>:int = 0}
    gbb_a0 := gbb_c2
    gbb_q1(t:type) := interface{gbb_V(gbb_X:t):t}
    gbb_c0 := class{gbb_W:gbb_c2}

# Generated program 16:117
gbb_g117 := module:
    gbb_B1(gbb_X:?gbb_p0(gbb_c1)):?gbb_p0(gbb_c1) = { var gbb_Y:?gbb_p0(gbb_c1) = gbb_X; set gbb_Y = gbb_X; gbb_Y }
    gbb_c0 := class(gbb_c1){gbb_W:int = 0, gbb_N<override>:int, gbb_M<override>(gbb_X:tuple(gbb_c0, gbb_c1)):tuple(gbb_c0, gbb_c1) = gbb_X}
    gbb_c1 := class{gbb_N:int, gbb_V(gbb_X:[]gbb_c0):[]gbb_c0 = gbb_X, gbb_M(gbb_X:tuple(gbb_c0, gbb_c1)):tuple(gbb_c0, gbb_c1) = gbb_X}
    gbb_B0(gbb_X:?gbb_c1, gbb_Y:int):tuple(?gbb_c1, int) = (gbb_X, gbb_Y)
    gbb_D3:??int = false
    gbb_F1(gbb_X:u where u:subtype([int]gbb_c0)):u = gbb_X
    gbb_F2(gbb_X:gbb_c0):gbb_c1 = gbb_X
    gbb_B4(gbb_X:tuple([int]int, [int]gbb_c1), gbb_Y:int):tuple(tuple([int]int, [int]gbb_c1), int) = (gbb_X, gbb_Y)
    gbb_F0(gbb_X:[][int]gbb_p0(int), gbb_Y:[][int]gbb_p0(int)):[][int]gbb_p0(int) = if (gbb_Y.Length > 0) then gbb_X else gbb_Y
    gbb_v3(t:type) := union{gbb_Some : t, gbb_None : void}
    gbb_M3(gbb_X:?gbb_p0(int)):gbb_v3(?gbb_p0(int)) = gbb_v3(?gbb_p0(int)).gbb_Some(gbb_X)
    gbb_B2(gbb_X:gbb_p0([]gbb_c0), gbb_Y:gbb_p0([]gbb_c0)):[]gbb_p0([]gbb_c0) = array{gbb_X, gbb_Y}
    gbb_p0(t:type) := class(gbb_c1){gbb_N<override>:int = 0, gbb_V<override>(gbb_X:[]gbb_c0):[]gbb_c0 = gbb_X}

# Generated program 16:120
gbb_g120 := module:
    gbb_F1(gbb_X:u where u:subtype(int)):u = gbb_X
    gbb_B0(gbb_X:?gbb_c1, gbb_D:gbb_c1):gbb_c1 = if (gbb_Y := gbb_X?) then gbb_Y else gbb_D
    gbb_F3(gbb_X:gbb_c0):any = gbb_X
    gbb_c3 := class<unique>(gbb_c0){gbb_V:gbb_c0, gbb_W:gbb_c0}
    gbb_p0(t:type) := class<unique>{}
    gbb_s0 := struct{gbb_X:gbb_c3}
    gbb_c2 := class{gbb_W:gbb_s0}
    gbb_c0 := class{}
    gbb_a1 := gbb_c3
    gbb_B3(gbb_X:[]gbb_c0):[]gbb_c0 = for (gbb_Y : gbb_X) { gbb_Y }
    gbb_F2(gbb_X:gbb_s0):gbb_s0 = gbb_X
    gbb_B2(gbb_X:?int, gbb_D:int):int = if (gbb_Y := gbb_X?) then gbb_Y else gbb_D
    gbb_v4(t:type) := union{gbb_Some : t, gbb_None : void}
    gbb_B4(gbb_X:gbb_v4(int)):?int =
        case (gbb_X):
            gbb_v4(int).gbb_Some(gbb_Y : int) => option{gbb_Y}
            gbb_v4(int).gbb_None() => false
    gbb_M4(gbb_X:int):gbb_v4(int) = gbb_v4(int).gbb_Some(gbb_X)
    gbb_F0(gbb_X:int):any = gbb_X
    gbb_c1 := class<abstract>(gbb_c0){gbb_V(gbb_X:gbb_c0):gbb_c0, gbb_N(gbb_X:int):int = gbb_X, gbb_M:gbb_a1}
    gbb_a0 := [][int]int
    gbb_B1(gbb_X:[]int, gbb_N:int):[]int = for (gbb_I -> gbb_Y : gbb_X, gbb_I > gbb_N) { gbb_Y }

# Generated program 16:123
gbb_g123 := module:
    gbb_a0 := gbb_q0(gbb_c1)
    gbb_F0(gbb_X:u where u:subtype(gbb_c1)):u = gbb_X
    gbb_B1(gbb_X:gbb_c0):tuple(gbb_a0, tuple(gbb_c0, gbb_c1)) = { gbb_L := gbb_X.gbb_V; gbb_L }
    gbb_v0(t:type) := union{gbb_Some : t, gbb_None : void}
    gbb_B0(gbb_X:gbb_v0([]int)):?[]int =
        case (gbb_X):
            gbb_v0([]int).gbb_Some(gbb_Y : []int) => option{gbb_Y}
            gbb_v0([]int).gbb_None() => false
    gbb_M0(gbb_X:[]int):gbb_v0([]int) = gbb_v0([]int).gbb_Some(gbb_X)
    gbb_p0(t:type) := class<abstract>(gbb_c1){gbb_V<override>:tuple(gbb_a0, tuple(gbb_c0, gbb_c1)), gbb_M<override>(gbb_X:int):int = gbb_X}
    gbb_c1 := class{gbb_V:tuple(gbb_a0, tuple(gbb_c0, gbb_c1)), gbb_M(gbb_X:int):int = gbb_X, gbb_N:gbb_c0}
    gbb_c0 := class(gbb_c1){gbb_N<override>:gbb_c0, gbb_M<override>(gbb_X:int):int = gbb_X}
    gbb_q0(t:type) := interface{}
    gbb_p1(t:type) := class<unique>{gbb_V:gbb_c1, gbb_M(gbb_X:gbb_p1(t)):gbb_p1(t) = gbb_X}

# Generated program 16:125
gbb_g125 := module:
    gbb_p1(t:type) := class<unique>(gbb_c0){gbb_M<override>(gbb_X:gbb_c0):gbb_c0 = gbb_X, gbb_W<override>(gbb_X:int):int = gbb_X}
    gbb_F0(gbb_X:u where u:subtype(gbb_c0)):u = gbb_X
    gbb_c0 := class<unique>(gbb_i0){gbb_M(gbb_X:gbb_c0):gbb_c0 = gbb_X, gbb_N<override>(gbb_X:[int]int):[int]int = gbb_X, gbb_W(gbb_X:int):int = gbb_X}
    gbb_B0(gbb_X:gbb_p1(gbb_c0)):?gbb_p1(gbb_c0) = option{gbb_X}
    gbb_w1 := union{gbb_A : gbb_i0, gbb_B : int}
    gbb_M1(gbb_X:gbb_i0, gbb_Y:int, gbb_C:logic):gbb_w1 = if (gbb_C?) then gbb_w1.gbb_A(gbb_X) else gbb_w1.gbb_B(gbb_Y)
    gbb_i0 := interface{gbb_N(gbb_X:[int]int):[int]int}
    gbb_p0(t:type) := class<abstract>{gbb_V(gbb_X:gbb_p0(t)):gbb_p0(t) = gbb_X, gbb_N:tuple(gbb_c0, gbb_p0(t))}

# Generated program 16:128
gbb_g128 := module:
    gbb_v1(t:type) := union{gbb_Some : t, gbb_None : void}
    gbb_B1(gbb_X:gbb_v1(int)):?int =
        case (gbb_X):
            gbb_v1(int).gbb_Some(gbb_Y : int) => option{gbb_Y}
            gbb_v1(int).gbb_None() => false
    gbb_M1(gbb_X:int):gbb_v1(int) = gbb_v1(int).gbb_Some(gbb_X)
    gbb_B3(gbb_X:[int]int):[]int = for (gbb_K -> gbb_V : gbb_X) { gbb_V }
    gbb_s0 := struct{gbb_X:?int}
    gbb_a0 := int
    gbb_F2(gbb_X:[]?gbb_i2, gbb_Y:[]?gbb_i2):[]?gbb_i2 = if (gbb_Y.Length > 0) then gbb_X else gbb_Y
    gbb_i0 := interface(gbb_i2){gbb_M:gbb_i1, gbb_W:tuple(gbb_q0(int), gbb_a1), gbb_V(gbb_X:?gbb_c0):?gbb_c0}
    gbb_i1 := interface(gbb_q0(gbb_i0)){}
    gbb_c0 := class<unique>(gbb_i2){gbb_W:gbb_a0, gbb_M(gbb_X:[]gbb_c0):[]gbb_c0 = gbb_X, gbb_N<override>(gbb_X:int):int = gbb_X}
    gbb_q0(t:type) := interface(gbb_i2){gbb_M:gbb_q0(t), gbb_W:gbb_s0}
    gbb_a1 := gbb_i1
    gbb_F0(gbb_X:[int]gbb_i2):any = gbb_X
    gbb_i2 := interface{gbb_N(gbb_X:int):int}
    gbb_B0(gbb_X:gbb_a1):?gbb_a1 = option{gbb_X}
    gbb_p0(t:type) := class(gbb_i2){gbb_N<override>(gbb_X:int):int = gbb_X, gbb_M:gbb_p0(t)}
    gbb_F1(gbb_X:u where u:subtype(gbb_p0(gbb_c0))):u = gbb_X
    gbb_B2(gbb_X:tuple(gbb_q0(gbb_i1), int)):gbb_q0(gbb_i1) = gbb_X(0)

# Generated program 16:131
gbb_g131 := module:
    gbb_a0 := gbb_c0
    gbb_B3(gbb_X:int):int = { gbb_Y:int = gbb_X; gbb_Y }
    gbb_D1:?tuple(int, int) = false
    gbb_q1(t:type) := interface(gbb_q0(gbb_c1)){}
    gbb_q0(t:type) := interface{gbb_V:gbb_a1, gbb_M:gbb_a0, gbb_N:gbb_c0}
    gbb_c0 := class(gbb_c1){gbb_V<override>(gbb_X:gbb_q0(int)):gbb_q0(int) = gbb_X, gbb_W(gbb_X:gbb_q0(int)):gbb_q0(int) = gbb_X, gbb_M<override>(gbb_X:tuple(gbb_c1, gbb_c1)):tuple(gbb_c1, gbb_c1) = gbb_X}
    gbb_c1 := class<castable>{gbb_N:int = 0, gbb_V(gbb_X:gbb_q0(int)):gbb_q0(int) = gbb_X, gbb_M(gbb_X:tuple(gbb_c1, gbb_c1)):tuple(gbb_c1, gbb_c1) = gbb_X}
    gbb_v1(t:type) := union{gbb_Some : t, gbb_None : void}
    gbb_B1(gbb_X:gbb_v1(logic)):?logic =
        case (gbb_X):
            gbb_v1(logic).gbb_Some(gbb_Y : logic) => option{gbb_Y}
            gbb_v1(logic).gbb_None() => false
    gbb_M1(gbb_X:logic):gbb_v1(logic) = gbb_v1(logic).gbb_Some(gbb_X)
    gbb_D2:?gbb_q0(tuple(int, gbb_c1)) = false
    gbb_F0(gbb_X:gbb_c1):any = gbb_X
    gbb_a1 := ?[]gbb_c0
    gbb_B0(gbb_X:?[int]gbb_q0(gbb_i0), gbb_D:[int]gbb_q0(gbb_i0)):[int]gbb_q0(gbb_i0) = if (gbb_Y := gbb_X?) then gbb_Y else gbb_D
    gbb_i0 := interface{gbb_N:gbb_c0, gbb_M:gbb_q1(gbb_q1(gbb_i0)), gbb_W:tuple(int, gbb_c1)}
    gbb_B2(gbb_X:[int]?gbb_c0):[]?gbb_c0 = for (gbb_K -> gbb_V : gbb_X) { gbb_V }

# Generated program 16:133
gbb_g133 := module:
    gbb_c2 := class<abstract>{gbb_M:gbb_c0}
    gbb_u1 := union{gbb_A : ?int, gbb_B : tuple(int, logic), gbb_N : void}
    gbb_B1(gbb_X:gbb_u1):int =
        case (gbb_X):
            gbb_u1.gbb_A(gbb_Y : ?int) => 1
            gbb_u1.gbb_B(gbb_Z : tuple(int, logic)) => 2
            gbb_u1.gbb_N() => 0
    gbb_M1(gbb_X:?int):gbb_u1 = gbb_u1.gbb_A(gbb_X)
    gbb_c1 := class(gbb_i0){gbb_N:gbb_i0}
    gbb_F0(gbb_X:[]gbb_c2):[]gbb_c2 = gbb_X
    gbb_q1(t:type) := interface{gbb_W:gbb_c1, gbb_V:gbb_q0(gbb_c0)}
    gbb_F1(gbb_X:gbb_i0):any = gbb_X
    gbb_c3 := class(gbb_c2){gbb_N:tuple(?gbb_c0, gbb_c1), gbb_M<override>:gbb_c0, gbb_W(gbb_X:gbb_c3):gbb_c3 = gbb_X}
    gbb_F2(gbb_X:u where u:subtype([]gbb_s0)):[]gbb_s0 = gbb_X
    gbb_B0(gbb_X:?gbb_q1(gbb_c2), gbb_D:gbb_q1(gbb_c2)):gbb_q1(gbb_c2) = if (gbb_Y := gbb_X?) then gbb_Y else gbb_D
    gbb_i0 := interface{}
    gbb_c0 := class(gbb_c3, gbb_i0){gbb_V(gbb_X:gbb_c0):gbb_c0 = gbb_X}
    gbb_q0(t:type) := interface(gbb_i0){gbb_M:gbb_q0(t)}
    gbb_s0 := struct{gbb_X:gbb_c0}

# Generated program 16:134
gbb_g134 := module:
    gbb_c2 := class<unique>{gbb_M:tuple(int, gbb_s0), gbb_V(gbb_X:gbb_a0):gbb_a0 = gbb_X}
    gbb_a0 := gbb_c0
    gbb_c1 := class<castable>{gbb_N(gbb_X:tuple(int, gbb_c0)):tuple(int, gbb_c0) = gbb_X, gbb_W:gbb_a0, gbb_M:gbb_c1}
    gbb_s0 := struct{gbb_X:[]int}
    gbb_i1 := interface{gbb_W(gbb_X:gbb_c1):gbb_c1, gbb_N:int}
    gbb_c0 := class<unique>(gbb_i0){gbb_N(gbb_X:gbb_c2):gbb_c2 = gbb_X, gbb_W:gbb_a0, gbb_V(gbb_X:type{_(:gbb_c2):gbb_s0}):type{_(:gbb_c2):gbb_s0} = gbb_X}
    gbb_B0(gbb_X:gbb_c2, gbb_Y:gbb_c2):[]gbb_c2 = array{gbb_X, gbb_Y}
    gbb_B2(gbb_X:int):?int = option{gbb_X}
    gbb_i0 := interface{}
    gbb_F1(gbb_X:gbb_i1):gbb_i1 = gbb_X
    gbb_F0(gbb_X:gbb_s0, gbb_Y:gbb_c1):gbb_c1 = gbb_Y
    gbb_v1(t:type) := union{gbb_Some : t, gbb_None : void}
    gbb_M1(gbb_X:gbb_c0):gbb_v1(gbb_c0) = gbb_v1(gbb_c0).gbb_Some(gbb_X)

# Generated program 16:135
gbb_g135 := module:
    gbb_B0(gbb_X:gbb_c0):gbb_c0 = { gbb_Y:gbb_c0 = gbb_X; gbb_Y }
    gbb_F3(gbb_X:[]gbb_c1):any = gbb_X
    gbb_B2(gbb_X:gbb_i1, gbb_Y:gbb_i0):gbb_i0 = { gbb_L := gbb_X; gbb_L.gbb_V(gbb_Y) }
    gbb_i2 := interface{gbb_N:gbb_a0, gbb_V(gbb_X:gbb_i0):gbb_i0}
    gbb_i0 := interface(gbb_i2){gbb_M:gbb_c0}
    gbb_B1(gbb_X:?int, gbb_D:int):int = if (gbb_Y := gbb_X?) then gbb_Y else gbb_D
    gbb_c0 := class(gbb_i2){gbb_W:gbb_i0, gbb_N<override>:gbb_a0, gbb_M(gbb_X:gbb_i1):gbb_i1 = gbb_X, gbb_V<override>(gbb_X:gbb_i0):gbb_i0 = gbb_X}
    gbb_i1 := interface(gbb_i2){}
    gbb_c1 := class<final>(gbb_c0){}
    gbb_F1(gbb_X:gbb_a0, gbb_Y:gbb_c1):gbb_c0 = gbb_Y
    gbb_F0(gbb_X:gbb_c1):gbb_i0 = gbb_X.gbb_W
    gbb_F2(gbb_X:u where u:subtype(tuple(?gbb_i2, gbb_c0))):tuple(?gbb_i2, gbb_c0) = gbb_X
    gbb_a0 := gbb_c1

# Generated program 16:136
gbb_g136 := module:
    gbb_B2(gbb_X:[]gbb_c2):[]gbb_c2 = for (gbb_Y : gbb_X) { gbb_Y.gbb_W }
    gbb_v3(t:type) := union{gbb_Some : t, gbb_None : void}
    gbb_B3(gbb_X:gbb_v3([]int)):?[]int =
        case (gbb_X):
            gbb_v3([]int).gbb_Some(gbb_Y : []int) => option{gbb_Y}
            gbb_v3([]int).gbb_None() => false
    gbb_M3(gbb_X:[]int):gbb_v3([]int) = gbb_v3([]int).gbb_Some(gbb_X)
    gbb_i1 := interface(gbb_i0){gbb_N:tuple([]int, int), gbb_V:int}
    gbb_F0(gbb_X:int, gbb_Y:gbb_c1):any = gbb_Y
    gbb_c2 := class(gbb_c0){}
    gbb_i0 := interface{gbb_W:gbb_c2}
    gbb_B0(gbb_X:[]gbb_c1):[]gbb_c2 = for (gbb_Y : gbb_X) { gbb_Y.gbb_W }
    gbb_F2(gbb_X:[int]gbb_p0(gbb_c1)):[int]gbb_p0(gbb_c1) = gbb_X
    gbb_B1(gbb_X:gbb_i0):gbb_i0 = { var gbb_Y:gbb_i0 = gbb_X; set gbb_Y = gbb_X; gbb_Y }
    gbb_c1 := class(gbb_c0){}
    gbb_F1(gbb_X:[int]gbb_c1):[int]gbb_c1 = gbb_X
    gbb_F3(gbb_X:[]type{_(:[int]int):gbb_c2}, gbb_Y:[]type{_(:[int]int):gbb_c2}):[]type{_(:[int]int):gbb_c2} = if (gbb_Y.Length > 0) then gbb_X else gbb_Y
    gbb_p0(t:type) := class(gbb_c2){}
    gbb_c0 := class(gbb_i0){gbb_N:gbb_c1, gbb_M:int = 0}

# Generated program 16:137
gbb_g137 := module:
    gbb_c3 := class{}
    gbb_B0(gbb_X:gbb_i0):?gbb_i0 = option{gbb_X}
    gbb_F1(gbb_X:gbb_c0):any = gbb_X
    gbb_i0 := interface{gbb_M(gbb_X:gbb_c2):gbb_c2}
    gbb_F2(gbb_X:gbb_c3):gbb_c3 = gbb_X
    gbb_B3(gbb_X:gbb_c3, gbb_Y:gbb_c1):tuple(gbb_c3, gbb_c1) = (gbb_X, gbb_Y)
    gbb_u2 := union{gbb_A : tuple(int, logic), gbb_B : ?int, gbb_N : void}
    gbb_B2(gbb_X:gbb_u2):int =
        case (gbb_X):
            gbb_u2.gbb_A(gbb_Y : tuple(int, logic)) => 1
            gbb_u2.gbb_B(gbb_Z : ?int) => 2
            gbb_u2.gbb_N() => 0
    gbb_M2(gbb_X:tuple(int, logic)):gbb_u2 = gbb_u2.gbb_A(gbb_X)
    gbb_B4(gbb_X:tuple(tuple(gbb_c3, gbb_c0), ?int)):tuple(gbb_c3, gbb_c0) = gbb_X(0)
    gbb_F3(gbb_X:u where u:subtype(gbb_c1)):u = gbb_X
    gbb_c0 := class<final>(gbb_c3){gbb_M:gbb_c3, gbb_N(gbb_X:[int]int):[int]int = gbb_X, gbb_V:gbb_i0}
    gbb_c1 := class<final>(gbb_i0){gbb_V(gbb_X:gbb_c2):gbb_c2 = gbb_X, gbb_M<override>(gbb_X:gbb_c2):gbb_c2 = gbb_X}
    gbb_B1(gbb_X:gbb_c0):gbb_i0 = { gbb_L := gbb_X.gbb_V; gbb_L }
    gbb_F0(gbb_X:u where u:subtype(gbb_a0)):gbb_a0 = gbb_X
    gbb_a0 := gbb_c1
    gbb_c2 := class{gbb_W:gbb_i0, gbb_V:gbb_c1}

# Generated program 16:139
gbb_g139 := module:
    gbb_B2(gbb_X:gbb_q0(?int), gbb_Y:gbb_q0(?int)):[]gbb_q0(?int) = array{gbb_X, gbb_Y}
    gbb_a1 := int
    gbb_B1(gbb_X:?gbb_a0, gbb_D:gbb_a0):gbb_a0 = if (gbb_Y := gbb_X?) then gbb_Y else gbb_D
    gbb_i0 := interface(gbb_q0(gbb_q1(gbb_i0))){gbb_M:int = 0}
    gbb_q1(t:type) := interface{gbb_W:gbb_a1, gbb_N(gbb_X:gbb_q1(t)):gbb_q1(t), gbb_V:t}
    gbb_F1(gbb_X:gbb_i0, gbb_Y:tuple(gbb_q0(gbb_c0), gbb_c0)):tuple(gbb_q0(gbb_c0), gbb_c0) = gbb_Y
    gbb_q0(t:type) := interface(gbb_q1(t)){}
    gbb_a0 := [int]gbb_i0
    gbb_c0 := class<final>{gbb_W:gbb_a1}
    gbb_B0(gbb_X:gbb_c0, gbb_Y:[]gbb_a0):tuple(gbb_c0, []gbb_a0) = (gbb_X, gbb_Y)
    gbb_F0(gbb_X:int):int = gbb_X

# Generated program 16:140
gbb_g140 := module:
    gbb_c0 := class(gbb_p0(tuple(gbb_i1, gbb_i1))){}
    gbb_i1 := interface(gbb_q0(gbb_q1(int))){}
    gbb_c1 := class(gbb_c0){gbb_M(gbb_X:tuple(int, gbb_c1)):tuple(int, gbb_c1) = gbb_X, gbb_W<override>:type{_(:tuple(gbb_i1, gbb_i1)):gbb_p0(tuple(gbb_i1, gbb_i1))}}
    gbb_B0(gbb_X:gbb_c1, gbb_Y:gbb_c1):[]gbb_c1 = array{gbb_X, gbb_Y}
    gbb_q0(t:type) := interface(gbb_q1(gbb_c1)){gbb_M:t}
    gbb_B2(gbb_X:[int][]?int):[][]?int = for (gbb_K -> gbb_V : gbb_X) { gbb_V }
    gbb_D0:?tuple(int, gbb_i0) = false
    gbb_q1(t:type) := interface(gbb_i0){gbb_W(gbb_X:int):int}
    gbb_a0 := gbb_q0(int)
    gbb_i0 := interface{gbb_N(gbb_X:?gbb_c0):?gbb_c0, gbb_V:[]int}
    gbb_O1(gbb_X:gbb_q0(logic)):int = 1
    gbb_O1(gbb_X:int):int = 2
    gbb_B1(gbb_X:gbb_q0(logic), gbb_Y:int):int = gbb_O1(gbb_X) + gbb_O1(gbb_Y)
    gbb_p0(t:type) := class{gbb_W:type{_(:t):gbb_p0(t)}, gbb_V(gbb_X:t):t = gbb_X, gbb_N(gbb_X:[int]t):[int]t = gbb_X}

# Generated program 16:142
gbb_g142 := module:
    gbb_B2(gbb_X:[int][]gbb_c0):[][]gbb_c0 = for (gbb_K -> gbb_V : gbb_X) { gbb_V }
    gbb_c1 := class<unique>{gbb_M:gbb_c0, gbb_V:int = 0, gbb_N:gbb_c1}
    gbb_B3(gbb_X:[]gbb_c2):[][int]gbb_s0 = for (gbb_Y : gbb_X) { gbb_Y.gbb_V }
    gbb_v4(t:type) := union{gbb_Some : t, gbb_None : void}
    gbb_B4(gbb_X:gbb_v4(tuple(int, logic))):?tuple(int, logic) =
        case (gbb_X):
            gbb_v4(tuple(int, logic)).gbb_Some(gbb_Y : tuple(int, logic)) => option{gbb_Y}
            gbb_v4(tuple(int, logic)).gbb_None() => false
    gbb_M4(gbb_X:tuple(int, logic)):gbb_v4(tuple(int, logic)) = gbb_v4(tuple(int, logic)).gbb_Some(gbb_X)
    gbb_B1(gbb_X:[]gbb_c1):[]gbb_c1 = for (gbb_Y : gbb_X) { gbb_Y }
    gbb_F2(gbb_X:u where u:subtype(int)):u = gbb_X
    gbb_s0 := struct{gbb_X:gbb_c0}
    gbb_B0(gbb_X:gbb_c2):[int]gbb_s0 = { gbb_L := gbb_X.gbb_V; gbb_L }
    gbb_F0(gbb_X:gbb_c0):gbb_c1 = gbb_X.gbb_W
    gbb_p0(t:type) := class{gbb_W(gbb_X:t):t = gbb_X, gbb_V:gbb_p0(t)}
    gbb_c2 := class<final>{gbb_M(gbb_X:gbb_c2):gbb_c2 = gbb_X, gbb_N:gbb_c0, gbb_V:[int]gbb_s0 = map{}}
    gbb_F1(gbb_X:gbb_c1):gbb_c1 = gbb_X.gbb_N
    gbb_c0 := class{gbb_N:int = 0, gbb_M:?gbb_c2 = false, gbb_W:gbb_c1}

# Generated program 16:143
gbb_g143 := module:
    gbb_B0(gbb_X:[]gbb_c1, gbb_N:int):[]gbb_c1 = for (gbb_I -> gbb_Y : gbb_X, gbb_I > gbb_N) { gbb_Y }
    gbb_c1 := class{gbb_W(gbb_X:[]gbb_c2):[]gbb_c2 = gbb_X, gbb_M(gbb_X:gbb_c0):gbb_c0 = gbb_X}
    gbb_p0(t:type) := class(gbb_p1(?gbb_c2)){gbb_M<override>:gbb_c0, gbb_N(gbb_X:gbb_p0(t)):gbb_p0(t) = gbb_X, gbb_V<override>(gbb_X:gbb_p1(?gbb_c2)):gbb_p1(?gbb_c2) = gbb_X}
    gbb_F0(gbb_X:gbb_p1(gbb_q0(gbb_c0))):gbb_c0 = gbb_X.gbb_M
    gbb_c0 := class<final>(gbb_c1, gbb_q0(gbb_c0)){}
    gbb_B1(gbb_X:tuple(gbb_p0(int), int)):gbb_p0(int) = gbb_X(0)
    gbb_p1(t:type) := class{gbb_M:gbb_c0, gbb_V(gbb_X:gbb_p1(t)):gbb_p1(t) = gbb_X}
    gbb_q0(t:type) := interface{}
    gbb_c2 := class<unique>{gbb_N(gbb_X:gbb_p0(gbb_c2)):gbb_p0(gbb_c2) = gbb_X}

# Generated program 16:146
gbb_g146 := module:
    gbb_a1 := gbb_q1(gbb_c0)
    gbb_i1 := interface{gbb_W(gbb_X:int):int}
    gbb_q0(t:type) := interface{gbb_M:t}
    gbb_p0(t:type) := class<unique>(gbb_q1(t)){gbb_N:gbb_p0(t), gbb_M<override>:tuple(t, gbb_q1(t)), gbb_V<override>(gbb_X:gbb_i1):gbb_i1 = gbb_X}
    gbb_a0 := gbb_i1
    gbb_i0 := interface(gbb_q1(gbb_i0)){}
    gbb_c0 := class<unique>(gbb_p0(?int)){gbb_M<override>:tuple(?int, gbb_q1(?int)), gbb_N<override>:gbb_p0(?int), gbb_V<override>(gbb_X:gbb_i1):gbb_i1 = gbb_X}
    gbb_q1(t:type) := interface{gbb_V(gbb_X:gbb_i1):gbb_i1, gbb_M:tuple(t, gbb_q1(t))}
    gbb_B0(gbb_X:tuple(gbb_c0, gbb_p0(gbb_p1(int)))):gbb_c0 = gbb_X(0)
    gbb_D0:?int = false
    gbb_O1(gbb_X:gbb_p1(logic)):int = 1
    gbb_O1(gbb_X:int):int = 2
    gbb_B1(gbb_X:gbb_p1(logic), gbb_Y:int):int = gbb_O1(gbb_X) + gbb_O1(gbb_Y)
    gbb_p1(t:type) := class(gbb_q1(gbb_a0)){gbb_V<override>(gbb_X:gbb_i1):gbb_i1 = gbb_X}

# Generated program 16:147
gbb_g147 := module:
    gbb_q0(t:type) := interface{gbb_N(gbb_X:gbb_c1):gbb_c1, gbb_V:gbb_c0, gbb_W:gbb_c1}
    gbb_i0 := interface(gbb_q0(gbb_c0)){}
    gbb_a1 := gbb_c0
    gbb_c0 := class(gbb_c1){gbb_M:gbb_c2, gbb_V(gbb_X:gbb_c2):gbb_c2 = gbb_X}
    gbb_a0 := gbb_c2
    gbb_B0(gbb_X:gbb_c0):gbb_c0 = { var gbb_Y:gbb_c0 = gbb_X; set gbb_Y = gbb_X; gbb_Y }
    gbb_F0(gbb_X:gbb_a0):any = gbb_X
    gbb_c2 := class<castable>(gbb_c0){gbb_V<override>(gbb_X:gbb_c2):gbb_c2 = gbb_X}
    gbb_B1(gbb_X:tuple(?tuple(gbb_c1, gbb_c0), int)):?tuple(gbb_c1, gbb_c0) = gbb_X(0)
    gbb_F1(gbb_X:[]gbb_a0, gbb_Y:[]gbb_a0):[]any = if (gbb_Y.Length > 0) then gbb_X else gbb_Y
    gbb_c1 := class{}

# Generated program 16:148
gbb_g148 := module:
    gbb_B0(gbb_X:[int][]gbb_a0):[][]gbb_a0 = for (gbb_K -> gbb_V : gbb_X) { gbb_V }
    gbb_F0(gbb_X:gbb_p1(int)):any = gbb_X
    gbb_c0 := class<castable>{gbb_M(gbb_X:gbb_c0):gbb_c0 = gbb_X, gbb_V:int = 0}
    gbb_p0(t:type) := class{gbb_M:type{_(:gbb_a0):gbb_c0}, gbb_W:gbb_p1(gbb_c2)}
    gbb_c1 := class<final>(gbb_c2){gbb_W<override>:tuple(gbb_a0, []gbb_c0)}
    gbb_a0 := gbb_c0
    gbb_B1(gbb_X:gbb_p1(gbb_c1), gbb_Y:gbb_p1(gbb_c1)):[]gbb_p1(gbb_c1) = array{gbb_X, gbb_Y}
    gbb_c2 := class(gbb_c0){gbb_W:tuple(gbb_a0, []gbb_c0), gbb_V<override>:int = 0}
    gbb_p1(t:type) := class{gbb_W:gbb_c2, gbb_V(gbb_X:type{_(:gbb_c2):int}):type{_(:gbb_c2):int} = gbb_X, gbb_M:int = 0}
