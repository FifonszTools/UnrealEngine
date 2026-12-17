# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# A local with a declared type and a value, `Name:type = value`, in the body of a function and in a code block under the value of a data definition: its definition, its type, its value and its uses, in the control scope it is written in. Every fact, identifier line and `expr` line `semacompare Main` lists of this file is expected to be `same`.

lc_enum := enum{LcRed, LcGreen}
lc_class := class{}
lc_struct := struct{}
lc_interface := interface{}
lc_int := int
LcBase:int = 10

# In the block of a function's body, read later in the block
LcDeclared():int =
    LvOne:int = 1
    LvOne
LcBraces():int = { LvOne:int = 1; LvOne }
LcBlock():int = block{ LvOne:int = 1; LvOne }

# The definition is the result of the body
LcLast():int =
    LvOne:int = 1
LcLastVoid():void =
    LvOne:int = 1

# The body is one definition: the local is in the function's scope
LcOnly():int = (LvOne:int = 1)
LcOnlyParam(P:int):int = (LvOne:int = P)
LcPairOfLocals():tuple(int, float) = (LvOne:int = 1, LvTwo:float = 2.0)

# Several locals, one read in the value of the next
LcTwo():int =
    LvOne:int = 1
    LvTwo:int = LvOne
    LvTwo
LcThree():tuple(int, int, int) =
    LvOne:int = 1
    LvTwo:int = LvOne
    LvThree:int = LvTwo
    (LvOne, LvTwo, LvThree)
LcNotRead():int =
    LvOne:int = 1
    LvTwo:float = 2.0
    3

# A parameter and a local together
LcWithParam(P:int):int =
    LvOne:int = P
    LvOne
LcParamAndLocal(P:int):tuple(int, int) =
    LvOne:int = 1
    (P, LvOne)
LcNamedParam(?P:int = 0):int =
    LvOne:int = P
    LvOne
LcDestructured((A:int, B:float)):float =
    LvOne:float = B
    LvOne
(P:int).LcExtension():int =
    LvOne:int = P
    LvOne

# Nested blocks: a local of the block around is read in a block
LcNested():int =
    LvOuter:int = 1
    block:
        LvInner:int = LvOuter
        LvInner
LcNestedTwice(P:int):int =
    LvOuter:int = P
    block:
        LvMiddle:int = LvOuter
        block:
            LvInner:int = LvMiddle
            (P, LvOuter, LvMiddle, LvInner)
            LvInner
LcReadInBlock():int =
    LvOuter:int = 1
    block:
        LvOuter

# Sibling blocks have a local of one name each
LcSiblings():int =
    block:
        LvSame:int = 1
        LvSame
    block:
        LvSame:int = 2
        LvSame
LcSiblingsInTuple():tuple(int, int) = (block{LvSame:int = 1; LvSame}, block{LvSame:int = 2; LvSame})
LcSiblingTypes():float =
    block:
        LvSame:int = 1
        LvSame
    block:
        LvSame:float = 2.0
        LvSame

# The value of a local is a block, with a local of its own
LcValueIsBlock():int =
    LvOuter:int = block:
        LvInner:int = 1
        LvInner
    LvOuter
LcValueIsBraces():int =
    LvOuter:int = { LvInner:int = 1; LvInner }
    LvOuter
LcValueIsTuple():tuple(int, float) =
    LvPair:tuple(int, float) = (1, 2.0)
    LvPair

# The type of a local: each kind of type, with a value that is of it
LcFloat():float =
    LvValue:float = 0.5
    LvValue
LcString():string =
    LvValue:string = "text"
    LvValue
LcChar():char =
    LvValue:char = 'a'
    LvValue
LcLogic():logic =
    LvValue:logic = true
    LvValue
LcRational():rational =
    LvValue:rational = 1
    LvValue
LcAny():any =
    LvValue:any = 1
    LvValue
LcComparable():comparable =
    LvValue:comparable = "text"
    LvValue
LcOption():?int =
    LvValue:?int = false
    LvValue
LcTuple():tuple(int, tuple(float, string)) =
    LvValue:tuple(int, tuple(float, string)) = (1, (2.0, "three"))
    LvValue
LcArray():[]int =
    LvValue:[]int = (1, 2)
    LvValue
LcMap(P:[string]int):[string]int =
    LvValue:[string]int = P
    LvValue
LcEnum():lc_enum =
    LvValue:lc_enum = lc_enum.LcRed
    LvValue
LcClass(P:lc_class):lc_class =
    LvValue:lc_class = P
    LvValue
LcAlias():int =
    LvValue:lc_int = 1
    LvValue
LcStruct(P:lc_struct):lc_struct =
    LvValue:lc_struct = P
    LvValue
LcQualified():int =
    LvValue:(/Verse.org/Verse:)int = 1
    LvValue
LcInterface(P:lc_interface):lc_interface =
    LvValue:lc_interface = P
    LvValue
LcType():type =
    LvValue:type = int
    LvValue
LcVoid():void =
    LvValue:void = 1
    LvValue

# The local is wider or narrower than what reads it
LcWider():rational =
    LvValue:int = 1
    LvValue
LcToAny():any =
    LvValue:float = 1.0
    LvValue
LcToOption(P:?int):?int =
    LvValue:?int = P
    LvValue

# A type that is defined after the function
LcLater(P:lc_later):lc_later_alias =
    LvValue:lc_later_alias = P
    LvValue
lc_later_alias := lc_later
lc_later := class{}

# Names of the module in the value of a local
LcReadsData():int =
    LvValue:int = LcBase
    LvValue
LcReadsEnumerator():lc_enum =
    LvValue:lc_enum = lc_enum.LcGreen
    LvValue
LcReadsClass():type =
    LvValue:type = lc_class
    LvValue

# Effects on the function
LcTransacts()<transacts>:int =
    LvValue:int = 1
    LvValue
LcDecides()<decides><transacts>:int =
    LvValue:int = 1
    LvValue
LcSuspends()<suspends>:int =
    LvValue:int = 1
    LvValue
LcComputes()<computes>:int =
    LvValue:int = 1
    LvValue
LcReads()<reads>:int =
    LvValue:int = LcBase
    LvValue

# In a block that is the value of a data definition of the module
LcData:int = block:
    LvValue:int = LcBase
    LvValue
LcDataBraces:int = block{ LvValue:int = 1; LvValue }
LcDataNested:int = block:
    LvOuter:int = 1
    block:
        LvInner:int = LvOuter
        LvInner
LcDataPair:tuple(int, int) = (block{LvSame:int = 1; LvSame}, block{LvSame:int = 2; LvSame})
LcDataReadsData:int = block:
    LvValue:int = LcData
    LvValue

# In a method, and in the block that is the default of a member
lc_holder := class:
    LcField:int = 1
    LcDefault:int = block:
        LvValue:int = 3
        LvValue
    LcDefaultOfBase:int = block:
        LvValue:int = LcBase
        LvValue
    LcMethod():int =
        LvValue:int = 2
        LvValue
    LcMethodParam(P:int):int =
        LvValue:int = P
        LvValue
    LcMethodField():int =
        LvValue:int = LcField
        LvValue
    LcMethodSelf():lc_holder =
        LvValue:lc_holder = Self
        LvValue
    LcMethodNested():int =
        LvOuter:int = LcField
        block:
            LvInner:int = LvOuter
            LvInner

lc_derived := class(lc_holder):
    LcMethod<override>():int =
        LvValue:int = LcField
        LvValue

lc_with_default := interface:
    LcWithDefault():int =
        LvValue:int = 3
        LvValue

lc_struct_with_default := struct:
    LcStructDefault:int = block:
        LvValue:int = 4
        LvValue

# In a function and in a data definition of a module in the module
lc_module := module:
    LcInnerBase<public>:int = 7
    LcInner<public>():int =
        LvValue:int = LcInnerBase
        LvValue
    LcInnerData<public>:int = block:
        LvValue:int = LcInnerBase
        LvValue
    lc_inner_class<public> := class:
        LcInnerMethod<public>(P:int):int =
            LvValue:int = P
            LvValue

# A local whose type is a type former over a class, a struct, an interface, an enumeration or a type alias
LcOptionOfClass():int =
    LvValue:?lc_class = false
    1
LcOptionOfArrayOfClass():int =
    LvValue:?[]lc_class = false
    2
LcOptionOfTuple():int =
    LvValue:?tuple(lc_class, lc_struct) = false
    3
LcOptionOfMapToClass():int =
    LvValue:?[int]lc_class = false
    4
LcOptionOfMapOfEnum():int =
    LvValue:?[lc_enum]lc_interface = false
    5
LcOptionOfMapOfString():int =
    LvValue:?[string]float = false
    6
LcOptionOfArrayOfAlias():int =
    LvValue:?[]lc_later_alias = false
    7
LcOptionOfOption():int =
    LvValue:??[]lc_int = false
    8
LcOptionOfMapOfMap():int =
    LvValue:?[int][char]lc_enum = false
    9
LcOptionOfSubtype():int =
    LvValue:?subtype(lc_class) = false
    10
LcArrayParam(P:[]lc_class):int =
    LvValue:[]lc_class = P
    11
LcMapParam(P:[int]lc_struct):int =
    LvValue:[int]lc_struct = P
    12
LcTupleParam(P:tuple(lc_interface, ?lc_enum)):int =
    LvValue:tuple(lc_interface, ?lc_enum) = P
    13

# An access specifier on a local of the function's own scope
LcOnlyPublic():int = (LvOne<public>:int = 1)
LcOnlyInternal():int = (LvOne<internal>:int = 2)

# A local under the value of a definition, where the definitions whose value it is in are the member and the local
LcSiteData:int = block:
    LvFirst:int = LcBase
    LvSecond:int = LvFirst
    LvSecond
LcSiteNested():int =
    LvOuter:int = (LvInner:int = 1)
    LvInner
lc_site := class:
    LcSiteField<final>:int = 1
    LcSiteDefault:int = block:
        LvValue:int = LcSiteField
        LvValue
    LcSiteDefaultTwo:int = block:
        LvFirst:int = LcBase
        LvSecond:int = LvFirst
        LvSecond
    LcSiteMethod():int =
        LvFirst:int = LcSiteField
        LvSecond:int = LvFirst
        LvSecond
