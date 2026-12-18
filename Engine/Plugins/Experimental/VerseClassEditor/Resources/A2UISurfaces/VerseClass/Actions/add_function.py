# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, declaration}: one function declaration with its body; with no declaration, an empty
# NewFunction<public>():void = {} under the first name no function of the class or its supertypes takes. The new
# function's edit pane opens.
import unreal

tools = unreal.VerseCodeModelTools
class_path = context["classPath"]
declaration = context.get("declaration")
if not declaration:
    taken = {function.name for function in tools.get_functions(class_path, unreal.VerseCodeModelFieldFilter.ALL)}
    name = "NewFunction"
    suffix = 1
    while name in taken:
        name = "NewFunction%d" % suffix
        suffix += 1
    declaration = name + "<public>():void = {}"
added = tools.add_function(class_path, declaration)
for function in reversed(tools.get_functions(class_path)):
    if function.name == added:
        result = {"newFieldName": "fn:" + added + function.parameters_text}
        break
