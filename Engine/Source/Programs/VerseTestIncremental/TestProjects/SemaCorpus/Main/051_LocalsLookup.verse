# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The lookup of a local: a name is found in the code block it is used in, then in each code block around it, then among the parameters and what the scope of the function finds, whatever the order the blocks are analyzed in; locals of one name in blocks that are not inside each other; and `(local:)Name` on a local and on a use. In the body of a function, in a method and in a code block under the value of a data definition. Every fact, identifier line and `expr` line `semacompare Main` lists of this file is expected to be `same`.

LlOuter:int = 5
LlTwice(P:int):int = P * 2
ll_class := class:
    LlField:int = 1
    var LlCount:int = 0

    # A local beside the members and the parameters
    LlMethod(P:int):int =
        LkSum:int = LlField - P
        block:
            LkMore:int = LkSum - LlField
            LkMore - LkSum
    LlSetsMember(P:int):void =
        LkNext:int = LlCount - P
        set LlCount = LkNext
    LlQualifiedInMethod(P:int):int =
        (local:)LkSum:int = LlField - P
        (local:)LkSum - (local:)P

# One name in two blocks, neither inside the other
LlSiblingBlocks():int =
    block:
        LkValue:int = 1
        LkValue
    block:
        LkValue:int = 2
        LkValue
LlSiblingValues():int =
    LkFirst:int = block:
        LkValue:int = 1
        LkValue
    LkSecond:int = block:
        LkValue:float = 2.0
        3
    LkFirst - LkSecond
LlSiblingInferred():float =
    block:
        LkValue := 1
        LkValue
    block:
        LkValue := 2.5
        LkValue

# A use in a block inside the block of the local
LlNestedReads(P:int):int =
    LkOne:int = P
    block:
        LkTwo:int = LkOne
        block:
            LkThree:int = LkTwo - LkOne - P
            LkThree
LlNestedSets():int =
    var LkTotal:int = 0
    block:
        LkStep:int = 2
        block:
            set LkTotal = LkTotal - LkStep
    LkTotal
LlNestedBraces():int = block{ LkOne:int = 1; block{ LkTwo:int = LkOne; block{ LkTwo - LkOne } } }
LlNestedCalls():int =
    LkOne:int = LlTwice(LlOuter)
    block:
        LkTwo:int = LlTwice(LkOne)
        LlTwice(LkTwo) - LkOne

# A local in the value of a local
LlValueOfLocal():int =
    LkOuter:int = block:
        LkInner:int = 1
        LkInner
    LkOuter
LlValueOfInferred():int =
    LkOuter := block:
        LkInner := LlOuter
        LkInner
    LkOuter
LlValueOfVar():int =
    var LkOuter:int = block:
        LkInner:int = 1
        LkInner
    set LkOuter = block:
        LkAgain:int = LkOuter
        LkAgain - 1
    LkOuter

# `(local:)` on a local, on a use of a local and of a parameter
LlQualifiedLocal():int =
    (local:)LkValue:int = 1
    LkValue
LlQualifiedUse():int =
    LkValue:int = 1
    (local:)LkValue
LlQualifiedBoth():int =
    (local:)LkValue:int = 1
    (local:)LkValue
LlQualifiedInferred():int =
    (local:)LkValue := 1
    (local:)LkValue
LlQualifiedNested():int =
    (local:)LkOne:int = 1
    block:
        LkTwo:int = (local:)LkOne
        (local:)LkTwo - LkOne
LlQualifiedParam(P:int):int =
    (local:)P
LlQualifiedVar():int =
    var (local:)LkValue:int = 0
    set (local:)LkValue = (local:)LkValue - 1
    (local:)LkValue
LlQualifiedOperands():int =
    LkValue:int = 3
    -(local:)LkValue * (local:)LkValue
LlQualifiedArgument():int =
    LkValue:int = 3
    LlTwice((local:)LkValue)

# A qualified name of the module beside a local
LlModuleQualified():int =
    LkValue:int = (Main:)LlOuter
    LkValue - LlOuter

# Operators on locals of several blocks
LlOperators():int =
    LkOne:int = 1
    LkTwo:int = -LkOne
    block:
        LkThree:int = LkOne * LkTwo - LkOne
        LkThree - LkTwo

# Under the value of a data definition
LlData:int = block:
    LkOne:int = LlOuter
    block:
        LkTwo:int = LkOne
        LkTwo
LlDataSiblings:int = block:
    block:
        LkValue:int = 1
        LkValue
    block:
        LkValue:int = 2
        LkValue
LlDataQualified:int = block:
    (local:)LkValue:int = 1
    (local:)LkValue
