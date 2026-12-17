# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# `if`, `for` and `case` beside the type of a declaration, where they are implemented: in the default of a named parameter, in the default of data of a class and in the body of a function whose return type is a `type{..}`. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

FbtForDefault(?X:[]int = for (I := 0..1) {I}):int = 1
fbt_case_default := class{X:int = case(1) {1 => 2; _ => 3}}
FbtTarget():int = 1
FbtCaseBody(X:int):type{_():int} = case(X) {0 => FbtTarget; _ => FbtTarget}
FbtDefaultOfParameter(X:int, ?Y:int = X + 1):int = Y
FbtIfBody(X:int):type{_():int} = if (X > 0) {FbtTarget} else {FbtTarget}
