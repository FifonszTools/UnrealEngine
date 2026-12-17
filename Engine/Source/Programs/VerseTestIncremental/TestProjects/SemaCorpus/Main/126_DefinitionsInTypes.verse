# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# A type alias or a class written where a type is expected is a member of the module the type is in, as one written at the top: in the value domain of data, under a type former, in the value of a type alias under a type former, in the super types of a class and of an interface, one in another, in a `module{..}` and named from outside it with a specifier of its own. Its name is known to the definitions after it and to those before it. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

TdtData:(tdt_alias := int) = 1
TdtUse:tdt_alias = 2
TdtClassData:(tdt_class := class<computes>{}) = tdt_class{}
TdtClassUse:tdt_class = tdt_class{}
TdtOption:?(tdt_array := []int) = false
TdtArrayUse:tdt_array = array{1}
tdt_option := ?(tdt_member_class := class{A:int = 1})
TdtFunction(A:tdt_member_class, B:tdt_option):void = {}
tdt_sub := class<computes>((tdt_super := class<computes>{B:int = 2})){}
TdtSuperUse:tdt_super = tdt_sub{}
tdt_interface := interface((tdt_base := interface{F():int})){}
tdt_implements := class(tdt_base){ F<override>():int = 1 }
TdtOuter:(tdt_outer := ?(tdt_inner := float)) = false
TdtInnerUse:tdt_inner = 1.0
TdtOuterUse:tdt_outer = false
tdt_module := module:
    TdtModuleData<public>:(tdt_module_alias<public> := int) = 1
    TdtModuleUse:tdt_module_alias = 2
TdtQualifiedUse:tdt_module.tdt_module_alias = 3
