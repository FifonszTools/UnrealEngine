# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Functions written in a body, in a package whose Verse path is one of Epic's, where they are supported: a function that reads a parameter and a local of the function it is in, one that calls another, overloads, a function in a block and in a branch, a function in a function written in a body, one whose body is a block with locals, in a method, where it reads a member, one that fails, one passed as a value, and uses of the deprecated definitions of `105_Deprecated.verse` in the signature and in the body of one, each of which is the warning 2009 on both sides.
# Then a parameter with no name, `suspends`, and a body that is one definition, one `for{..}`, one `first{..}` or one `if`. Then the qualifier `(local:)` on the name of the function, and a parameter that is a function.

NfReadsParameter(X:int):int =
    Add(Y:int):int = X + Y
    Add(2)

NfReadsLocal(X:int):int =
    Base:int = X * 2
    Add(Y:int):int = Base + Y
    Add(1) + Add(2)

NfCallsAnother(X:int):int =
    Double(Y:int):int = Y * 2
    Quadruple(Y:int):int = Double(Double(Y))
    Quadruple(X)

NfOverloads(X:int, F:float):int =
    Pick(Y:int):int = Y
    Pick(Y:float):int = 0
    Pick(X) + Pick(F)

NfSeveralParameters(X:int):int =
    Sum(A:int, B:int, C:int):int = A + B + C
    Sum(X, 1, 2)

NfNoParameters():int =
    One():int = 1
    One() + One()

NfInBlock(X:int):int =
    block:
        Inner(Y:int):int = Y + X
        Inner(1)

NfInBranch(X:int):int =
    if (X > 0):
        Positive(Y:int):int = Y + 1
        Positive(X)
    else:
        Negative(Y:int):int = Y - 1
        Negative(X)

NfNested(X:int):int =
    Outer(Y:int):int =
        Inner(Z:int):int = X + Y + Z
        Inner(3)
    Outer(2)

NfBlockBody(X:int):int =
    Compute(Y:int):int =
        Twice:int = Y * 2
        Thrice:int = Y * 3
        Twice + Thrice
    Compute(X)

nf_class := class:
    NfField:int = 4
    NfMethod(X:int):int =
        AddField(Y:int):int = NfField + Y
        AddField(X)

NfFails(X:int)<decides><transacts>:int =
    Positive(Y:int)<decides><transacts>:int =
        Y > 0
        Y
    Positive[X]

NfAsValue(X:int):int =
    Increment(Y:int):int = Y + 1
    Function:type{_(:int):int} = Increment
    Function(X)

NfVoid(X:int):void =
    Nothing(Y:int):void = {}
    Nothing(X)

# Uses of deprecated definitions
NfDeprecatedSignature():void =
    Typed(C:dpr_class):?dpr_struct = false
    Typed(dpr_class{})

NfDeprecatedBody():int =
    Reads():int = DprFunction() + DprData
    Reads()

# A parameter with no name
NfUnnamed(X:int):int =
    First(Y:int, :int):int = Y
    Ignores(:int, :float):int = 0
    First(X, 1) + Ignores(X, 1.0)

# `suspends`
NfSuspends(X:int)<suspends>:int =
    Waits(Y:int)<suspends>:int = Y
    Inner(Y:int)<suspends>:int =
        Deeper(Z:int)<suspends>:int = Z + Y
        Deeper(Y)
    Waits(X) + Inner(1)

NfSpawned(X:int):void =
    Runs(Y:int)<suspends>:void = {}
    spawn{Runs(X)}

NfSync(X:int)<suspends>:tuple(int, int) =
    One(Y:int)<suspends>:int = Y
    Two(Y:int)<suspends>:int = Y + 1
    sync:
        One(X)
        Two(X)

# A body that is one definition or one `for{..}`: a local and a generated name of the nested function's own scope
NfOneDefinition(X:int):void =
    Defines(Y:int):void =
        Z := Y + 1
    Typed(Y:int):int =
        Z:int = Y + 1
    Variable(Y:int):void =
        var Z:int = Y
    Nested(Y:int):void =
        Inner(Z:int):int = Z
    Defines(X)
    Typed(X)
    Variable(X)
    Nested(X)

NfBraceFor(Xs:[]int):[]int =
    As := for{X : Xs}
    Copies(Ys:[]int):[]int = for{Y : Ys}
    Filters(Ys:[]int):[]int = for{Y : Ys; Y > 0}
    Unnamed(Ys:[]int, :int):[]int = for{Y : Ys}
    Deep(Ys:[]int):[]int =
        Deeper(Zs:[]int):[]int = for{Z : Zs}
        Deeper(Ys)
    Twice(Ys:[]int):[]int =
        Bs := for{Y : Ys}
        for{B : Bs}
    Copies(As) + Filters(Xs) + Unnamed(Xs, 1) + Deep(Xs) + Twice(Xs)

NfBraceFirst(Xs:[]int)<decides><transacts>:int =
    Finds(Ys:[]int)<decides><transacts>:int = first{Y : Ys; Y > 0}
    Finds[Xs]

NfOneIf(X:int):string =
    Says(Y:int):string = if (Y > 0) then "some" else "none"
    Says(X)

# The qualifier `(local:)` on the name, and on a use
NfLocalQualifier(X:int):int =
    (local:)Add(Y:int):int = Y + X
    Plain(Y:int):int = Y
    Add(X) + (local:)Add(1) + (local:)Plain(X)

NfLocalQualifierModule(Y:float):int = 0
NfLocalQualifierOverload(X:int):int =
    (local:)NfLocalQualifierModule(Y:int):int = Y
    NfLocalQualifierModule(X) + NfLocalQualifierModule(1.0) + (local:)NfLocalQualifierModule(X)

NfLocalQualifierInBlock(X:int):int =
    block:
        (local:)Add(Y:int):int = Y
        Add(X)

# A parameter that is a function of one parameter with no name
NfFunctionParameter(X:int):int =
    Applies(H(:int):int, Y:int):int = H(Y)
    Last(Y:int, H(:int):int):int = H(Y)
    Fails(H(:int)<transacts><decides>:int, Y:int)<transacts><decides>:int = H[Y]
    Twice(H(:int):int, Y:int):int =
        Both(Z:int):int = H(H(Z))
        Both(Y)
    Adds(Z:int):int = Z + X
    Positive(Z:int)<transacts><decides>:int = Z > 0
    Applies(Adds, X) + Last(X, Adds) + Twice(Adds, X) + (Fails[Positive, X] or 0)

# A parameter that is a function of no parameter and of two with no name
NfFunctionParameterTuple(X:int):int =
    Calls(H():int):int = H()
    Joins(H(:int, :int):int, Y:int):int = H(Y, X)
    Gives():int = X
    Adds(A:int, B:int):int = A + B
    Calls(Gives) + Joins(Adds, 2)
