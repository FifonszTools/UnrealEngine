# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Not an action: what the function and access scripts share. The declaration itself is edited by the model, never as
# text here.
import re
import unreal


def access_level(name):
    """A level as the layout spells it (Public, EpicInternal) as the unreal.VerseCodeModelAccess member."""
    return getattr(unreal.VerseCodeModelAccess, re.sub(r"(?<!^)(?=[A-Z])", "_", name).upper())


def text(value):
    return value[0] if isinstance(value, list) and value else (value or "")


def spell(type_path):
    """A picked type as Verse source: a path is written qualified, (/Module:)name, so it needs no using."""
    if type_path.startswith("[]"):
        return "[]" + spell(type_path[2:])
    if type_path.startswith("?"):
        return "?" + spell(type_path[1:])
    if "/" not in type_path:
        return type_path
    module, _, short_name = type_path.rpartition("/")
    return "(%s:)%s" % (module, short_name)


def signature_of(context):
    return context.get("signature") or context.get("parametersText") or ""


def find_function(class_path, name, signature):
    for function in unreal.VerseCodeModelTools.get_functions(class_path):
        if function.name == name and (not signature or signature in (function.signature, function.parameters_text)):
            return function
    raise RuntimeError("%s declares no function %s%s" % (class_path, name, signature))


def parameter_lists(class_path, name):
    """The parameter lists of every overload of name, to tell the edited one apart afterwards."""
    return {function.parameters_text for function in unreal.VerseCodeModelTools.get_functions(class_path) if function.name == name}


def pane_key_after(class_path, name, lists_before):
    """The result that keeps the edited function's pane open: its key changes with its parameter list."""
    for function in unreal.VerseCodeModelTools.get_functions(class_path):
        if function.name == name and function.parameters_text not in lists_before:
            return {"newFieldName": "fn:" + name + function.parameters_text}
    return {}
