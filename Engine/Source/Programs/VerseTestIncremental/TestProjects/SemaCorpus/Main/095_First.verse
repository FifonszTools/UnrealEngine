# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# `first`: of a generator and filters, in each way to write its two clauses; its value is the value of its body, of the type that is required; a range, a map and a filter before the generator; where its failure is handled; as a statement, nested, and in a method. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

FirstPasses()<transacts><decides>:void = {}

FirstThing()<transacts><decides>:int = 2

# `first` of a generator and a filter: its value is the value of the body, and it fails
FirstIndex(X:int, Xs:[]int)<transacts><decides>:int =
    first(I->Y:Xs; X = Y){I}

FirstDo(X:int, Xs:[]int)<transacts><decides>:int =
    first:
        I->Y:Xs
        X = Y
    do:
        I

FirstDot(X:int, Xs:[]int)<transacts><decides>:int =
    first(I->Y:Xs; X = Y). I

FirstColon(Xs:[]int)<transacts><decides>:int =
    first(Y:Xs; Y > 2):
        Z := Y * 2
        Z + 1

FirstEmptyBody(X:int, Xs:[]int)<decides>:void =
    first(I->Y:Xs; X = Y){}

# The body has the type that is required, not that of an element
FirstFloat(Xs:[]int)<transacts><decides>:float =
    first(Y:Xs; Y > 2){1.5}

FirstArray(Xs:[]int)<transacts><decides>:[]int =
    first(Y:Xs; Y > 2){array{Y}}

FirstTuple(Xs:[]int, Ys:[]int)<transacts><decides>:tuple(int, int) =
    first(X:Xs; Y:Ys; X = Y){(X, Y)}

# A range, a map, and a filter before the generator
FirstRange()<transacts><decides>:int =
    first(FirstPasses[], I := 1..3){I}

FirstBinding()<transacts><decides>:int =
    first(Thing := FirstThing[]; I := Thing..Thing + 2){Thing * 10 + I}

FirstMap(Ms:[string]int)<transacts><decides>:string =
    first(K->V:Ms; V > 2){K}

FirstFilterLocal(Xs:[]int)<transacts><decides>:int =
    first(Y:Xs; Z := Y + 1; Z > 3){Z}

# A body that fails
FirstBodyFails(Xs:[]int)<transacts><decides>:int =
    first(X:Xs){X > 2}

# Where its failure is handled
FirstInCondition(Xs:[]int)<transacts>:int =
    if (R := first(Y:Xs; Y > 2){Y}):
        R
    else:
        0

FirstOption(Xs:[]int)<transacts>:?int =
    option{first(Y:Xs){Y + 1}}

FirstOr(Xs:[]int)<transacts>:int =
    first(Y:Xs){Y} or 0

# As a statement, twice, with the same names, and nested
FirstStatements(Xs:[]int)<transacts><decides>:void =
    first(Y:Xs){Y}
    first(Y:Xs){Y}

FirstNested(Xs:[]int)<transacts><decides>:int =
    first(Y:Xs):
        first(Z:Xs; Z > Y){Z}

FirstWithFor(Xs:[]int)<transacts><decides>:int =
    first(X:Xs){for (Y:Xs){Y}; X}

first_c := class:
    Xs:[]int = array{}

    Method()<transacts><decides>:int =
        first(Y:Xs; Y > 2){Y}
