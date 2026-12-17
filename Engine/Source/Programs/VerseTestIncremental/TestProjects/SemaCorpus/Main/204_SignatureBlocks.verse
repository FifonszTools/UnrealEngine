# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

signature_blocks := module:
    # A block with statements where the type of a parameter is written: its type is that of its last expression, and the
    # statements before it are those of a code block of the function
    SgbLiteral(Y:block{1; int}):int = Y

    SgbInnerBlock(Y:block{block{if (1 = 1) {}}; int}):int = Y

    SgbTwo(Y:block{1; int}, Z:block{block{2}; 3; float}):float = Z * Y

    SgbCalls():float = SgbTwo(SgbLiteral(1) + SgbInnerBlock(2), 3.0)

    # A local of the block is no parameter, and its value is analyzed as any value
    SgbLocals(Y:block{V := 1; W := V; int}):int = Y

    SgbValueOfLocal(Y:block{V := if (1 = 1) {1} else {2}; int}):int = Y

    SgbLocalAndDefault(Y:block{V := 1; int}, ?Z:int = 2):int = Y + Z

    SgbLocalCalls():int = SgbLocals(1) + SgbValueOfLocal(2) + SgbLocalAndDefault(3) + SgbLocalAndDefault(4, ?Z := 5)
