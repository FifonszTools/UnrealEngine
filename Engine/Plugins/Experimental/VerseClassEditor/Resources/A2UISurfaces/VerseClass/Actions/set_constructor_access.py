# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, access}: one of /class/constructorAccessOptions values; "" clears the constructor's own access level.
import importlib
import os
import sys
import unreal

actions_dir = os.path.dirname(__file__)
if actions_dir not in sys.path:
    sys.path.insert(0, actions_dir)
import function_text
importlib.reload(function_text)

tools = unreal.VerseCodeModelTools
class_path = context["classPath"]
access = function_text.text(context.get("access"))
if access:
    tools.set_class_constructor_access(class_path, function_text.access_level(access))
else:
    tools.clear_class_constructor_access(class_path)
