# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Data typed by a call of a type function written in a body, whose value is a macro call: an array, an option, a map, a block, an archetype, `for` and `if`.

mv_class := class {}
mv_struct := struct {}
mv_enum := enum {A}
mv_concrete := class<concrete> { A:int = 1 }
mv_type(u:type) := u

MvArray():void =
    d(u:type) := u
    Y:d([]int) = array{1}

MvArchetype():void =
    d(u:type) := u
    Y:d(mv_class) = mv_class{}

MvOption():void =
    d(u:type) := u
    Y:d(?int) = option{1}

MvMap():void =
    d(u:type) := u
    Y:d([int]int) = map{1 => 2}

MvBlock():void =
    d(u:type) := u
    Y:d(int) = block{1}

MvStruct():void =
    d(u:type) := u
    Y:d(mv_struct) = mv_struct{}

MvEnum():void =
    d(u:type) := u
    Y:d(mv_enum) = mv_enum.A

MvArchetypeWithValue():void =
    d(u:type) := u
    Y:d(mv_concrete) = mv_concrete{A := 2}
    Z:int = Y.A

MvArrayOfClass():void =
    d(u:type) := u
    Y:d([]mv_class) = array{mv_class{}}

MvModuleTypeFunction():void =
    Y:mv_type(mv_class) = mv_class{}

MvArrayRead()<decides><transacts>:int =
    d(u:type) := u
    Y:d([]int) = array{1}
    Y[0]

MvVar():void =
    d(u:type) := u
    var Y:d([]int) = array{1}
    set Y = array{2}

MvOptionOfVariable():void =
    d(u:type) := ?u
    Y:d(int) = option{1}

MvNoParameter():void =
    d() := []int
    Y:d() = array{1}

MvNoParameterOptionOfClass():void =
    d() := ?mv_class
    Y:d() = option{mv_class{}}

MvFor():void =
    d(u:type) := u
    Y:d([]int) = for (X:array{1}) {X}

MvIf():void =
    d(u:type) := u
    Y:d(int) = if (true?) {1} else {2}
