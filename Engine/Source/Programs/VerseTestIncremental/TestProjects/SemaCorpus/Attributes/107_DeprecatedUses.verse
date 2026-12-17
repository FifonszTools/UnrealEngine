# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Uses of the deprecated definitions of `105_Deprecated.verse`, each of which is the warning 2009 on both sides: in the type of data, of a parameter and of a result, as a super class and a super interface, in a type alias, under a type former, an override of a deprecated method; and in a body, a call, a read, a member, a method, a member of a deprecated module, an archetype, the type of a local, a class of a deprecated module and an enumerator. This package is the one of the corpus that has warnings: `semacompare Attributes` lists those of this file alone, and every fact it lists of it is expected to be `same`.

# In declarations
DuTyped(X:dpr_class):void = {}
DuResult():?dpr_struct = false
du_sub := class(dpr_class){}
du_impl := class(dpr_interface){}
du_field := class{DuOption:?dpr_class_message = false}
du_alias := dpr_class_message
DuArray:[]dpr_alias = array{}
du_overrides := class(dpr_base):
    DprOverridden<override>():int = 9

# In bodies
DuCall():int = DprFunction()
DuRead():int = DprData
DuMember(C:dpr_live_class):int = C.DprMember
DuMethod(C:dpr_live_class):int = C.DprMethod() + C.DprLiveMethod()
DuQualified():int = dpr_module.DprInModule
DuInner():int = dpr_module.dpr_inner.DprInInner()
DuArchetype():void =
    L:dpr_class = dpr_class{}
DuEnumerator():void =
    E := dpr_enum.DprSecond
DuInModule():void =
    L:?dpr_module.dpr_in_module_class = false
DuLive():int = dpr_live_module.DprInLive

# In the type of data of the module: the digest writes the `using` of the deprecated module with `@deprecated`
DuDigestField:?dpr_module.dpr_in_module_class = false
