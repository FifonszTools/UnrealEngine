# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# An attribute class as a type where it is no data type: a parameter, the return type of a function of a module, and the
# return type of a method of an attribute class

@attribscope_function @attribscope_data @attribscope_class
ntd_mark<public> := class<computes>(attribute) {}

@attribscope_function
ntd_note<public> := class<computes>(ntd_mark) {}

NtdTakesMark(Mark:ntd_mark):int = 1

NtdPassesMark(Mark:ntd_mark):ntd_mark = Mark

NtdPassesNote(Note:ntd_note)<computes>:ntd_mark = Note

NtdTakesBoth(Mark:ntd_mark, Note:ntd_note):ntd_mark = Mark

ntd_keeper<public> := class<computes>(attribute):
    NtdKeep(Mark:ntd_mark)<computes>:ntd_mark = Mark
    NtdNarrow(Note:ntd_note)<computes>:ntd_note = Note

ntd_user := class:
    NtdCount(Mark:ntd_mark):int = NtdTakesMark(Mark)

    @ntd_mark
    NtdMarked:int = 0

    @ntd_note
    NtdNoted():int = NtdMarked

@ntd_mark
ntd_marked_class := class {}
