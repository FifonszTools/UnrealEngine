# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# A call in the body of a function, of one function with a declared return type and no type variables, or of data of a function type, with arguments that are not named: the invocation with its brackets and the type that is called, the function identifier, the argument required to be of the parameters' type, the effects of the callee, and what can fail. Every fact, identifier line and `expr` line `semacompare Main` lists of this file is expected to be `same`.

CalData:int = 3
CalZero():int = 0
CalOne(X:int):int = X
CalTwo(X:int, Y:float):int = X
CalThree(X:int, Y:float, Z:string):float = Y
CalPair(P:tuple(int, float)):int = 0
CalPairAnd(P:tuple(int, float), X:int):int = X
CalVoid(X:int):void = {}
CalAny(X:any):int = 0
CalRational(X:rational):rational = X
CalOption(X:?int):?int = X
CalArray(X:[]int):[]int = X
CalDefault(X:int, ?Y:int = 1):int = X

# No argument, one, several
CalCallZero():int = CalZero()
CalCallOne():int = CalOne(1)
CalCallTwo():int = CalTwo(1, 2.0)
CalCallThree():float = CalThree(1, 2.0, "three")

# A tuple argument
CalCallPair():int = CalPair((1, 2.0))
CalCallPairAnd():int = CalPairAnd((1, 2.0), 3)
CalCallPairParam(P:tuple(int, float)):int = CalPair(P)

# A parameter and data of the module as the argument
CalCallParam(X:int):int = CalOne(X)
CalCallData():int = CalOne(CalData)

# Nested calls, and a call as an argument
CalCallNested():int = CalOne(CalOne(CalZero()))
CalCallArgument():int = CalTwo(CalZero(), 1.0)
CalCallArguments():float = CalThree(CalOne(1), 2.0, "three")

# The result where it is used
CalCallWider():rational = CalOne(1)
CalCallAnyResult():any = CalZero()
CalCallVoid():void = CalVoid(1)
CalCallUnit():void = CalZero()
CalCallIgnored():int =
    CalVoid(1)
    CalZero()
CalCallInBlock():int = block{CalOne(2)}
CalCallInTuple():tuple(int, int) = (CalZero(), CalOne(1))

# An argument of a type below the parameter's
CalCallAny():int = CalAny("text")
CalCallRational():rational = CalRational(1)
CalCallOption():?int = CalOption(false)
CalCallArray():[]int = CalArray((1, 2))
CalCallDefault():int = CalDefault(1)

# A function that can fail is called with brackets where failure is allowed
CalFails(X:int)<decides><transacts>:int = X
CalCallFails()<decides><transacts>:int = CalFails[1]
CalComputesOne(X:int)<computes>:int = X
CalCallFailsArgument()<decides><transacts>:int = CalComputesOne(CalFails[1])
CalCallFailsNested()<decides><transacts>:int = CalFails[CalFails[1]]
CalCallFailsInTuple()<decides><transacts>:tuple(int, int) = (CalFails[1], CalComputesOne(2))
CalCallFailsInBlock()<decides><transacts>:int = block{CalFails[2]}

# A function with each effect, called from a function that allows it
CalTransacts()<transacts>:int = 1
CalComputes()<computes>:int = 1
CalReads()<reads>:int = 1
CalSuspends()<suspends>:int = 1
CalFromTransacts()<transacts>:int = CalTransacts()
CalFromComputes()<computes>:int = CalComputes()
CalFromReads()<reads>:int = CalReads()
CalFromSuspends()<suspends>:int = CalSuspends()
CalFromDefault():int = CalTransacts()
CalComputesFromTransacts()<transacts>:int = CalComputes()
CalReadsFromTransacts()<transacts>:int = CalReads()
CalComputesFromReads()<reads>:int = CalComputes()
CalComputesFromSuspends()<suspends>:int = CalComputes()
CalTransactsFromSuspends()<suspends>:int = CalTransacts()
CalTransactsFromDecides()<decides><transacts>:int = CalTransacts()

# A qualified callee, and a callee through a module path
cal_module := module:
    CalInner<public>(X:int):int = X
    CalInnerZero<public>():int = 0
    CalInnerCalls<public>():int = CalInner(1)
    CalInnerQualified<public>():int = (cal_module:)CalInner(1)
    CalInnerOuter<public>():int = CalOne(1)
    CalInnerFails<public>(X:int)<decides><transacts>:int = X
    cal_nested<public> := module:
        CalDeep<public>(X:int):int = X
        CalDeepCalls<public>():int = CalDeep(CalDeep(1))

CalCallQualified():int = (/incremental.test/SemaCorpus/Main:)CalOne(1)
CalCallPath():int = cal_module.CalInner(1)
CalCallPathZero():int = cal_module.CalInnerZero()
CalCallDeep():int = cal_module.cal_nested.CalDeep(1)
CalCallPathFails()<decides><transacts>:int = cal_module.CalInnerFails[1]
CalCallPathArgument():int = cal_module.CalInner(cal_module.CalInnerZero())

# A method calls a sibling method and a function of the module
cal_class := class:
    CalField:int = 1
    CalMethod(X:int):int = X
    CalSibling():int = CalMethod(1)
    CalSiblingQualified():int = (cal_class:)CalMethod(1)
    CalModuleFunction():int = CalOne(1)
    CalWithField():int = CalMethod(CalField)
    CalMethodFails(X:int)<decides><transacts>:int = X
    CalSiblingFails()<decides><transacts>:int = CalMethodFails[1]
    CalPathFromMethod():int = cal_module.CalInner(CalField)

cal_derived := class(cal_class):
    CalInherited():int = CalMethod(2)

cal_interface := interface:
    CalAbstract(X:int):int
    CalDefaulted():int = CalAbstract(1)

# Data of a function type is called
CalApply(F:type{_(:int):int}, X:int):int = F(X)
CalApplyZero(F:type{_():int}):int = F()
CalApplyTwo(F:type{_(:int, :float):int}):int = F(1, 2.0)
CalApplyFails(F:type{_(:int)<decides><transacts>:int})<decides><transacts>:int = F[1]
cal_holder := class:
    CalCallback:type{_(:int):int}
    CalInvoke():int = CalCallback(1)

# A function calls itself, and two functions call each other
CalRecursive(X:int):int = CalRecursive(X)
CalEven(X:int):logic = CalOdd(X)
CalOdd(X:int):logic = CalEven(X)

# An enumerator, `Self`, a member and a `var` member as the argument
cal_enum := enum{CalRed, CalGreen}
CalTakesEnum(X:cal_enum):cal_enum = X
CalCallEnum():cal_enum = CalTakesEnum(cal_enum.CalRed)
CalTakesClass(X:cal_self):int = 0
cal_self := class:
    var CalCount:int = 0
    CalMethodRecursive():int = CalMethodRecursive()
    CalPassSelf():int = CalTakesClass(Self)
    CalPassVar():int = CalOne(CalCount)
CalCallClassParam(X:cal_self):int = CalTakesClass(X)

# A call in a method of a class with effects, and in the default method of an interface
cal_transacts := class<transacts>:
    CalInTransacts():int = CalOne(1)
cal_default := interface:
    CalInInterface():int = CalOne(2)

# Statements that are calls
CalStatements():int = { CalOne(1); CalOne(2) }
CalSpread():int =
    CalOne(
        1
    )

# Data whose type is an alias of a function type is called
cal_fn := type{_(:int):int}
cal_fn_fails := type{_(:int)<decides><transacts>:int}
CalApplyAlias(F:cal_fn, X:int):int = F(X)
CalApplyAliasFails(F:cal_fn_fails)<decides><transacts>:int = F[1]
cal_alias_holder := class:
    CalAliasCallback:cal_fn
    CalAliasInvoke():int = CalAliasCallback(1)

# A method names itself with its own class or interface as the qualifier
cal_own := class:
    CalOwn():int = (cal_own:)CalOwn()
cal_own_interface := interface:
    CalOwnDefault():int = (cal_own_interface:)CalOwnDefault()
