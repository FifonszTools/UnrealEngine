# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, functionName, signature, parametersText, index, typeVersePath} of a parameter row: typeVersePath
# as set_function_return_type.py takes it. Only the type changes; the name, default and ? stay.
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
unreal.VerseCodeModelTools.set_function_parameter_type(class_path, name, int(context["index"]), function_text.spell(function_text.text(context["typeVersePath"])), function_text.signature_of(context))
result = function_text.pane_key_after(class_path, name, before)
