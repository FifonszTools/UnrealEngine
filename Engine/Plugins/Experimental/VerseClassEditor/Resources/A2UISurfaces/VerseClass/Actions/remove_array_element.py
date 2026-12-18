# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, name (the element's dotted value path, e.g. Counts.0)}: the elements after it move down one index.
import unreal

unreal.VerseCodeModelTools.remove_array_element(context["classPath"], context["name"])
