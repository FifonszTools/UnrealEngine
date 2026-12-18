# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Shared by the scc_*.py actions: the class's .verse file and one revision control operation on it, with the refusal
# as the action's message.
import os
import unreal


def file_path(class_path):
    path = unreal.VerseCodeModelTools.get_class_info(class_path).get_editor_property("SourceFilePath")
    return os.path.normpath(path) if path else ""


def run(context, operation, verb):
    path = file_path(context["classPath"])
    if not path or not os.path.isfile(path):
        return {"message": "The class has no .verse file yet; save it first."}
    if not unreal.SourceControl.is_available():
        return {"message": "Revision control is not available."}
    if not operation(path):
        error = unreal.SourceControl.last_error_msg() if hasattr(unreal.SourceControl, "last_error_msg") else None
        detail = str(error) if error and str(error) else "see the Output Log"
        return {"message": "Could not %s %s: %s" % (verb, os.path.basename(path), detail)}
    return {}
