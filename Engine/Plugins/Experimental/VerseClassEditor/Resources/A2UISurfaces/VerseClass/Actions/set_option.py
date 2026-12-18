# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, name (the option's dotted value path), set, override}: set makes the option hold its value type's
# default, which set_value then sets at <name>.Value; otherwise the option holds none, `false`. override first makes the
# class override the inherited member that holds the option, as does a path into an inherited member's value.
import unreal

tools = unreal.VerseCodeModelTools
class_path = context["classPath"]
value_path = context["name"]
root_name = value_path.split(".")[0]
own_names = {str(field.get_editor_property("Name")) for field in tools.get_fields(class_path, unreal.VerseCodeModelFieldFilter.OWN)}
if context.get("override") or ("." in value_path and root_name not in own_names):
    tools.override_field(class_path, root_name)

if context.get("set"):
    tools.set_option(class_path, value_path)
else:
    tools.unset_option(class_path, value_path)
