# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Identifiers as the value of a data definition, at module scope and as the default of a member: `true` and `false`, and a name that means a class, an enumeration, an enumerator, a type alias, a data definition of a module, a module or a module alias. Every fact, identifier line and `expr` line `semacompare Main` lists of this file is expected to be `same`.

idv_enum := enum{IdvA, IdvB}
idv_empty_enum := enum{}
idv_class := class{}
idv_abstract := class<abstract>{}
idv_concrete := class<concrete>{}
idv_struct := struct{}
idv_interface := interface{}
idv_int := int
idv_alias_of_alias := idv_int
idv_enum_alias := idv_enum

idv_module := module:
    idv_inner_class<public> := class{}
    idv_inner_enum<public> := enum{IdvX, IdvY}
    idv_inner_int<public> := int
    IdvInner<public>:int = 7
    IdvInnerRead<public>:int = IdvInner
    IdvInnerQualified<public>:int = (idv_module:)IdvInner
    IdvInnerType<public>:type = (idv_module:)idv_inner_class
    IdvInnerLogic<public>:logic = true
    idv_deep<public> := module:
        IdvDeep<public>:int = 3
        IdvDeepRead<public>:int = IdvDeep
        IdvDeepOuter<public>:int = IdvInner

IdvImport := import(/incremental.test/SemaCorpus/Main/idv_module)

# `true` and `false`: a logic, the empty option, and the type where a type is required
IdvTrue:logic = true
IdvFalse:logic = false
IdvTrueAny:any = true
IdvFalseComparable:comparable = false
IdvNoInt:?int = false
IdvNoLogic:?logic = false
IdvNoEnum:?idv_enum = false
IdvTrueType:type = true
IdvFalseType:type = false

# Types: built-in aliases, aliases, classes, structs, interfaces and enumerations
IdvIntType:type = int
IdvFloatType:type = float
IdvLogicType:type = logic
IdvAnyType:type = any
IdvComparableType:type = comparable
IdvQualifiedType:type = (/Verse.org/Verse:)int
IdvAliasType:type = idv_int
IdvAliasOfAliasType:type = idv_alias_of_alias
IdvEnumAliasType:type = idv_enum_alias
IdvClassType:type = idv_class
IdvAbstractType:type = idv_abstract
IdvConcreteType:type = idv_concrete
IdvStructType:type = idv_struct
IdvInterfaceType:type = idv_interface
IdvEnumType:type = idv_enum
IdvEmptyEnumType:type = idv_empty_enum

# A module or a module alias on the left of a dot
IdvInnerClassType:type = idv_module.idv_inner_class
IdvInnerEnumType:type = idv_module.idv_inner_enum
IdvInnerAliasType:type = idv_module.idv_inner_int
IdvInnerData:int = idv_module.IdvInner
IdvDeepData:int = idv_module.idv_deep.IdvDeep
IdvImportData:int = IdvImport.IdvInner
IdvImportType:type = IdvImport.idv_inner_class

# Enumerators
IdvEnumerator:idv_enum = idv_enum.IdvA
IdvSecondEnumerator:idv_enum = idv_enum.IdvB
IdvInnerEnumerator:idv_module.idv_inner_enum = idv_module.idv_inner_enum.IdvX
IdvEnumeratorAsAny:any = idv_enum.IdvA
IdvEnumeratorOption:?idv_enum = false

# Data of a module that is written before in the same snippet
IdvNumber:int = 5
IdvRead:int = IdvNumber
IdvReadByPath:int = (/incremental.test/SemaCorpus/Main:)IdvNumber
IdvReadAsAny:any = IdvNumber
IdvReadAsComparable:comparable = IdvNumber
IdvReadAsRational:rational = IdvNumber
IdvFloat:float = 1.5
IdvReadFloat:float = IdvFloat
IdvReadLogic:logic = IdvTrue
IdvReadOption:?int = IdvNoInt
IdvReadEnumerator:idv_enum = IdvEnumerator
IdvReadType:type = IdvIntType

# The defaults of members
idv_members := class:
    IdvMemberTrue:logic = true
    IdvMemberFalse:logic = false
    IdvMemberNone:?int = false
    IdvMemberEnumerator:idv_enum = idv_enum.IdvB
    IdvMemberType:type = int
    IdvMemberClassType:type = idv_class
    IdvMemberData:int = IdvNumber
    IdvMemberInnerData:int = idv_module.IdvInner
    var IdvMemberVar:logic = false

idv_struct_members := struct:
    IdvStructTrue:logic = true
    IdvStructData:int = IdvNumber

# A ring through types: the value of a definition reads the type of the data it names, and never its value
idv_ring := class:
    IdvRingMember:int = IdvRingData
IdvRingData:int = 5

# Identifiers as the elements of a tuple: under a tuple type of as many elements each has its element's type as the required type, under an array type the inner type
IdvTupleOfData:tuple(int, float) = (IdvNumber, IdvFloat)
IdvTupleOfLogic:tuple(logic, logic) = (true, false)
IdvTupleOfOption:tuple(?int, int) = (false, 2)
IdvTupleOfTrueType:tuple(type, int) = (true, 1)
IdvTupleOfTypes:tuple(type, type) = (int, idv_class)
IdvTupleOfInnerTypes:tuple(type, type) = (idv_module.idv_inner_class, idv_enum)
IdvTupleOfEnumerator:tuple(idv_enum, int) = (idv_enum.IdvB, IdvNumber)
IdvTupleOfOptions:tuple(?int, ?logic) = (IdvNoInt, false)
IdvTupleOfAny:tuple(any, any) = (true, int)
IdvNestedTuple:tuple(tuple(?int, type), int) = ((false, true), 1)
IdvArrayOfOptions:[]?int = (false, false)
IdvArrayOfLogicTypes:[]type = (true, false)
IdvArrayOfTypes:[]type = (int, float, idv_int)
IdvArrayOfData:[]int = (IdvNumber, idv_module.IdvInner, 3)
IdvArrayOfLogic:[]logic = (true, false, IdvTrue)
IdvArrayOfEnumerators:[]idv_enum = (idv_enum.IdvA, idv_enum.IdvB)
IdvArrayOfAny:[]any = (false, idv_enum.IdvA, IdvNumber)
IdvArrayOfTuples:[]tuple(?int, type) = ((false, true), (false, false))

# Identifiers in a code block: the last statement has the block's required type
IdvBlockOfData:int = block{IdvNumber}
IdvBlockOfLogic:logic = block{1; true}
IdvBlockOfOption:?int = block{false}
IdvBlockOfType:type = block{int}
IdvBlockOfTrueType:type = block{true}
IdvBlockOfEnumerator:idv_enum = block{IdvNumber; idv_enum.IdvA}
IdvParensOfData:int = (IdvFloat; IdvNumber)
IdvBlockOfElements:tuple(?int, type) = block{false, true}
IdvBlockOfTuple:tuple(int, logic) = block{(IdvNumber, true)}
IdvTupleOfBlocks:tuple(int, ?int) = (block{IdvNumber}, block{false})
IdvBlockAsAny:any = block{true; false}
IdvBlockAfterLogic:int = block{true; IdvNumber}
IdvBlockOfArray:[]?int = block{(false, false)}

idv_element_members := class:
    IdvElementTuple:tuple(?int, type) = (false, true)
    IdvElementArray:[]int = (IdvNumber, 2)
    IdvElementBlock:logic = block{IdvNumber; true}
    var IdvElementVar:tuple(logic, ?int) = (true, false)
