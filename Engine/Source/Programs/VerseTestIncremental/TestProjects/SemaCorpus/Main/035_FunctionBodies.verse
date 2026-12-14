# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The body of a function with a return type, of a module and of a class or interface: literals, code blocks, tuples, the function's parameters and names of the module, with the result required to be of the return type. Every fact, identifier line and `expr` line `semacompare Main` lists of this file is expected to be `same`.

fb_enum := enum{FbRed, FbGreen}
fb_class := class{}
fb_struct := struct{}
fb_int := int
FbData:int = 10

# A literal as the body, under each kind of return type
FbZero():int = 0
FbHalf():float = 0.5
FbName():string = "name"
FbLetter():char = 'a'
FbYes():logic = true
FbNo():logic = false
FbWider():rational = 1
FbAny():any = 1
FbComparable():comparable = "text"
FbMaybe():?int = false
FbMaybeLogic():?logic = false
FbPair():tuple(int, float) = (1, 2.0)
FbNestedPair():tuple(int, tuple(float, string)) = (1, (2.0, "three"))
FbArrayOfPair():[]int = (1, 2)
FbLogicPair():tuple(logic, logic) = (true, false)

# `void`: the result is not required to be anything
FbNothing():void = {}
FbUnit():void = 1
FbUnitText():void = "text"
FbUnitPair():void = (1, 2.0)
FbTrue():true = {}

# Code blocks: the last expression is the result
FbBraces():int = { 3 }
FbBracesTwo():int = { 3; 4 }
FbIndented():int =
    4
FbLines():int =
    1
    2
FbMixedLines():float =
    1
    "two"
    3.0
FbBlock():int = block{ 5 }
FbBlockColon():int = block:
    6
    7
FbBlockInBlock():int =
    block:
        block:
            8
FbBlockVoid():void = block{}

# Parameters
FbIdentity(X:int):int = X
FbFirst(X:int, Y:float):int = X
FbSecond(X:int, Y:float):float = Y
FbBoth(X:int, Y:float):tuple(int, float) = (X, Y)
FbSwapped(X:int, Y:float):tuple(float, int) = (Y, X)
FbNamed(?X:int = 0):int = X
FbNamedSecond(X:int, ?Y:float = 1.0):float = Y
FbInBlock(X:int):int =
    X
    X
FbInNestedBlock(X:int):int =
    block:
        X
    block:
        block:
            X
FbParamWider(X:int):rational = X
FbParamAny(X:int):any = X
FbParamComparable(X:int):comparable = X
FbParamVoid(X:int):void = X
FbParamOption(X:?int):?int = X
FbParamArray(X:[]int):[]int = X
FbParamMap(X:[string]int):[string]int = X
FbParamTuple(X:tuple(int, float)):tuple(int, float) = X
FbParamEnum(X:fb_enum):fb_enum = X
FbParamClass(X:fb_class):fb_class = X
FbParamAlias(X:fb_int):int = X
FbParamStruct(X:fb_struct):fb_struct = X
FbDestructured((A:int, B:float)):float = B
FbDestructuredBoth(X:int, (A:int, B:float), ?N:int = 1):tuple(int, int, float, int) = (X, A, B, N)
FbDefaultUses(X:int, ?Y:int = X):int = Y
(X:int).FbExtension():int = X
(X:int).FbExtensionWith(Y:float):tuple(int, float) = (X, Y)

# Names of the module
FbReadData():int = FbData
FbPick():fb_enum = fb_enum.FbRed
FbTypeOf():type = int
FbClassOf():type = fb_class
FbAliasOf():type = fb_int
FbDataAndParam(X:int):tuple(int, int) = (FbData, X)

# Effects on the function
FbTransacts()<transacts>:int = 1
FbDecides()<decides><transacts>:int = 1
FbSuspends()<suspends>:int = 1
FbComputes()<computes>:int = 1
FbReads()<reads>:int = 1
FbDecidesParam(X:?int)<decides><transacts>:?int = X
FbSuspendsParam(X:int)<suspends>:int = X
FbTransactsParam(X:int)<transacts>:int = X
FbComputesParam(X:int)<computes>:int = X
FbDecidesVoid()<decides><transacts>:void = {}

# Methods
fb_holder := class:
    FbField:int = 1
    FbGet():int = 2
    FbTake(X:int):int = X
    FbTakeTwo(X:int, Y:float):tuple(int, float) = (X, Y)
    FbEmpty():void = {}
    FbReadModule():int = FbData
    FbPickEnum():fb_enum = fb_enum.FbGreen
    FbSuspendsMethod(X:int)<suspends>:int = X
    FbDecidesMethod(X:int)<decides><transacts>:int = X

fb_derived := class(fb_holder):
    FbGet<override>():int = 3
    FbMore(X:int):int = X

fb_interface := interface:
    FbAbstract():int
    FbWithDefault():int = 3
    FbWithParam(X:int):int = X

fb_unique := class<unique>:
    FbId(X:int):int = X

fb_transacts := class<transacts>:
    FbTake(X:int):int = X

fb_computes := class<computes>:
    FbTake(X:int):int = X

# Functions of a module in the module
fb_module := module:
    FbInnerData<public>:int = 7
    FbInner<public>():int = 1
    FbInnerParam<public>(X:int):int = X
    FbInnerRead<public>():int = FbInnerData
    FbInnerOuter<public>():int = FbData
    fb_inner_class<public> := class:
        FbMethod<public>(X:int):int = X

# `Self`, a member of the class and the read of a `var` in a method
fb_self := class:
    FbMember:int = 1
    var FbCount:int = 0
    FbRatio<private>:float = 1.0
    FbPredicts<predicts>:int = 1
    FbSelf():fb_self = Self
    FbSelfAny():any = Self
    FbSelfBlock():fb_self = { FbMember; Self }
    FbReadMember():int = FbMember
    FbReadQualified():int = (fb_self:)FbMember
    FbReadComputes()<computes>:int = FbMember
    FbReadReads()<reads>:int = FbMember
    FbReadSuspends()<suspends>:int = FbMember
    FbReadDecides()<decides><transacts>:int = FbMember
    FbReadPredicts()<computes>:int = FbPredicts
    FbReadVar():int = FbCount
    FbReadVarReads()<reads>:int = FbCount
    FbReadVarTransacts()<transacts>:int = FbCount
    FbReadBoth():tuple(int, float) = (FbMember, FbRatio)
    FbReadBlock():int = { FbMember; FbCount }
    FbWithParam(X:int):tuple(int, int) = (X, FbMember)
    FbReadModuleToo():tuple(int, int) = (FbData, FbMember)

fb_self_derived := class(fb_self):
    FbOwn:int = 2
    FbReadBase():int = FbMember
    FbReadBaseVar():int = FbCount
    FbReadOwn():int = FbOwn
    FbSelfDerived():fb_self_derived = Self
    FbSelfAsBase():fb_self = Self

fb_self_interface := interface:
    FbIMember:int = 1
    FbIRead():int = FbIMember
    FbISelf():fb_self_interface = Self

fb_self_impl := class(fb_self_interface):
    FbImplRead():int = FbIMember
    FbImplSelf():fb_self_interface = Self

fb_self_computes := class<computes>:
    FbCMember:int = 1
    FbCRead():int = FbCMember
    FbCReadComputes()<computes>:int = FbCMember

fb_self_unique := class<unique>:
    FbUMember:int = 1
    FbURead():int = FbUMember
    FbUSelf():fb_self_unique = Self

fb_self_module := module:
    fb_self_inner<public> := class:
        FbMMember<public>:int = 1
        FbMRead<public>():int = FbMMember
        FbMSelf<public>():fb_self_inner = Self

# Methods of the class of a parametric type, with no type variables of their own
fb_box(t:type) := class:
    FbValue:t
    FbFixed(X:int):int = X
    FbEcho(X:t):t = X
