# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# A function with no return type whose body is a type expression: a parametric type that is no class. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`, but those of the last part, which it lists as `expected`.

# The body is the type: a type former of the type parameters, or one of them
NrtArray(t:type) := []t
NrtOption(t:type) := ?t
NrtMap(t:type) := [int]t
NrtPair(t:type, u:type) := tuple(t, []u)
NrtFunction(t:type) := t->int
NrtSelf(t:type) := t

# With access specifiers
NrtPublic<public>(t:type) := []t
NrtInternal<internal>(t:type) := ?t

# A call is the type the body denotes, with the arguments for the type parameters: of a parameter and of a return type,
# in a type former and as the argument of another call
NrtLength(X:NrtArray(int)):int = X.Length
NrtCall(G:NrtFunction(float)):int = G(1.0)
NrtReturn(X:[]int):NrtArray(int) = X
NrtGeneric(A:t where t:type):NrtArray(t) = array{A}
NrtUnwrap(X:NrtOption(int))<decides>:int = X?
NrtFirst(X:NrtPair(int, float)):int = X(0)
NrtLookup(X:NrtMap(float), Key:int)<decides>:float = X[Key]
NrtSame(X:NrtSelf(int)):int = X
NrtRows(X:[]NrtArray(int)):int = X.Length
NrtGrid(X:NrtArray(NrtArray(int))):int = X.Length

# An alias of a call
nrt_alias := NrtArray(int)
NrtAliased:nrt_alias = array{1}

# In a body: the type of a local, and the value of the function
NrtLocal():[]int =
    X:NrtArray(int) = array{1}
    X

NrtLocals():int =
    A:NrtOption(int) = false
    B:NrtPair(int, float) = (1, array{1.0})
    C:NrtMap(float) = map{1 => 1.0}
    B(0)

# In the body of another: of a class of a parametric type
nrt_box(t:type) := class{Value:t}
NrtBoxes(t:type) := []nrt_box(t)
NrtCount():int =
    X:NrtBoxes(int) = array{}
    X.Length

# In a module, and of one
nrt_module := module:
    NrtInner<public>(t:type) := []t
    NrtInnerLength<public>(X:NrtInner(int)):int = X.Length
NrtOuterLength(X:nrt_module.NrtInner(int)):int = X.Length

# What follows differs from the legacy compiler in ways `semacompare Main` lists as `expected`, each for the flow types the
# legacy compiler makes of a call. The facts of what is above are `same`.

# A call in the body of another: the legacy compiler prints both types of the type of types
NrtNested(t:type) := NrtArray(NrtOption(t))
NrtNestedLength(X:NrtNested(int)):int = X.Length

# Definitions with the type of one call: the legacy compiler has a type of its own for each
NrtFirstData:NrtArray(float) = array{}
NrtSecondData:NrtArray(float) = array{}
NrtPlainData:[]float = array{}
nrt_holder := class:
    First:NrtOption(float) = false
    Second:NrtOption(float) = false
