# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, name}: AddFields gives the copy a numeric suffix; the copy's row stays collapsed.
import unreal

tools = unreal.VerseCodeModelTools
class_path = context["classPath"]
tools.add_fields(class_path, tools.get_field_text(class_path, context["name"]))
