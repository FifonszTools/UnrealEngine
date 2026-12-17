# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Attributes on an identifier that means a function, of classes that may be used with an identifier or an expression.

@attribscope_function @attribscope_identifier
ia_on_identifier<public> := class(attribute){}

@attribscope_function @attribscope_expression
ia_on_expression<public> := class(attribute){}

IaOne()<computes>:int = 1

IaSeveral(X:int)<computes>:int = X
IaSeveral(X:float)<computes>:float = X

IaCalls()<computes>:int = IaOne<ia_on_identifier>() + IaOne<ia_on_expression>() + IaSeveral<ia_on_identifier>(1)

IaTwo()<computes>:int = IaOne<ia_on_identifier><ia_on_expression>()

ia_holder<public> := class:
    Base<public>:int = 2
    Get()<computes>:int = Base
    Use()<computes>:int = Get<ia_on_identifier>() + IaSeveral<ia_on_expression>(Base)
