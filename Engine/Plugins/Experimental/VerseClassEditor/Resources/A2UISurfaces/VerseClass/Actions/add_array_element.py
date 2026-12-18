# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, name (the array's dotted value path)}: appends a default element.
import unreal

unreal.VerseCodeModelTools.add_array_element(context["classPath"], context["name"])
