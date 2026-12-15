# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

@attribscope_class @attribscope_struct @attribscope_enum @attribscope_interface @attribscope_module
cpp_name_attribute<epic_internal> := class<internal><computes>(attribute):
    CPPName:string

cpp_name<epic_internal><constructor>(CPPName:string)<computes> := cpp_name_attribute:
    CPPName := CPPName
