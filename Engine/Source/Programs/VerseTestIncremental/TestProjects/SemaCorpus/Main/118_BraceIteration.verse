# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# `for{..}` and `first{..}` with expressions and no body clause: the result is the last expression, or the tuple of the expressions between commas; of an expression that defines a variable, as `X : Xs`, `X := A..B` or `Key -> X : M`, the variable, else the value of the expression; in the scope of a function with an unnamed parameter, in a block, in both branches of an `if`, nested in one another, as the default of a module's and of a class's data and in a method. `(local:)` on the variable of an iteration. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

BriLast(Xs:[]int):[]int = for{X : Xs; X + 1}
BriVariable(Xs:[]int):[]int = for{X : Xs}
BriValue(Xs:[]int):[]int = for{I -> X : Xs}
BriRangeVariable():[]int = for{X := 1..3}
BriRange():[]int = for{1..3}
BriTuple(Xs:[]int):[]tuple(int, int) = for{X : Xs, X + 1}
BriTupleDefinition(Xs:[]int):[]tuple(int, int, int) = for{X : Xs, Y := X + 1, Y * 2}
BriTwoInBlock(Xs:[]int):[]int =
    Ys := for{X : Xs; X + 1}
    for{Y : Ys; Y > 0; Y * 2}
BriUnnamedParameter(Xs:[]int, :int):[]int = for{X : Xs; X + 1}
BriNested(Xs:[]int):[][]int = for{X : Xs; for{Y : Xs; X + Y}}
BriLastDefinition(Xs:[]int):[]int = for{X : Xs; Y := X + 1}
BriBranches(Xs:[]int):[]int = if (Xs.Length > 0) { for{X : Xs; X + 1} } else { for{X : Xs; X + 2} }
BriFirst(Xs:[]int)<decides><transacts>:int = first{X : Xs; X > 0}
BriFirstVariable(Xs:[]int)<decides><transacts>:int = first{X : Xs}
BriFirstTuple(Xs:[]int)<decides><transacts>:tuple(int, int) = first{X : Xs, X + 0}
BriFirstInIf(Xs:[]int)<transacts>:int = if (R := first{X : Xs; X > 0}) { R } else { 0 }
BriBlock(Xs:[]int):[]int = for{X : Xs; block{X}}
BriIf(Xs:[]int):[]int = for{X : Xs; if (X > 0) {X} else {0}}
BriFilterLast(Xs:[]int):void = for{X : Xs; X > 0}
BriFailable(Xs:[]int):[]int = for{Xs[0]}
BriMap(M:[string]int):[]int = for{K -> V : M}
BriLocalQualifier(Xs:[]int):[]int = for{(local:)X : Xs}
BriLocalQualifierTwoClauses(Xs:[]int):[]int = for((local:)X : Xs) { (local:)X }
BriModuleData:[]int = for{X : array{1, 2}; X + 1}

bri_class := class:
    Ys:[]int = for{X : array{1, 2}; X + 1}
    BriMethod(Xs:[]int):[]int = for{X : Xs; X + 1}

BriTypeParameter(t:type, Xs:[]t):[]int = for{X : Xs; 1}
BriUnnamedParameters(:int, :int, Xs:[]int):[]int = for{X : Xs; X + 1}
BriNestedAfterUnnamed(:int):[]int = for{X : for{1..2}; 0}
BriRangeTuple(Xs:[]int):[]tuple(int, int) = for{X : Xs, 1..3}
BriDefaultTwoClauses(Xs:[]int, ?N:[]int = for(X : array{1}) { X }):[]int = for{X : N; X + 1}
