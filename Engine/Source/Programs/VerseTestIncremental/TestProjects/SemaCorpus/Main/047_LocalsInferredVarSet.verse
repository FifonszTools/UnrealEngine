# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# A local with no value domain, `Name := value`, whose type is its value's; a `var` local, `var Name:type = value`, with its read; and `set Name = value` of a `var` local and of a `var` member of the class the function is in. In the body of a function, in a method and, for the first, in a code block under the value of a data definition. Every fact, identifier line and `expr` line `semacompare Main` lists of this file is expected to be `same`.

li_enum := enum{LiRed, LiGreen}
li_class := class{}
li_interface := interface{}
li_int := int
LiBase:int = 10
LiText:string = "text"
LiRatio:float = 0.5
LiOne():int = 1
LiHalf()<transacts>:float = 0.5
LiSame(P:li_class):li_class = P
LiFails(P:int)<decides><transacts>:int = P

# The value is a literal: the type is the literal's own
LiInt():int =
    LvValue := 1
    LvValue
LiFloat():float =
    LvValue := 1.5
    LvValue
LiString():string =
    LvValue := "text"
    LvValue
LiChar():char =
    LvValue := 'a'
    LvValue
LiTrue():logic =
    LvValue := true
    LvValue
LiFalse():logic =
    LvValue := false
    LvValue
LiBraces():int = { LvValue := 1; LvValue }
LiBlock():int = block{ LvValue := 1; LvValue }

# The definition is the result of the body, or is not read
LiLast():int =
    LvValue := 1
LiLastVoid():void =
    LvValue := 1
LiOnly():int = (LvValue := 1)
LiNotRead():int =
    LvOne := 1
    LvTwo := 2.0
    3

# The local is narrower than what reads it
LiToRational():rational =
    LvValue := 1
    LvValue
LiToAny():any =
    LvValue := "text"
    LvValue
LiToVoid():void =
    LvValue := 1
    LvValue

# The value is the name of data, of a parameter or of another local
LiData():int =
    LvValue := LiBase
    LvValue
LiDataString():string =
    LvValue := LiText
    LvValue
LiParam(P:float):float =
    LvValue := P
    LvValue
LiNamedParam(?P:int = 0):int =
    LvValue := P
    LvValue
LiDestructured((A:int, B:float)):float =
    LvValue := B
    LvValue
(P:int).LiExtension():int =
    LvValue := P
    LvValue
LiOptionParam(P:?int):?int =
    LvValue := P
    LvValue
LiArrayParam(P:[]li_class):[]li_class =
    LvValue := P
    LvValue
LiMapParam(P:[string]li_int):[string]int =
    LvValue := P
    LvValue
LiClassParam(P:li_class):li_class =
    LvValue := P
    LvValue
LiAliasParam(P:li_int):int =
    LvValue := P
    LvValue
LiInterfaceParam(P:li_interface):li_interface =
    LvValue := P
    LvValue
LiDeclaredLocal():int =
    LvOne:int = 1
    LvTwo := LvOne
    LvTwo
LiChain():int =
    LvOne := 1
    LvTwo := LvOne
    LvThree := LvTwo
    LvThree
LiDeclaredFromInferred():rational =
    LvOne := 1
    LvTwo:rational = LvOne
    LvTwo
LiEnumerator():li_enum =
    LvValue := li_enum.LiRed
    LvValue

# The value is a tuple, a block or a call
LiTuple():tuple(int, float) =
    LvValue := (1, 2.0)
    LvValue
LiTupleOfNames(P:string):tuple(int, string, float) =
    LvOne := LiBase
    LvValue := (LvOne, P, LiRatio)
    LvValue
LiValueIsBlock():int =
    LvOuter := block:
        LvInner := 2
        LvInner
    LvOuter
LiValueIsBraces():float =
    LvOuter := { LvInner := LiRatio; LvInner }
    LvOuter
LiCall():int =
    LvValue := LiOne()
    LvValue
LiCallTransacts()<transacts>:float =
    LvValue := LiHalf()
    LvValue
LiCallArgument(P:li_class):li_class =
    LvValue := LiSame(P)
    LvValue
LiCallFails()<decides><transacts>:int =
    LvValue := LiFails[1]
    LvValue
LiCallInTuple():tuple(int, int) =
    LvValue := (LiOne(), 2)
    LvValue

# Nested blocks, and sibling blocks with a local of one name each
LiNested(P:int):int =
    LvOuter := P
    block:
        LvMiddle := LvOuter
        block:
            LvInner := LvMiddle
            LvInner
LiSiblings():float =
    block:
        LvSame := 1
        LvSame
    block:
        LvSame := 2.0
        LvSame

# Effects on the function
LiComputes()<computes>:int =
    LvValue := 1
    LvValue
LiReads()<reads>:int =
    LvValue := LiBase
    LvValue
LiSuspends()<suspends>:int =
    LvValue := 1
    LvValue

# In a block that is the value of a data definition of the module
LiValue:int = block:
    LvValue := LiBase
    LvValue
LiValueBraces:float = block{ LvValue := 1.5; LvValue }
LiValueChain:int = block:
    LvOne := LiValue
    LvTwo := LvOne
    LvTwo
LiValuePair:tuple(int, string) = block:
    LvValue := (1, "two")
    LvValue

# A `var` local: its definition, its read and `set` of it
LiVar():int =
    var LvValue:int = 1
    set LvValue = 2
    LvValue
LiVarBraces():int = { var LvValue:int = 1; set LvValue = 2; LvValue }
LiVarNotSet():int =
    var LvValue:int = 1
    LvValue
LiVarNotRead():void =
    var LvValue:int = 1
    set LvValue = 2
LiVarOnly():int =
    var LvValue:int = 1
LiVarOnlyVoid():void =
    var LvValue:int = 1
LiVarSetLast():int =
    var LvValue:int = 1
    set LvValue = 2
LiVarSetTwice(P:int):int =
    var LvValue:int = 1
    set LvValue = P
    set LvValue = LiBase
    LvValue
LiVarSetFromItself():int =
    var LvValue:int = 1
    set LvValue = LvValue
    LvValue
LiVarTwo():int =
    var LvOne:int = 1
    var LvTwo:int = LvOne
    set LvOne = LvTwo
    set LvTwo = LvOne
    LvOne
LiVarFromCall():int =
    var LvValue:int = LiOne()
    set LvValue = LiOne()
    LvValue
LiVarToInferred():int =
    var LvOne:int = 1
    LvTwo := LvOne
    LvTwo
LiVarFromInferred():float =
    LvOne := 1.5
    var LvTwo:float = LvOne
    set LvTwo = LvOne
    LvTwo
LiVarNested():int =
    var LvOuter:int = 1
    block:
        set LvOuter = 2
        var LvInner:int = LvOuter
        set LvInner = 3
        LvInner
    LvOuter
LiVarValueIsBlock():int =
    var LvOuter:int = block:
        var LvInner:int = 1
        set LvInner = 2
        LvInner
    LvOuter

# The assignment is a value, and a `var` definition is one too
LiSetValue():int =
    var LvValue:int = 1
    LvResult := (set LvValue = 2)
    LvResult
LiSetChain():int =
    var LvOne:int = 1
    var LvTwo:int = 2
    set LvOne = set LvTwo = 3
LiSetInTuple():tuple(int, int) =
    var LvValue:int = 1
    (set LvValue = 2, LvValue)
LiVarOwnScope():int = (var LvValue:int = 1)
LiVarPair():tuple(int, float) = (var LvOne:int = 1, var LvTwo:float = 2.0)

# The type of a `var` local, with values that are of it
LiVarFloat():float =
    var LvValue:float = 1.0
    set LvValue = LiRatio
    LvValue
LiVarString():string =
    var LvValue:string = "one"
    set LvValue = LiText
    LvValue
LiVarLogic():logic =
    var LvValue:logic = false
    set LvValue = true
    LvValue
LiVarRational():rational =
    var LvValue:rational = 1
    set LvValue = 2
    LvValue
LiVarAny():any =
    var LvValue:any = 1
    set LvValue = "text"
    LvValue
LiVarOption(P:?int):?int =
    var LvValue:?int = false
    set LvValue = P
    LvValue
LiVarTuple():tuple(int, float) =
    var LvValue:tuple(int, float) = (1, 2.0)
    set LvValue = (3, 4.0)
    LvValue
LiVarEnum():li_enum =
    var LvValue:li_enum = li_enum.LiRed
    set LvValue = li_enum.LiGreen
    LvValue
LiVarClass(P:li_class, Q:li_class):li_class =
    var LvValue:li_class = P
    set LvValue = Q
    LvValue
LiVarAlias():int =
    var LvValue:li_int = 1
    set LvValue = 2
    LvValue
LiVarArray(P:[]int):[]int =
    var LvValue:[]int = P
    set LvValue = P
    LvValue

# Effects on a function with a `var` local
LiVarTransacts()<transacts>:int =
    var LvValue:int = 1
    set LvValue = 2
    LvValue
LiVarDecides()<decides><transacts>:int =
    var LvValue:int = 1
    set LvValue = 2
    LvValue
LiVarSuspends()<suspends>:int =
    var LvValue:int = 1
    set LvValue = 2
    LvValue

# In a method: locals, and `set` of a `var` member of the class
li_holder := class:
    LiField:int = 1
    var LiCount:int = 0
    var LiName:string = ""
    var LiWide:rational = 0
    LiGet():int = LiField
    LiDefault:int = block:
        LvValue := 3
        LvValue
    LiDefaultOfBase:float = block:
        LvValue := LiRatio
        LvValue
    LiMethod():int =
        LvValue := 2
        LvValue
    LiMethodField():int =
        LvValue := LiField
        LvValue
    LiMethodVarField():int =
        LvValue := LiCount
        LvValue
    LiMethodSelf():li_holder =
        LvValue := Self
        LvValue
    LiMethodCall():int =
        LvValue := LiGet()
        LvValue
    LiMethodVar(P:int):int =
        var LvValue:int = LiField
        set LvValue = P
        LvValue
    LiSet():void =
        set LiCount = 1
    LiSetResult():int =
        set LiCount = 1
    LiSetFromParam(P:int):int =
        set LiCount = P
        LiCount
    LiSetFromField():void =
        set LiCount = LiField
    LiSetFromItself():void =
        set LiCount = LiCount
    LiSetFromCall():void =
        set LiCount = LiGet()
    LiSetString(P:string):void =
        set LiName = P
    LiSetWide():void =
        set LiWide = LiCount
    LiSetTransacts()<transacts>:void =
        set LiCount = 2
    LiSetDecides()<decides><transacts>:void =
        set LiCount = 2
    LiSetInBlock():int =
        block:
            set LiCount = 2
        LiCount
    LiSwap():void =
        var LvValue:int = LiCount
        set LiCount = LiField
        set LvValue = LiCount
    LiSetFromLocals():void =
        LvOne := 1
        var LvTwo:int = LvOne
        set LiCount = LvOne
        set LiCount = LvTwo

li_derived := class(li_holder):
    LiMethod<override>():int =
        LvValue := LiField
        LvValue
    LiSetInherited(P:int):void =
        set LiCount = P
        set LiName = "derived"

li_with_default := interface:
    var LiTotal:int = 0
    LiAddToTotal(P:int):void =
        set LiTotal = P
    LiWithDefault():int =
        LvOne := 3
        var LvTwo:int = LvOne
        set LvTwo = 4
        LvTwo

# Who may write a `var` member, and a `var` member of an interface the class has
li_writers := class(li_with_default):
    var<private> LiHidden:int = 0
    var<protected> LiGuarded:int = 0
    var LiOpen<private>:int = 0
    LiSetEach():void =
        set LiHidden = 1
        set LiGuarded = 2
        set LiOpen = 3
        set LiTotal = 4
li_writers_derived := class(li_writers):
    LiSetGuarded():void =
        set LiGuarded = 5

li_struct_with_default := struct:
    LiStructDefault:int = block:
        LvValue := 4
        LvValue

# In a function and in a data definition of a module in the module
li_module := module:
    LiInnerBase<public>:int = 7
    LiInner<public>():int =
        LvValue := LiInnerBase
        LvValue
    LiInnerVar<public>():int =
        var LvValue:int = LiInnerBase
        set LvValue = 8
        LvValue
    LiInnerData<public>:int = block:
        LvValue := LiInnerBase
        LvValue
    li_inner_class<public> := class:
        var LiInnerCount<public>:int = 0
        LiInnerSet<public>(P:int):void =
            LvValue := P
            set LiInnerCount = LvValue
