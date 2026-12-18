# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, name, signature, parametersText, inherited, origin}: overrides an inherited function, or drops
# the class's override of one, restoring the supertype's.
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
signature = function_text.signature_of(context)
if context.get("inherited"):
    tools.override_function(context["classPath"], context["name"], signature)
elif context.get("origin") == "Override":
    tools.clear_function_override(context["classPath"], context["name"], signature)
