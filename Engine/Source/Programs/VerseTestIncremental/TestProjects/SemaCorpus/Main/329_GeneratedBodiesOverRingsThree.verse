# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# More programs of a random generator, valid on both sides: declarations that name each other, with functions whose bodies have locals, for with filters, case over unions, tuples, options, and overloads called with instances of parametric types.

# Generated program 16:153
gbc_g153 := module:
    gbc_c1 := class{gbc_N(gbc_X:gbc_i0):gbc_i0 = gbc_X, gbc_V(gbc_X:[]gbc_i1):[]gbc_i1 = gbc_X, gbc_W(gbc_X:gbc_c1):gbc_c1 = gbc_X}
    gbc_c0 := class(gbc_i0){gbc_N<override>:gbc_i0, gbc_M<override>(gbc_X:tuple(int, int)):tuple(int, int) = gbc_X}
    gbc_F0(gbc_X:[]gbc_p1(int), gbc_Y:[]gbc_p1(int)):[]any = if (gbc_Y.Length > 0) then gbc_X else gbc_Y
    gbc_a0 := gbc_q0(gbc_c1)
    gbc_i1 := interface(gbc_q1(gbc_a0), gbc_q0(?gbc_c0)){}
    gbc_i0 := interface{gbc_M(gbc_X:tuple(int, int)):tuple(int, int), gbc_N:gbc_i0}
    gbc_O3(gbc_X:gbc_p1(int)):int = 1
    gbc_O3(gbc_X:int):int = 2
    gbc_B3(gbc_X:gbc_p1(int), gbc_Y:int):int = gbc_O3(gbc_X) + gbc_O3(gbc_Y)
    gbc_p0(t:type) := class<unique>(gbc_q1(gbc_q1(gbc_i0))){gbc_N<override>:gbc_q0(gbc_p1(gbc_i0)), gbc_W<override>(gbc_X:tuple(gbc_c0, gbc_c1)):tuple(gbc_c0, gbc_c1) = gbc_X, gbc_V:t}
    gbc_w0 := union{gbc_A : gbc_i0, gbc_B : gbc_q0(gbc_a0)}
    gbc_M0(gbc_X:gbc_i0, gbc_Y:gbc_q0(gbc_a0), gbc_C:logic):gbc_w0 = if (gbc_C?) then gbc_w0.gbc_A(gbc_X) else gbc_w0.gbc_B(gbc_Y)
    gbc_B2(gbc_X:[]gbc_p1(gbc_c0)):[]gbc_i0 = for (gbc_Y : gbc_X) { gbc_Y.gbc_N }
    gbc_q1(t:type) := interface(gbc_q0(gbc_p1(int))){gbc_W(gbc_X:tuple(gbc_c0, gbc_c1)):tuple(gbc_c0, gbc_c1), gbc_N:gbc_q0(gbc_p1(gbc_i0))}
    gbc_q0(t:type) := interface{}
    gbc_O1(gbc_X:gbc_q1(gbc_c0)):int = 1
    gbc_O1(gbc_X:int):int = 2
    gbc_B1(gbc_X:gbc_q1(gbc_c0), gbc_Y:int):int = gbc_O1(gbc_X) + gbc_O1(gbc_Y)
    gbc_p1(t:type) := class(gbc_i0){gbc_V(gbc_X:[int]gbc_c1):[int]gbc_c1 = gbc_X, gbc_M<override>(gbc_X:tuple(int, int)):tuple(int, int) = gbc_X, gbc_N<override>:gbc_i0}

# Generated program 16:154
gbc_g154 := module:
    gbc_F0(gbc_X:gbc_c3, gbc_Y:gbc_c1):gbc_c1 = gbc_X.gbc_V(gbc_Y)
    gbc_B0(gbc_X:[]?gbc_c3, gbc_N:int):[]?gbc_c3 = for (gbc_I -> gbc_Y : gbc_X, gbc_I > gbc_N) { gbc_Y }
    gbc_c3 := class<unique>(gbc_c0){gbc_W<override>(gbc_X:gbc_i0):gbc_i0 = gbc_X, gbc_V(gbc_X:gbc_c1):gbc_c1 = gbc_X, gbc_M:type{_(:int):gbc_i1}}
    gbc_u1 := union{gbc_A : gbc_c3, gbc_B : gbc_c3, gbc_N : void}
    gbc_B1(gbc_X:gbc_u1):int =
        case (gbc_X):
            gbc_u1.gbc_A(gbc_Y : gbc_c3) => 1
            gbc_u1.gbc_B(gbc_Z : gbc_c3) => 2
            gbc_u1.gbc_N() => 0
    gbc_M1(gbc_X:gbc_c3):gbc_u1 = gbc_u1.gbc_A(gbc_X)
    gbc_p1(t:type) := class{gbc_M:gbc_c1, gbc_N:t, gbc_W:t}
    gbc_q1(t:type) := interface{}
    gbc_p0(t:type) := class<abstract>(gbc_p1(gbc_c0)){gbc_W<override>:gbc_c0}
    gbc_c0 := class<unique>{gbc_W(gbc_X:gbc_i0):gbc_i0 = gbc_X, gbc_N:gbc_c2}
    gbc_q0(t:type) := interface(gbc_i1){}
    gbc_c2 := class(gbc_q1(tuple(gbc_i1, gbc_c2)), gbc_i0){gbc_V<override>:?int = false}
    gbc_i1 := interface(gbc_i0){gbc_M:gbc_c0, gbc_N(gbc_X:gbc_i1):gbc_i1}
    gbc_O3(gbc_X:gbc_p0(gbc_c3)):int = 1
    gbc_O3(gbc_X:int):int = 2
    gbc_B3(gbc_X:gbc_p0(gbc_c3), gbc_Y:int):int = gbc_O3(gbc_X) + gbc_O3(gbc_Y)
    gbc_O2(gbc_X:gbc_q1(gbc_c3)):int = 1
    gbc_O2(gbc_X:int):int = 2
    gbc_B2(gbc_X:gbc_q1(gbc_c3), gbc_Y:int):int = gbc_O2(gbc_X) + gbc_O2(gbc_Y)
    gbc_i0 := interface{gbc_W:gbc_p1(gbc_c1), gbc_V:?int}
    gbc_c1 := class<abstract>{gbc_M:gbc_i1, gbc_W:gbc_p1(gbc_p1(gbc_i0)), gbc_V:gbc_c1}

# Generated program 16:155
gbc_g155 := module:
    gbc_i1 := interface{gbc_N(gbc_X:gbc_c0):gbc_c0, gbc_V(gbc_X:[int]gbc_a1):[int]gbc_a1}
    gbc_c0 := class<abstract>(gbc_p1(gbc_a1)){gbc_W<override>(gbc_X:int):int = gbc_X, gbc_N<override>:gbc_a1}
    gbc_F0(gbc_X:gbc_a1):gbc_a1 = gbc_X
    gbc_p0(t:type) := class<unique>(gbc_i0){gbc_M<override>(gbc_X:gbc_p1(gbc_c0)):gbc_p1(gbc_c0) = gbc_X}
    gbc_F1(gbc_X:?[int]gbc_a0):any = gbc_X
    gbc_a1 := gbc_i1
    gbc_i0 := interface{gbc_M(gbc_X:gbc_p1(gbc_c0)):gbc_p1(gbc_c0), gbc_W:gbc_p1(gbc_c0), gbc_V:tuple(gbc_i1, gbc_c0)}
    gbc_B0(gbc_X:int):?int = option{gbc_X}
    gbc_s0 := struct{gbc_X:[]int}
    gbc_a0 := []int
    gbc_p1(t:type) := class{gbc_W(gbc_X:int):int = gbc_X, gbc_N:t, gbc_M:tuple([]gbc_i0, ?t)}
    gbc_B1(gbc_X:gbc_i1):gbc_i1 = { gbc_Y:gbc_i1 = gbc_X; gbc_Y }

# Generated program 16:157
gbc_g157 := module:
    gbc_c0 := class<castable>(gbc_c1){gbc_W:gbc_c1}
    gbc_c3 := class(gbc_c1){}
    gbc_a0 := tuple(gbc_i0, [int]gbc_i0)
    gbc_c2 := class<unique>(gbc_i0){gbc_M<override>(gbc_X:gbc_a1):gbc_a1 = gbc_X}
    gbc_i0 := interface{gbc_M(gbc_X:gbc_a1):gbc_a1}
    gbc_F2(gbc_X:u where u:subtype(gbc_i0)):u = gbc_X
    gbc_c1 := class(gbc_i0){gbc_V:gbc_c1, gbc_M<override>(gbc_X:gbc_a1):gbc_a1 = gbc_X}
    gbc_F1(gbc_X:u where u:subtype(gbc_c0)):gbc_c1 = gbc_X
    gbc_B1(gbc_X:gbc_c0):?gbc_c0 = option{gbc_X}
    gbc_a1 := ?gbc_c3
    gbc_B0(gbc_X:[][int]gbc_c0):[][int]gbc_c0 = for (gbc_Y : gbc_X) { gbc_Y }
    gbc_p0(t:type) := class<abstract>(gbc_i0){gbc_N:t}
    gbc_F0(gbc_X:[]gbc_a0, gbc_Y:[]gbc_a0):[]any = if (gbc_Y.Length > 0) then gbc_X else gbc_Y

# Generated program 16:158
gbc_g158 := module:
    gbc_B3(gbc_X:?gbc_s0, gbc_D:gbc_s0):gbc_s0 = if (gbc_Y := gbc_X?) then gbc_Y else gbc_D
    gbc_B1(gbc_X:gbc_c3, gbc_Y:gbc_c3):gbc_c3 = { gbc_L := gbc_X; gbc_L.gbc_W(gbc_Y) }
    gbc_F0(gbc_X:u where u:subtype(int)):u = gbc_X
    gbc_c2 := class<abstract>(gbc_c0){gbc_V:tuple(gbc_c3, tuple(gbc_c0, gbc_c1)), gbc_N<override>(gbc_X:?int):?int = gbc_X, gbc_W<override>(gbc_X:gbc_c3):gbc_c3 = gbc_X}
    gbc_c1 := class(gbc_c3){gbc_W<override>(gbc_X:gbc_c3):gbc_c3 = gbc_X, gbc_V:gbc_c0, gbc_N<override>(gbc_X:?int):?int = gbc_X}
    gbc_u4 := union{gbc_A : int, gbc_B : int, gbc_N : void}
    gbc_B4(gbc_X:gbc_u4):int =
        case (gbc_X):
            gbc_u4.gbc_A(gbc_Y : int) => 1
            gbc_u4.gbc_B(gbc_Z : int) => 2
            gbc_u4.gbc_N() => 0
    gbc_M4(gbc_X:int):gbc_u4 = gbc_u4.gbc_A(gbc_X)
    gbc_s0 := struct{gbc_X:gbc_c1}
    gbc_O2(gbc_X:gbc_p0(logic)):int = 1
    gbc_O2(gbc_X:int):int = 2
    gbc_B2(gbc_X:gbc_p0(logic), gbc_Y:int):int = gbc_O2(gbc_X) + gbc_O2(gbc_Y)
    gbc_B0(gbc_X:[]int, gbc_N:int):[]int = for (gbc_I -> gbc_Y : gbc_X, gbc_I > gbc_N) { gbc_Y }
    gbc_c0 := class<castable>{gbc_W(gbc_X:gbc_c3):gbc_c3 = gbc_X, gbc_N(gbc_X:?int):?int = gbc_X}
    gbc_p0(t:type) := class<unique>{gbc_M:t}
    gbc_c3 := class<castable>(gbc_c0){}

# Generated program 16:159
gbc_g159 := module:
    gbc_c2 := class<abstract>{gbc_N:[]int = array{}}
    gbc_c1 := class{gbc_M:int = 0, gbc_W:gbc_i0, gbc_V:gbc_c2}
    gbc_c0 := class(gbc_c2, gbc_i0){gbc_W<override>(gbc_X:gbc_c0):gbc_c0 = gbc_X, gbc_V<override>:tuple(gbc_c1, gbc_c2)}
    gbc_B1(gbc_X:[]gbc_i0, gbc_N:int):[]gbc_i0 = for (gbc_I -> gbc_Y : gbc_X, gbc_I > gbc_N) { gbc_Y }
    gbc_F1(gbc_X:[int]gbc_c0, gbc_Y:gbc_i0):gbc_i0 = gbc_Y
    gbc_F2(gbc_X:[]tuple(gbc_c1, gbc_c1), gbc_Y:[]tuple(gbc_c1, gbc_c1)):[]any = if (gbc_Y.Length > 0) then gbc_X else gbc_Y
    gbc_F0(gbc_X:tuple(gbc_c2, gbc_c1), gbc_Y:[int][int]gbc_c0):[int][int]gbc_c0 = gbc_Y
    gbc_s0 := struct{gbc_X:gbc_c0}
    gbc_i0 := interface{gbc_W(gbc_X:gbc_c0):gbc_c0, gbc_V:tuple(gbc_c1, gbc_c2)}
    gbc_B0(gbc_X:[]gbc_c1):[]int = for (gbc_Y : gbc_X) { gbc_Y.gbc_M }

# Generated program 16:160
gbc_g160 := module:
    gbc_F1(gbc_X:[]tuple(gbc_c0, gbc_q1(gbc_i1)), gbc_Y:[]tuple(gbc_c0, gbc_q1(gbc_i1))):[]any = if (gbc_Y.Length > 0) then gbc_X else gbc_Y
    gbc_B1(gbc_X:[int][int]tuple(int, int)):[][int]tuple(int, int) = for (gbc_K -> gbc_V : gbc_X) { gbc_V }
    gbc_i1 := interface{}
    gbc_q0(t:type) := interface(gbc_i1){}
    gbc_B3(gbc_X:[]?gbc_i0):[]gbc_i0 = for (gbc_Y : gbc_X, gbc_Z := gbc_Y?) { gbc_Z }
    gbc_F0(gbc_X:gbc_i1):gbc_i1 = gbc_X
    gbc_B0(gbc_X:tuple([]gbc_i2, gbc_s0)):[]gbc_i2 = gbc_X(0)
    gbc_c0 := class{}
    gbc_s0 := struct{gbc_X:gbc_c0}
    gbc_F2(gbc_X:[]int, gbc_Y:[]int):[]any = if (gbc_Y.Length > 0) then gbc_X else gbc_Y
    gbc_F3(gbc_X:tuple(tuple(int, int), gbc_q1(gbc_i2))):any = gbc_X
    gbc_B2(gbc_X:gbc_q1(tuple(int, gbc_c0))):gbc_i2 = { gbc_L := gbc_X.gbc_N; gbc_L }
    gbc_q1(t:type) := interface(gbc_i1, gbc_i2){gbc_V:gbc_i2}
    gbc_i2 := interface{gbc_N:gbc_i2, gbc_W:gbc_c0}
    gbc_i0 := interface(gbc_i1){gbc_V:gbc_i0}

# Generated program 16:161
gbc_g161 := module:
    gbc_B1(gbc_X:[]gbc_i0):[][int]?gbc_i0 = for (gbc_Y : gbc_X) { gbc_Y.gbc_N }
    gbc_F2(gbc_X:gbc_q0(gbc_i1)):[]?gbc_c0 = gbc_X.gbc_N
    gbc_F1(gbc_X:u where u:subtype(?gbc_i2)):any = gbc_X
    gbc_i2 := interface{gbc_W(gbc_X:gbc_i1):gbc_i1, gbc_V(gbc_X:int):int, gbc_M:int}
    gbc_F0(gbc_X:u where u:subtype(?gbc_i1)):?gbc_i1 = gbc_X
    gbc_a1 := gbc_i2
    gbc_i0 := interface{gbc_N:[int]?gbc_i0, gbc_V:gbc_c0}
    gbc_i1 := interface(gbc_q0(tuple(gbc_c0, gbc_c0))){gbc_W:[]gbc_a1}
    gbc_q0(t:type) := interface{gbc_V:gbc_q0(t), gbc_M(gbc_X:gbc_q0(t)):gbc_q0(t), gbc_N:[]?gbc_c0 = array{}}
    gbc_a0 := gbc_c0
    gbc_c0 := class<final>(gbc_i2){gbc_W<override>(gbc_X:gbc_i1):gbc_i1 = gbc_X, gbc_N(gbc_X:gbc_a1):gbc_a1 = gbc_X, gbc_M<override>:int, gbc_V<override>(gbc_X:int):int = gbc_X}
    gbc_B0(gbc_X:gbc_c0):?gbc_c0 = option{gbc_X}

# Generated program 16:162
gbc_g162 := module:
    gbc_c0 := class<unique>{gbc_M:int = 0}
    gbc_u0 := union{gbc_A : ?int, gbc_B : []int, gbc_N : void}
    gbc_B0(gbc_X:gbc_u0):int =
        case (gbc_X):
            gbc_u0.gbc_A(gbc_Y : ?int) => 1
            gbc_u0.gbc_B(gbc_Z : []int) => 2
            gbc_u0.gbc_N() => 0
    gbc_M0(gbc_X:?int):gbc_u0 = gbc_u0.gbc_A(gbc_X)
    gbc_B1(gbc_X:tuple(int, gbc_c0)):int = gbc_X(0)
    gbc_F2(gbc_X:gbc_i2, gbc_Y:gbc_a0):gbc_a0 = gbc_X.gbc_W(gbc_Y)
    gbc_B2(gbc_X:gbc_p1(int)):gbc_p1(int) = { var gbc_Y:gbc_p1(int) = gbc_X; set gbc_Y = gbc_X; gbc_Y }
    gbc_a0 := gbc_i1
    gbc_p1(t:type) := class<unique>{}
    gbc_i0 := interface{gbc_N:int, gbc_W(gbc_X:gbc_a0):gbc_a0}
    gbc_p0(t:type) := class{gbc_M:[int]gbc_i1 = map{}}
    gbc_i1 := interface(gbc_i2){}
    gbc_F0(gbc_X:int, gbc_Y:gbc_i2):gbc_i2 = gbc_Y
    gbc_i2 := interface(gbc_i0){gbc_M:int}
    gbc_F1(gbc_X:u where u:subtype(gbc_p0(tuple(gbc_c0, gbc_i1)))):any = gbc_X

# Generated program 16:163
gbc_g163 := module:
    gbc_B2(gbc_X:[]?gbc_i0):[]gbc_i0 = for (gbc_Y : gbc_X, gbc_Z := gbc_Y?) { gbc_Z }
    gbc_w3 := union{gbc_A : ?gbc_i1, gbc_B : int}
    gbc_M3(gbc_X:?gbc_i1, gbc_Y:int, gbc_C:logic):gbc_w3 = if (gbc_C?) then gbc_w3.gbc_A(gbc_X) else gbc_w3.gbc_B(gbc_Y)
    gbc_B1(gbc_X:gbc_c2, gbc_Y:gbc_c1):[]gbc_c1 = array{gbc_X, gbc_Y}
    gbc_c2 := class<unique>(gbc_c1){gbc_M:tuple(?gbc_c1, []int), gbc_W<override>:[]gbc_c0 = array{}, gbc_N<override>(gbc_X:gbc_c1):gbc_c1 = gbc_X}
    gbc_i1 := interface{gbc_V(gbc_X:[]int):[]int, gbc_N(gbc_X:gbc_c1):gbc_c1}
    gbc_v4(t:type) := union{gbc_Some : t, gbc_None : void}
    gbc_B4(gbc_X:gbc_v4(logic)):?logic =
        case (gbc_X):
            gbc_v4(logic).gbc_Some(gbc_Y : logic) => option{gbc_Y}
            gbc_v4(logic).gbc_None() => false
    gbc_M4(gbc_X:logic):gbc_v4(logic) = gbc_v4(logic).gbc_Some(gbc_X)
    gbc_D0:?gbc_c0 = false
    gbc_p0(t:type) := class(gbc_c0){gbc_M<override>:gbc_c2, gbc_V<override>(gbc_X:[]int):[]int = gbc_X}
    gbc_c0 := class<abstract>(gbc_i1){gbc_M:gbc_c2, gbc_N<override>(gbc_X:gbc_c1):gbc_c1 = gbc_X, gbc_V<override>(gbc_X:[]int):[]int = gbc_X}
    gbc_i0 := interface{gbc_M:gbc_i1, gbc_V(gbc_X:gbc_i2):gbc_i2}
    gbc_F1(gbc_X:gbc_p0(gbc_p0(int))):any = gbc_X
    gbc_B0(gbc_X:gbc_c1, gbc_Y:gbc_c1):gbc_c1 = { gbc_L := gbc_X; gbc_L.gbc_N(gbc_Y) }
    gbc_c1 := class(gbc_i1){gbc_W:[]gbc_c0 = array{}, gbc_V<override>(gbc_X:[]int):[]int = gbc_X, gbc_N<override>(gbc_X:gbc_c1):gbc_c1 = gbc_X}
    gbc_i2 := interface(gbc_i1){gbc_M(gbc_X:gbc_i2):gbc_i2}

# Generated program 16:165
gbc_g165 := module:
    gbc_F2(gbc_X:tuple(tuple(gbc_s0, gbc_c0), gbc_c1)):any = gbc_X
    gbc_s0 := struct{gbc_X:gbc_c0}
    gbc_B3(gbc_X:tuple(gbc_c2, gbc_i1)):gbc_c2 = gbc_X(0)
    gbc_B2(gbc_X:tuple(gbc_c0, gbc_s0)):gbc_c0 = gbc_X(0)
    gbc_c2 := class(gbc_c1){gbc_M<override>(gbc_X:gbc_a0):gbc_a0 = gbc_X, gbc_V<override>:gbc_a0, gbc_W(gbc_X:gbc_c0):gbc_c0 = gbc_X}
    gbc_B4(gbc_X:gbc_c0, gbc_Y:gbc_i1):tuple(gbc_c0, gbc_i1) = (gbc_X, gbc_Y)
    gbc_i1 := interface{gbc_W:gbc_c1, gbc_M:gbc_c0, gbc_V(gbc_X:gbc_i1):gbc_i1}
    gbc_B0(gbc_X:[]tuple(gbc_c1, gbc_c0)):[]tuple(gbc_c1, gbc_c0) = for (gbc_Y : gbc_X) { gbc_Y }
    gbc_a0 := gbc_i0
    gbc_i0 := interface(gbc_i1){}
    gbc_c0 := class<unique>{gbc_N:gbc_c0, gbc_M(gbc_X:gbc_a0):gbc_a0 = gbc_X, gbc_V:gbc_a0}
    gbc_B1(gbc_X:gbc_c1, gbc_Y:gbc_c0, gbc_C:logic):gbc_c0 = if (gbc_C?) then gbc_X else gbc_Y
    gbc_F0(gbc_X:u where u:subtype(int)):int = gbc_X
    gbc_F1(gbc_X:u where u:subtype(?gbc_c2)):any = gbc_X
    gbc_F3(gbc_X:int):int = gbc_X
    gbc_c1 := class<unique>(gbc_c0){}

# Generated program 16:170
gbc_g170 := module:
    gbc_B2(gbc_X:[int]gbc_i2):[]gbc_i2 = for (gbc_K -> gbc_V : gbc_X) { gbc_V }
    gbc_c1 := class<unique>(gbc_i2){gbc_V<override>(gbc_X:gbc_c2):gbc_c2 = gbc_X}
    gbc_p0(t:type) := class(gbc_i2){gbc_V<override>(gbc_X:gbc_c2):gbc_c2 = gbc_X}
    gbc_i2 := interface{gbc_V(gbc_X:gbc_c2):gbc_c2, gbc_N:gbc_i0}
    gbc_c2 := class<abstract>(gbc_p0(gbc_c2)){gbc_V<override>(gbc_X:gbc_c2):gbc_c2 = gbc_X, gbc_N<override>:gbc_i0}
    gbc_i0 := interface(gbc_i2){gbc_M(gbc_X:gbc_c0):gbc_c0}
    gbc_c3 := class(gbc_c2){}
    gbc_F0(gbc_X:int):any = gbc_X
    gbc_c0 := class<final>(gbc_c3){}
    gbc_B0(gbc_X:gbc_c0, gbc_Y:[]gbc_p0(gbc_c1)):tuple(gbc_c0, []gbc_p0(gbc_c1)) = (gbc_X, gbc_Y)
    gbc_B3(gbc_X:?gbc_i0):?gbc_i0 = { gbc_Y:?gbc_i0 = gbc_X; gbc_Y }
    gbc_B4(gbc_X:gbc_c0, gbc_Y:gbc_c0):[]gbc_c0 = array{gbc_X, gbc_Y}
    gbc_B1(gbc_X:[][]gbc_p0(gbc_i2)):[][]gbc_p0(gbc_i2) = for (gbc_Y : gbc_X) { gbc_Y }
    gbc_i1 := interface{gbc_M(gbc_X:gbc_c0):gbc_c0, gbc_V(gbc_X:tuple(gbc_i2, int)):tuple(gbc_i2, int), gbc_W(gbc_X:gbc_p0(gbc_c2)):gbc_p0(gbc_c2)}

# Generated program 16:172
gbc_g172 := module:
    gbc_i0 := interface{}
    gbc_v1(t:type) := union{gbc_Some : t, gbc_None : void}
    gbc_M1(gbc_X:int):gbc_v1(int) = gbc_v1(int).gbc_Some(gbc_X)
    gbc_i2 := interface{}
    gbc_F3(gbc_X:gbc_c0):int = gbc_X.gbc_N
    gbc_D2:?int = false
    gbc_F1(gbc_X:[]int, gbc_Y:[]int):[]int = if (gbc_Y.Length > 0) then gbc_X else gbc_Y
    gbc_B0(gbc_X:tuple(gbc_i2, gbc_c0), gbc_Y:tuple(gbc_i2, gbc_c0)):[]tuple(gbc_i2, gbc_c0) = array{gbc_X, gbc_Y}
    gbc_i1 := interface(gbc_i0, gbc_i2){gbc_W(gbc_X:?gbc_c0):?gbc_c0}
    gbc_F0(gbc_X:[int]gbc_i2):[int]gbc_i2 = gbc_X
    gbc_c0 := class<abstract>(gbc_i1){gbc_N:int = 0, gbc_V:gbc_i1}

# Generated program 16:173
gbc_g173 := module:
    gbc_c2 := class(gbc_c0){gbc_V:[]gbc_q0(gbc_c1) = array{}, gbc_M<override>:gbc_c1, gbc_W<override>(gbc_X:[int]gbc_c0):[int]gbc_c0 = gbc_X}
    gbc_B2(gbc_X:[][]int):[][]int = { gbc_Y:[][]int = gbc_X; gbc_Y }
    gbc_c1 := class<castable>(gbc_q0([]gbc_c0), gbc_i1){}
    gbc_i0 := interface(gbc_i1, gbc_q0(gbc_c3)){gbc_M:gbc_c0, gbc_W:gbc_i2}
    gbc_i1 := interface(gbc_q0(?gbc_c1)){}
    gbc_q0(t:type) := interface{}
    gbc_c0 := class<castable>(gbc_p1(?gbc_c2)){}
    gbc_B1(gbc_X:tuple([int]gbc_c1, gbc_i2)):tuple([int]gbc_c1, gbc_i2) = { gbc_Y:tuple([int]gbc_c1, gbc_i2) = gbc_X; gbc_Y }
    gbc_p0(t:type) := class<abstract>(gbc_c2){gbc_V<override>:[]gbc_q0(gbc_c1) = array{}}
    gbc_i2 := interface{gbc_N:gbc_p0(tuple(gbc_s0, int))}
    gbc_F0(gbc_X:?int, gbc_Y:gbc_c2):gbc_c0 = gbc_Y
    gbc_p1(t:type) := class<unique>(gbc_q0(type{_(:gbc_c2):gbc_c1})){gbc_M:gbc_c1, gbc_W(gbc_X:[int]gbc_c0):[int]gbc_c0 = gbc_X}
    gbc_c3 := class{gbc_V(gbc_X:gbc_i0):gbc_i0 = gbc_X, gbc_M(gbc_X:gbc_c0):gbc_c0 = gbc_X}
    gbc_v0(t:type) := union{gbc_Some : t, gbc_None : void}
    gbc_B0(gbc_X:gbc_v0(tuple(int, logic))):?tuple(int, logic) =
        case (gbc_X):
            gbc_v0(tuple(int, logic)).gbc_Some(gbc_Y : tuple(int, logic)) => option{gbc_Y}
            gbc_v0(tuple(int, logic)).gbc_None() => false
    gbc_M0(gbc_X:tuple(int, logic)):gbc_v0(tuple(int, logic)) = gbc_v0(tuple(int, logic)).gbc_Some(gbc_X)
    gbc_s0 := struct{gbc_X:[]int}

# Generated program 16:174
gbc_g174 := module:
    gbc_B1(gbc_X:int):?int = option{gbc_X}
    gbc_p1(t:type) := class{gbc_W(gbc_X:gbc_p1(t)):gbc_p1(t) = gbc_X}
    gbc_p0(t:type) := class<abstract>(gbc_p1(?gbc_c0), gbc_i2){gbc_N:[]int = array{}, gbc_M:int = 0}
    gbc_i0 := interface(gbc_i2){gbc_W:gbc_c0, gbc_M:gbc_c0}
    gbc_B2(gbc_X:[]gbc_p1(?gbc_c0)):[]gbc_p1(?gbc_c0) = for (gbc_Y : gbc_X) { gbc_Y }
    gbc_i1 := interface{gbc_N(gbc_X:tuple(gbc_c0, gbc_c0)):tuple(gbc_c0, gbc_c0)}
    gbc_c0 := class<final>(gbc_p1(int), gbc_i2){gbc_W<override>(gbc_X:gbc_p1(int)):gbc_p1(int) = gbc_X}
    gbc_F0(gbc_X:u where u:subtype(gbc_p1([]gbc_c0))):u = gbc_X
    gbc_i2 := interface{}
    gbc_O0(gbc_X:gbc_p0(gbc_c0)):int = 1
    gbc_O0(gbc_X:int):int = 2
    gbc_B0(gbc_X:gbc_p0(gbc_c0), gbc_Y:int):int = gbc_O0(gbc_X) + gbc_O0(gbc_Y)

# Generated program 16:175
gbc_g175 := module:
    gbc_F2(gbc_X:tuple(gbc_c2, gbc_c1), gbc_Y:gbc_c0):gbc_c0 = gbc_Y
    gbc_D0:?int = false
    gbc_a0 := gbc_c2
    gbc_c0 := class(gbc_p0(int)){gbc_W(gbc_X:type{_(:int):gbc_c2}):type{_(:int):gbc_c2} = gbc_X}
    gbc_q0(t:type) := interface{gbc_V:gbc_a0}
    gbc_c2 := class<final>(gbc_q0(gbc_a1)){gbc_N(gbc_X:gbc_q0(int)):gbc_q0(int) = gbc_X}
    gbc_w0 := union{gbc_A : int, gbc_B : [int]tuple(gbc_c0, int)}
    gbc_M0(gbc_X:int, gbc_Y:[int]tuple(gbc_c0, int), gbc_C:logic):gbc_w0 = if (gbc_C?) then gbc_w0.gbc_A(gbc_X) else gbc_w0.gbc_B(gbc_Y)
    gbc_B1(gbc_X:gbc_c1, gbc_Y:gbc_c1):[]gbc_c1 = array{gbc_X, gbc_Y}
    gbc_c1 := class(gbc_c0){gbc_W<override>(gbc_X:type{_(:int):gbc_c2}):type{_(:int):gbc_c2} = gbc_X}
    gbc_p0(t:type) := class<unique>(gbc_q0(gbc_c0)){}
    gbc_a1 := gbc_q0(?int)
    gbc_u2 := union{gbc_A : ?int, gbc_B : logic, gbc_N : void}
    gbc_B2(gbc_X:gbc_u2):int =
        case (gbc_X):
            gbc_u2.gbc_A(gbc_Y : ?int) => 1
            gbc_u2.gbc_B(gbc_Z : logic) => 2
            gbc_u2.gbc_N() => 0
    gbc_M2(gbc_X:?int):gbc_u2 = gbc_u2.gbc_A(gbc_X)
    gbc_F1(gbc_X:gbc_q0(gbc_c0)):gbc_a0 = gbc_X.gbc_V

# Generated program 16:176
gbc_g176 := module:
    gbc_i0 := interface{gbc_W(gbc_X:gbc_c2):gbc_c2, gbc_N:type{_(:gbc_c1):[int]gbc_c1}, gbc_M:tuple(gbc_i1, gbc_c1)}
    gbc_B2(gbc_X:tuple(gbc_c0, gbc_p0(gbc_c2))):gbc_c0 = gbc_X(0)
    gbc_c1 := class<castable>{gbc_W:gbc_p0(gbc_c1), gbc_M:gbc_c2}
    gbc_B1(gbc_X:tuple(int, [int]int)):tuple(int, [int]int) = { var gbc_Y:tuple(int, [int]int) = gbc_X; set gbc_Y = gbc_X; gbc_Y }
    gbc_s0 := struct{gbc_X:gbc_c2}
    gbc_p0(t:type) := class{gbc_V(gbc_X:[]int):[]int = gbc_X}
    gbc_q0(t:type) := interface{gbc_M:gbc_c2, gbc_V:int = 0, gbc_N:gbc_c1}
    gbc_D0:?int = false
    gbc_B3(gbc_X:?gbc_p0([]gbc_c2), gbc_D:gbc_p0([]gbc_c2)):gbc_p0([]gbc_c2) = if (gbc_Y := gbc_X?) then gbc_Y else gbc_D
    gbc_c2 := class<castable>(gbc_c0){gbc_N(gbc_X:int):int = gbc_X, gbc_V<override>:gbc_c2}
    gbc_c0 := class(gbc_c1){gbc_W<override>:gbc_p0(gbc_c1), gbc_M<override>:gbc_c2, gbc_V:gbc_c2}
    gbc_i1 := interface{gbc_V:gbc_p0(gbc_i0), gbc_M:gbc_c0, gbc_N:gbc_s0}
    gbc_B0(gbc_X:tuple([int]gbc_c1, gbc_c1)):[int]gbc_c1 = gbc_X(0)

# Generated program 16:177
gbc_g177 := module:
    gbc_c3 := class<abstract>(gbc_i0){}
    gbc_D0:?gbc_c0 = false
    gbc_F1(gbc_X:gbc_c0):gbc_c3 = gbc_X
    gbc_i1 := interface(gbc_i0){gbc_V:gbc_c1}
    gbc_c0 := class(gbc_c3){gbc_N:[int]gbc_i1 = map{}, gbc_V(gbc_X:[int]gbc_i1):[int]gbc_i1 = gbc_X}
    gbc_c2 := class(gbc_c3, gbc_i1){}
    gbc_F2(gbc_X:gbc_i0):gbc_i0 = gbc_X
    gbc_q0(t:type) := interface(gbc_i1){gbc_N:tuple(gbc_c2, gbc_c0)}
    gbc_B0(gbc_X:gbc_c0, gbc_Y:gbc_c0):[]gbc_c0 = array{gbc_X, gbc_Y}
    gbc_v1(t:type) := union{gbc_Some : t, gbc_None : void}
    gbc_M1(gbc_X:gbc_c0):gbc_v1(gbc_c0) = gbc_v1(gbc_c0).gbc_Some(gbc_X)
    gbc_i2 := interface(gbc_q0(gbc_i2), gbc_i0){}
    gbc_i0 := interface{}
    gbc_c1 := class(gbc_i1){}

# Generated program 16:178
gbc_g178 := module:
    gbc_F2(gbc_X:gbc_c1):gbc_i0 = gbc_X.gbc_W
    gbc_a1 := tuple([int]gbc_i0, int)
    gbc_F1(gbc_X:gbc_q0(?gbc_a1), gbc_Y:gbc_i0):gbc_i0 = gbc_X.gbc_V(gbc_Y)
    gbc_B0(gbc_X:[int]gbc_a1, gbc_Y:[int]gbc_a1):[][int]gbc_a1 = array{gbc_X, gbc_Y}
    gbc_F3(gbc_X:gbc_p0(gbc_q0(gbc_i0)), gbc_Y:gbc_c1):gbc_c1 = gbc_X.gbc_M(gbc_Y)
    gbc_q0(t:type) := interface{gbc_V(gbc_X:gbc_i0):gbc_i0, gbc_M(gbc_X:gbc_i0):gbc_i0, gbc_W(gbc_X:t):t}
    gbc_c1 := class(gbc_p1(gbc_p0(gbc_a0))){gbc_W<override>:gbc_i0}
    gbc_p1(t:type) := class<abstract>(gbc_p0(gbc_p1(t))){gbc_W:gbc_i0, gbc_V<override>:gbc_i0}
    gbc_F0(gbc_X:gbc_p0(gbc_c1)):gbc_p0(gbc_c1) = gbc_X
    gbc_B2(gbc_X:[][]gbc_c0):[][]gbc_c0 = for (gbc_Y : gbc_X) { gbc_Y }
    gbc_p0(t:type) := class{gbc_V:gbc_i0, gbc_M(gbc_X:gbc_c1):gbc_c1 = gbc_X}
    gbc_s0 := struct{gbc_X:gbc_c1}
    gbc_c0 := class(gbc_p0(gbc_p1(gbc_c1))){gbc_V<override>:gbc_i0, gbc_W:gbc_q0(gbc_s0)}
    gbc_a0 := int
    gbc_B1(gbc_X:tuple(tuple(gbc_q0(gbc_c1), int), gbc_c0)):tuple(gbc_q0(gbc_c1), int) = gbc_X(0)
    gbc_i0 := interface{gbc_M:gbc_p0(gbc_c1)}

# Generated program 16:179
gbc_g179 := module:
    gbc_i0 := interface(gbc_i1){}
    gbc_i1 := interface{gbc_W:int, gbc_N:gbc_i1, gbc_V(gbc_X:gbc_i2):gbc_i2}
    gbc_F1(gbc_X:?gbc_a0):?gbc_a0 = gbc_X
    gbc_F0(gbc_X:u where u:subtype(gbc_c0)):any = gbc_X
    gbc_a1 := int
    gbc_B0(gbc_X:gbc_c0):[int]int = { gbc_L := gbc_X.gbc_W; gbc_L }
    gbc_i2 := interface(gbc_i1){gbc_M:gbc_c0}
    gbc_a0 := []type{_(:int):int}
    gbc_B2(gbc_X:?[int]gbc_a0, gbc_D:[int]gbc_a0):[int]gbc_a0 = if (gbc_Y := gbc_X?) then gbc_Y else gbc_D
    gbc_B1(gbc_X:[int]gbc_i1):[int]gbc_i1 = { var gbc_Y:[int]gbc_i1 = gbc_X; set gbc_Y = gbc_X; gbc_Y }
    gbc_c0 := class<abstract>{gbc_W:[int]int = map{}, gbc_V:gbc_c0}

# Generated program 16:180
gbc_g180 := module:
    gbc_O2(gbc_X:gbc_p0(logic)):int = 1
    gbc_O2(gbc_X:int):int = 2
    gbc_B2(gbc_X:gbc_p0(logic), gbc_Y:int):int = gbc_O2(gbc_X) + gbc_O2(gbc_Y)
    gbc_c1 := class<final>{}
    gbc_p0(t:type) := class(gbc_q1(gbc_i0)){gbc_W<override>:gbc_i0, gbc_M<override>(gbc_X:gbc_q0(gbc_c0)):gbc_q0(gbc_c0) = gbc_X, gbc_V<override>(gbc_X:gbc_i0):gbc_i0 = gbc_X}
    gbc_F1(gbc_X:gbc_q0([int]gbc_c2)):any = gbc_X
    gbc_i0 := interface{gbc_N(gbc_X:[]gbc_a0):[]gbc_a0, gbc_V:gbc_c1}
    gbc_c2 := class{}
    gbc_a0 := ?gbc_q1(gbc_c0)
    gbc_w1 := union{gbc_A : [int][]gbc_s0, gbc_B : int}
    gbc_M1(gbc_X:[int][]gbc_s0, gbc_Y:int, gbc_C:logic):gbc_w1 = if (gbc_C?) then gbc_w1.gbc_A(gbc_X) else gbc_w1.gbc_B(gbc_Y)
    gbc_F0(gbc_X:[]gbc_c0, gbc_Y:gbc_c2):gbc_c2 = gbc_Y
    gbc_q1(t:type) := interface{gbc_W:t, gbc_M(gbc_X:gbc_q0(gbc_c0)):gbc_q0(gbc_c0), gbc_V(gbc_X:t):t}
    gbc_a1 := gbc_c0
    gbc_F3(gbc_X:u where u:subtype(gbc_p0(gbc_s0))):any = gbc_X
    gbc_c0 := class<unique>(gbc_c2, gbc_q0(gbc_a1)){gbc_N<override>(gbc_X:gbc_c1):gbc_c1 = gbc_X, gbc_V:gbc_c1, gbc_W<override>:gbc_q0(gbc_a1)}
    gbc_q0(t:type) := interface{gbc_N(gbc_X:gbc_c1):gbc_c1, gbc_W:gbc_q0(t)}
    gbc_D2:?gbc_a1 = false
    gbc_B0(gbc_X:?gbc_c1):?gbc_c1 = { var gbc_Y:?gbc_c1 = gbc_X; set gbc_Y = gbc_X; gbc_Y }
    gbc_s0 := struct{gbc_X:gbc_c2}

# Generated program 16:181
gbc_g181 := module:
    gbc_B2(gbc_X:?gbc_p0(gbc_c1), gbc_Y:?gbc_p0(gbc_c1)):[]?gbc_p0(gbc_c1) = array{gbc_X, gbc_Y}
    gbc_B3(gbc_X:[]gbc_i0, gbc_N:int):[]gbc_i0 = for (gbc_I -> gbc_Y : gbc_X, gbc_I > gbc_N) { gbc_Y }
    gbc_p1(t:type) := class(gbc_c0){}
    gbc_c2 := class<castable>(gbc_i1){}
    gbc_i2 := interface{gbc_W(gbc_X:gbc_a0):gbc_a0, gbc_V(gbc_X:gbc_p1(gbc_c1)):gbc_p1(gbc_c1), gbc_M:gbc_p1(gbc_c2)}
    gbc_c0 := class{gbc_V:gbc_c0, gbc_W:gbc_i1}
    gbc_B0(gbc_X:[]gbc_c0):[]gbc_i1 = for (gbc_Y : gbc_X) { gbc_Y.gbc_W }
    gbc_p0(t:type) := class{gbc_N(gbc_X:gbc_i1):gbc_i1 = gbc_X, gbc_V:gbc_c0, gbc_M(gbc_X:t):t = gbc_X}
    gbc_O1(gbc_X:gbc_p0(gbc_c0)):int = 1
    gbc_O1(gbc_X:gbc_p0(gbc_c1)):int = 2
    gbc_B1(gbc_X:gbc_p0(gbc_c0)):int = gbc_O1(gbc_X)
    gbc_i1 := interface{gbc_W:[][int]int = array{}, gbc_M:gbc_c2}
    gbc_F0(gbc_X:u where u:subtype(gbc_p0(gbc_i0))):u = gbc_X
    gbc_a0 := gbc_c1
    gbc_i0 := interface(gbc_i1){gbc_N(gbc_X:gbc_p1(gbc_c1)):gbc_p1(gbc_c1)}
    gbc_c1 := class{gbc_V(gbc_X:tuple(gbc_c2, gbc_c1)):tuple(gbc_c2, gbc_c1) = gbc_X, gbc_M:[int]gbc_c0 = map{}}

# Generated program 16:182
gbc_g182 := module:
    gbc_q0(t:type) := interface(gbc_i1){gbc_W:gbc_c0}
    gbc_B1(gbc_X:tuple(gbc_q1(int), int)):tuple(gbc_q1(int), int) = { gbc_Y:tuple(gbc_q1(int), int) = gbc_X; gbc_Y }
    gbc_c0 := class(gbc_i1){gbc_N<override>(gbc_X:tuple(gbc_c0, gbc_a0)):tuple(gbc_c0, gbc_a0) = gbc_X, gbc_M<override>(gbc_X:int):int = gbc_X}
    gbc_F0(gbc_X:u where u:subtype(gbc_q0(gbc_c0))):u = gbc_X
    gbc_D2:??int = false
    gbc_q1(t:type) := interface(gbc_q0(gbc_q1(t))){}
    gbc_D3:?tuple([int]int, gbc_i0) = false
    gbc_v0(t:type) := union{gbc_Some : t, gbc_None : void}
    gbc_M0(gbc_X:[]gbc_i0):gbc_v0([]gbc_i0) = gbc_v0([]gbc_i0).gbc_Some(gbc_X)
    gbc_i0 := interface{gbc_M:gbc_i0, gbc_V(gbc_X:gbc_c0):gbc_c0, gbc_N(gbc_X:int):int}
    gbc_a0 := tuple(int, []gbc_c0)
    gbc_p0(t:type) := class(gbc_c0){gbc_W(gbc_X:t):t = gbc_X, gbc_V<override>:tuple(type{_(:gbc_i0):int}, gbc_i0)}
    gbc_D1:?gbc_i1 = false
    gbc_O3(gbc_X:gbc_q0(int)):int = 1
    gbc_O3(gbc_X:int):int = 2
    gbc_B3(gbc_X:gbc_q0(int), gbc_Y:int):int = gbc_O3(gbc_X) + gbc_O3(gbc_Y)
    gbc_O2(gbc_X:gbc_p0(logic)):int = 1
    gbc_O2(gbc_X:int):int = 2
    gbc_B2(gbc_X:gbc_p0(logic), gbc_Y:int):int = gbc_O2(gbc_X) + gbc_O2(gbc_Y)
    gbc_i1 := interface{gbc_M(gbc_X:int):int, gbc_V:tuple(type{_(:gbc_i0):int}, gbc_i0), gbc_N(gbc_X:tuple(gbc_c0, gbc_a0)):tuple(gbc_c0, gbc_a0)}

# Generated program 16:183
gbc_g183 := module:
    gbc_c3 := class{gbc_N:gbc_i0}
    gbc_F2(gbc_X:gbc_c0):gbc_c0 = gbc_X
    gbc_s0 := struct{gbc_X:gbc_c3}
    gbc_v0(t:type) := union{gbc_Some : t, gbc_None : void}
    gbc_M0(gbc_X:gbc_c2):gbc_v0(gbc_c2) = gbc_v0(gbc_c2).gbc_Some(gbc_X)
    gbc_F1(gbc_X:gbc_c2):gbc_i0 = gbc_X.gbc_N
    gbc_c2 := class(gbc_c1, gbc_i0){gbc_N<override>:gbc_i0, gbc_W(gbc_X:gbc_c0):gbc_c0 = gbc_X, gbc_M(gbc_X:gbc_c1):gbc_c1 = gbc_X}
    gbc_F0(gbc_X:gbc_c1):gbc_i0 = gbc_X.gbc_N
    gbc_c0 := class{gbc_M(gbc_X:gbc_c2):gbc_c2 = gbc_X}
    gbc_B1(gbc_X:tuple(gbc_c0, int)):gbc_c0 = gbc_X(0)
    gbc_c1 := class<castable>(gbc_c3, gbc_i0){}
    gbc_D3:?tuple(gbc_c2, gbc_s0) = false
    gbc_i0 := interface{}

# Generated program 16:184
gbc_g184 := module:
    gbc_v2(t:type) := union{gbc_Some : t, gbc_None : void}
    gbc_M2(gbc_X:int):gbc_v2(int) = gbc_v2(int).gbc_Some(gbc_X)
    gbc_B3(gbc_X:[]??int):[]?int = for (gbc_Y : gbc_X, gbc_Z := gbc_Y?) { gbc_Z }
    gbc_v0(t:type) := union{gbc_Some : t, gbc_None : void}
    gbc_M0(gbc_X:int):gbc_v0(int) = gbc_v0(int).gbc_Some(gbc_X)
    gbc_B1(gbc_X:gbc_c0, gbc_Y:gbc_i1, gbc_C:logic):gbc_i1 = if (gbc_C?) then gbc_X else gbc_Y
    gbc_c1 := class(gbc_c0, gbc_i1){gbc_W:gbc_c0}
    gbc_c0 := class<abstract>(gbc_i1){gbc_N:gbc_c1}
    gbc_F1(gbc_X:gbc_c0):gbc_c1 = gbc_X.gbc_N
    gbc_i1 := interface{}
    gbc_D0:?gbc_c0 = false
    gbc_F3(gbc_X:?int):?int = gbc_X
    gbc_D2:?tuple(int, gbc_c1) = false
    gbc_i0 := interface{gbc_W:gbc_c0, gbc_M:gbc_c1, gbc_N(gbc_X:int):int}

# Generated program 16:186
gbc_g186 := module:
    gbc_i2 := interface(gbc_i0){gbc_V:[]gbc_i0 = array{}}
    gbc_B0(gbc_X:int):int = { var gbc_Y:int = gbc_X; set gbc_Y = gbc_X; gbc_Y }
    gbc_c0 := class<castable>(gbc_p0(gbc_c0)){gbc_M<override>(gbc_X:gbc_q0(int)):gbc_q0(int) = gbc_X}
    gbc_O2(gbc_X:gbc_p0(logic)):int = 1
    gbc_O2(gbc_X:int):int = 2
    gbc_B2(gbc_X:gbc_p0(logic), gbc_Y:int):int = gbc_O2(gbc_X) + gbc_O2(gbc_Y)
    gbc_F2(gbc_X:[]int, gbc_Y:[]int):[]any = if (gbc_Y.Length > 0) then gbc_X else gbc_Y
    gbc_i1 := interface(gbc_i0){gbc_V(gbc_X:[]int):[]int}
    gbc_B1(gbc_X:tuple(int, gbc_q0(gbc_p0(gbc_i0)))):int = gbc_X(0)
    gbc_i0 := interface(gbc_q0(?gbc_i1)){gbc_M(gbc_X:gbc_q0(int)):gbc_q0(int)}
    gbc_q0(t:type) := interface{gbc_N:t, gbc_W(gbc_X:int):int}
    gbc_p0(t:type) := class(gbc_i2){gbc_V<override>:[]gbc_i0 = array{}, gbc_M<override>(gbc_X:gbc_q0(int)):gbc_q0(int) = gbc_X, gbc_W<override>(gbc_X:int):int = gbc_X}
    gbc_F0(gbc_X:int):int = gbc_X
    gbc_F1(gbc_X:gbc_p0(int)):?gbc_i1 = gbc_X.gbc_N

# Generated program 16:187
gbc_g187 := module:
    gbc_c1 := class(gbc_p0(gbc_c1), gbc_q1(?gbc_c1)){gbc_N:gbc_p0([]gbc_c3), gbc_M(gbc_X:gbc_q1(int)):gbc_q1(int) = gbc_X, gbc_W(gbc_X:tuple(gbc_c1, gbc_s0)):tuple(gbc_c1, gbc_s0) = gbc_X}
    gbc_s0 := struct{gbc_X:gbc_c3}
    gbc_F1(gbc_X:u where u:subtype([]gbc_c1)):[]gbc_c1 = gbc_X
    gbc_p1(t:type) := class<unique>(gbc_p0(gbc_c2)){gbc_V(gbc_X:gbc_i0):gbc_i0 = gbc_X, gbc_W(gbc_X:gbc_c0):gbc_c0 = gbc_X, gbc_M:gbc_c3}
    gbc_B1(gbc_X:gbc_p0(gbc_c3)):gbc_p0(gbc_c3) = { var gbc_Y:gbc_p0(gbc_c3) = gbc_X; set gbc_Y = gbc_X; gbc_Y }
    gbc_q1(t:type) := interface{gbc_V:gbc_c1}
    gbc_a0 := gbc_c2
    gbc_q0(t:type) := interface(gbc_q1(int)){gbc_W:int}
    gbc_p0(t:type) := class{}
    gbc_B3(gbc_X:gbc_q0(gbc_c1)):int = { gbc_L := gbc_X.gbc_W; gbc_L }
    gbc_O0(gbc_X:gbc_q1(logic)):int = 1
    gbc_O0(gbc_X:int):int = 2
    gbc_B0(gbc_X:gbc_q1(logic), gbc_Y:int):int = gbc_O0(gbc_X) + gbc_O0(gbc_Y)
    gbc_u2 := union{gbc_A : ?int, gbc_B : int, gbc_N : void}
    gbc_B2(gbc_X:gbc_u2):int =
        case (gbc_X):
            gbc_u2.gbc_A(gbc_Y : ?int) => 1
            gbc_u2.gbc_B(gbc_Z : int) => 2
            gbc_u2.gbc_N() => 0
    gbc_M2(gbc_X:?int):gbc_u2 = gbc_u2.gbc_A(gbc_X)
    gbc_F0(gbc_X:[]gbc_p0(gbc_p1(gbc_c2)), gbc_Y:[]gbc_p0(gbc_p1(gbc_c2))):[]gbc_p0(gbc_p1(gbc_c2)) = if (gbc_Y.Length > 0) then gbc_X else gbc_Y
    gbc_c0 := class{gbc_V:gbc_c3, gbc_N:gbc_s0, gbc_M:[]gbc_c3 = array{}}
    gbc_i0 := interface(gbc_q0(gbc_i0)){}
    gbc_c3 := class(gbc_p1([int]gbc_c3)){gbc_N:gbc_c0, gbc_M<override>:gbc_c3}
    gbc_c2 := class<unique>(gbc_p0(gbc_c0), gbc_q1(?gbc_c3)){gbc_N:gbc_p0(gbc_s0), gbc_V<override>:gbc_c1}
    gbc_w4 := union{gbc_A : gbc_q0(gbc_c3), gbc_B : gbc_q0(tuple(gbc_s0, int))}
    gbc_M4(gbc_X:gbc_q0(gbc_c3), gbc_Y:gbc_q0(tuple(gbc_s0, int)), gbc_C:logic):gbc_w4 = if (gbc_C?) then gbc_w4.gbc_A(gbc_X) else gbc_w4.gbc_B(gbc_Y)

# Generated program 16:188
gbc_g188 := module:
    gbc_p1(t:type) := class<unique>(gbc_i1, gbc_i0){gbc_V<override>(gbc_X:gbc_i1):gbc_i1 = gbc_X, gbc_N<override>(gbc_X:gbc_i1):gbc_i1 = gbc_X}
    gbc_u2 := union{gbc_A : ?int, gbc_B : tuple(int, logic), gbc_N : void}
    gbc_B2(gbc_X:gbc_u2):int =
        case (gbc_X):
            gbc_u2.gbc_A(gbc_Y : ?int) => 1
            gbc_u2.gbc_B(gbc_Z : tuple(int, logic)) => 2
            gbc_u2.gbc_N() => 0
    gbc_M2(gbc_X:?int):gbc_u2 = gbc_u2.gbc_A(gbc_X)
    gbc_a0 := ?[]int
    gbc_u1 := union{gbc_A : int, gbc_B : ?int, gbc_N : void}
    gbc_B1(gbc_X:gbc_u1):int =
        case (gbc_X):
            gbc_u1.gbc_A(gbc_Y : int) => 1
            gbc_u1.gbc_B(gbc_Z : ?int) => 2
            gbc_u1.gbc_N() => 0
    gbc_M1(gbc_X:int):gbc_u1 = gbc_u1.gbc_A(gbc_X)
    gbc_F1(gbc_X:tuple(gbc_c1, gbc_p0(gbc_i0)), gbc_Y:tuple(?gbc_c2, []gbc_i0)):tuple(?gbc_c2, []gbc_i0) = gbc_Y
    gbc_s0 := struct{gbc_X:gbc_c0}
    gbc_u0 := union{gbc_A : int, gbc_B : int, gbc_N : void}
    gbc_B0(gbc_X:gbc_u0):int =
        case (gbc_X):
            gbc_u0.gbc_A(gbc_Y : int) => 1
            gbc_u0.gbc_B(gbc_Z : int) => 2
            gbc_u0.gbc_N() => 0
    gbc_M0(gbc_X:int):gbc_u0 = gbc_u0.gbc_A(gbc_X)
    gbc_i0 := interface{gbc_N(gbc_X:gbc_i1):gbc_i1}
    gbc_q0(t:type) := interface(gbc_i1, gbc_i0){}
    gbc_c2 := class{gbc_N:[int]gbc_c1 = map{}}
    gbc_c0 := class(gbc_i1, gbc_i0){gbc_V<override>(gbc_X:gbc_i1):gbc_i1 = gbc_X, gbc_W<override>:gbc_c1, gbc_N<override>(gbc_X:gbc_i1):gbc_i1 = gbc_X}
    gbc_F2(gbc_X:gbc_q0(int)):gbc_q0(int) = gbc_X
    gbc_i1 := interface{gbc_W:gbc_c1, gbc_V(gbc_X:gbc_i1):gbc_i1, gbc_M:gbc_c1}
    gbc_c1 := class(gbc_i1){gbc_W<override>:gbc_c1, gbc_V<override>(gbc_X:gbc_i1):gbc_i1 = gbc_X}
    gbc_p0(t:type) := class{}
    gbc_F0(gbc_X:int, gbc_Y:gbc_p0(gbc_p1(gbc_i0))):any = gbc_Y

# Generated program 16:189
gbc_g189 := module:
    gbc_F2(gbc_X:gbc_q1(gbc_c3), gbc_Y:gbc_c1):gbc_p0(gbc_c0) = gbc_Y
    gbc_q0(t:type) := interface(gbc_q1(gbc_s0)){gbc_M(gbc_X:gbc_c3):gbc_c3}
    gbc_q1(t:type) := interface{gbc_N(gbc_X:gbc_p0(gbc_c1)):gbc_p0(gbc_c1), gbc_W:gbc_s0, gbc_V:gbc_p0(gbc_c0)}
    gbc_F1(gbc_X:gbc_s0, gbc_Y:[int]gbc_q1(gbc_c2)):[int]gbc_q1(gbc_c2) = gbc_Y
    gbc_a0 := gbc_q1(gbc_c3)
    gbc_B1(gbc_X:gbc_c3):gbc_c3 = { var gbc_Y:gbc_c3 = gbc_X; set gbc_Y = gbc_X; gbc_Y }
    gbc_v0(t:type) := union{gbc_Some : t, gbc_None : void}
    gbc_M0(gbc_X:int):gbc_v0(int) = gbc_v0(int).gbc_Some(gbc_X)
    gbc_p0(t:type) := class(gbc_c2){}
    gbc_s0 := struct{gbc_X:gbc_c0}
    gbc_c3 := class<castable>(gbc_q1(gbc_q1(gbc_c3))){gbc_N<override>(gbc_X:gbc_p0(gbc_c1)):gbc_p0(gbc_c1) = gbc_X, gbc_W<override>:gbc_s0, gbc_V<override>:gbc_p0(gbc_c0)}
    gbc_a1 := gbc_p0(gbc_s0)
    gbc_c2 := class<abstract>{gbc_W(gbc_X:[]gbc_c1):[]gbc_c1 = gbc_X, gbc_N:?[int]gbc_c3 = false, gbc_V(gbc_X:gbc_a0):gbc_a0 = gbc_X}
    gbc_c1 := class<unique>(gbc_p0(gbc_c0)){gbc_V<override>(gbc_X:gbc_a0):gbc_a0 = gbc_X}
    gbc_c0 := class(gbc_c2){gbc_M(gbc_X:int):int = gbc_X, gbc_V<override>(gbc_X:gbc_a0):gbc_a0 = gbc_X}
    gbc_F0(gbc_X:gbc_c0):?[int]gbc_c3 = gbc_X.gbc_N

# Generated program 16:190
gbc_g190 := module:
    gbc_F1(gbc_X:gbc_q0(gbc_p1(gbc_c1))):gbc_q0(gbc_p1(gbc_c1)) = gbc_X
    gbc_w2 := union{gbc_A : gbc_c2, gbc_B : gbc_c1}
    gbc_M2(gbc_X:gbc_c2, gbc_Y:gbc_c1, gbc_C:logic):gbc_w2 = if (gbc_C?) then gbc_w2.gbc_A(gbc_X) else gbc_w2.gbc_B(gbc_Y)
    gbc_O3(gbc_X:gbc_p0(gbc_c1)):int = 1
    gbc_O3(gbc_X:int):int = 2
    gbc_B3(gbc_X:gbc_p0(gbc_c1), gbc_Y:int):int = gbc_O3(gbc_X) + gbc_O3(gbc_Y)
    gbc_a0 := gbc_c0
    gbc_w1 := union{gbc_A : gbc_q0(gbc_c3), gbc_B : gbc_p1(tuple(gbc_c3, gbc_c1))}
    gbc_M1(gbc_X:gbc_q0(gbc_c3), gbc_Y:gbc_p1(tuple(gbc_c3, gbc_c1)), gbc_C:logic):gbc_w1 = if (gbc_C?) then gbc_w1.gbc_A(gbc_X) else gbc_w1.gbc_B(gbc_Y)
    gbc_p1(t:type) := class<abstract>(gbc_c0){gbc_V(gbc_X:gbc_q0(gbc_a1)):gbc_q0(gbc_a1) = gbc_X, gbc_M:gbc_c1, gbc_W:gbc_p1(t)}
    gbc_c2 := class<castable>{gbc_W:tuple(gbc_c2, gbc_c1), gbc_V:gbc_a1}
    gbc_c1 := class<abstract>(gbc_c0){gbc_M(gbc_X:gbc_c0):gbc_c0 = gbc_X, gbc_W(gbc_X:gbc_i0):gbc_i0 = gbc_X, gbc_N<override>(gbc_X:int):int = gbc_X}
    gbc_B4(gbc_X:gbc_c0):gbc_c0 = { var gbc_Y:gbc_c0 = gbc_X; set gbc_Y = gbc_X; gbc_Y }
    gbc_F0(gbc_X:u where u:subtype(gbc_a1)):u = gbc_X
    gbc_B0(gbc_X:tuple(gbc_p0(gbc_c0), ?int)):?tuple(gbc_p0(gbc_c0), ?int) = option{gbc_X}
    gbc_q1(t:type) := interface{gbc_M(gbc_X:gbc_i0):gbc_i0, gbc_W:t, gbc_V:gbc_p1(gbc_q0(gbc_c2))}
    gbc_i0 := interface{gbc_N:gbc_c3, gbc_W:int = 0}
    gbc_a1 := int
    gbc_c0 := class{gbc_N(gbc_X:int):int = gbc_X}
    gbc_p0(t:type) := class(gbc_c0){gbc_M:gbc_p0(t), gbc_V(gbc_X:gbc_c2):gbc_c2 = gbc_X}
    gbc_q0(t:type) := interface(gbc_i0){gbc_M(gbc_X:gbc_a0):gbc_a0}
    gbc_F2(gbc_X:gbc_c0):gbc_c0 = gbc_X
    gbc_c3 := class<final>(gbc_c0){gbc_N<override>(gbc_X:int):int = gbc_X, gbc_M:type{_(:int):gbc_c3}, gbc_W:[]gbc_a1 = array{}}

# Generated program 16:191
gbc_g191 := module:
    gbc_s0 := struct{gbc_X:int}
    gbc_i0 := interface{gbc_M(gbc_X:gbc_c2):gbc_c2}
    gbc_i2 := interface{gbc_N(gbc_X:gbc_c1):gbc_c1, gbc_V:gbc_a1}
    gbc_F0(gbc_X:gbc_p0(?gbc_c0), gbc_Y:gbc_i2):gbc_i2 = gbc_X.gbc_W(gbc_Y)
    gbc_c2 := class<final>(gbc_p0(?gbc_i1)){gbc_N(gbc_X:gbc_c0):gbc_c0 = gbc_X, gbc_W<override>(gbc_X:gbc_i2):gbc_i2 = gbc_X}
    gbc_p0(t:type) := class{gbc_W(gbc_X:gbc_i2):gbc_i2 = gbc_X, gbc_V:gbc_p0(t), gbc_M(gbc_X:gbc_s0):gbc_s0 = gbc_X}
    gbc_B0(gbc_X:?gbc_a0, gbc_D:gbc_a0):gbc_a0 = if (gbc_Y := gbc_X?) then gbc_Y else gbc_D
    gbc_i1 := interface{}
    gbc_F1(gbc_X:gbc_i2, gbc_Y:gbc_c1):gbc_c1 = gbc_X.gbc_N(gbc_Y)
    gbc_B4(gbc_X:[int]gbc_i0):[]gbc_i0 = for (gbc_K -> gbc_V : gbc_X) { gbc_V }
    gbc_B1(gbc_X:[]gbc_i1, gbc_N:int):[]gbc_i1 = for (gbc_I -> gbc_Y : gbc_X, gbc_I > gbc_N) { gbc_Y }
    gbc_a1 := ?gbc_i0
    gbc_c3 := class{}
    gbc_c1 := class<final>(gbc_c3, gbc_i2){gbc_N<override>(gbc_X:gbc_c1):gbc_c1 = gbc_X}
    gbc_c0 := class<final>{}
    gbc_u3 := union{gbc_A : []int, gbc_B : []int, gbc_N : void}
    gbc_B3(gbc_X:gbc_u3):int =
        case (gbc_X):
            gbc_u3.gbc_A(gbc_Y : []int) => 1
            gbc_u3.gbc_B(gbc_Z : []int) => 2
            gbc_u3.gbc_N() => 0
    gbc_M3(gbc_X:[]int):gbc_u3 = gbc_u3.gbc_A(gbc_X)
    gbc_a0 := gbc_i0
    gbc_F2(gbc_X:gbc_c3, gbc_Y:tuple(gbc_c1, []gbc_c2)):any = gbc_Y
    gbc_D3:?[int]int = false
    gbc_B2(gbc_X:[]tuple(tuple(gbc_c3, gbc_c3), int), gbc_N:int):[]tuple(tuple(gbc_c3, gbc_c3), int) = for (gbc_I -> gbc_Y : gbc_X, gbc_I > gbc_N) { gbc_Y }

# Generated program 16:193
gbc_g193 := module:
    gbc_a0 := int
    gbc_c2 := class<unique>{}
    gbc_i0 := interface{gbc_M:gbc_i0, gbc_V:gbc_c2}
    gbc_c1 := class{}
    gbc_v1(t:type) := union{gbc_Some : t, gbc_None : void}
    gbc_B1(gbc_X:gbc_v1(int)):?int =
        case (gbc_X):
            gbc_v1(int).gbc_Some(gbc_Y : int) => option{gbc_Y}
            gbc_v1(int).gbc_None() => false
    gbc_M1(gbc_X:int):gbc_v1(int) = gbc_v1(int).gbc_Some(gbc_X)
    gbc_F3(gbc_X:u where u:subtype(?gbc_c2)):u = gbc_X
    gbc_q0(t:type) := interface{gbc_M:[int]gbc_c1, gbc_W(gbc_X:int):int}
    gbc_p0(t:type) := class(gbc_i1){gbc_V<override>(gbc_X:gbc_c2):gbc_c2 = gbc_X}
    gbc_B0(gbc_X:[int]tuple(gbc_i1, gbc_i0)):[]tuple(gbc_i1, gbc_i0) = for (gbc_K -> gbc_V : gbc_X) { gbc_V }
    gbc_F1(gbc_X:gbc_c0):gbc_c0 = gbc_X.gbc_M
    gbc_F2(gbc_X:gbc_i1):gbc_i1 = gbc_X
    gbc_i1 := interface{gbc_V(gbc_X:gbc_c2):gbc_c2}
    gbc_D0:?tuple(gbc_i1, []gbc_c0) = false
    gbc_c0 := class<unique>(gbc_c2){gbc_V:int = 0, gbc_N:gbc_q0(gbc_c0), gbc_M:gbc_c0}

# Generated program 16:194
gbc_g194 := module:
    gbc_D1:?gbc_q0(gbc_p1(gbc_i1)) = false
    gbc_F0(gbc_X:[]tuple(gbc_i1, gbc_p0(gbc_s0)), gbc_Y:[]tuple(gbc_i1, gbc_p0(gbc_s0))):[]any = if (gbc_Y.Length > 0) then gbc_X else gbc_Y
    gbc_F2(gbc_X:gbc_p1(gbc_c0), gbc_Y:gbc_i0):gbc_i0 = gbc_Y
    gbc_p0(t:type) := class(gbc_c0){gbc_V(gbc_X:?gbc_c0):?gbc_c0 = gbc_X}
    gbc_q0(t:type) := interface{}
    gbc_B3(gbc_X:?gbc_q0(gbc_c0), gbc_D:gbc_q0(gbc_c0)):gbc_q0(gbc_c0) = if (gbc_Y := gbc_X?) then gbc_Y else gbc_D
    gbc_c0 := class{gbc_W(gbc_X:gbc_q0(gbc_i1)):gbc_q0(gbc_i1) = gbc_X}
    gbc_O2(gbc_X:gbc_q0(gbc_c0)):int = 1
    gbc_O2(gbc_X:int):int = 2
    gbc_B2(gbc_X:gbc_q0(gbc_c0), gbc_Y:int):int = gbc_O2(gbc_X) + gbc_O2(gbc_Y)
    gbc_i1 := interface{gbc_V(gbc_X:gbc_i1):gbc_i1, gbc_M:gbc_s0}
    gbc_p1(t:type) := class<abstract>(gbc_q0(gbc_p1(t))){gbc_V:gbc_c0}
    gbc_w0 := union{gbc_A : gbc_p1(gbc_p0(gbc_c0)), gbc_B : gbc_i0}
    gbc_M0(gbc_X:gbc_p1(gbc_p0(gbc_c0)), gbc_Y:gbc_i0, gbc_C:logic):gbc_w0 = if (gbc_C?) then gbc_w0.gbc_A(gbc_X) else gbc_w0.gbc_B(gbc_Y)
    gbc_s0 := struct{gbc_X:[]int}
    gbc_i0 := interface{}
    gbc_B1(gbc_X:int):int = { gbc_Y:int = gbc_X; gbc_Y }

# Generated program 16:196
gbc_g196 := module:
    gbc_p0(t:type) := class<unique>{gbc_W:int = 0, gbc_M:gbc_c0, gbc_N(gbc_X:gbc_c1):gbc_c1 = gbc_X}
    gbc_c3 := class<castable>(gbc_c1){}
    gbc_F0(gbc_X:gbc_c3):gbc_c3 = gbc_X.gbc_V
    gbc_c2 := class{gbc_V:tuple(gbc_p0(gbc_c0), []gbc_c1), gbc_N(gbc_X:gbc_c0):gbc_c0 = gbc_X, gbc_M(gbc_X:tuple(gbc_s0, gbc_c2)):tuple(gbc_s0, gbc_c2) = gbc_X}
    gbc_c1 := class<abstract>{gbc_W(gbc_X:int):int = gbc_X, gbc_V:gbc_c3}
    gbc_c0 := class{gbc_V:[]gbc_p0(gbc_c1) = array{}, gbc_N:?gbc_c2 = false, gbc_M:gbc_c2}
    gbc_B1(gbc_X:tuple(gbc_p0(gbc_c1), type{_(:[]int):gbc_c3})):gbc_p0(gbc_c1) = gbc_X(0)
    gbc_B0(gbc_X:gbc_c1):gbc_c3 = { gbc_L := gbc_X.gbc_V; gbc_L }
    gbc_s0 := struct{gbc_X:gbc_c0}
    gbc_F1(gbc_X:gbc_c3, gbc_Y:tuple(?gbc_c3, tuple(gbc_s0, gbc_c0))):tuple(?gbc_c3, tuple(gbc_s0, gbc_c0)) = gbc_Y
    gbc_B2(gbc_X:[][]int, gbc_N:int):[][]int = for (gbc_I -> gbc_Y : gbc_X, gbc_I > gbc_N) { gbc_Y }

# Generated program 16:202
gbc_g202 := module:
    gbc_F0(gbc_X:gbc_c0):gbc_p1(int) = gbc_X.gbc_N
    gbc_i2 := interface{gbc_M(gbc_X:gbc_p0(int)):gbc_p0(int)}
    gbc_v2(t:type) := union{gbc_Some : t, gbc_None : void}
    gbc_B2(gbc_X:gbc_v2(?int)):??int =
        case (gbc_X):
            gbc_v2(?int).gbc_Some(gbc_Y : ?int) => option{gbc_Y}
            gbc_v2(?int).gbc_None() => false
    gbc_M2(gbc_X:?int):gbc_v2(?int) = gbc_v2(?int).gbc_Some(gbc_X)
    gbc_c0 := class(gbc_i0){gbc_V:?gbc_c1 = false, gbc_N:gbc_p1(int)}
    gbc_F1(gbc_X:[]gbc_p1(int), gbc_Y:[]gbc_p1(int)):[]gbc_p1(int) = if (gbc_Y.Length > 0) then gbc_X else gbc_Y
    gbc_O1(gbc_X:gbc_p0(gbc_c0)):int = 1
    gbc_O1(gbc_X:int):int = 2
    gbc_B1(gbc_X:gbc_p0(gbc_c0), gbc_Y:int):int = gbc_O1(gbc_X) + gbc_O1(gbc_Y)
    gbc_s0 := struct{gbc_X:gbc_c1}
    gbc_i0 := interface{}
    gbc_B0(gbc_X:tuple(int, gbc_p0(gbc_c1))):int = gbc_X(0)
    gbc_p1(t:type) := class<unique>{gbc_W:[int][int]gbc_s0 = map{}, gbc_M:gbc_s0, gbc_N:gbc_p1(t)}
    gbc_p0(t:type) := class<abstract>(gbc_i0){gbc_M:t}
    gbc_i1 := interface(gbc_i0, gbc_i2){gbc_N(gbc_X:gbc_c0):gbc_c0, gbc_W:[]gbc_c1}
    gbc_F3(gbc_X:int, gbc_Y:gbc_c1):gbc_c0 = gbc_Y
    gbc_F2(gbc_X:u where u:subtype([]gbc_s0)):u = gbc_X
    gbc_c1 := class(gbc_c0){gbc_V<override>:?gbc_c1 = false, gbc_W(gbc_X:gbc_c0):gbc_c0 = gbc_X}

# Generated program 16:203
gbc_g203 := module:
    gbc_F0(gbc_X:?gbc_c3):?gbc_c3 = gbc_X
    gbc_v1(t:type) := union{gbc_Some : t, gbc_None : void}
    gbc_B1(gbc_X:gbc_v1(int)):?int =
        case (gbc_X):
            gbc_v1(int).gbc_Some(gbc_Y : int) => option{gbc_Y}
            gbc_v1(int).gbc_None() => false
    gbc_M1(gbc_X:int):gbc_v1(int) = gbc_v1(int).gbc_Some(gbc_X)
    gbc_c0 := class(gbc_c2){gbc_W(gbc_X:gbc_q0(gbc_c1)):gbc_q0(gbc_c1) = gbc_X, gbc_V:gbc_i1, gbc_N<override>(gbc_X:gbc_i2):gbc_i2 = gbc_X}
    gbc_u2 := union{gbc_A : logic, gbc_B : []int, gbc_N : void}
    gbc_B2(gbc_X:gbc_u2):int =
        case (gbc_X):
            gbc_u2.gbc_A(gbc_Y : logic) => 1
            gbc_u2.gbc_B(gbc_Z : []int) => 2
            gbc_u2.gbc_N() => 0
    gbc_M2(gbc_X:logic):gbc_u2 = gbc_u2.gbc_A(gbc_X)
    gbc_D2:?gbc_c2 = false
    gbc_B3(gbc_X:[]?tuple(gbc_s0, gbc_i2)):[]tuple(gbc_s0, gbc_i2) = for (gbc_Y : gbc_X, gbc_Z := gbc_Y?) { gbc_Z }
    gbc_c3 := class(gbc_c0){gbc_V<override>:gbc_i1, gbc_N<override>(gbc_X:gbc_i2):gbc_i2 = gbc_X, gbc_W<override>(gbc_X:gbc_q0(gbc_c1)):gbc_q0(gbc_c1) = gbc_X}
    gbc_c2 := class(gbc_i0){gbc_N<override>(gbc_X:gbc_i2):gbc_i2 = gbc_X}
    gbc_s0 := struct{gbc_X:?int}
    gbc_F1(gbc_X:gbc_i0):gbc_i0 = gbc_X
    gbc_i1 := interface{}
    gbc_q0(t:type) := interface{gbc_N(gbc_X:gbc_i2):gbc_i2}
    gbc_c1 := class<final>(gbc_i2){gbc_W:[int]gbc_i0 = map{}}
    gbc_i2 := interface{gbc_M:gbc_c2}
    gbc_B0(gbc_X:tuple(gbc_s0, int)):gbc_s0 = gbc_X(0)
    gbc_i0 := interface{gbc_N(gbc_X:gbc_i2):gbc_i2, gbc_M:int = 0}

# Generated program 16:204
gbc_g204 := module:
    gbc_p0(t:type) := class{gbc_V:t, gbc_M(gbc_X:int):int = gbc_X, gbc_W:gbc_c0}
    gbc_B4(gbc_X:[]int):[]int = for (gbc_Y : gbc_X) { gbc_Y }
    gbc_p1(t:type) := class<abstract>{gbc_V:gbc_i0, gbc_N:t}
    gbc_a1 := gbc_p1(gbc_i1)
    gbc_B2(gbc_X:[int]gbc_c0):[]gbc_c0 = for (gbc_K -> gbc_V : gbc_X) { gbc_V }
    gbc_B1(gbc_X:[]gbc_i2):[]gbc_c0 = for (gbc_Y : gbc_X) { gbc_Y.gbc_M }
    gbc_i0 := interface(gbc_i1){}
    gbc_s0 := struct{gbc_X:gbc_c0}
    gbc_c0 := class<unique>(gbc_p0(?gbc_c0)){gbc_V<override>:?gbc_c0 = false, gbc_M<override>(gbc_X:int):int = gbc_X}
    gbc_B3(gbc_X:[int]gbc_a1):[]gbc_a1 = for (gbc_K -> gbc_V : gbc_X) { gbc_V }
    gbc_a0 := gbc_i0
    gbc_i2 := interface(gbc_i1){gbc_M:gbc_c0}
    gbc_F0(gbc_X:int):int = gbc_X
    gbc_i1 := interface{gbc_W(gbc_X:gbc_p0(gbc_c0)):gbc_p0(gbc_c0), gbc_V:gbc_i0}
    gbc_O0(gbc_X:gbc_p0(logic)):int = 1
    gbc_O0(gbc_X:int):int = 2
    gbc_B0(gbc_X:gbc_p0(logic), gbc_Y:int):int = gbc_O0(gbc_X) + gbc_O0(gbc_Y)

# Generated program 16:205
gbc_g205 := module:
    gbc_c0 := class<castable>(gbc_c1, gbc_i0){gbc_M<override>(gbc_X:gbc_c2):gbc_c2 = gbc_X, gbc_W<override>:gbc_c2, gbc_N(gbc_X:int):int = gbc_X}
    gbc_i2 := interface{gbc_N:?gbc_i1}
    gbc_B2(gbc_X:gbc_c1, gbc_Y:gbc_i0):[]gbc_i0 = array{gbc_X, gbc_Y}
    gbc_B1(gbc_X:tuple(gbc_c2, gbc_p0(gbc_a1))):tuple(gbc_c2, gbc_p0(gbc_a1)) = { var gbc_Y:tuple(gbc_c2, gbc_p0(gbc_a1)) = gbc_X; set gbc_Y = gbc_X; gbc_Y }
    gbc_F0(gbc_X:[]gbc_q0([int]gbc_c0), gbc_Y:[]gbc_q0([int]gbc_c0)):[]gbc_q0([int]gbc_c0) = if (gbc_Y.Length > 0) then gbc_X else gbc_Y
    gbc_i1 := interface(gbc_i2, gbc_q0(gbc_p0(gbc_a0))){gbc_W:gbc_c2, gbc_V(gbc_X:gbc_c2):gbc_c2}
    gbc_q0(t:type) := interface{}
    gbc_a0 := gbc_i0
    gbc_c2 := class(gbc_i0){gbc_M:[int]gbc_a1 = map{}, gbc_W(gbc_X:int):int = gbc_X, gbc_V:gbc_i0}
    gbc_p0(t:type) := class<abstract>(gbc_c0, gbc_i0){gbc_M<override>(gbc_X:gbc_c2):gbc_c2 = gbc_X, gbc_V<override>(gbc_X:[]gbc_i1):[]gbc_i1 = gbc_X}
    gbc_v0(t:type) := union{gbc_Some : t, gbc_None : void}
    gbc_B0(gbc_X:gbc_v0(?int)):??int =
        case (gbc_X):
            gbc_v0(?int).gbc_Some(gbc_Y : ?int) => option{gbc_Y}
            gbc_v0(?int).gbc_None() => false
    gbc_M0(gbc_X:?int):gbc_v0(?int) = gbc_v0(?int).gbc_Some(gbc_X)
    gbc_B3(gbc_X:tuple([]gbc_a0, ?gbc_i2), gbc_Y:gbc_c2):tuple(tuple([]gbc_a0, ?gbc_i2), gbc_c2) = (gbc_X, gbc_Y)
    gbc_c1 := class<castable>(gbc_i0){gbc_V(gbc_X:[]gbc_i1):[]gbc_i1 = gbc_X, gbc_W:gbc_c2, gbc_M(gbc_X:gbc_c2):gbc_c2 = gbc_X}
    gbc_B4(gbc_X:int):int = { gbc_Y:int = gbc_X; gbc_Y }
    gbc_i0 := interface{}
    gbc_a1 := gbc_c2

# Generated program 16:207
gbc_g207 := module:
    gbc_i1 := interface(gbc_i0){}
    gbc_c2 := class{}
    gbc_O1(gbc_X:gbc_p0(gbc_c1)):int = 1
    gbc_O1(gbc_X:int):int = 2
    gbc_B1(gbc_X:gbc_p0(gbc_c1), gbc_Y:int):int = gbc_O1(gbc_X) + gbc_O1(gbc_Y)
    gbc_c0 := class<final>{gbc_V:gbc_c0, gbc_W:gbc_i1}
    gbc_v2(t:type) := union{gbc_Some : t, gbc_None : void}
    gbc_M2(gbc_X:gbc_a0):gbc_v2(gbc_a0) = gbc_v2(gbc_a0).gbc_Some(gbc_X)
    gbc_p0(t:type) := class(gbc_c2){}
    gbc_s0 := struct{gbc_X:gbc_c2}
    gbc_a1 := gbc_s0
    gbc_B0(gbc_X:[][int]gbc_c0):[][int]gbc_c0 = for (gbc_Y : gbc_X) { gbc_Y }
    gbc_a0 := ?int
    gbc_D1:?type{_(:gbc_p0(gbc_s0)):gbc_c0} = false
    gbc_c1 := class<unique>(gbc_c2, gbc_i0){gbc_N:[]?gbc_c1 = array{}}
    gbc_F0(gbc_X:int, gbc_Y:gbc_c0):any = gbc_Y
    gbc_i0 := interface{}
    gbc_B3(gbc_X:[int]gbc_a0):[]gbc_a0 = for (gbc_K -> gbc_V : gbc_X) { gbc_V }

# Generated program 16:208
gbc_g208 := module:
    gbc_v2(t:type) := union{gbc_Some : t, gbc_None : void}
    gbc_M2(gbc_X:int):gbc_v2(int) = gbc_v2(int).gbc_Some(gbc_X)
    gbc_p0(t:type) := class(gbc_i1){gbc_N<override>:?[int]gbc_i0 = false, gbc_M<override>(gbc_X:gbc_i1):gbc_i1 = gbc_X, gbc_V<override>(gbc_X:tuple(int, gbc_s0)):tuple(int, gbc_s0) = gbc_X}
    gbc_v1(t:type) := union{gbc_Some : t, gbc_None : void}
    gbc_B1(gbc_X:gbc_v1(int)):?int =
        case (gbc_X):
            gbc_v1(int).gbc_Some(gbc_Y : int) => option{gbc_Y}
            gbc_v1(int).gbc_None() => false
    gbc_M1(gbc_X:int):gbc_v1(int) = gbc_v1(int).gbc_Some(gbc_X)
    gbc_a0 := tuple(tuple(gbc_c0, gbc_i1), tuple(int, gbc_i0))
    gbc_s0 := struct{gbc_X:int}
    gbc_D0:?int = false
    gbc_i1 := interface{gbc_M(gbc_X:gbc_i1):gbc_i1, gbc_N:?[int]gbc_i0 = false, gbc_V(gbc_X:tuple(int, gbc_s0)):tuple(int, gbc_s0)}
    gbc_p1(t:type) := class<abstract>(gbc_i0){}
    gbc_c0 := class(gbc_i1){gbc_M<override>(gbc_X:gbc_i1):gbc_i1 = gbc_X, gbc_V<override>(gbc_X:tuple(int, gbc_s0)):tuple(int, gbc_s0) = gbc_X}
    gbc_i0 := interface{gbc_N:gbc_i0, gbc_W:gbc_p0(gbc_s0)}
    gbc_O3(gbc_X:gbc_p0(gbc_c0)):int = 1
    gbc_O3(gbc_X:int):int = 2
    gbc_B3(gbc_X:gbc_p0(gbc_c0), gbc_Y:int):int = gbc_O3(gbc_X) + gbc_O3(gbc_Y)
    gbc_B0(gbc_X:gbc_p0(gbc_i1), gbc_Y:gbc_i1):gbc_i1 = { gbc_L := gbc_X; gbc_L.gbc_M(gbc_Y) }

# Generated program 16:212
gbc_g212 := module:
    gbc_D0:?gbc_c0 = false
    gbc_w1 := union{gbc_A : []tuple(gbc_c0, int), gbc_B : [int]?gbc_c0}
    gbc_M1(gbc_X:[]tuple(gbc_c0, int), gbc_Y:[int]?gbc_c0, gbc_C:logic):gbc_w1 = if (gbc_C?) then gbc_w1.gbc_A(gbc_X) else gbc_w1.gbc_B(gbc_Y)
    gbc_a0 := tuple(int, [int]gbc_c1)
    gbc_c0 := class(gbc_c2){gbc_W<override>(gbc_X:gbc_s0):gbc_s0 = gbc_X, gbc_M<override>(gbc_X:gbc_c0):gbc_c0 = gbc_X}
    gbc_F1(gbc_X:u where u:subtype([int]gbc_c3)):[int]gbc_c3 = gbc_X
    gbc_c3 := class<unique>{gbc_V:gbc_c0, gbc_M(gbc_X:int):int = gbc_X, gbc_N(gbc_X:gbc_c3):gbc_c3 = gbc_X}
    gbc_c1 := class<unique>(gbc_c0){gbc_W<override>(gbc_X:gbc_s0):gbc_s0 = gbc_X, gbc_V:int = 0, gbc_M<override>(gbc_X:gbc_c0):gbc_c0 = gbc_X}
    gbc_s0 := struct{gbc_X:int}
    gbc_c2 := class<abstract>{gbc_W(gbc_X:gbc_s0):gbc_s0 = gbc_X, gbc_M(gbc_X:gbc_c0):gbc_c0, gbc_N(gbc_X:gbc_c0):gbc_c0 = gbc_X}
    gbc_B0(gbc_X:[]tuple(gbc_c3, gbc_c2), gbc_N:int):[]tuple(gbc_c3, gbc_c2) = for (gbc_I -> gbc_Y : gbc_X, gbc_I > gbc_N) { gbc_Y }

# Generated program 16:213
gbc_g213 := module:
    gbc_c1 := class{}
    gbc_p0(t:type) := class(gbc_i0, gbc_i1){gbc_N(gbc_X:gbc_c1):gbc_c1 = gbc_X, gbc_V<override>(gbc_X:?gbc_c0):?gbc_c0 = gbc_X}
    gbc_i1 := interface{gbc_W:tuple(gbc_c0, []gbc_c1), gbc_M:?gbc_c0 = false, gbc_V(gbc_X:?gbc_c0):?gbc_c0}
    gbc_F0(gbc_X:int):any = gbc_X
    gbc_c0 := class<final>(gbc_i0){gbc_V:tuple(int, gbc_a0), gbc_N:gbc_c0, gbc_M:gbc_a0}
    gbc_B4(gbc_X:gbc_i1):?gbc_i1 = option{gbc_X}
    gbc_p1(t:type) := class(gbc_i1){gbc_V<override>(gbc_X:?gbc_c0):?gbc_c0 = gbc_X}
    gbc_B0(gbc_X:gbc_p1(int)):gbc_p1(int) = { var gbc_Y:gbc_p1(int) = gbc_X; set gbc_Y = gbc_X; gbc_Y }
    gbc_a0 := gbc_c1
    gbc_i0 := interface{}
    gbc_B1(gbc_X:[int]gbc_p0(int)):[]gbc_p0(int) = for (gbc_K -> gbc_V : gbc_X) { gbc_V }
    gbc_v3(t:type) := union{gbc_Some : t, gbc_None : void}
    gbc_M3(gbc_X:gbc_c1):gbc_v3(gbc_c1) = gbc_v3(gbc_c1).gbc_Some(gbc_X)
    gbc_B2(gbc_X:tuple(gbc_i0, int)):tuple(gbc_i0, int) = { var gbc_Y:tuple(gbc_i0, int) = gbc_X; set gbc_Y = gbc_X; gbc_Y }

# Generated program 16:214
gbc_g214 := module:
    gbc_v0(t:type) := union{gbc_Some : t, gbc_None : void}
    gbc_B0(gbc_X:gbc_v0([]int)):?[]int =
        case (gbc_X):
            gbc_v0([]int).gbc_Some(gbc_Y : []int) => option{gbc_Y}
            gbc_v0([]int).gbc_None() => false
    gbc_M0(gbc_X:[]int):gbc_v0([]int) = gbc_v0([]int).gbc_Some(gbc_X)
    gbc_c0 := class(gbc_q0(gbc_q0(gbc_c0))){gbc_M(gbc_X:int):int = gbc_X, gbc_V<override>(gbc_X:tuple(gbc_c0, gbc_c0)):tuple(gbc_c0, gbc_c0) = gbc_X}
    gbc_p0(t:type) := class<unique>(gbc_c1){gbc_W:gbc_c0}
    gbc_s0 := struct{gbc_X:int}
    gbc_c1 := class{gbc_V(gbc_X:int):int = gbc_X, gbc_N:gbc_s0}
    gbc_a1 := []gbc_p0(gbc_s0)
    gbc_B1(gbc_X:gbc_p0(tuple(gbc_c1, gbc_c1))):gbc_c0 = { gbc_L := gbc_X.gbc_W; gbc_L }
    gbc_a0 := gbc_q0(gbc_c1)
    gbc_i0 := interface(gbc_q0([]gbc_c0)){}
    gbc_q0(t:type) := interface{gbc_V(gbc_X:tuple(gbc_c0, gbc_c0)):tuple(gbc_c0, gbc_c0)}
    gbc_F0(gbc_X:u where u:subtype(gbc_a1)):u = gbc_X

# Generated program 16:215
gbc_g215 := module:
    gbc_i0 := interface{gbc_W(gbc_X:gbc_c0):gbc_c0, gbc_V(gbc_X:gbc_a0):gbc_a0}
    gbc_F0(gbc_X:u where u:subtype(int)):int = gbc_X
    gbc_c1 := class<unique>(gbc_c0){}
    gbc_v1(t:type) := union{gbc_Some : t, gbc_None : void}
    gbc_B1(gbc_X:gbc_v1(tuple(int, logic))):?tuple(int, logic) =
        case (gbc_X):
            gbc_v1(tuple(int, logic)).gbc_Some(gbc_Y : tuple(int, logic)) => option{gbc_Y}
            gbc_v1(tuple(int, logic)).gbc_None() => false
    gbc_M1(gbc_X:tuple(int, logic)):gbc_v1(tuple(int, logic)) = gbc_v1(tuple(int, logic)).gbc_Some(gbc_X)
    gbc_F1(gbc_X:type{_(:gbc_c1):?gbc_a0}):type{_(:gbc_c1):?gbc_a0} = gbc_X
    gbc_u2 := union{gbc_A : logic, gbc_B : ?int, gbc_N : void}
    gbc_B2(gbc_X:gbc_u2):int =
        case (gbc_X):
            gbc_u2.gbc_A(gbc_Y : logic) => 1
            gbc_u2.gbc_B(gbc_Z : ?int) => 2
            gbc_u2.gbc_N() => 0
    gbc_M2(gbc_X:logic):gbc_u2 = gbc_u2.gbc_A(gbc_X)
    gbc_B0(gbc_X:[]gbc_i1):[]gbc_i1 = { gbc_Y:[]gbc_i1 = gbc_X; gbc_Y }
    gbc_a0 := gbc_i1
    gbc_i1 := interface(gbc_i0){gbc_M:int = 0}
    gbc_F2(gbc_X:?gbc_i0, gbc_Y:gbc_i1):gbc_i1 = gbc_Y
    gbc_a1 := []gbc_c1
    gbc_c0 := class{}
