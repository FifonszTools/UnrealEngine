# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Unions that are the bodies of functions with no parameters.

pu_plain() := union{PuA:int, PuB:logic}
PuData:?pu_plain() = false
PuParam(X:pu_plain()):int = 0
pu_self() := union{PuC:int, PuD:?pu_self()}
pu_first() := union{PuE:int, PuF:[]pu_second()}
pu_second() := union{PuG:int, PuH:?pu_first()}
pu_comparable(t:subtype(comparable)) := class{}
PuComparable:?pu_comparable(pu_plain()) = false
PuMake:pu_plain() = pu_plain().PuA(1)
pu_in_class() := class{PuX:?pu_plain() = false}
pu_of_class() := union{PuI:pu_names_union()}
pu_names_union() := class{PuY:?pu_of_class() = false}
pu_direct() := union{PuJ:pu_direct()}
PuEqual(X:pu_plain(), Y:pu_plain())<decides>:void = X = Y
PuReturn():pu_plain() = pu_plain().PuB(false)
PuAny(X:pu_plain()):any = X
pu_floats() := union{PuK:int, PuL:float}
PuUp(X:pu_floats()):comparable = X
pu_inner() := union{PuM:int}
pu_outer() := union{PuN:int, PuO:pu_inner()}
PuWrap(X:pu_inner()):pu_outer() = pu_outer().PuO(X)
