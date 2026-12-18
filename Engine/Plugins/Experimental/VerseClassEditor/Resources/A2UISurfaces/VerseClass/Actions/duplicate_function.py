# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, name, signature, parametersText}: declares a copy of the function under the first free
# Name1, Name2... no function of the class or its supertypes takes.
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

tools = unreal.VerseCodeModelTools
class_path = context["classPath"]
name = context["name"]
taken = {function.name for function in tools.get_functions(class_path, unreal.VerseCodeModelFieldFilter.ALL)}
suffix = 1
while "%s%d" % (name, suffix) in taken:
    suffix += 1
declaration = re.sub(r"\b%s(?=\s*[<(])" % re.escape(name), "%s%d" % (name, suffix), tools.get_function_text(class_path, name, function_text.signature_of(context)), count=1)
tools.add_function(class_path, declaration)
