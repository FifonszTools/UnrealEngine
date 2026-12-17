# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# The default of a parameter: a literal of each kind, an option, an array, a tuple, arithmetic, a call, another parameter, an archetype, a call with `transacts` in a function that has it, in a method, two defaults, and a call that takes the default. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

PdOne(?X:int = 1):int = X

PdTwo(X:int, ?Y:int = 2):int = X + Y

PdFloat(?X:float = 1.5):float = X

PdString(?X:string = "abc"):string = X

PdOption(?X:?int = false):?int = X

PdSome(?X:?int = option{1}):?int = X

PdArray(?X:[]int = array{1, 2}):[]int = X

PdTuple(?X:tuple(int, float) = (1, 2.0)):int = X(0)

PdLogic(?X:logic = true):logic = X

PdSum(?X:int = 1 + 2):int = X

PdGet()<computes>:int = 3

PdCall(?X:int = PdGet()):int = X

PdOther(X:int, ?Y:int = X):int = Y

pd_class := class<computes>:
    A:int = 1

PdArchetype(?X:pd_class = pd_class{}):int = X.A

PdArchetypeField(?X:pd_class = pd_class{A := 2}):int = X.A

PdTransacts()<transacts>:int = 4

PdEffect(?X:int = PdTransacts())<transacts>:int = X

PdDecides(?X:int = PdTransacts())<transacts><decides>:int = X

PdDefaultEffects(?X:int = PdTransacts()):int = X

pd_methods := class:
    B:int = 1

    Method(?X:int = 1):int = X + B

    MethodCall(?X:int = PdGet()):int = X

    MethodTransacts(?X:int = PdTransacts()):int = X

PdTwoDefaults(?X:int = 1, ?Y:float = 2.0):int = X

PdCallOne():int = PdOne()

PdCallNamed():int = PdOne(?X := 5)

PdRational(?X:rational = 1):rational = X

PdAny(?X:any = 1):void = {}

PdComparable(?X:comparable = 1):void = {}

PdInf(?X:float = Inf):float = X

PdNaN(?X:float = NaN):float = X

PdNegativeInf(?X:float = -Inf):float = X

PdInfArray(?X:[]float = array{Inf}):[]float = X

PdInfOption(?X:?float = option{Inf}):?float = X

PdInfTuple(?X:tuple(float, float) = (Inf, NaN)):float = X(0)

PdInfTwo(?X:float = Inf, ?Y:float = NaN):float = X + Y

pd_inf_methods := class:
    C:float = 1.0

    MethodInf(?X:float = Inf):float = X

    MethodNaN(?X:float = NaN):float = X + C

PdEarlier(X:int, ?Y:int = X):int = Y

PdEarlierNamed(?X:int = 1, ?Y:int = X):int = Y
