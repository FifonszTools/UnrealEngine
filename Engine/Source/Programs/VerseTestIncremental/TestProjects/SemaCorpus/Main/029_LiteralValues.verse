# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Literals, code blocks and tuples as the value of a data definition, at module scope and as the default of a member. Every fact, identifier and `expr` line `semacompare Main` lists of this file is expected to be `same`.

# Characters: a `char` of each way to write one, and a `char32`
ZlvChar:char = 'a'
ZlvCharOctet:char = 0o61
ZlvChar32:char32 = 0u1F600
ZlvCharAsAny:any = 'x'
ZlvCharAsComparable:comparable = 'x'

# Strings
ZlvString:string = "Hello"
ZlvEmptyString:string = ""
ZlvEscapedString:string = "a\tb\"c\\"
ZlvStringAsArray:[]char = "abc"
ZlvStringAsAny:any = "abc"
ZlvStringAsComparable:comparable = "abc"

# Defaults of the members of a class, a struct and an interface
zlv_class := class:
    ZlvMemberChar:char = 'm'
    ZlvMemberString:string = "member"
    var ZlvMemberVarString:string = "var member"
    var ZlvMemberVarChar:char32 = 0u76

zlv_struct := struct:
    ZlvStructChar:char = 's'
    ZlvStructString:string = "struct"

zlv_interface := interface:
    ZlvInterfaceChar:char = 'i'
    ZlvInterfaceString:string = "interface"

# Code blocks: the macro with one statement, with several, with none, on lines, with commas and in one another, and the form in parentheses
ZlvBlock:int = block{1; 2}
ZlvBlockOfOne:string = block{"a"}
ZlvBlockOnLines:int = block:
    1
    2
ZlvParens:int = (1; 2)
ZlvBlockOfTuple:tuple(int, int) = block{1, 2}
ZlvBlockInBlock:int = block{block{1}}
ZlvBlockFloat:float = block{1; 2.0}
ZlvEmptyBlock:any = block{}

# Tuples: under a tuple, an array, `any`, `comparable`, `void` and an alias of a tuple, in one another, and with no element
zlv_pair := tuple(int, int)
ZlvTuple:tuple(int, float) = (1, 2.0)
ZlvTupleOfText:tuple(char, string) = ('a', "b")
ZlvTupleAsArray:[]int = (1, 2, 3)
ZlvTupleAsString:string = ('a', 'b')
ZlvTupleAsAny:any = (1, 2)
ZlvTupleAsComparable:comparable = (1, 2)
ZlvTupleAsVoid:void = (1, 2)
ZlvTupleAsAlias:zlv_pair = (1, 2)
ZlvNestedTuple:tuple(tuple(int, int), int) = ((1, 2), 3)
ZlvArrayOfTuples:[]tuple(int, int) = ((1, 2), (3, 4))
ZlvArrayOfArrays:[][]int = ((1, 2), (3, 4))
ZlvTuplesAsAny:tuple(any, comparable) = ((1, 2), (3, 4))
ZlvEmptyTuple:tuple() = ()
ZlvEmptyTupleAsArray:[]int = ()
ZlvTupleOfEmpty:tuple(tuple(), int) = ((), 1)
ZlvMixedArray:[]any = ("a", 'b', 3, 4.0)

# Blocks and tuples in one another
ZlvTupleInBlock:tuple(int, int) = block{(1, 2)}
ZlvBlockInTuple:tuple(int, tuple(char, string)) = (1, block{('a', "b")})
ZlvParensInTuple:tuple(int, int) = (1, (2; 3))
ZlvBlocksInTuple:tuple(int, int) = ((1; 2), block{3; 4})
ZlvTupleInBlockAsAny:any = block{(1, 2)}

zlv_blocks := class:
    ZlvMemberBlock:int = block{1; 2}
    ZlvMemberTuple:tuple(int, string) = (1, "m")
    var ZlvMemberVarTuple:tuple(int, int) = (1, 2)
    var ZlvMemberVarBlock:int = block{3}

zlv_blocks_struct := struct:
    ZlvStructBlock:int = block{1}
    ZlvStructTuple:tuple(int, int) = (1, 2)

zlv_blocks_interface := interface:
    ZlvInterfaceBlock:int = block{1}
    ZlvInterfaceTuple:tuple(int, int) = (1, 2)
