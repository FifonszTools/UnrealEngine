# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# A type that is called on a value: `c[X]`, the cast that may fail, of a class, an interface, `int` and `float`, of a parameter whose type is a `castable_subtype` and of a local that is one of two classes; and `c(X)`, the call that takes a value the type has and cannot fail. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

cst_base := class {}
cst_iface := interface {}
cst_mid := class(cst_base, cst_iface) {}
cst_leaf := class(cst_mid) {}
cst_other := class(cst_base) {}
cst_struct := struct {}
cst_unique := class<unique><castable>() {}

# A cast that may fail, of a class and of an interface
CstDown(X:cst_base)<decides><transacts>:cst_mid = cst_mid[X]
CstToInterface(X:cst_base)<decides><transacts>:cst_iface = cst_iface[X]
CstFromInterface(X:cst_iface)<decides><transacts>:cst_mid = cst_mid[X]
CstUp(X:cst_leaf)<decides><transacts>:cst_base = cst_base[X]
CstInCondition(X:cst_base):int = if (Y := cst_mid[X]) then 1 else 2
CstOfArchetype()<decides><transacts>:cst_base = cst_base[cst_leaf{}]
CstIntOfInt(X:int)<decides><transacts>:int = int[X]
CstFloatOfFloat(X:float)<decides><transacts>:float = float[X]

# A call that cannot fail
CstWiden(X:cst_mid):cst_base = cst_base(X)
CstWidenToInterface(X:cst_mid):cst_iface = cst_iface(X)
CstSameClass(X:cst_mid):cst_mid = cst_mid(X)
CstOfStruct(X:cst_struct):cst_struct = cst_struct(X)
CstIntOf():int = int(0)
CstFloatOf():float = float(0.0)
CstLogicOf():logic = logic(false)
CstVoidOfInt():void = void(0)
CstVoidOfString():void = void("0")
CstAnyOf(X:cst_base):any = any(X)
CstComparableOf(X:int):comparable = comparable(X)
CstNested(X:cst_leaf):cst_base = cst_base(cst_mid(X))
CstInArgument(X:cst_leaf):cst_base = CstWiden(cst_mid(X))
CstInLocal(X:cst_leaf):cst_base =
    Y := cst_mid(X)
    Y

# In the value of a data definition
CstDataInt:int = int(5)
CstDataFloat:float = float(1.5)
cst_holder := class:
    Member:int = int(7)
    Other:cst_base = cst_base(cst_mid{})

# Through a parameter whose type is a type of types
CstThroughCastable(T:castable_subtype(cst_base), X:cst_base)<decides><transacts>:cst_base = T[X]
CstThroughCastableInterface(T:castable_subtype(cst_iface), X:cst_base)<decides><transacts>:cst_iface = T[X]
CstCalledWithClass(X:cst_base)<decides><transacts>:cst_base = CstThroughCastable[cst_mid, X]

# Through a parameter that the result type names
CstThroughTypeParameter(t:castable_subtype(cst_base), X:cst_base)<decides><transacts>:t = t[X]

# Through a local that is one of two classes
CstThroughLocal(X:cst_base):int =
    T := if (true?) then cst_leaf else cst_other
    if (Y := T[X]) then 1 else 2

# Through a `var`
CstThroughVar(X:cst_base)<decides><transacts>:cst_base =
    var T:castable_subtype(cst_base) = cst_mid
    T[X]

# The result of a cast that is compared
CstCompared(query_type:castable_subtype(cst_unique))<decides><transacts>:void =
    NewEntity:cst_unique = cst_unique{}
    NewEntity2:cst_unique = cst_unique{}
    query_type[NewEntity] = NewEntity2
