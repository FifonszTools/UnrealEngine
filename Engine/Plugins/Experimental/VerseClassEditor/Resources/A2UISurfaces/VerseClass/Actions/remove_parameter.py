# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, functionName, signature, parametersText, index} of a parameter row: the body is kept, and the
# message names the removed parameter when the body still uses it.
import importlib
import os
import re
import sys
import unreal

actions_dir = os.path.dirname(__file__)
if actions_dir not in sys.path:
    sys.path.insert(0, actions_dir)
import function_text
importlib.reload(function_text)

class_path = context["classPath"]
name = context["functionName"]
signature = function_text.signature_of(context)
function = function_text.find_function(class_path, name, signature)
index = int(context["index"])
removed = function.parameters[index].name
before = function_text.parameter_lists(class_path, name)
unreal.VerseCodeModelTools.remove_function_parameter(class_path, name, index, signature)
result = function_text.pane_key_after(class_path, name, before)
if re.search(r"(?<![\w.])%s\b" % re.escape(removed), function.body_text):
    result["message"] = "The body still uses %s, which no longer compiles." % removed
