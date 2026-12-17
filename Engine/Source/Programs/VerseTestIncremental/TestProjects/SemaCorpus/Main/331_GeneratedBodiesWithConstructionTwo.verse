# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Programs of a random generator, valid on both sides: declarations that name each other, with functions whose bodies construct the classes, index arrays and maps, unwrap options with a default, filter by equality, call extension methods and methods of the elements, and join two values.

# Generated program 17:73
gbe_g73 := module:
    gbe_B3(gbe_X:?gbe_c1, gbe_D:gbe_c1):gbe_c1 = if (gbe_Y := gbe_X?) then gbe_Y else gbe_D
    gbe_F2(gbe_X:gbe_c1, gbe_Y:gbe_p0([]gbe_c0)):gbe_p0([]gbe_c0) = gbe_Y
    gbe_c0 := class(gbe_c2){}
    gbe_F3(gbe_X:gbe_c1, gbe_Y:gbe_c0):gbe_c0 = gbe_X.gbe_W(gbe_Y)
    gbe_B0(gbe_X:int, gbe_Y:gbe_p0(gbe_c2)):tuple(int, gbe_p0(gbe_c2)) = (gbe_X, gbe_Y)
    gbe_i0 := interface{gbe_M(gbe_X:[int]gbe_c2):[int]gbe_c2, gbe_V:gbe_c2}
    gbe_F1(gbe_X:[int]int):[int]int = gbe_X
    gbe_F0(gbe_X:[int]gbe_c2, gbe_Y:int):int = gbe_Y
    gbe_p0(t:type) := class<abstract>{gbe_N(gbe_X:t):t = gbe_X, gbe_W(gbe_X:gbe_c0):gbe_c0}
    gbe_B2(gbe_X:[]gbe_c2, gbe_D:gbe_c2):gbe_c2 = { if (gbe_V := gbe_X[0]) then gbe_V else gbe_D }
    gbe_c2 := class{gbe_N(gbe_X:gbe_c0):gbe_c0 = gbe_X}
    gbe_c1 := class{gbe_W(gbe_X:gbe_c0):gbe_c0 = gbe_X, gbe_M:gbe_c2, gbe_V(gbe_X:?int):?int = gbe_X}
    gbe_B1(gbe_X:[int]gbe_c0, gbe_K:int):?gbe_c0 = { if (gbe_V := gbe_X[gbe_K]) then option{gbe_V} else false }

# Generated program 17:74
gbe_g74 := module:
    gbe_a0 := int
    gbe_c0 := class<final>(gbe_p0(gbe_p0(int))){gbe_W:gbe_p0(gbe_c1), gbe_V(gbe_X:tuple(gbe_i0, gbe_i1)):tuple(gbe_i0, gbe_i1) = gbe_X}
    gbe_D2:?gbe_c1 = false
    gbe_p1(t:type) := class{}
    gbe_F0(gbe_X:u where u:subtype(gbe_c0)):u = gbe_X
    gbe_B0(gbe_X:[]gbe_c1, gbe_Y:gbe_c1):[]gbe_c1 = for (gbe_Z : gbe_X, gbe_Z = gbe_Y) { gbe_Z }
    gbe_i1 := interface{gbe_N:gbe_p1(gbe_p1(gbe_i0))}
    gbe_B1(gbe_X:?int, gbe_D:int):int = if (gbe_Y := gbe_X?) then gbe_Y else gbe_D
    gbe_p0(t:type) := class{gbe_M:t}
    gbe_c1 := class<unique>(gbe_p0(gbe_a0)){gbe_V(gbe_X:gbe_c1):gbe_c1 = gbe_X, gbe_M<override>:gbe_a0, gbe_N(gbe_X:gbe_c0):gbe_c0 = gbe_X}
    gbe_F1(gbe_X:gbe_c0):any = gbe_X
    gbe_B2(gbe_X:gbe_p0(gbe_p0(gbe_a0))):gbe_p0(gbe_p0(gbe_a0)) = { var gbe_Y:gbe_p0(gbe_p0(gbe_a0)) = gbe_X; set gbe_Y = gbe_X; gbe_Y }
    gbe_B3(gbe_X:gbe_c1, gbe_Y:gbe_c1):gbe_c1 = { gbe_L := gbe_X; gbe_L.gbe_V(gbe_Y) }
    gbe_i0 := interface(gbe_i1){}

# Generated program 17:75
gbe_g75 := module:
    gbe_c0 := class{gbe_M:gbe_q0(gbe_s0), gbe_W:?int = false, gbe_N(gbe_X:gbe_c0):gbe_c0 = gbe_X}
    gbe_F1(gbe_X:[]int, gbe_Y:[]int):[]int = if (gbe_Y.Length > 0) then gbe_X else gbe_Y
    gbe_q0(t:type) := interface{gbe_V:t, gbe_N(gbe_X:[]t):[]t}
    gbe_B1(gbe_X:[]?gbe_q0(gbe_c0), gbe_Y:?gbe_q0(gbe_c0)):[]?gbe_q0(gbe_c0) = gbe_X + array{gbe_Y}
    gbe_s0 := struct{gbe_X:?int}
    gbe_B0(gbe_X:?gbe_q0(gbe_c0), gbe_D:gbe_q0(gbe_c0)):gbe_q0(gbe_c0) = gbe_X? or gbe_D
    gbe_F0(gbe_X:int):int = gbe_X

# Generated program 17:77
gbe_g77 := module:
    gbe_B1(gbe_X:gbe_i0, gbe_Y:[int][int]gbe_i0):tuple(gbe_i0, [int][int]gbe_i0) = (gbe_X, gbe_Y)
    gbe_D0:?gbe_p0(gbe_c0) = false
    gbe_p0(t:type) := class(gbe_q0(type{_(:gbe_c1):gbe_c1})){gbe_N<override>(gbe_X:gbe_c3):gbe_c3 = gbe_X, gbe_V<override>:[int]gbe_a0 = map{}, gbe_W(gbe_X:gbe_c1):gbe_c1 = gbe_X}
    gbe_i0 := interface{gbe_N(gbe_X:gbe_c3):gbe_c3, gbe_V:[int]gbe_a0}
    gbe_p1(t:type) := class(gbe_q0(gbe_p1(t))){gbe_N<override>(gbe_X:gbe_c3):gbe_c3 = gbe_X, gbe_M(gbe_X:gbe_c2):gbe_c2 = gbe_X, gbe_W(gbe_X:gbe_p0(t)):gbe_p0(t) = gbe_X}
    gbe_s0 := struct{gbe_X:int}
    gbe_F1(gbe_X:gbe_q0(gbe_c3)):[int]gbe_a0 = gbe_X.gbe_V
    gbe_B0():gbe_c3 = gbe_c3{}
    gbe_q0(t:type) := interface(gbe_i0){}
    gbe_c0 := class(gbe_c2){gbe_M<override>:gbe_c3, gbe_W(gbe_X:?gbe_c2):?gbe_c2 = gbe_X, gbe_V<override>:[int]gbe_a0 = map{}}
    gbe_c1 := class<abstract>(gbe_i0){}
    gbe_c2 := class<abstract>(gbe_i0){gbe_M:gbe_c3, gbe_V<override>:[int]gbe_a0 = map{}, gbe_N<override>(gbe_X:gbe_c3):gbe_c3 = gbe_X}
    gbe_c3 := class(gbe_i0){gbe_V<override>:[int]gbe_a0 = map{}, gbe_N<override>(gbe_X:gbe_c3):gbe_c3 = gbe_X}
    gbe_a0 := gbe_i0

# Generated program 17:78
gbe_g78 := module:
    gbe_B3(gbe_X:gbe_a1):gbe_a1 = { gbe_Y:gbe_a1 = gbe_X; gbe_Y }
    gbe_B0(gbe_X:[]gbe_c1, gbe_Y:gbe_c1):[]gbe_c1 = for (gbe_Z : gbe_X, gbe_Z = gbe_Y) { gbe_Z }
    gbe_B2(gbe_X:[]logic, gbe_Y:logic):[]logic = for (gbe_Z : gbe_X, gbe_Z = gbe_Y) { gbe_Z }
    gbe_D1:?gbe_c0 = false
    gbe_c2 := class(gbe_c0){gbe_M<override>(gbe_X:int):int = gbe_X, gbe_W(gbe_X:?gbe_c2):?gbe_c2 = gbe_X, gbe_N:[int]gbe_p1(gbe_a0) = map{}}
    gbe_B4(gbe_X:[]gbe_p1(gbe_a1), gbe_Y:int):[]int = for (gbe_Z : gbe_X) { gbe_Z.gbe_M(gbe_Y) }
    gbe_F0(gbe_X:gbe_s0, gbe_Y:int):int = gbe_Y
    gbe_c0 := class{gbe_M(gbe_X:int):int = gbe_X}
    gbe_a0 := gbe_c1
    gbe_a1 := ?[]gbe_c0
    gbe_F2(gbe_X:gbe_c0, gbe_Y:int):int = gbe_X.gbe_M(gbe_Y)
    gbe_s0 := struct{gbe_X:?int}
    gbe_B1():gbe_c2 = gbe_c2{}
    gbe_c1 := class<unique>(gbe_c0){gbe_N:?int = false, gbe_V(gbe_X:?gbe_s0):?gbe_s0 = gbe_X}
    gbe_p0(t:type) := class<unique>{gbe_N(gbe_X:?t):?t = gbe_X, gbe_M(gbe_X:tuple(t, gbe_c1)):tuple(t, gbe_c1) = gbe_X, gbe_V:[]gbe_a0 = array{}}
    gbe_F3(gbe_X:gbe_a1):gbe_a1 = gbe_X
    gbe_p1(t:type) := class<unique>(gbe_c0){gbe_M<override>(gbe_X:int):int = gbe_X, gbe_W:?t = false}

# Generated program 17:79
gbe_g79 := module:
    gbe_F1(gbe_X:[]tuple(int, tuple(gbe_a0, gbe_a1)), gbe_Y:[]tuple(int, tuple(gbe_a0, gbe_a1))):[]tuple(int, tuple(gbe_a0, gbe_a1)) = if (gbe_Y.Length > 0) then gbe_X else gbe_Y
    gbe_c1 := class(gbe_p1([]gbe_c3), gbe_i1, gbe_i0){gbe_W:int, gbe_V:gbe_a0, gbe_N<override>:[]gbe_p1([]gbe_c3) = array{}}
    gbe_i1 := interface{}
    gbe_O1(gbe_X:gbe_p0(int)):int = 1
    gbe_O1(gbe_X:gbe_p0(gbe_c1)):int = 2
    gbe_B1(gbe_X:gbe_p0(int)):int = gbe_O1(gbe_X)
    gbe_c3 := class<abstract>{}
    gbe_a0 := int
    gbe_D0:?gbe_p1(gbe_a1) = false
    gbe_a1 := int
    gbe_s0 := struct{gbe_X:gbe_c2}
    gbe_p1(t:type) := class<unique>(gbe_i0, gbe_i1){gbe_N:[]gbe_p1(t) = array{}}
    gbe_i0 := interface(gbe_i1){}
    gbe_v0(t:type) := union{gbe_Some : t, gbe_None : void}
    gbe_B0(gbe_X:gbe_v0([]int)):?[]int =
        case (gbe_X):
            gbe_v0([]int).gbe_Some(gbe_Y : []int) => option{gbe_Y}
            gbe_v0([]int).gbe_None() => false
    gbe_M0(gbe_X:[]int):gbe_v0([]int) = gbe_v0([]int).gbe_Some(gbe_X)
    gbe_c2 := class<castable>{}
    gbe_c0 := class<castable>{gbe_M(gbe_X:gbe_c1):gbe_c1 = gbe_X, gbe_V(gbe_X:gbe_c0):gbe_c0 = gbe_X}
    gbe_p0(t:type) := class(gbe_i0, gbe_i1){gbe_W:t, gbe_V:gbe_c3, gbe_M(gbe_X:gbe_c3):gbe_c3 = gbe_X}

# Generated program 17:80
gbe_g80 := module:
    gbe_i1 := interface(gbe_q1(gbe_c0)){}
    gbe_i0 := interface{gbe_W:gbe_c0, gbe_N:int}
    gbe_F0(gbe_X:u where u:subtype(tuple([int]gbe_i1, []gbe_c0))):tuple([int]gbe_i1, []gbe_c0) = gbe_X
    gbe_i2 := interface(gbe_q0(?gbe_i0)){}
    gbe_c0 := class<castable>(gbe_p0(gbe_a0)){gbe_M<override>:[int]gbe_a0 = map{}, gbe_V<override>:?gbe_i0 = false}
    gbe_q0(t:type) := interface(gbe_i0){gbe_V:t}
    gbe_a0 := gbe_i0
    gbe_q1(t:type) := interface(gbe_i0){}
    gbe_O1(gbe_X:gbe_p1(int)):int = 1
    gbe_O1(gbe_X:int):int = 2
    gbe_B1(gbe_X:gbe_p1(int), gbe_Y:int):int = gbe_O1(gbe_X) + gbe_O1(gbe_Y)
    gbe_p1(t:type) := class<unique>(gbe_q1(gbe_i2)){}
    gbe_p0(t:type) := class<unique>(gbe_i2){gbe_M:[int]t = map{}}
    gbe_O0(gbe_X:gbe_q0(gbe_c0)):int = 1
    gbe_O0(gbe_X:int):int = 2
    gbe_B0(gbe_X:gbe_q0(gbe_c0), gbe_Y:int):int = gbe_O0(gbe_X) + gbe_O0(gbe_Y)
    gbe_B2(gbe_X:[]gbe_q0(gbe_q1(gbe_a0))):[]gbe_q0(gbe_q1(gbe_a0)) = for (gbe_Y : gbe_X) { gbe_Y }

# Generated program 17:81
gbe_g81 := module:
    gbe_B2(gbe_X:[int]gbe_a0, gbe_K:int):?gbe_a0 = { if (gbe_V := gbe_X[gbe_K]) then option{gbe_V} else false }
    gbe_F2(gbe_X:gbe_a1, gbe_Y:tuple(gbe_q1(gbe_c1), gbe_c1)):any = gbe_Y
    gbe_q0(t:type) := interface{gbe_V:gbe_i0}
    gbe_a1 := gbe_q0(gbe_q1(gbe_i1))
    gbe_a0 := gbe_i0
    gbe_q1(t:type) := interface(gbe_i1){gbe_W:t}
    gbe_F1(gbe_X:[]gbe_q0(int), gbe_Y:[]gbe_q0(int)):[]any = if (gbe_Y.Length > 0) then gbe_X else gbe_Y
    gbe_v3(t:type) := union{gbe_Some : t, gbe_None : void}
    gbe_B3(gbe_X:gbe_v3(int)):?int =
        case (gbe_X):
            gbe_v3(int).gbe_Some(gbe_Y : int) => option{gbe_Y}
            gbe_v3(int).gbe_None() => false
    gbe_M3(gbe_X:int):gbe_v3(int) = gbe_v3(int).gbe_Some(gbe_X)
    gbe_i0 := interface(gbe_i1){gbe_W(gbe_X:gbe_c2):gbe_c2, gbe_M:gbe_c0}
    gbe_c1 := class(gbe_c0){gbe_V<override>(gbe_X:gbe_c1):gbe_c1 = gbe_X}
    gbe_c0 := class(gbe_c2){gbe_N<override>(gbe_X:gbe_c1):gbe_c1 = gbe_X, gbe_M<override>:gbe_a1, gbe_W:gbe_c1}
    gbe_c2 := class<castable>(gbe_i1){gbe_M:gbe_a1, gbe_N(gbe_X:gbe_c1):gbe_c1 = gbe_X, gbe_V<override>(gbe_X:gbe_c1):gbe_c1 = gbe_X}
    gbe_F3(gbe_X:u where u:subtype(gbe_q1(gbe_q0(gbe_c2)))):u = gbe_X
    gbe_O1(gbe_X:gbe_q0(gbe_c2)):int = 1
    gbe_O1(gbe_X:int):int = 2
    gbe_B1(gbe_X:gbe_q0(gbe_c2), gbe_Y:int):int = gbe_O1(gbe_X) + gbe_O1(gbe_Y)
    gbe_F0(gbe_X:gbe_c2):gbe_a1 = gbe_X.gbe_M
    gbe_i1 := interface{gbe_V(gbe_X:gbe_c1):gbe_c1}
    gbe_B0(gbe_X:[]gbe_c2, gbe_Y:gbe_c1):[]gbe_c1 = for (gbe_Z : gbe_X) { gbe_Z.gbe_N(gbe_Y) }

# Generated program 17:83
gbe_g83 := module:
    gbe_B0(gbe_X:gbe_c1):gbe_c1 = { gbe_Y:gbe_c1 = gbe_X; gbe_Y }
    gbe_c2 := class(gbe_i0){gbe_M:gbe_i1, gbe_N:gbe_c3, gbe_V:gbe_p0(gbe_p0(gbe_i2))}
    gbe_B3(gbe_X:[]logic, gbe_Y:logic):[]logic = for (gbe_Z : gbe_X, gbe_Z = gbe_Y) { gbe_Z }
    gbe_i1 := interface(gbe_i0, gbe_i2){gbe_W:gbe_c1, gbe_N(gbe_X:gbe_c0):gbe_c0}
    gbe_i0 := interface{}
    gbe_O4(gbe_X:gbe_p0(gbe_c0)):int = 1
    gbe_O4(gbe_X:int):int = 2
    gbe_B4(gbe_X:gbe_p0(gbe_c0), gbe_Y:int):int = gbe_O4(gbe_X) + gbe_O4(gbe_Y)
    gbe_F1(gbe_X:[]gbe_c3, gbe_Y:[]gbe_c3):[]gbe_c3 = if (gbe_Y.Length > 0) then gbe_X else gbe_Y
    gbe_F0(gbe_X:[]gbe_i0, gbe_Y:[]gbe_i0):[]any = if (gbe_Y.Length > 0) then gbe_X else gbe_Y
    gbe_i2 := interface{}
    gbe_p0(t:type) := class{}
    gbe_c1 := class<abstract>(gbe_i0){gbe_N:gbe_c2}
    gbe_a0 := gbe_i0
    gbe_B2():gbe_c0 = gbe_c0{}
    gbe_c0 := class(gbe_c3, gbe_i2){gbe_N(gbe_X:int):int = gbe_X, gbe_V(gbe_X:int):int = gbe_X, gbe_W<override>(gbe_X:gbe_c1):gbe_c1 = gbe_X}
    gbe_a1 := gbe_c2
    gbe_c3 := class<abstract>(gbe_p0(gbe_i2), gbe_i0){gbe_W(gbe_X:gbe_c1):gbe_c1 = gbe_X}
    gbe_B1(gbe_X:[]gbe_c0):[]gbe_c3 = for (gbe_Y : gbe_X) { gbe_Y }

# Generated program 17:85
gbe_g85 := module:
    gbe_s0 := struct{gbe_X:int}
    gbe_B0(gbe_X:gbe_a0):gbe_c0 = gbe_c0{gbe_N := gbe_X}
    gbe_B1(gbe_X:?tuple(gbe_p0(gbe_i1), int), gbe_D:tuple(gbe_p0(gbe_i1), int)):tuple(gbe_p0(gbe_i1), int) = gbe_X? or gbe_D
    gbe_F0(gbe_X:u where u:subtype(gbe_a0)):gbe_a0 = gbe_X
    gbe_i0 := interface{gbe_V:??gbe_c0, gbe_W:gbe_i0}
    gbe_p1(t:type) := class(gbe_i0){gbe_N:gbe_i0, gbe_M(gbe_X:gbe_i1):gbe_i1 = gbe_X, gbe_W<override>:gbe_i0}
    gbe_B3(gbe_X:int):int = { var gbe_Y:int = gbe_X; set gbe_Y = gbe_X; gbe_Y }
    gbe_B2(gbe_X:[]gbe_p0(gbe_c0), gbe_D:gbe_p0(gbe_c0)):gbe_p0(gbe_c0) = { if (gbe_V := gbe_X[0]) then gbe_V else gbe_D }
    gbe_i1 := interface(gbe_i0){gbe_N:tuple(gbe_c0, gbe_p1(gbe_c0))}
    gbe_p0(t:type) := class<abstract>(gbe_c0){gbe_M:int = 0, gbe_W:t, gbe_V(gbe_X:tuple(int, gbe_i0)):tuple(int, gbe_i0)}
    gbe_a0 := int
    gbe_c0 := class{gbe_N:gbe_a0}

# Generated program 17:87
gbe_g87 := module:
    gbe_O1(gbe_X:gbe_q1(int)):int = 1
    gbe_O1(gbe_X:int):int = 2
    gbe_B1(gbe_X:gbe_q1(int), gbe_Y:int):int = gbe_O1(gbe_X) + gbe_O1(gbe_Y)
    gbe_c2 := class<unique>{gbe_V:?gbe_q1(int) = false, gbe_N(gbe_X:gbe_s0):gbe_s0 = gbe_X, gbe_M:gbe_s0}
    gbe_q0(t:type) := interface{gbe_N:t, gbe_M(gbe_X:int):int}
    gbe_q1(t:type) := interface{}
    gbe_F2(gbe_X:gbe_c0, gbe_Y:gbe_c0):gbe_c0 = gbe_Y
    gbe_c0 := class{gbe_M(gbe_X:gbe_c2):gbe_c2 = gbe_X}
    gbe_F3(gbe_X:u where u:subtype(tuple([int]gbe_c2, gbe_c1))):u = gbe_X
    gbe_D0:?[int]gbe_c0 = false
    gbe_p0(t:type) := class<unique>(gbe_c2, gbe_q1(int)){gbe_M<override>:gbe_s0}
    gbe_F1(gbe_X:gbe_q1([]gbe_c2)):any = gbe_X
    gbe_B0(gbe_X:?gbe_q0(?int), gbe_D:gbe_q0(?int)):gbe_q0(?int) = if (gbe_Y := gbe_X?) then gbe_Y else gbe_D
    gbe_s0 := struct{gbe_X:gbe_c2}
    gbe_B2():gbe_c1 = gbe_c1{}
    gbe_c1 := class<castable>(gbe_c0, gbe_q1(tuple(gbe_c2, gbe_c0))){}

# Generated program 17:88
gbe_g88 := module:
    gbe_i0 := interface{gbe_M:gbe_c1, gbe_V(gbe_X:gbe_a0):gbe_a0}
    gbe_F2(gbe_X:gbe_c1):gbe_a0 = gbe_X.gbe_M
    gbe_F0(gbe_X:u where u:subtype(gbe_c0)):gbe_c0 = gbe_X
    gbe_c0 := class<abstract>(gbe_c1){gbe_M<override>:gbe_a0, gbe_N:[int]gbe_c1 = map{}, gbe_V(gbe_X:[]gbe_c0):[]gbe_c0 = gbe_X}
    gbe_c1 := class<abstract>{gbe_W:gbe_c0, gbe_M:gbe_a0}
    gbe_a0 := gbe_p1(gbe_p1(gbe_c0))
    gbe_p0(t:type) := class<unique>{gbe_V(gbe_X:[int]t):[int]t = gbe_X, gbe_W:t}
    gbe_a1 := gbe_c1
    gbe_p1(t:type) := class{gbe_W:gbe_p1(t), gbe_N:[][]t = array{}}
    gbe_F1(gbe_X:u where u:subtype(?gbe_c1)):any = gbe_X
    gbe_B1(gbe_X:[int]tuple([]gbe_c0, gbe_i0), gbe_K:int):?tuple([]gbe_c0, gbe_i0) = { if (gbe_V := gbe_X[gbe_K]) then option{gbe_V} else false }
    gbe_B0(gbe_X:[]?int):[]int = for (gbe_Y : gbe_X, gbe_Z := gbe_Y?) { gbe_Z }

# Generated program 17:89
gbe_g89 := module:
    gbe_c2 := class<unique>{gbe_N(gbe_X:gbe_c0):gbe_c0 = gbe_X, gbe_V:gbe_i0, gbe_M:tuple(int, gbe_c0)}
    gbe_i2 := interface{gbe_V:int = 0}
    gbe_c0 := class{gbe_W(gbe_X:gbe_i0):gbe_i0 = gbe_X, gbe_M(gbe_X:int):int = gbe_X}
    gbe_B0():gbe_c0 = gbe_c0{}
    gbe_F0(gbe_X:gbe_i2):int = gbe_X.gbe_V
    gbe_F2(gbe_X:gbe_c2):gbe_i0 = gbe_X.gbe_V
    gbe_B3():gbe_c1 = gbe_c1{}
    gbe_i0 := interface(gbe_i2){gbe_W:gbe_c2}
    gbe_B2(gbe_X:?int, gbe_D:int):int = gbe_X? or gbe_D
    gbe_B1(gbe_X:?gbe_i0, gbe_D:gbe_i0):gbe_i0 = if (gbe_Y := gbe_X?) then gbe_Y else gbe_D
    gbe_D3:?[][]int = false
    gbe_D1:?gbe_c1 = false
    gbe_c1 := class<final>{}
    gbe_i1 := interface(gbe_i2){gbe_W:gbe_i2, gbe_N(gbe_X:type{_(:gbe_c0):gbe_c0}):type{_(:gbe_c0):gbe_c0}, gbe_M:gbe_i1}

# Generated program 17:90
gbe_g90 := module:
    gbe_F1(gbe_X:[]gbe_a1, gbe_Y:[]gbe_a1):[]gbe_a1 = if (gbe_Y.Length > 0) then gbe_X else gbe_Y
    gbe_c0 := class<abstract>{gbe_M:gbe_c0, gbe_N(gbe_X:gbe_a0):gbe_a0, gbe_W:[int]?gbe_c0 = map{}}
    gbe_q0(t:type) := interface{gbe_W:tuple(int, [int]gbe_a0)}
    gbe_v1(t:type) := union{gbe_Some : t, gbe_None : void}
    gbe_B1(gbe_X:gbe_v1(int)):?int =
        case (gbe_X):
            gbe_v1(int).gbe_Some(gbe_Y : int) => option{gbe_Y}
            gbe_v1(int).gbe_None() => false
    gbe_M1(gbe_X:int):gbe_v1(int) = gbe_v1(int).gbe_Some(gbe_X)
    gbe_B4(gbe_X:[]?gbe_q0(gbe_c0), gbe_Y:[]?gbe_q0(gbe_c0)):[]?gbe_q0(gbe_c0) = gbe_X + gbe_Y
    gbe_a0 := tuple(int, gbe_c0)
    gbe_F2(gbe_X:[]gbe_c0):[]gbe_c0 = gbe_X
    gbe_D0:?[]gbe_q0(gbe_a0) = false
    gbe_B2(gbe_X:?gbe_q0(gbe_a0)):??gbe_q0(gbe_a0) = option{gbe_X}
    gbe_B0(gbe_X:tuple([int][]gbe_c0, gbe_q0(gbe_c0))):[int][]gbe_c0 = gbe_X(0)
    gbe_F3(gbe_X:int, gbe_Y:gbe_a0):any = gbe_Y
    gbe_B3(gbe_X:[]int):?[]int = option{gbe_X}
    gbe_a1 := gbe_c0

# Generated program 17:92
gbe_g92 := module:
    gbe_q0(t:type) := interface(gbe_i2, gbe_i0){}
    gbe_p0(t:type) := class<abstract>{gbe_V:gbe_c0, gbe_W:gbe_i2}
    gbe_i1 := interface(gbe_i2){}
    gbe_F0(gbe_X:u where u:subtype(gbe_p0(tuple(int, gbe_c0)))):gbe_p0(tuple(int, gbe_c0)) = gbe_X
    gbe_F1(gbe_X:gbe_i0):gbe_i0 = gbe_X
    gbe_B0(gbe_X:[int]gbe_c0):[]gbe_c0 = for (gbe_K -> gbe_V : gbe_X) { gbe_V }
    gbe_i2 := interface{gbe_V:gbe_i2}
    gbe_B2(gbe_X:[int]gbe_i2, gbe_K:int):?gbe_i2 = { if (gbe_V := gbe_X[gbe_K]) then option{gbe_V} else false }
    gbe_w3 := union{gbe_A : []gbe_c0, gbe_B : gbe_c0}
    gbe_M3(gbe_X:[]gbe_c0, gbe_Y:gbe_c0, gbe_C:logic):gbe_w3 = if (gbe_C?) then gbe_w3.gbe_A(gbe_X) else gbe_w3.gbe_B(gbe_Y)
    gbe_F2(gbe_X:gbe_q0([]gbe_c0)):gbe_i2 = gbe_X.gbe_V
    gbe_c0 := class<abstract>{gbe_M:int = 0, gbe_N:tuple(int, gbe_c0), gbe_W(gbe_X:gbe_c0):gbe_c0}
    gbe_i0 := interface{gbe_M(gbe_X:gbe_i0):gbe_i0, gbe_N(gbe_X:int):int, gbe_W(gbe_X:gbe_i0):gbe_i0}
    gbe_B1(gbe_X:gbe_i0, gbe_Y:gbe_i0, gbe_C:logic):gbe_i0 = if (gbe_C?) then gbe_X else gbe_Y

# Generated program 17:95
gbe_g95 := module:
    gbe_s0 := struct{gbe_X:?int}
    gbe_p0(t:type) := class(gbe_i0){gbe_N:int}
    gbe_c1 := class(gbe_c0, gbe_i0){gbe_W<override>:gbe_p0(gbe_c0), gbe_M<override>:gbe_c1, gbe_V(gbe_X:gbe_c1):gbe_c1 = gbe_X}
    gbe_p1(t:type) := class<unique>(gbe_c0, gbe_i0){gbe_V:gbe_c2, gbe_W<override>:gbe_p0(gbe_c0), gbe_M<override>:gbe_c1}
    gbe_c2 := class<unique>(gbe_i0){gbe_M:int}
    gbe_B1(gbe_X:int):gbe_c2 = gbe_c2{gbe_M := gbe_X}
    gbe_F1(gbe_X:[]gbe_c1):any = gbe_X
    gbe_O0(gbe_X:gbe_p0(logic)):int = 1
    gbe_O0(gbe_X:int):int = 2
    gbe_B0(gbe_X:gbe_p0(logic), gbe_Y:int):int = gbe_O0(gbe_X) + gbe_O0(gbe_Y)
    gbe_c0 := class<abstract>(gbe_p0(gbe_p0(gbe_i0)), gbe_i0){gbe_M:gbe_c1, gbe_N<override>:int = 0, gbe_W:gbe_p0(gbe_c0)}
    gbe_i0 := interface{}
    gbe_D0:?gbe_i0 = false
    gbe_F2(gbe_X:u where u:subtype(gbe_i0)):any = gbe_X

# Generated program 17:97
gbe_g97 := module:
    gbe_p0(t:type) := class{}
    gbe_c0 := class<final>{}
    gbe_D0:?gbe_c0 = false
    gbe_D2:?gbe_i0 = false
    gbe_F1(gbe_X:[int]gbe_i0):[int]gbe_i0 = gbe_X
    gbe_q0(t:type) := interface{}
    gbe_B2(gbe_X:gbe_c0, gbe_Y:gbe_c0):[]gbe_c0 = array{gbe_X, gbe_Y}
    gbe_B3(gbe_X:gbe_p0(gbe_q0(gbe_c1))):gbe_p0(gbe_q0(gbe_c1)) = { var gbe_Y:gbe_p0(gbe_q0(gbe_c1)) = gbe_X; set gbe_Y = gbe_X; gbe_Y }
    gbe_i0 := interface(gbe_q0([]gbe_c1)){gbe_M(gbe_X:gbe_c1):gbe_c1, gbe_N:int, gbe_W:gbe_c1}
    gbe_s0 := struct{gbe_X:?int}
    gbe_u0 := union{gbe_A : ?int, gbe_B : []int, gbe_N : void}
    gbe_B0(gbe_X:gbe_u0):int =
        case (gbe_X):
            gbe_u0.gbe_A(gbe_Y : ?int) => 1
            gbe_u0.gbe_B(gbe_Z : []int) => 2
            gbe_u0.gbe_N() => 0
    gbe_M0(gbe_X:?int):gbe_u0 = gbe_u0.gbe_A(gbe_X)
    gbe_c1 := class(gbe_p0(gbe_c0)){gbe_N(gbe_X:gbe_c1):gbe_c1 = gbe_X, gbe_W(gbe_X:gbe_c0):gbe_c0 = gbe_X}
    gbe_B1(gbe_X:?[int]gbe_p0(gbe_c1), gbe_D:[int]gbe_p0(gbe_c1)):[int]gbe_p0(gbe_c1) = if (gbe_Y := gbe_X?) then gbe_Y else gbe_D

# Generated program 17:98
gbe_g98 := module:
    gbe_c1 := class(gbe_i0, gbe_i1){}
    gbe_c0 := class(gbe_p0(?gbe_c2), gbe_i0){gbe_V<override>:gbe_c2}
    gbe_a0 := gbe_c1
    gbe_B1(gbe_X:[]?gbe_i0):[]gbe_i0 = for (gbe_Y : gbe_X, gbe_Z := gbe_Y?) { gbe_Z }
    gbe_B0(gbe_X:tuple(int, gbe_c2)):int = gbe_X(0)
    gbe_q0(t:type) := interface(gbe_i0, gbe_i1){gbe_V:gbe_c1}
    gbe_p0(t:type) := class<abstract>{gbe_W(gbe_X:tuple(gbe_c0, t)):tuple(gbe_c0, t) = gbe_X, gbe_V:gbe_c2}
    gbe_F0(gbe_X:gbe_p0([]gbe_i1)):gbe_c2 = gbe_X.gbe_V
    gbe_i1 := interface{gbe_M:?gbe_c1}
    gbe_F2(gbe_X:[]int, gbe_Y:[]int):[]int = if (gbe_Y.Length > 0) then gbe_X else gbe_Y
    gbe_i0 := interface{gbe_N:gbe_a1}
    gbe_F1(gbe_X:gbe_q0(tuple(gbe_c1, gbe_c1))):gbe_q0(tuple(gbe_c1, gbe_c1)) = gbe_X
    gbe_c2 := class<unique>(gbe_i0){gbe_N<override>:gbe_a1, gbe_V(gbe_X:gbe_p0(int)):gbe_p0(int) = gbe_X}
    gbe_c3 := class{gbe_V:tuple(?int, gbe_i1)}
    gbe_a1 := gbe_i1

# Generated program 17:100
gbe_g100 := module:
    gbe_i1 := interface(gbe_q0([]gbe_i1), gbe_i0){gbe_M(gbe_X:gbe_s0):gbe_s0}
    gbe_s0 := struct{gbe_X:gbe_c0}
    gbe_c1 := class(gbe_i0){gbe_W<override>:gbe_c1, gbe_M:gbe_c1, gbe_V<override>(gbe_X:gbe_c0):gbe_c0 = gbe_X}
    gbe_F3(gbe_X:gbe_c1, gbe_Y:gbe_q0(gbe_p0(int))):gbe_q0(gbe_p0(int)) = gbe_Y
    gbe_F2(gbe_X:gbe_s0):gbe_s0 = gbe_X
    gbe_B1(gbe_X:[int]gbe_p0(gbe_i1)):gbe_c0 = gbe_c0{gbe_W := gbe_X}
    gbe_c0 := class{gbe_N:int = 0, gbe_M(gbe_X:int):int = gbe_X, gbe_W:[int]gbe_p0(gbe_i1) = map{}}
    gbe_F0(gbe_X:int):int = gbe_X
    gbe_B4(gbe_X:gbe_p0(gbe_s0)):gbe_p0(gbe_s0) = { var gbe_Y:gbe_p0(gbe_s0) = gbe_X; set gbe_Y = gbe_X; gbe_Y }
    gbe_i0 := interface(gbe_q0([int]gbe_c1)){gbe_V(gbe_X:gbe_c0):gbe_c0, gbe_W:gbe_c1}
    gbe_q0(t:type) := interface{}
    gbe_B0(gbe_X:?gbe_i0, gbe_D:gbe_i0):gbe_i0 = gbe_X? or gbe_D
    gbe_B3(gbe_X:??gbe_c1, gbe_D:?gbe_c1):?gbe_c1 = if (gbe_Y := gbe_X?) then gbe_Y else gbe_D
    gbe_p0(t:type) := class<abstract>{gbe_M:int = 0, gbe_W:int = 0}
    gbe_F1(gbe_X:gbe_p0(gbe_c0)):int = gbe_X.gbe_M
    (gbe_X:[int]int).gbe_E2():[int]int = gbe_X
    gbe_B2(gbe_Y:[int]int):[int]int = gbe_Y.gbe_E2()

# Generated program 17:102
gbe_g102 := module:
    gbe_a0 := ?gbe_i1
    gbe_c0 := class(gbe_i1){gbe_N<override>(gbe_X:int):int = gbe_X, gbe_M(gbe_X:gbe_i0):gbe_i0 = gbe_X}
    gbe_p0(t:type) := class(gbe_c1){gbe_V<override>:gbe_a1, gbe_N<override>(gbe_X:int):int = gbe_X}
    gbe_i0 := interface(gbe_i1){}
    gbe_F0(gbe_X:gbe_a1):gbe_a1 = gbe_X
    gbe_c1 := class<castable>(gbe_i1){gbe_W:[]int = array{}, gbe_V:gbe_a1, gbe_N<override>(gbe_X:int):int = gbe_X}
    gbe_a1 := gbe_i0
    gbe_O1(gbe_X:gbe_p0(logic)):int = 1
    gbe_O1(gbe_X:int):int = 2
    gbe_B1(gbe_X:gbe_p0(logic), gbe_Y:int):int = gbe_O1(gbe_X) + gbe_O1(gbe_Y)
    gbe_i1 := interface{gbe_N(gbe_X:int):int}
    gbe_B0(gbe_X:gbe_a0, gbe_Y:gbe_a0):[]gbe_a0 = array{gbe_X, gbe_Y}
    gbe_i2 := interface(gbe_i1){gbe_W:gbe_c1}
    gbe_B2():gbe_c0 = gbe_c0{}

# Generated program 17:103
gbe_g103 := module:
    gbe_c3 := class<final>(gbe_c0){gbe_V:gbe_i0, gbe_N:gbe_i0}
    gbe_B0():gbe_c0 = gbe_c0{}
    gbe_i0 := interface(gbe_i2){gbe_M:gbe_c1}
    gbe_B1(gbe_X:?gbe_c0, gbe_D:gbe_c0):gbe_c0 = gbe_X? or gbe_D
    gbe_q0(t:type) := interface{gbe_M:t, gbe_V:gbe_c1}
    gbe_B2(gbe_X:?gbe_i1, gbe_D:gbe_i1):gbe_i1 = gbe_X? or gbe_D
    gbe_O3(gbe_X:gbe_q0(gbe_c1)):int = 1
    gbe_O3(gbe_X:int):int = 2
    gbe_B3(gbe_X:gbe_q0(gbe_c1), gbe_Y:int):int = gbe_O3(gbe_X) + gbe_O3(gbe_Y)
    gbe_F0(gbe_X:gbe_c2, gbe_Y:gbe_q0(gbe_c3)):gbe_q0(gbe_c3) = gbe_Y
    gbe_c2 := class(gbe_c0){}
    gbe_p0(t:type) := class(gbe_c2){gbe_V:t}
    gbe_i2 := interface(gbe_i1){}
    gbe_s0 := struct{gbe_X:gbe_c0}
    gbe_c1 := class<unique>(gbe_i1){gbe_N<override>(gbe_X:[int]gbe_i0):[int]gbe_i0 = gbe_X}
    gbe_i1 := interface{gbe_N(gbe_X:[int]gbe_i0):[int]gbe_i0, gbe_W:gbe_c2}
    gbe_c0 := class<castable>{}

# Generated program 17:104
gbe_g104 := module:
    gbe_F0(gbe_X:[]gbe_i0, gbe_Y:[]gbe_i0):[]any = if (gbe_Y.Length > 0) then gbe_X else gbe_Y
    gbe_c2 := class{}
    gbe_w0 := union{gbe_A : gbe_c0, gbe_B : gbe_c2}
    gbe_M0(gbe_X:gbe_c0, gbe_Y:gbe_c2, gbe_C:logic):gbe_w0 = if (gbe_C?) then gbe_w0.gbe_A(gbe_X) else gbe_w0.gbe_B(gbe_Y)
    gbe_c1 := class(gbe_i1){gbe_N<override>:gbe_c1, gbe_V(gbe_X:gbe_c2):gbe_c2 = gbe_X, gbe_W<override>:?gbe_c2 = false, gbe_M<override>(gbe_X:gbe_c1):gbe_c1 = gbe_X}
    gbe_B3():gbe_c0 = gbe_c0{}
    gbe_i0 := interface{gbe_V:int}
    gbe_B2(gbe_X:[]?gbe_c2):[]gbe_c2 = for (gbe_Y : gbe_X, gbe_Z := gbe_Y?) { gbe_Z }
    gbe_a0 := gbe_c1
    gbe_B1(gbe_X:?gbe_c1, gbe_D:gbe_c1):gbe_c1 = if (gbe_Y := gbe_X?) then gbe_Y else gbe_D
    gbe_i1 := interface{gbe_N:gbe_c1, gbe_M(gbe_X:gbe_c1):gbe_c1, gbe_W:?gbe_c2 = false}
    gbe_c0 := class{}

# Generated program 17:106
gbe_g106 := module:
    gbe_i0 := interface(gbe_q0(gbe_c2)){}
    gbe_F2(gbe_X:[]gbe_c0):[]gbe_c0 = gbe_X
    gbe_B0():gbe_c2 = gbe_c2{}
    gbe_F0(gbe_X:[]gbe_q0(gbe_c1)):[]gbe_q0(gbe_c1) = gbe_X
    gbe_s0 := struct{gbe_X:gbe_c1}
    gbe_i2 := interface(gbe_q0(gbe_c2)){}
    gbe_c1 := class<castable>(gbe_c0){gbe_W(gbe_X:gbe_q0(gbe_i0)):gbe_q0(gbe_i0) = gbe_X}
    gbe_i1 := interface{gbe_N:gbe_s0, gbe_V:gbe_q0(gbe_q0(int)), gbe_M:gbe_c0}
    gbe_c2 := class{gbe_V(gbe_X:gbe_i1):gbe_i1 = gbe_X, gbe_M(gbe_X:gbe_c2):gbe_c2 = gbe_X}
    gbe_F1(gbe_X:gbe_i2, gbe_Y:int):int = gbe_Y
    gbe_q0(t:type) := interface{gbe_W(gbe_X:[]gbe_c0):[]gbe_c0}
    gbe_B4():gbe_c1 = gbe_c1{}
    gbe_B2(gbe_X:?tuple(gbe_q0(gbe_c0), gbe_c2), gbe_D:tuple(gbe_q0(gbe_c0), gbe_c2)):tuple(gbe_q0(gbe_c0), gbe_c2) = gbe_X? or gbe_D
    gbe_c0 := class<unique>{gbe_M(gbe_X:[]gbe_c2):[]gbe_c2 = gbe_X}
    gbe_B1(gbe_X:[]gbe_c0, gbe_Y:[]gbe_c0):[]gbe_c0 = gbe_X + gbe_Y
    gbe_B3():gbe_c2 = gbe_c2{}

# Generated program 17:107
gbe_g107 := module:
    gbe_F1(gbe_X:u where u:subtype(gbe_a0)):gbe_a0 = gbe_X
    gbe_c0 := class(gbe_q0(gbe_q1(gbe_c1))){gbe_M(gbe_X:gbe_c0):gbe_c0 = gbe_X, gbe_W<override>(gbe_X:int):int = gbe_X, gbe_N(gbe_X:gbe_q0(gbe_c0)):gbe_q0(gbe_c0) = gbe_X}
    gbe_a1 := gbe_c1
    gbe_p1(t:type) := class<abstract>(gbe_i1){}
    gbe_c1 := class<castable>(gbe_q0(gbe_q0(gbe_i1))){gbe_V(gbe_X:gbe_s0):gbe_s0 = gbe_X, gbe_M:gbe_q0(?gbe_c1), gbe_W<override>(gbe_X:int):int = gbe_X}
    gbe_i1 := interface(gbe_q0([int]gbe_c1)){gbe_V(gbe_X:int):int}
    gbe_s0 := struct{gbe_X:?int}
    gbe_B0(gbe_X:gbe_q0(?gbe_c1)):gbe_c1 = gbe_c1{gbe_M := gbe_X}
    gbe_q1(t:type) := interface(gbe_i1){gbe_N(gbe_X:gbe_c1):gbe_c1}
    gbe_p0(t:type) := class{gbe_V(gbe_X:gbe_s0):gbe_s0 = gbe_X}
    gbe_a0 := []tuple(gbe_c1, gbe_c0)
    gbe_F0(gbe_X:gbe_q0(gbe_i1), gbe_Y:int):int = gbe_X.gbe_W(gbe_Y)
    gbe_F3(gbe_X:gbe_p0(?gbe_c0), gbe_Y:gbe_s0):gbe_s0 = gbe_X.gbe_V(gbe_Y)
    gbe_F2(gbe_X:gbe_q0(gbe_p0(gbe_c1))):gbe_q0(gbe_p0(gbe_c1)) = gbe_X
    gbe_q0(t:type) := interface{gbe_W(gbe_X:int):int}
    gbe_i0 := interface(gbe_q1([]gbe_a1)){}
    gbe_B2(gbe_X:gbe_p1(gbe_q1(gbe_s0)), gbe_Y:int):int = { gbe_L := gbe_X; gbe_L.gbe_V(gbe_Y) }
    gbe_O1(gbe_X:gbe_p1(int)):int = 1
    gbe_O1(gbe_X:int):int = 2
    gbe_B1(gbe_X:gbe_p1(int), gbe_Y:int):int = gbe_O1(gbe_X) + gbe_O1(gbe_Y)

# Generated program 17:109
gbe_g109 := module:
    gbe_v2(t:type) := union{gbe_Some : t, gbe_None : void}
    gbe_B2(gbe_X:gbe_v2(int)):?int =
        case (gbe_X):
            gbe_v2(int).gbe_Some(gbe_Y : int) => option{gbe_Y}
            gbe_v2(int).gbe_None() => false
    gbe_M2(gbe_X:int):gbe_v2(int) = gbe_v2(int).gbe_Some(gbe_X)
    gbe_q0(t:type) := interface{}
    gbe_v1(t:type) := union{gbe_Some : t, gbe_None : void}
    gbe_M1(gbe_X:gbe_c0):gbe_v1(gbe_c0) = gbe_v1(gbe_c0).gbe_Some(gbe_X)
    gbe_p0(t:type) := class<unique>{gbe_V:t, gbe_W:gbe_p0(t)}
    gbe_c0 := class(gbe_p0(int)){}
    gbe_B4(gbe_X:gbe_c0):gbe_c0 = { gbe_Y:gbe_c0 = gbe_X; gbe_Y }
    gbe_B0(gbe_X:gbe_p1([]gbe_c0)):gbe_p1([]gbe_c0) = { gbe_Y:gbe_p1([]gbe_c0) = gbe_X; gbe_Y }
    gbe_F1(gbe_X:[]gbe_c0, gbe_Y:[]gbe_c0):[]gbe_c0 = if (gbe_Y.Length > 0) then gbe_X else gbe_Y
    gbe_B3(gbe_X:tuple(?[]gbe_a0, gbe_p1(int))):?[]gbe_a0 = gbe_X(0)
    gbe_a0 := gbe_p0(int)
    gbe_F0(gbe_X:[]gbe_q0(int)):[]gbe_q0(int) = gbe_X
    gbe_p1(t:type) := class<unique>(gbe_q0(t)){gbe_V(gbe_X:gbe_c0):gbe_c0 = gbe_X, gbe_N:gbe_a0, gbe_M:gbe_c0}

# Generated program 17:110
gbe_g110 := module:
    gbe_i0 := interface{}
    gbe_c2 := class{gbe_N:[int]gbe_i2 = map{}, gbe_V:?[int]gbe_c1 = false, gbe_W:type{_(:gbe_c0):gbe_c0}}
    gbe_i1 := interface(gbe_i0){gbe_V(gbe_X:gbe_c2):gbe_c2}
    gbe_F0(gbe_X:gbe_q0(int)):gbe_q0(int) = gbe_X
    gbe_u0 := union{gbe_A : tuple(int, logic), gbe_B : tuple(int, logic), gbe_N : void}
    gbe_B0(gbe_X:gbe_u0):int =
        case (gbe_X):
            gbe_u0.gbe_A(gbe_Y : tuple(int, logic)) => 1
            gbe_u0.gbe_B(gbe_Z : tuple(int, logic)) => 2
            gbe_u0.gbe_N() => 0
    gbe_M0(gbe_X:tuple(int, logic)):gbe_u0 = gbe_u0.gbe_A(gbe_X)
    (gbe_X:gbe_q0(gbe_c1)).gbe_E3():gbe_q0(gbe_c1) = gbe_X
    gbe_B3(gbe_Y:gbe_q0(gbe_c1)):gbe_q0(gbe_c1) = gbe_Y.gbe_E3()
    gbe_B1(gbe_X:??gbe_c0):??gbe_c0 = { var gbe_Y:??gbe_c0 = gbe_X; set gbe_Y = gbe_X; gbe_Y }
    gbe_q0(t:type) := interface{gbe_N(gbe_X:[]t):[]t}
    gbe_p0(t:type) := class(gbe_i0){}
    gbe_c1 := class<abstract>(gbe_p1(gbe_c0)){gbe_N<override>:[]gbe_c0 = array{}, gbe_M<override>:[]gbe_c2 = array{}, gbe_V<override>:gbe_p1(gbe_c0)}
    gbe_B2(gbe_X:[int]int, gbe_K:int):?int = { if (gbe_V := gbe_X[gbe_K]) then option{gbe_V} else false }
    gbe_F1(gbe_X:gbe_i2):gbe_i1 = gbe_X
    gbe_i2 := interface(gbe_i1){gbe_M:[int]gbe_i1, gbe_W:gbe_c1}
    gbe_p1(t:type) := class<abstract>{gbe_N:[]t = array{}, gbe_V:gbe_p1(t), gbe_M:[]gbe_c2 = array{}}
    gbe_c0 := class<castable>(gbe_p1(gbe_p1(gbe_c0))){gbe_N<override>:[]gbe_p1(gbe_c0) = array{}, gbe_V<override>:gbe_p1(gbe_p1(gbe_c0)), gbe_M<override>:[]gbe_c2 = array{}}

# Generated program 17:111
gbe_g111 := module:
    gbe_i0 := interface{gbe_N:gbe_p0(int), gbe_W:gbe_c1}
    gbe_p1(t:type) := class<unique>(gbe_p0(tuple(gbe_i0, t))){gbe_M<override>(gbe_X:gbe_p0(tuple(gbe_i0, t))):gbe_p0(tuple(gbe_i0, t)) = gbe_X, gbe_W:t}
    gbe_v0(t:type) := union{gbe_Some : t, gbe_None : void}
    gbe_B0(gbe_X:gbe_v0(logic)):?logic =
        case (gbe_X):
            gbe_v0(logic).gbe_Some(gbe_Y : logic) => option{gbe_Y}
            gbe_v0(logic).gbe_None() => false
    gbe_M0(gbe_X:logic):gbe_v0(logic) = gbe_v0(logic).gbe_Some(gbe_X)
    gbe_D1:?gbe_c0 = false
    gbe_i1 := interface{}
    gbe_c2 := class<final>(gbe_i0){gbe_V(gbe_X:gbe_c0):gbe_c0 = gbe_X}
    gbe_F0(gbe_X:u where u:subtype(gbe_p0(int))):gbe_p0(int) = gbe_X
    gbe_c0 := class<final>(gbe_i0){}
    gbe_c1 := class<castable>(gbe_p0(gbe_p0(gbe_c2))){gbe_V:int}
    gbe_p0(t:type) := class<abstract>{gbe_M(gbe_X:gbe_p0(t)):gbe_p0(t) = gbe_X, gbe_N(gbe_X:t):t = gbe_X}
    gbe_B1(gbe_X:?gbe_i1, gbe_D:gbe_i1):gbe_i1 = gbe_X? or gbe_D

# Generated program 17:113
gbe_g113 := module:
    gbe_F2(gbe_X:gbe_s0):gbe_s0 = gbe_X
    gbe_i1 := interface(gbe_i0){gbe_V(gbe_X:int):int}
    gbe_w0 := union{gbe_A : gbe_c2, gbe_B : gbe_p0(gbe_s0)}
    gbe_M0(gbe_X:gbe_c2, gbe_Y:gbe_p0(gbe_s0), gbe_C:logic):gbe_w0 = if (gbe_C?) then gbe_w0.gbe_A(gbe_X) else gbe_w0.gbe_B(gbe_Y)
    gbe_c2 := class<unique>(gbe_c0){}
    gbe_c0 := class<castable>{gbe_M:gbe_c0, gbe_V:gbe_c2}
    gbe_B1(gbe_X:[int]gbe_c1, gbe_K:int):?gbe_c1 = { if (gbe_V := gbe_X[gbe_K]) then option{gbe_V} else false }
    gbe_B3(gbe_X:?gbe_i1, gbe_D:gbe_i1):gbe_i1 = if (gbe_Y := gbe_X?) then gbe_Y else gbe_D
    gbe_c1 := class{gbe_V:int = 0}
    gbe_F1(gbe_X:gbe_c2):gbe_c2 = gbe_X.gbe_V
    gbe_i0 := interface{gbe_M:[int][]gbe_c2, gbe_N:gbe_c0}
    gbe_s0 := struct{gbe_X:?int}
    gbe_B2(gbe_X:[]gbe_c0, gbe_N:int):[]gbe_c0 = for (gbe_I -> gbe_Y : gbe_X, gbe_I > gbe_N) { gbe_Y }
    gbe_p0(t:type) := class<unique>{gbe_M:[]t = array{}, gbe_W(gbe_X:gbe_c1):gbe_c1 = gbe_X, gbe_N(gbe_X:gbe_c0):gbe_c0 = gbe_X}
    gbe_F0(gbe_X:gbe_c0, gbe_Y:[int]int):[int]int = gbe_Y
    gbe_F3(gbe_X:[]gbe_c0, gbe_Y:[]gbe_c0):[]gbe_c0 = if (gbe_Y.Length > 0) then gbe_X else gbe_Y

# Generated program 17:114
gbe_g114 := module:
    gbe_q1(t:type) := interface{}
    gbe_F0(gbe_X:int):int = gbe_X
    gbe_c1 := class<castable>{gbe_W(gbe_X:gbe_q0(gbe_c1)):gbe_q0(gbe_c1) = gbe_X, gbe_M(gbe_X:int):int = gbe_X}
    gbe_F1(gbe_X:gbe_q1(type{_(:int):gbe_c1}), gbe_Y:gbe_c0):any = gbe_Y
    (gbe_X:?gbe_c1).gbe_E2():?gbe_c1 = gbe_X
    gbe_B2(gbe_Y:?gbe_c1):?gbe_c1 = gbe_Y.gbe_E2()
    gbe_O3(gbe_X:gbe_q1(gbe_c1)):int = 1
    gbe_O3(gbe_X:int):int = 2
    gbe_B3(gbe_X:gbe_q1(gbe_c1), gbe_Y:int):int = gbe_O3(gbe_X) + gbe_O3(gbe_Y)
    gbe_B0(gbe_X:tuple(gbe_c0, int)):gbe_c0 = gbe_X(0)
    gbe_B4(gbe_X:[]int, gbe_Y:int):[]int = for (gbe_Z : gbe_X, gbe_Z = gbe_Y) { gbe_Z }
    gbe_a0 := gbe_q1(type{_(:int):gbe_c1})
    gbe_D2:?gbe_q1(gbe_q1(int)) = false
    gbe_B1(gbe_X:[]??[]gbe_c0):[]?[]gbe_c0 = for (gbe_Y : gbe_X, gbe_Z := gbe_Y?) { gbe_Z }
    gbe_c0 := class<final>(gbe_q1(gbe_q1(gbe_c1))){}
    gbe_q0(t:type) := interface(gbe_q1(int)){gbe_M:?gbe_c1, gbe_N:tuple(gbe_q0(t), []gbe_a0)}

# Generated program 17:115
gbe_g115 := module:
    gbe_O1(gbe_X:gbe_p1(int)):int = 1
    gbe_O1(gbe_X:int):int = 2
    gbe_B1(gbe_X:gbe_p1(int), gbe_Y:int):int = gbe_O1(gbe_X) + gbe_O1(gbe_Y)
    gbe_i1 := interface(gbe_q1(gbe_c2)){gbe_W:tuple(int, gbe_p0(gbe_c3)), gbe_M(gbe_X:gbe_q1(gbe_c3)):gbe_q1(gbe_c3)}
    gbe_q0(t:type) := interface{gbe_N(gbe_X:gbe_c1):gbe_c1, gbe_W:t}
    gbe_c0 := class(gbe_q1(gbe_q1(gbe_c0)), gbe_q0(tuple(gbe_c0, gbe_c0))){gbe_N<override>(gbe_X:gbe_c1):gbe_c1 = gbe_X}
    gbe_p0(t:type) := class{}
    gbe_c2 := class{gbe_V:[int][]gbe_c2 = map{}, gbe_N:gbe_i0, gbe_M(gbe_X:gbe_c2):gbe_c2 = gbe_X}
    gbe_q1(t:type) := interface{}
    gbe_B0(gbe_X:tuple(gbe_c0, gbe_c0)):gbe_c0 = gbe_c0{gbe_W := gbe_X}
    gbe_F0(gbe_X:u where u:subtype(gbe_c2)):gbe_c2 = gbe_X
    gbe_F1(gbe_X:u where u:subtype(gbe_c2)):gbe_c2 = gbe_X
    gbe_c3 := class{}
    gbe_B4(gbe_X:[]int, gbe_Y:int):[]int = for (gbe_Z : gbe_X, gbe_Z = gbe_Y) { gbe_Z }
    gbe_i0 := interface(gbe_q1(gbe_q1(int)), gbe_i1){gbe_N(gbe_X:[]gbe_c0):[]gbe_c0, gbe_V:gbe_i1}
    gbe_c1 := class(gbe_c0){gbe_V(gbe_X:?gbe_c0):?gbe_c0 = gbe_X}
    gbe_p1(t:type) := class(gbe_p0(gbe_q1(int))){gbe_M(gbe_X:gbe_p0(gbe_c0)):gbe_p0(gbe_c0) = gbe_X}
    gbe_u3 := union{gbe_A : ?int, gbe_B : []int, gbe_N : void}
    gbe_B3(gbe_X:gbe_u3):int =
        case (gbe_X):
            gbe_u3.gbe_A(gbe_Y : ?int) => 1
            gbe_u3.gbe_B(gbe_Z : []int) => 2
            gbe_u3.gbe_N() => 0
    gbe_M3(gbe_X:?int):gbe_u3 = gbe_u3.gbe_A(gbe_X)
    gbe_B2(gbe_X:[int]gbe_q0(gbe_p0(gbe_c0))):[]gbe_q0(gbe_p0(gbe_c0)) = for (gbe_K -> gbe_V : gbe_X) { gbe_V }

# Generated program 17:118
gbe_g118 := module:
    gbe_c0 := class{gbe_M:gbe_c0}
    gbe_D0:?gbe_c2 = false
    gbe_B2(gbe_X:gbe_a0):gbe_a0 = { var gbe_Y:gbe_a0 = gbe_X; set gbe_Y = gbe_X; gbe_Y }
    gbe_c3 := class(gbe_p0(gbe_c0)){gbe_M<override>:gbe_c1, gbe_V(gbe_X:gbe_c2):gbe_c2 = gbe_X}
    gbe_i0 := interface{gbe_W:[]gbe_c1 = array{}, gbe_N(gbe_X:gbe_i0):gbe_i0}
    gbe_c1 := class{gbe_N:gbe_c0}
    gbe_c2 := class<unique>(gbe_p0(gbe_a1)){gbe_V(gbe_X:gbe_c2):gbe_c2 = gbe_X, gbe_N<override>:gbe_c0, gbe_W<override>(gbe_X:gbe_c0):gbe_c0 = gbe_X}
    gbe_B3(gbe_X:tuple(gbe_c2, int)):?tuple(gbe_c2, int) = option{gbe_X}
    gbe_s0 := struct{gbe_X:?int}
    gbe_a0 := []gbe_i0
    gbe_B0(gbe_X:gbe_c1):?gbe_c1 = option{gbe_X}
    gbe_B4(gbe_X:[]gbe_p0(gbe_a0), gbe_Y:gbe_p0(gbe_a0)):[]gbe_p0(gbe_a0) = gbe_X + array{gbe_Y}
    gbe_p0(t:type) := class<unique>(gbe_c1){gbe_N<override>:gbe_c0, gbe_W(gbe_X:gbe_c0):gbe_c0 = gbe_X, gbe_M:gbe_c1}
    gbe_B1(gbe_X:gbe_c0):gbe_c0 = gbe_c0{gbe_M := gbe_X}
    gbe_a1 := gbe_c0

# Generated program 17:120
gbe_g120 := module:
    gbe_F1(gbe_X:[]gbe_c3, gbe_Y:[]gbe_c3):[]gbe_c3 = if (gbe_Y.Length > 0) then gbe_X else gbe_Y
    gbe_c0 := class<abstract>(gbe_q0(gbe_c3), gbe_i0){gbe_V(gbe_X:gbe_c1):gbe_c1 = gbe_X, gbe_N<override>:gbe_i2}
    gbe_i1 := interface(gbe_i0){gbe_V(gbe_X:int):int}
    gbe_a1 := gbe_c2
    gbe_a0 := ?gbe_q0(gbe_c1)
    gbe_q0(t:type) := interface{}
    gbe_c3 := class(gbe_c1){gbe_W<override>:[int]?gbe_c0 = map{}}
    gbe_B1(gbe_X:gbe_c3):gbe_c3 = { gbe_L := gbe_X.gbe_M; gbe_L }
    gbe_F3(gbe_X:u where u:subtype(int)):int = gbe_X
    gbe_B0(gbe_X:[]logic, gbe_Y:logic):[]logic = for (gbe_Z : gbe_X, gbe_Z = gbe_Y) { gbe_Z }
    gbe_i0 := interface(gbe_q0(tuple(gbe_c0, gbe_i2))){gbe_W:[int]?gbe_c0, gbe_M:gbe_c3, gbe_N:gbe_i2}
    gbe_p0(t:type) := class(gbe_i0, gbe_q0(gbe_a0)){gbe_W<override>:[int]?gbe_c0 = map{}}
    gbe_i2 := interface(gbe_i1, gbe_q0(gbe_q0(gbe_c0))){}
    gbe_c1 := class(gbe_i0){gbe_V:gbe_q0(gbe_c0), gbe_M<override>:gbe_c3}
    gbe_D0:?gbe_c2 = false
    gbe_c2 := class(gbe_c3, gbe_q0([]gbe_i1)){}
    gbe_s0 := struct{gbe_X:gbe_c1}
    gbe_F2(gbe_X:gbe_i1):gbe_i2 = gbe_X.gbe_N

# Generated program 17:121
gbe_g121 := module:
    gbe_F0(gbe_X:gbe_p0(tuple(gbe_c0, gbe_c2)), gbe_Y:gbe_p0(gbe_a0)):any = gbe_Y
    gbe_F3(gbe_X:int, gbe_Y:gbe_p0(gbe_q0(gbe_a1))):any = gbe_Y
    gbe_c0 := class<unique>{gbe_V:int = 0, gbe_M:gbe_c2}
    gbe_B2(gbe_X:[int]gbe_q0(gbe_c0)):[]gbe_q0(gbe_c0) = for (gbe_K -> gbe_V : gbe_X) { gbe_V }
    gbe_q0(t:type) := interface(gbe_i0){}
    gbe_c1 := class{gbe_M:gbe_s0, gbe_V(gbe_X:int):int = gbe_X, gbe_W(gbe_X:?gbe_c0):?gbe_c0 = gbe_X}
    gbe_B0(gbe_X:gbe_c2):?gbe_c2 = option{gbe_X}
    gbe_F2(gbe_X:type{_(:tuple(int, gbe_c1)):gbe_p0(gbe_c2)}):type{_(:tuple(int, gbe_c1)):gbe_p0(gbe_c2)} = gbe_X
    gbe_p1(t:type) := class<unique>(gbe_p0(gbe_p0(int))){gbe_W<override>:gbe_c0, gbe_V(gbe_X:int):int = gbe_X}
    gbe_s0 := struct{gbe_X:int}
    gbe_q1(t:type) := interface{}
    gbe_i0 := interface{gbe_V(gbe_X:gbe_c1):gbe_c1, gbe_M(gbe_X:tuple(int, gbe_a0)):tuple(int, gbe_a0), gbe_W:gbe_p0(gbe_s0)}
    gbe_a1 := gbe_p1(gbe_q0(gbe_c1))
    gbe_p0(t:type) := class{gbe_N:tuple([]gbe_c0, gbe_s0), gbe_W:gbe_c0}
    gbe_a0 := tuple(gbe_c2, ?gbe_i0)
    gbe_c2 := class<final>{}
    gbe_F1(gbe_X:[][int][]gbe_c0, gbe_Y:[][int][]gbe_c0):[]any = if (gbe_Y.Length > 0) then gbe_X else gbe_Y
    gbe_v1(t:type) := union{gbe_Some : t, gbe_None : void}
    gbe_B1(gbe_X:gbe_v1(?int)):??int =
        case (gbe_X):
            gbe_v1(?int).gbe_Some(gbe_Y : ?int) => option{gbe_Y}
            gbe_v1(?int).gbe_None() => false
    gbe_M1(gbe_X:?int):gbe_v1(?int) = gbe_v1(?int).gbe_Some(gbe_X)

# Generated program 17:122
gbe_g122 := module:
    gbe_F0(gbe_X:[int]gbe_c1, gbe_Y:gbe_a1):gbe_a1 = gbe_Y
    gbe_a0 := []gbe_c2
    gbe_i0 := interface{gbe_M:[int]gbe_i0}
    gbe_F1(gbe_X:gbe_a0, gbe_Y:gbe_c1):gbe_c2 = gbe_Y
    gbe_B4(gbe_X:[int]gbe_i0):gbe_c1 = gbe_c1{gbe_M := gbe_X}
    gbe_s0 := struct{gbe_X:[]int}
    gbe_c0 := class(gbe_c2){gbe_W<override>(gbe_X:gbe_a0):gbe_a0 = gbe_X, gbe_M<override>:[int]gbe_i0 = map{}}
    gbe_D2:?gbe_a1 = false
    gbe_B3(gbe_X:[]gbe_c0, gbe_Y:[]gbe_c0):[]gbe_c0 = gbe_X + gbe_Y
    gbe_a1 := gbe_c0
    gbe_c2 := class<abstract>(gbe_i0){gbe_W(gbe_X:gbe_a0):gbe_a0 = gbe_X}
    gbe_B1(gbe_X:type{_(:gbe_a0):gbe_s0}):?type{_(:gbe_a0):gbe_s0} = option{gbe_X}
    gbe_c1 := class(gbe_c2){}
    gbe_B0(gbe_X:gbe_c2, gbe_Y:gbe_c2):[]gbe_c2 = array{gbe_X, gbe_Y}
    gbe_B2(gbe_X:[]gbe_a0):[]gbe_a0 = for (gbe_Y : gbe_X) { gbe_Y }

# Generated program 17:124
gbe_g124 := module:
    gbe_p0(t:type) := class<unique>{gbe_V(gbe_X:gbe_c1):gbe_c1 = gbe_X, gbe_W(gbe_X:gbe_c1):gbe_c1 = gbe_X}
    gbe_c1 := class<abstract>(gbe_p0(gbe_p0(gbe_i1))){}
    gbe_F1(gbe_X:gbe_c1):any = gbe_X
    gbe_a0 := type{_(:gbe_c1):[]gbe_c1}
    gbe_i0 := interface{gbe_W:gbe_c0, gbe_N:gbe_i1}
    gbe_B0(gbe_X:gbe_q0(gbe_c0)):gbe_i0 = { gbe_L := gbe_X.gbe_M; gbe_L }
    gbe_B1(gbe_X:?gbe_p0(gbe_c1), gbe_D:gbe_p0(gbe_c1)):gbe_p0(gbe_c1) = if (gbe_Y := gbe_X?) then gbe_Y else gbe_D
    gbe_s0 := struct{gbe_X:gbe_c1}
    gbe_q1(t:type) := interface(gbe_i0){gbe_M(gbe_X:gbe_p0(t)):gbe_p0(t)}
    gbe_c0 := class<abstract>(gbe_p0(int)){}
    gbe_F0(gbe_X:[]gbe_q0(gbe_q1(gbe_a0)), gbe_Y:[]gbe_q0(gbe_q1(gbe_a0))):[]gbe_q0(gbe_q1(gbe_a0)) = if (gbe_Y.Length > 0) then gbe_X else gbe_Y
    gbe_i1 := interface(gbe_q0(gbe_c1)){}
    gbe_q0(t:type) := interface(gbe_i0){gbe_M:gbe_i0}

# Generated program 17:125
gbe_g125 := module:
    gbe_p0(t:type) := class{gbe_V:gbe_s0, gbe_W:gbe_s0}
    gbe_i0 := interface(gbe_i1){}
    gbe_B2(gbe_X:[int]tuple(gbe_i1, gbe_p0(gbe_s0)), gbe_K:int):?tuple(gbe_i1, gbe_p0(gbe_s0)) = { if (gbe_V := gbe_X[gbe_K]) then option{gbe_V} else false }
    gbe_c0 := class<unique>{}
    gbe_c1 := class(gbe_i1){gbe_W<override>:gbe_i1, gbe_N<override>:tuple(gbe_c0, gbe_i2)}
    gbe_F0(gbe_X:[]int):[]int = gbe_X
    gbe_q0(t:type) := interface(gbe_i1, gbe_i2){}
    gbe_i2 := interface{}
    gbe_i1 := interface{gbe_M:int, gbe_N:tuple(gbe_c0, gbe_i2), gbe_W:gbe_i1}
    gbe_a0 := gbe_s0
    gbe_s0 := struct{gbe_X:?int}
    gbe_w0 := union{gbe_A : gbe_c1, gbe_B : int}
    gbe_M0(gbe_X:gbe_c1, gbe_Y:int, gbe_C:logic):gbe_w0 = if (gbe_C?) then gbe_w0.gbe_A(gbe_X) else gbe_w0.gbe_B(gbe_Y)
    gbe_B1(gbe_X:[]gbe_c1):[]tuple(gbe_c0, gbe_i2) = for (gbe_Y : gbe_X) { gbe_Y.gbe_N }

# Generated program 17:126
gbe_g126 := module:
    gbe_c0 := class(gbe_i0){gbe_M<override>:gbe_i1, gbe_W:gbe_p0(gbe_p0(gbe_c0)), gbe_N(gbe_X:[int]gbe_s0):[int]gbe_s0 = gbe_X}
    gbe_p0(t:type) := class{gbe_N(gbe_X:[int]t):[int]t = gbe_X, gbe_V:gbe_c0, gbe_W:gbe_i0}
    gbe_O2(gbe_X:gbe_p0(logic)):int = 1
    gbe_O2(gbe_X:gbe_p0(int)):int = 2
    gbe_B2(gbe_X:gbe_p0(logic)):int = gbe_O2(gbe_X)
    gbe_s0 := struct{gbe_X:gbe_c0}
    gbe_D2:?tuple([int]gbe_i0, gbe_p0(gbe_i1)) = false
    gbe_F0(gbe_X:[][int]int, gbe_Y:[][int]int):[][int]int = if (gbe_Y.Length > 0) then gbe_X else gbe_Y
    gbe_i1 := interface{gbe_V:tuple(gbe_a0, []int), gbe_N:gbe_i0}
    gbe_F3(gbe_X:u where u:subtype(gbe_p0(tuple(gbe_i0, gbe_i1)))):u = gbe_X
    gbe_B3(gbe_X:gbe_c0):gbe_c0 = { var gbe_Y:gbe_c0 = gbe_X; set gbe_Y = gbe_X; gbe_Y }
    gbe_B4(gbe_X:gbe_a0, gbe_Y:gbe_a0):[]gbe_a0 = array{gbe_X, gbe_Y}
    gbe_i0 := interface{gbe_M:gbe_i1}
    gbe_p1(t:type) := class(gbe_p0(gbe_c0)){}
    gbe_F1(gbe_X:[]gbe_p1([int]gbe_i0), gbe_Y:[]gbe_p1([int]gbe_i0)):[]any = if (gbe_Y.Length > 0) then gbe_X else gbe_Y
    gbe_B0(gbe_X:[int]gbe_p0(gbe_p0(gbe_i1)), gbe_K:int):?gbe_p0(gbe_p0(gbe_i1)) = { if (gbe_V := gbe_X[gbe_K]) then option{gbe_V} else false }
    gbe_B1(gbe_X:?gbe_s0, gbe_D:gbe_s0):gbe_s0 = gbe_X? or gbe_D
    gbe_a0 := []?int

# Generated program 17:127
gbe_g127 := module:
    gbe_i0 := interface{gbe_V(gbe_X:int):int, gbe_N:gbe_i0}
    gbe_q1(t:type) := interface{gbe_N:t, gbe_W:gbe_s0, gbe_M:int = 0}
    gbe_F0(gbe_X:[]int):any = gbe_X
    gbe_a1 := gbe_c0
    gbe_q0(t:type) := interface{gbe_V(gbe_X:int):int, gbe_M:t, gbe_W(gbe_X:t):t}
    gbe_c2 := class{gbe_M:gbe_a1, gbe_W(gbe_X:?gbe_c3):?gbe_c3 = gbe_X, gbe_V(gbe_X:int):int = gbe_X}
    gbe_c1 := class(gbe_c3){}
    gbe_F3(gbe_X:gbe_q1(gbe_a1)):any = gbe_X
    gbe_O1(gbe_X:gbe_q1(gbe_c3)):int = 1
    gbe_O1(gbe_X:int):int = 2
    gbe_B1(gbe_X:gbe_q1(gbe_c3), gbe_Y:int):int = gbe_O1(gbe_X) + gbe_O1(gbe_Y)
    gbe_s0 := struct{gbe_X:gbe_c1}
    gbe_B0(gbe_X:gbe_a1):gbe_c0 = gbe_c0{gbe_M := gbe_X}
    gbe_F1(gbe_X:gbe_c0):gbe_a1 = gbe_X.gbe_M
    gbe_F2(gbe_X:gbe_c3):gbe_c3 = gbe_X
    gbe_p0(t:type) := class{gbe_N(gbe_X:gbe_c3):gbe_c3 = gbe_X, gbe_W:gbe_p0(t), gbe_V:t}
    gbe_c0 := class<unique>(gbe_c2){}
    gbe_a0 := gbe_s0
    gbe_B2(gbe_X:gbe_i0, gbe_Y:int):int = { gbe_L := gbe_X; gbe_L.gbe_V(gbe_Y) }
    gbe_c3 := class{gbe_W:gbe_c2, gbe_N:gbe_a0, gbe_M:int = 0}

# Generated program 17:128
gbe_g128 := module:
    gbe_s0 := struct{gbe_X:gbe_c1}
    gbe_B2(gbe_X:[int]?gbe_p0(gbe_c0)):[]?gbe_p0(gbe_c0) = for (gbe_K -> gbe_V : gbe_X) { gbe_V }
    gbe_B0(gbe_X:?gbe_p0(gbe_p0(gbe_c0)), gbe_D:gbe_p0(gbe_p0(gbe_c0))):gbe_p0(gbe_p0(gbe_c0)) = if (gbe_Y := gbe_X?) then gbe_Y else gbe_D
    gbe_F2(gbe_X:?gbe_p0(gbe_c0)):any = gbe_X
    gbe_i0 := interface{gbe_M(gbe_X:gbe_p0(gbe_i0)):gbe_p0(gbe_i0)}
    gbe_p0(t:type) := class{gbe_W:int = 0}
    gbe_D3:??[int]gbe_c1 = false
    gbe_c0 := class{gbe_W:int, gbe_V:[int]gbe_c1 = map{}}
    gbe_F0(gbe_X:int):any = gbe_X
    gbe_F1(gbe_X:tuple(gbe_s0, gbe_i0)):tuple(gbe_s0, gbe_i0) = gbe_X
    gbe_O1(gbe_X:gbe_p0(gbe_c0)):int = 1
    gbe_O1(gbe_X:int):int = 2
    gbe_B1(gbe_X:gbe_p0(gbe_c0), gbe_Y:int):int = gbe_O1(gbe_X) + gbe_O1(gbe_Y)
    gbe_B3(gbe_X:[]?gbe_s0):[]gbe_s0 = for (gbe_Y : gbe_X, gbe_Z := gbe_Y?) { gbe_Z }
    gbe_c1 := class<final>(gbe_c0){gbe_V<override>:[int]gbe_c1 = map{}, gbe_M:int}

# Generated program 17:129
gbe_g129 := module:
    gbe_F0(gbe_X:[int]tuple(gbe_c0, gbe_c3), gbe_Y:tuple(int, int)):tuple(int, int) = gbe_Y
    gbe_v2(t:type) := union{gbe_Some : t, gbe_None : void}
    gbe_M2(gbe_X:[int][]gbe_c0):gbe_v2([int][]gbe_c0) = gbe_v2([int][]gbe_c0).gbe_Some(gbe_X)
    gbe_c1 := class<abstract>{}
    gbe_v0(t:type) := union{gbe_Some : t, gbe_None : void}
    gbe_B0(gbe_X:gbe_v0(tuple(int, logic))):?tuple(int, logic) =
        case (gbe_X):
            gbe_v0(tuple(int, logic)).gbe_Some(gbe_Y : tuple(int, logic)) => option{gbe_Y}
            gbe_v0(tuple(int, logic)).gbe_None() => false
    gbe_M0(gbe_X:tuple(int, logic)):gbe_v0(tuple(int, logic)) = gbe_v0(tuple(int, logic)).gbe_Some(gbe_X)
    gbe_c2 := class<final>{gbe_M:gbe_c0}
    gbe_B3(gbe_X:[]gbe_c1, gbe_Y:gbe_c1):[]gbe_c1 = gbe_X + array{gbe_Y}
    gbe_c3 := class<final>(gbe_c1){}
    gbe_i0 := interface{gbe_W(gbe_X:?gbe_c0):?gbe_c0, gbe_N(gbe_X:gbe_c1):gbe_c1}
    gbe_B4(gbe_X:gbe_c1, gbe_Y:gbe_c1, gbe_C:logic):gbe_c1 = if (gbe_C?) then gbe_X else gbe_Y
    gbe_c0 := class<final>(gbe_c1){gbe_W:gbe_c1, gbe_V(gbe_X:gbe_c0):gbe_c0 = gbe_X}
    gbe_B1(gbe_X:gbe_c1, gbe_Y:gbe_c0):tuple(gbe_c1, gbe_c0) = (gbe_X, gbe_Y)

# Generated program 17:131
gbe_g131 := module:
    gbe_F0(gbe_X:gbe_c1):gbe_c2 = gbe_X.gbe_M
    gbe_c2 := class(gbe_i1){gbe_W(gbe_X:gbe_i1):gbe_i1 = gbe_X, gbe_N<override>:int = 0, gbe_V<override>(gbe_X:gbe_c1):gbe_c1 = gbe_X}
    gbe_B1(gbe_X:[]gbe_i0):[]gbe_i0 = { gbe_Y:[]gbe_i0 = gbe_X; gbe_Y }
    gbe_F1(gbe_X:int):int = gbe_X
    gbe_F2(gbe_X:gbe_c0):gbe_c1 = gbe_X.gbe_V
    gbe_i1 := interface{gbe_V(gbe_X:gbe_c1):gbe_c1, gbe_N:int = 0}
    gbe_c0 := class<unique>{gbe_V:gbe_c1}
    (gbe_X:[int]int).gbe_E0():[int]int = gbe_X
    gbe_B0(gbe_Y:[int]int):[int]int = gbe_Y.gbe_E0()
    gbe_i0 := interface(gbe_i1){gbe_M:gbe_c1}
    gbe_c1 := class<abstract>(gbe_i1){gbe_N<override>:int, gbe_V<override>(gbe_X:gbe_c1):gbe_c1 = gbe_X, gbe_M:gbe_c2}

# Generated program 17:132
gbe_g132 := module:
    gbe_F0(gbe_X:tuple(gbe_c0, gbe_c1), gbe_Y:gbe_c2):gbe_c2 = gbe_Y
    gbe_B3(gbe_X:[int]?gbe_c2, gbe_K:int):??gbe_c2 = { if (gbe_V := gbe_X[gbe_K]) then option{gbe_V} else false }
    gbe_B0(gbe_X:[]int, gbe_Y:int):[]int = for (gbe_Z : gbe_X, gbe_Z = gbe_Y) { gbe_Z }
    gbe_c1 := class{gbe_M:[]?gbe_c0 = array{}}
    gbe_B1(gbe_X:?gbe_c1, gbe_D:gbe_c1):gbe_c1 = gbe_X? or gbe_D
    gbe_c0 := class<unique>(gbe_c1){gbe_M<override>:[]?gbe_c0 = array{}, gbe_V:gbe_c1}
    (gbe_X:int).gbe_E2():int = gbe_X
    gbe_B2(gbe_Y:int):int = gbe_Y.gbe_E2()
    gbe_c2 := class{gbe_M:gbe_c1, gbe_W:gbe_s0, gbe_V(gbe_X:gbe_c0):gbe_c0 = gbe_X}
    gbe_s0 := struct{gbe_X:gbe_c1}

# Generated program 17:133
gbe_g133 := module:
    gbe_i2 := interface(gbe_i1){}
    gbe_c0 := class<castable>(gbe_c1, gbe_i0){gbe_V(gbe_X:int):int = gbe_X, gbe_M:gbe_c0, gbe_N<override>(gbe_X:gbe_i1):gbe_i1 = gbe_X}
    gbe_q0(t:type) := interface(gbe_i1){gbe_M(gbe_X:tuple(t, t)):tuple(t, t)}
    gbe_B3(gbe_X:[]gbe_i2):[]gbe_i1 = for (gbe_Y : gbe_X) { gbe_Y }
    gbe_i1 := interface{gbe_N:??gbe_c1 = false}
    gbe_F0(gbe_X:gbe_c0):gbe_c0 = gbe_X.gbe_M
    gbe_i0 := interface{gbe_N(gbe_X:gbe_i1):gbe_i1}
    gbe_O1(gbe_X:gbe_q0(logic)):int = 1
    gbe_O1(gbe_X:int):int = 2
    gbe_B1(gbe_X:gbe_q0(logic), gbe_Y:int):int = gbe_O1(gbe_X) + gbe_O1(gbe_Y)
    gbe_s0 := struct{gbe_X:gbe_c1}
    gbe_B2(gbe_X:[]gbe_c0):[]gbe_c0 = for (gbe_Y : gbe_X) { gbe_Y }
    gbe_c1 := class{}
    gbe_v0(t:type) := union{gbe_Some : t, gbe_None : void}
    gbe_B0(gbe_X:gbe_v0(int)):?int =
        case (gbe_X):
            gbe_v0(int).gbe_Some(gbe_Y : int) => option{gbe_Y}
            gbe_v0(int).gbe_None() => false
    gbe_M0(gbe_X:int):gbe_v0(int) = gbe_v0(int).gbe_Some(gbe_X)

# Generated program 17:134
gbe_g134 := module:
    gbe_i0 := interface{gbe_M(gbe_X:?int):?int}
    gbe_p0(t:type) := class(gbe_i0){gbe_W:t, gbe_M<override>(gbe_X:?int):?int = gbe_X}
    gbe_F2(gbe_X:int):int = gbe_X
    gbe_O1(gbe_X:gbe_p0(logic)):int = 1
    gbe_O1(gbe_X:int):int = 2
    gbe_B1(gbe_X:gbe_p0(logic), gbe_Y:int):int = gbe_O1(gbe_X) + gbe_O1(gbe_Y)
    gbe_i2 := interface(gbe_i0){gbe_W(gbe_X:gbe_i1):gbe_i1}
    gbe_i1 := interface{gbe_W:type{_(:gbe_i0):[]int}, gbe_M:[int]gbe_c0}
    gbe_F1(gbe_X:gbe_c0):gbe_c0 = gbe_X
    gbe_a0 := gbe_i0
    gbe_F0(gbe_X:gbe_p0([int]gbe_i2), gbe_Y:?int):?int = gbe_X.gbe_M(gbe_Y)
    gbe_B0(gbe_X:[]gbe_c0, gbe_Y:[int]int):[][int]int = for (gbe_Z : gbe_X) { gbe_Z.gbe_W(gbe_Y) }
    gbe_c0 := class<unique>{gbe_N(gbe_X:[]gbe_i0):[]gbe_i0 = gbe_X, gbe_V:gbe_p0([]gbe_c0), gbe_W(gbe_X:[int]int):[int]int = gbe_X}

# Generated program 17:136
gbe_g136 := module:
    gbe_p1(t:type) := class<abstract>{}
    gbe_B2(gbe_X:?gbe_c1, gbe_D:gbe_c1):gbe_c1 = if (gbe_Y := gbe_X?) then gbe_Y else gbe_D
    gbe_c0 := class<unique>(gbe_p1([]gbe_c0)){gbe_W:gbe_p1(gbe_c2), gbe_V:int = 0, gbe_N(gbe_X:gbe_c3):gbe_c3 = gbe_X}
    gbe_q0(t:type) := interface{gbe_M:gbe_p1([int]gbe_s0)}
    gbe_c1 := class<abstract>(gbe_c2){gbe_V:gbe_q0(gbe_q0(int))}
    gbe_F0(gbe_X:[]gbe_c3):[]gbe_c3 = gbe_X
    gbe_a0 := gbe_c1
    gbe_s0 := struct{gbe_X:gbe_c2}
    gbe_p0(t:type) := class(gbe_c2, gbe_q0(gbe_c1)){gbe_N:gbe_q0(t), gbe_W:gbe_q0(gbe_q0(gbe_c1)), gbe_M<override>:gbe_p1([int]gbe_s0)}
    gbe_B1(gbe_X:gbe_c1, gbe_Y:gbe_c2, gbe_C:logic):gbe_c2 = if (gbe_C?) then gbe_X else gbe_Y
    gbe_D3:?gbe_c3 = false
    gbe_w0 := union{gbe_A : [int][]gbe_c2, gbe_B : [int]gbe_c3}
    gbe_M0(gbe_X:[int][]gbe_c2, gbe_Y:[int]gbe_c3, gbe_C:logic):gbe_w0 = if (gbe_C?) then gbe_w0.gbe_A(gbe_X) else gbe_w0.gbe_B(gbe_Y)
    gbe_c3 := class<final>(gbe_p1(gbe_c0)){gbe_M:gbe_p1(gbe_s0)}
    gbe_a1 := tuple(int, gbe_c0)
    gbe_F2(gbe_X:int):any = gbe_X
    gbe_c2 := class<unique>(gbe_p1(int)){}
    gbe_F1(gbe_X:gbe_p0(gbe_p1(gbe_c0))):gbe_q0(gbe_q0(gbe_c1)) = gbe_X.gbe_W

# Generated program 17:137
gbe_g137 := module:
    gbe_B0(gbe_X:gbe_c1):gbe_c1 = { gbe_Y:gbe_c1 = gbe_X; gbe_Y }
    gbe_B2(gbe_X:?int, gbe_D:int):int = if (gbe_Y := gbe_X?) then gbe_Y else gbe_D
    gbe_D2:?gbe_i0 = false
    gbe_a0 := []gbe_c1
    gbe_F0(gbe_X:tuple(?gbe_i0, [int]int)):any = gbe_X
    gbe_c1 := class<abstract>{}
    gbe_i0 := interface{gbe_V:gbe_a0, gbe_W:gbe_c0, gbe_M:int}
    gbe_D1:?tuple(gbe_p0(gbe_c0), gbe_a0) = false
    gbe_c0 := class{gbe_N(gbe_X:gbe_c0):gbe_c0 = gbe_X, gbe_W:int, gbe_M:?gbe_a0 = false}
    gbe_p0(t:type) := class<abstract>{gbe_M(gbe_X:int):int = gbe_X, gbe_N:gbe_i0, gbe_W(gbe_X:gbe_c0):gbe_c0 = gbe_X}
    gbe_B4(gbe_X:?tuple(gbe_a0, gbe_c1), gbe_D:tuple(gbe_a0, gbe_c1)):tuple(gbe_a0, gbe_c1) = if (gbe_Y := gbe_X?) then gbe_Y else gbe_D
    gbe_B1(gbe_X:[int]int):[]int = for (gbe_K -> gbe_V : gbe_X) { gbe_V }
    gbe_B3(gbe_X:?gbe_i0, gbe_D:gbe_i0):gbe_i0 = if (gbe_Y := gbe_X?) then gbe_Y else gbe_D

# Generated program 17:138
gbe_g138 := module:
    gbe_c1 := class<castable>(gbe_c2){gbe_M<override>:gbe_c0, gbe_W<override>(gbe_X:[]gbe_c0):[]gbe_c0 = gbe_X, gbe_N(gbe_X:gbe_c2):gbe_c2 = gbe_X}
    gbe_F0(gbe_X:[]int):[]int = gbe_X
    gbe_a0 := []int
    gbe_c2 := class<abstract>{gbe_V:[int]gbe_a0 = map{}, gbe_W(gbe_X:[]gbe_c0):[]gbe_c0, gbe_M:gbe_c0}
    gbe_c0 := class<final>{}
    gbe_B0(gbe_X:gbe_q0(int), gbe_Y:gbe_q0(gbe_c1)):tuple(gbe_q0(int), gbe_q0(gbe_c1)) = (gbe_X, gbe_Y)
    gbe_q0(t:type) := interface{gbe_V:[int][int]gbe_c1, gbe_N(gbe_X:int):int, gbe_M:t}
    gbe_B1(gbe_X:gbe_c1):?gbe_c1 = { if (gbe_Y := gbe_c1[gbe_X]) then option{gbe_Y} else false }

# Generated program 17:139
gbe_g139 := module:
    gbe_i0 := interface{gbe_M:gbe_c0}
    gbe_F0(gbe_X:?gbe_p0(gbe_c0)):?gbe_p0(gbe_c0) = gbe_X
    gbe_i1 := interface(gbe_q1(gbe_c2)){gbe_N:[]gbe_q1(gbe_i0)}
    gbe_q1(t:type) := interface(gbe_i0){gbe_V(gbe_X:t):t, gbe_W(gbe_X:[]gbe_c3):[]gbe_c3}
    gbe_B0():gbe_c2 = gbe_c2{}
    gbe_c3 := class<castable>(gbe_c0){}
    gbe_F2(gbe_X:[]gbe_c1, gbe_Y:[]gbe_c1):[]any = if (gbe_Y.Length > 0) then gbe_X else gbe_Y
    gbe_c0 := class(gbe_c1){}
    gbe_c2 := class{}
    gbe_q0(t:type) := interface(gbe_i0){}
    gbe_v3(t:type) := union{gbe_Some : t, gbe_None : void}
    gbe_B3(gbe_X:gbe_v3([]int)):?[]int =
        case (gbe_X):
            gbe_v3([]int).gbe_Some(gbe_Y : []int) => option{gbe_Y}
            gbe_v3([]int).gbe_None() => false
    gbe_M3(gbe_X:[]int):gbe_v3([]int) = gbe_v3([]int).gbe_Some(gbe_X)
    gbe_p0(t:type) := class(gbe_c2, gbe_i0){gbe_W(gbe_X:gbe_p0(t)):gbe_p0(t) = gbe_X, gbe_M<override>:gbe_c0, gbe_N:gbe_p0(t)}
    gbe_B4(gbe_X:tuple(int, gbe_c2)):int = gbe_X(0)
    gbe_B1(gbe_X:[int]?gbe_i1, gbe_K:int):??gbe_i1 = { if (gbe_V := gbe_X[gbe_K]) then option{gbe_V} else false }
    gbe_B2(gbe_X:gbe_c2):gbe_c3 = gbe_c3{gbe_M := gbe_X}
    gbe_c1 := class{gbe_N(gbe_X:gbe_c1):gbe_c1 = gbe_X, gbe_M:gbe_c2}
    gbe_F1(gbe_X:gbe_c1, gbe_Y:gbe_c1):gbe_c1 = gbe_X.gbe_N(gbe_Y)

# Generated program 17:141
gbe_g141 := module:
    gbe_c1 := class<unique>(gbe_i1){gbe_M<override>(gbe_X:gbe_i1):gbe_i1 = gbe_X, gbe_N<override>(gbe_X:gbe_c2):gbe_c2 = gbe_X}
    gbe_B0(gbe_X:[]gbe_i1, gbe_N:int):[]gbe_i1 = for (gbe_I -> gbe_Y : gbe_X, gbe_I > gbe_N) { gbe_Y }
    gbe_s0 := struct{gbe_X:?int}
    gbe_F0(gbe_X:?tuple(gbe_i1, gbe_c1), gbe_Y:int):any = gbe_Y
    gbe_c0 := class(gbe_c2, gbe_i1){gbe_N<override>(gbe_X:gbe_c2):gbe_c2 = gbe_X, gbe_M<override>(gbe_X:gbe_i1):gbe_i1 = gbe_X}
    gbe_q0(t:type) := interface(gbe_i1){}
    gbe_i1 := interface(gbe_i0){gbe_N(gbe_X:gbe_c2):gbe_c2, gbe_M(gbe_X:gbe_i1):gbe_i1, gbe_W:[]?gbe_c1}
    gbe_a0 := gbe_c2
    gbe_c3 := class<castable>{gbe_N(gbe_X:gbe_c3):gbe_c3 = gbe_X, gbe_V:tuple(gbe_c2, gbe_c1), gbe_M:gbe_c3}
    gbe_B1(gbe_X:[]gbe_c1, gbe_Y:[]gbe_c1, gbe_C:logic):[]gbe_c1 = if (gbe_C?) then gbe_X else gbe_Y
    gbe_c2 := class<abstract>(gbe_i0){}
    gbe_F1(gbe_X:gbe_c0):gbe_c0 = gbe_X
    gbe_i0 := interface{}

# Generated program 17:142
gbe_g142 := module:
    gbe_B2(gbe_X:int):int = { var gbe_Y:int = gbe_X; set gbe_Y = gbe_X; gbe_Y }
    gbe_c0 := class{gbe_M(gbe_X:[int]gbe_i2):[int]gbe_i2 = gbe_X, gbe_N(gbe_X:gbe_i1):gbe_i1 = gbe_X}
    gbe_a0 := []tuple(gbe_i2, gbe_i0)
    gbe_F1(gbe_X:gbe_p0(tuple(gbe_i1, int)), gbe_Y:gbe_i1):gbe_i1 = gbe_X.gbe_N(gbe_Y)
    gbe_B1(gbe_X:gbe_i2, gbe_Y:gbe_i2, gbe_C:logic):gbe_i2 = if (gbe_C?) then gbe_X else gbe_Y
    gbe_i0 := interface(gbe_i1){}
    gbe_i1 := interface(gbe_i2){}
    gbe_B0(gbe_X:gbe_c1, gbe_Y:gbe_c0):tuple(gbe_c1, gbe_c0) = (gbe_X, gbe_Y)
    gbe_F0(gbe_X:gbe_i1):any = gbe_X
    gbe_p0(t:type) := class(gbe_c0){gbe_V:t}
    gbe_c1 := class<castable>{gbe_M(gbe_X:gbe_i2):gbe_i2 = gbe_X, gbe_V:[int]int = map{}}
    gbe_i2 := interface{gbe_V:gbe_c1, gbe_M(gbe_X:tuple(int, gbe_a0)):tuple(int, gbe_a0), gbe_W:[]gbe_c0 = array{}}
    gbe_F2(gbe_X:u where u:subtype(gbe_i0)):gbe_i0 = gbe_X
    gbe_s0 := struct{gbe_X:gbe_c1}
    gbe_a1 := gbe_i2
