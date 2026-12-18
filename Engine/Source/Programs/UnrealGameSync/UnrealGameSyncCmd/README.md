# Inspect a Perforce sync with `ugs sync-plan`

Choose a command based on what you need to do.

* Use `ugs sync-plan -Json` for read-only access to sync paths and ordered
  filter rules. Run it at the root of an initialized Perforce workspace.
* Use `ugs filter` to inspect or change categories and view rules. Running it
  without arguments still writes `.ugs/settings.json` and `.ugs/p4sync.txt`.
* Use `ugs lore-view` to generate a Lore view. Add `-Check=<file>` to compare
  its decisions with UGS for a list of paths, one per line.

## Export a sync plan

```text
ugs sync-plan -Json
ugs sync-plan -Json -Binaries
```

The command reads local settings and queries Perforce. It leaves workspace files,
settings, state, caches, and the Perforce have list unchanged. Standard CLI logging
still applies. The branch must be mapped at the client root. The project must
map exactly once, at its client-relative path under that root. Lore workspaces,
including those pending Lore recovery, are unsupported.

`-Binaries` applies the project's zipped binaries filter when archives are enabled.
The command does not look up archive availability, choose a changelist, or enumerate
individual revisions. Use the same binary option as the intended sync.

## Reading the result

Check the exit code before parsing stdout. Success writes one JSON object to
stdout. Diagnostics go to stderr with `-Json`. A failed command produces no usable
plan. Stop on failure or an unknown version. Never substitute an unrestricted view.

A version 1 response for an example workspace looks like this.

```json
{
  "Version": 1,
  "ServerAndPort": "perforce.example.com:1666",
  "UserName": "dev",
  "ClientName": "dev_main",
  "StreamName": "//Depot/Main",
  "Root": "C:\\Work\\Main",
  "BranchPath": "",
  "ProjectPath": "/Game/Test.uproject",
  "Binaries": false,
  "SkippedConfigScripts": false,
  "RelativeSyncPaths": ["/*", "/Game/...", "/Engine/..."],
  "SyncFilter": ["-/Game/Private/...", "/Game/Private/Keep/..."],
  "TransferExclusions": ["/Engine/Build/Build.version"],
  "UnresolvedWorkspaceCategories": [],
  "UnresolvedGlobalCategories": []
}
```

* Check the workspace identity before using the result. `ServerAndPort` and
  `UserName` are saved settings and can be null when inherited. `StreamName`
  can be null for a classic client. `Root` is an absolute local path.
* `Binaries` reports the effective setting after applying the archive preference.
* `RelativeSyncPaths` gives the starting paths relative to the root. `/*` selects
  top-level files and `/...` selects the entire tree.
* Apply `SyncFilter` in order using UGS file filter semantics. A later rule can
  re-include a previously excluded path. Preserve the order and wildcards.
  `TransferExclusions` lists additional paths UGS omits from the file transfer.
* `UnresolvedWorkspaceCategories` and `UnresolvedGlobalCategories` list category
  IDs saved in the workspace and global filters respectively that the selected
  project does not define. UGS ignores these IDs when calculating the rules.
  Check both lists before applying the plan. A global ID may belong to another
  project. If an expected exclusion is missing, review the filter in UGS first.
* `SkippedConfigScripts` is true when the configuration declares dynamic injection
  scripts. Planning never executes them. A real sync may load additional settings.
  Only use the plan for automated changes if you have verified that those scripts
  cannot change the selected files. Otherwise use a normal UGS sync.

Like a normal sync, the plan reuses cached project metadata while the workspace
settings timestamp and stream match. Editing the project file alone may not
refresh that metadata. Missing settings can use defaults, but unreadable global
or project settings stop the command. Recompute the plan when settings, project
configuration, or sync options change.
