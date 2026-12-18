# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, functionName, signature, parametersText, index, newName} of a parameter row: uses in the body are
# renamed with it; a member access such as Other.Name and the left of a := are not uses.
import importlib
import os
import sys
import unreal

actions_dir = os.path.dirname(__file__)
if actions_dir not in sys.path:
    sys.path.insert(0, actions_dir)
import function_text
importlib.reload(function_text)

class_path = context["classPath"]
name = context["functionName"]
before = function_text.parameter_lists(class_path, name)
unreal.VerseCodeModelTools.rename_function_parameter(class_path, name, int(context["index"]), function_text.text(context["newName"]), function_text.signature_of(context))
result = function_text.pane_key_after(class_path, name, before)
