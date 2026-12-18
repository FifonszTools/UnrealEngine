# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Helper module, not an action: which classes the pickers offer, told by the tag the asset reflection puts on the
# classes it generates. A class tagged reflected stands for an asset and is not the user's to open; build_model.py
# shows what it declares as the class below it. The asset's concrete class is the user's to edit: the first edit authors
# it. It carries no tag: it is the class that derives the reflected class at the path made from the asset's.
import unreal

# Spelled as declared: list_classes_with_attribute takes a Verse path, whose steps after the domain are case-sensitive.
# has_tag compares in lower case, since the code model reports the domain in lower case.
REFLECTED_CLASS_TAG = "/UnrealEngine.com/VerseAssetReflection/reflected_class"

# What the asset reflection names an asset's reflected class with after the asset's own name, which names its concrete
# class beside it: FVerseAssetClassPaths.
REFLECTED_CLASS_SUFFIX = "_reflected"


def has_tag(attribute_paths, tag):
    return any(str(path).lower() == tag.lower() for path in attribute_paths)


def visible_class_paths():
    tools = unreal.VerseCodeModelTools
    reflected = {str(path) for path in tools.list_classes_with_attribute(REFLECTED_CLASS_TAG)}
    return sorted(path for path in (str(path) for path in tools.list_classes("")) if path not in reflected)


def concrete_class_path(reflected_class_path):
    """The path of the concrete class of the asset a reflected class stands for; "" for a path that is no reflected class's."""
    path = str(reflected_class_path)
    return path[:-len(REFLECTED_CLASS_SUFFIX)] if path.endswith(REFLECTED_CLASS_SUFFIX) and len(path) > len(REFLECTED_CLASS_SUFFIX) else ""


def is_concrete_class(class_path, supertype_paths, reflected_class_paths):
    """Whether class_path is the concrete class of an asset: it derives the asset's reflected class and is at the path the
    asset's gives it. A class of the user's own that derives a reflected class from another path is not one."""
    reflected = {str(path).lower() for path in reflected_class_paths}
    return any(str(supertype).lower() in reflected and concrete_class_path(supertype).lower() == str(class_path).lower() for supertype in supertype_paths)


def concrete_class_paths():
    """The concrete class of every asset the reflection gave classes, among the classes the model lists."""
    tools = unreal.VerseCodeModelTools
    listed = {str(path).lower(): str(path) for path in tools.list_classes("")}
    paths = []
    for reflected_path in tools.list_classes_with_attribute(REFLECTED_CLASS_TAG):
        concrete = listed.get(concrete_class_path(reflected_path).lower())
        if concrete:
            paths.append(concrete)
    return paths
