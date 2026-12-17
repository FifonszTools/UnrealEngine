# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# The body of a constructor function of an attribute class: an archetype of an attribute class is what such a function returns.

@attribscope_data @attribscope_function @attribscope_class
ca_note<public> := class<computes>(attribute):
    Text<public>:string = ""

CaNote<public><constructor>(Text:string)<computes> := ca_note:
    Text := Text

CaNoteBraces<public><constructor>()<computes> := ca_note{Text := "braces"}
