# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# `.Length` of an array and of a map, which is a call of a function of the Verse module: of a parameter, a literal, a string, a `var`, a member, an element, the value of an option and the sum of two arrays; as an operand, an argument, a local's value and the bound of a range. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

len_class := class:
    Items:[]int = array{}
    var Names:[]string = array{}
    Table:[string]int = map{}
    Count():int = Items.Length
    TableCount():int = Table.Length

LenOfArray(A:[]int):int = A.Length
LenOfMap(M:[int]int):int = M.Length
LenOfString(S:string):int = S.Length
LenOfLiteral():int = array{1, 2, 3}.Length
LenOfMapLiteral():int = map{1 => 2}.Length
LenOfStringLiteral():int = "abc".Length
LenPlus(A:[]int):int = A.Length + 1
LenOfElement(A:[][]int)<decides><transacts>:int = A[0].Length
LenOfVar():int =
    var A:[]int = array{1}
    A.Length
LenOfVarMap():int =
    var M:[int]int = map{}
    M.Length
LenOfMember(X:len_class):int = X.Items.Length
LenOfVarMember(X:len_class)<reads>:int = X.Names.Length
LenLocal(A:[]int):int =
    N := A.Length
    N
LenCompared(A:[]int):logic = logic{A.Length > 0}
LenOfParametric(A:[]t where t:type):int = A.Length
LenOfSum(A:[]int, B:[]int):int = (A + B).Length
LenOfOption(A:?[]int)<decides><transacts>:int = A?.Length
LenTaken(N:int):int = N
LenAsArgument(A:[]int):int = LenTaken(A.Length)
LenInRange(A:[]int):int =
    for (I := 0..A.Length - 1) { I }
    A.Length
