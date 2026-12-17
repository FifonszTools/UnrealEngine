# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Overrides: a method with a qualifier on its name, which overrides the function of the class the qualifier names or is a new function of its own class. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact, identifier and expression line it lists of it is expected to be `same`.

# The qualifier is the class that first defines the function: an override, at each depth
dao_q_base := class<abstract>:
    DaoQ(X:int):int
    DaoQBody(X:int):int = X
dao_q_child := class(dao_q_base):
    (dao_q_base:)DaoQ<override>(X:int):int = X + 1
dao_q_grandchild := class(dao_q_child):
    (dao_q_base:)DaoQ<override>(X:int):int = X + 2
    (dao_q_base:)DaoQBody<override>(X:int):int = X + 3

# The qualifier is the method's own class: a new function, and a new overload of an inherited name
dao_q_new := class(dao_q_child):
    (dao_q_new:)DaoQNew(X:int):int = X
    (dao_q_new:)DaoQBody(X:float):int = 0

# Two interfaces with a function of one name: the qualifier says which of the two a method overrides
dao_q_first := interface:
    DaoQBoth(X:int):int
dao_q_second := interface:
    DaoQBoth(X:int):int
dao_q_both := class(dao_q_first, dao_q_second):
    (dao_q_first:)DaoQBoth<override>(X:int):int = 1
    (dao_q_second:)DaoQBoth<override>(X:int):int = 2

# The qualifier by its path
dao_q_path := class(dao_q_base):
    (/incremental.test/SemaCorpus/Main/dao_q_base:)DaoQ<override>(X:int):int = X
