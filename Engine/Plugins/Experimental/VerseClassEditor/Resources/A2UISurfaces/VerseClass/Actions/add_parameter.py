# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, name, signature, parametersText} of a function row: appends NewParam:int under the first free
# NewParam, NewParam1... name. The body is kept.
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
name = context["name"]
signature = function_text.signature_of(context)
taken = {parameter.name for parameter in function_text.find_function(class_path, name, signature).parameters}
parameter = "NewParam"
suffix = 1
while parameter in taken:
    parameter = "NewParam%d" % suffix
    suffix += 1
before = function_text.parameter_lists(class_path, name)
unreal.VerseCodeModelTools.add_function_parameter(class_path, name, parameter + ":int", signature)
result = function_text.pane_key_after(class_path, name, before)
