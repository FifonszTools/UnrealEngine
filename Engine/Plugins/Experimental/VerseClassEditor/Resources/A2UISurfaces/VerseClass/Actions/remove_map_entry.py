# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, name (the entry's dotted value path, e.g. Scores.0)}: the entries after it move down one index.
import unreal

unreal.VerseCodeModelTools.remove_map_entry(context["classPath"], context["name"])
