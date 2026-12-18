# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath}: removes every interface from the super list, keeping the superclass.
import unreal

tools = unreal.VerseCodeModelTools
class_path = context["classPath"]
for supertype in tools.get_class_info(class_path).supertypes:
    if tools.get_verse_path_kind(supertype).name.upper() != "CLASS":
        tools.remove_supertype(class_path, supertype)
