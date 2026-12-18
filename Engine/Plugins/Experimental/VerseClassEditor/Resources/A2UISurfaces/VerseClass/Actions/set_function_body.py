# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, name, signature, parametersText, bodyText}: replaces the function's body with bodyText, Verse
# statements at no indentation; an empty body is written as {}.
import importlib
import os
import sys
import unreal

actions_dir = os.path.dirname(__file__)
if actions_dir not in sys.path:
    sys.path.insert(0, actions_dir)
import function_text
importlib.reload(function_text)

unreal.VerseCodeModelTools.set_function_body(context["classPath"], context["name"], function_text.text(context["bodyText"]), function_text.signature_of(context))
