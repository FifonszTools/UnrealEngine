# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# `using` at the top level of a snippet and in the body of a `module{..}`. The modules used are of package Digest (Digest/Digest.digest.verse). Every fact and identifier line `semacompare Main` lists of this file is expected to be `same`.

# Names of the modules that are used below, above the `using`s
UsingAbove:?digest_using_class = false
UsingAboveSignature(C:digest_using_class):?digest_inner_class = false

# By path
using{/incremental.test/SemaCorpus/DigestUsing}

# By name: the module is found from the snippet's scope. Package Unseen has a class of the name, which Main does not see.
using{DigestModule}

# By a dotted name: the right side is a member of the module on the left
using{DigestModule.DigestDeep}

# A module a second time, by name, and a module by a name that a `using` above gives
using{DigestUsing}
using{DigestUsingDeep}

# Below the `using`s
UsingBelow:?digest_inner_class = false
UsingBelowDeep:[]digest_deep_class = array{}
UsingBelowUsingDeep:?digest_using_deep_class = false

# The module around Main's root module, by path. DigestModule gives `digest_inner_class`, and so does this module, from package Unseen, which Main does not see. `digest_class` is found through the `using` and at the module itself.
using{/incremental.test/SemaCorpus}
UsingFiltered:?digest_inner_class = false
UsingAndWalk:?digest_class = false

# In the body of a `module{..}`: what the body uses, and what the snippet around it uses
UsingBody := module:
    UsingBodyAbove:?digest_deep_class = false
    using{DigestModule.DigestDeep}
    UsingBodyBelow:?digest_deep_class = false
    UsingBodyOfSnippet:?digest_using_class = false

    # A module in it: what the modules around it use
    UsingBodyInner := module:
        UsingInnerOfBody:?digest_deep_class = false
        UsingInnerOfSnippet:?digest_inner_class = false

        # The operand is looked up with what the modules around it use: DigestUsingDeep is of DigestUsing
        using{DigestUsingDeep}
        UsingInnerOwn:?digest_using_deep_class = false

# A module whose body uses what the snippet does not
UsingBodyOnly := module:
    using{/incremental.test/SemaCorpus/Main/UsingTarget}
    UsingOnlyBelow:?digest_using_class = false
    UsingOnlyData:int = 1
UsingTarget := module:
    UsingTargetData:int = 1
