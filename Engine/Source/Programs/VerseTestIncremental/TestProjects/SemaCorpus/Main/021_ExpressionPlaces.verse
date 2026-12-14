# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Expressions as the value of a data definition, at module scope and as the default of a member. Every fact and identifier line `semacompare Main` lists of this file is expected to be `same`, and every `expr` line `not handled` until a query analyzes the value.

zep_enum := enum{ZepA, ZepB}

zep_class := class<computes>:
    ZepField:int = 1

# Literals
ZepInt:int = 5
ZepNegative:int = -5
ZepFloat:float = -1.5
ZepChar:char = 'a'
ZepString:string = "abc"
ZepTrue:logic = true
ZepFalse:logic = false
ZepVoid:void = 5
ZepAny:any = 5

# Operators
ZepSum:int = 1 + 2 * 3
ZepParens:int = (1 + 2) * 3
ZepQuotient:float = 1.0 / 2.0

# Options, arrays, maps and tuples
ZepOption:?int = option{1}
ZepNoOption:?int = false
ZepArray:[]int = array{1, 2, 3}
ZepMap:[int]string = map{1 => "a", 2 => "b"}
ZepTuple:tuple(int, logic) = (1, true)
ZepTupleOfOption:tuple(?int, int) = (false, 2)
ZepNestedTuple:tuple(tuple(?int, int), int) = ((false, 1), 2)
ZepTupleAsArray:[]?int = (false, false)
ZepTupleAsAny:any = (false, 2)

# A code block and an `if`
ZepBlock:int = block{1; 2}
ZepIf:int = if (1 < 2) then 3 else 4

# Identifiers: an enumerator, types, data written before
ZepEnumerator:zep_enum = zep_enum.ZepA
ZepType:type = int
ZepClassType:type = zep_class
ZepTrueType:type = true
ZepData:int = ZepInt

# An archetype. A call is not here: Legacy allows none that may not complete in the value of a data definition
ZepArchetype:zep_class = zep_class{ZepField := 2}

# Defaults of the members of a class, a struct and an interface
zep_members := class:
    ZepMemberSum:int = 1 + 2
    ZepMemberFinal<final>:int = 3
    ZepMemberRead:int = ZepMemberFinal
    var ZepMemberVar:int = 4
    ZepMemberNoOption:?int = false
    ZepMemberArray:[]int = array{1}
    ZepMemberTuple:tuple(int, logic) = (1, false)
    ZepMemberArchetype:zep_class = zep_class{}
    ZepMemberEnumerator:zep_enum = zep_enum.ZepB

zep_struct := struct:
    ZepStructField:int = 1

zep_interface := interface:
    ZepInterfaceField:int = 1
