# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The valid side of each rule of a `using`, a module alias and the parts of a module: every `using` here names a module, every path a logical scope, and the parts of each module have one `@available`: none, as `available` is of no package of this project. Every fact and identifier line `semacompare Main` lists of this file is expected to be `same`.

# Modules in modules, each with a class and a struct, which a path lists as its possible segments
MuOuter := module:
    mu_outer_class<public> := class{}
    mu_outer_struct<public> := struct{}
    MuInner<public> := module:
        mu_inner_class<public> := class{}
        MuDeep<public> := module:
            mu_deep_class<public> := class{}

# A path to a module in a module, and to one in that
using{/incremental.test/SemaCorpus/Main/MuOuter/MuInner}
using{/incremental.test/SemaCorpus/Main/MuOuter/MuInner/MuDeep}
MuByPath:?mu_inner_class = false
MuByDeepPath(X:mu_deep_class):int = 0

# A module alias as the operand, and an alias of a module in a module
MuAlias := import(/incremental.test/SemaCorpus/Main/MuOuter)
using{MuAlias}
mu_by_alias := ?mu_outer_class
mu_by_alias_struct := ?mu_outer_struct
MuAliasDeep := import(/incremental.test/SemaCorpus/Main/MuTarget/MuTargetInner)
using{MuAliasDeep}
mu_by_alias_deep := ?mu_target_inner_class

# A name with a qualifier that is a path, and one whose qualifier is a module by name
using{(/incremental.test/SemaCorpus/Main:)MuQualified}
using{(MuQualified:)MuQualifiedInner}
mu_by_qualified := ?mu_qualified_class
mu_by_qualified_inner := ?mu_qualified_inner_class

# A dotted name
using{MuDotted.MuDottedInner}
mu_by_dotted := ?mu_dotted_inner_class

MuTarget := module:
    MuTargetInner<public> := module:
        mu_target_inner_class<public> := class{}
MuQualified := module:
    mu_qualified_class<public> := class{}
    MuQualifiedInner<public> := module:
        mu_qualified_inner_class<public> := class{}
MuDotted := module:
    MuDottedInner<public> := module:
        mu_dotted_inner_class<public> := class{}

# A module of two parts, this `module{..}` definition and the directory MuDir: neither has `@available`
MuDir := module:
    mu_dir_body_class<public> := class{}
    mu_dir_body_to_file<public> := ?mu_dir_file_class
using{MuDir}
mu_by_dir_body := ?mu_dir_body_class
mu_by_dir_file := ?mu_dir_file_class

# In the body of a module: a path, an alias of a module and a `using` of that alias
MuBody := module:
    using{/incremental.test/SemaCorpus/Main/MuBodyTarget}
    mu_body_by_path := ?mu_body_target_class
    MuBodyAlias := import(/incremental.test/SemaCorpus/Main/MuBodyOther)
    using{MuBodyAlias}
    mu_body_by_alias := ?mu_body_other_class
MuBodyTarget := module:
    mu_body_target_class<public> := class{}
MuBodyOther := module:
    mu_body_other_class<public> := class{}

# `import[..]` is an alias as `import(..)`
MuBracketAlias := import[/incremental.test/SemaCorpus/Main/MuBracketTarget]
using{MuBracketAlias}
mu_by_bracket_alias := ?mu_bracket_target_class
MuBracketTarget := module:
    mu_bracket_target_class<public> := class{}
