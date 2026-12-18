# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, name, signature, parametersText}: puts the function's declaration, body included, on the
# clipboard. Give it no description.
import importlib
import os
import sys
import unreal

actions_dir = os.path.dirname(__file__)
if actions_dir not in sys.path:
    sys.path.insert(0, actions_dir)
import function_text
importlib.reload(function_text)

result = {"clipboard": unreal.VerseCodeModelTools.get_function_text(context["classPath"], context["name"], function_text.signature_of(context))}
