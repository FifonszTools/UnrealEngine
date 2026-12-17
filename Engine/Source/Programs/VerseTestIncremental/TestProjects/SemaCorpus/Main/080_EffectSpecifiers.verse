# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The effect specifiers of a function: the attributes of the invocation it defines, each checked to be a class that can be used as an effect, and those of a parameter that is a function. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# One effect
EsTransacts()<transacts>:void = {}
EsComputes()<computes>:int = 1
EsReads()<reads>:int = 1
EsWrites()<writes>:void = {}
EsAllocates()<allocates>:void = {}
EsDecides()<decides>:int = 1
EsSuspends()<suspends>:void = {}

# Several
EsReadsWrites()<reads><writes>:void = {}
EsReadsAllocates()<reads><allocates>:void = {}
EsComputesReads()<computes><reads>:int = 1
EsDecidesTransacts()<transacts><decides>:int = 1
EsDecidesComputes()<computes><decides>:int = 1
EsSuspendsTransacts()<suspends><transacts>:void = {}

# With the specifiers of the name before them
EsPublic<public>()<transacts>:void = {}
EsInternal<internal>(X:int)<decides><transacts>:int = X

# The methods of a class, of an abstract class and of an interface
es_class := class:
    EsMethod()<transacts>:void = {}
    EsMethodDecides()<decides><computes>:int = 1
    EsMethodSuspends()<suspends>:void = {}
es_abstract := class<abstract>:
    EsAbstract()<reads>:int
    EsAbstractDecides()<transacts><decides>:int
es_interface := interface:
    EsMethod()<transacts>:void
    EsMethodDecides()<decides><transacts>:int

# An extension method
(X:int).EsExtension()<computes>:int = X

# A parameter that is a function, and one of its parameters that is
EsParamFunction(F()<transacts>:void):void = {}
EsParamFunctionDecides(F(:int)<decides><computes>:int):void = {}
EsParamFunctions(F()<computes>:int, G(:int)<reads>:int):void = {}
EsParamFunctionNested(F(G()<computes>:int)<transacts>:void):void = {}
EsParamFunctionWhere(F(:t)<computes>:t, X:t where t:type):t = X
