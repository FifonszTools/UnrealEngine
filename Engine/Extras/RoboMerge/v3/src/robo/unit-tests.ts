// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import { ContextualLogger } from '../common/logger';
import { runTests as autoBranchUpdater_runTests } from './autobranchupdater-tests';
import { runTests as backout_restore_runTests } from './backout-restore-tests';
import { runTests as backout_runTests } from './backout-tests';
import { runTests as blockage_ops_runTests } from './blockage-ops-tests';
import { runTests as botMigration_runTests } from './bot-migration-tests';
import { runTests as botMigrationChain_runTests } from './bot-migration-chain-tests';
import { runTests as allowlistFilter_runTests } from './changelistfilter-allowlist-tests';
import { runTests as perforceGroupFilter_runTests } from './changelistfilter-perforcegroup-tests';
import { runTests as caller_runTests } from './caller-tests';
import { runTests as callerTimeouts_runTests } from './caller-timeouts-tests';
import { runTests as agentAllowlist_runTests } from './agent-allowlist-tests';
import { runTests as conflicts_runTests } from './conflicts-tests';
import { runTests as gate_runTests } from './gate';
import { runTests as integrationCollisionLog_runTests } from './integration-collision-log-tests';
import { runTests as ipcVisibility_runTests } from './ipc-visibility-tests';
import { runTests as graph_runTests } from './graph';
import { runTests as mcp_runTests } from './mcp-tests';
import { runTests as nodeRename_runTests } from './node-rename-tests';
import { runTests as sharedArgs_runTests } from './shared-args-tests';
import { runTests as shelfSubmit_runTests } from './shelf-submit-tests';
import { runTests as notifications_runTests } from './notifications';
import { runTests as pauseState_runTests } from './pause-state-tests';
import { runTests as macro_runTests } from './macro-tests';
import { runTests as sourceTags_runTests } from './source-tags-tests';
import { runTests as statusViews_runTests } from './status-views-tests';
import { runTests as targets_runTests } from './targets';
import { runTests as trackChange_runTests } from './trackchange-tests';
import { runTests as tweakables_runTests } from './tweakables-tests';
import { runTests as viewMapper_runTests } from '../common/p4-view-mapper-tests';
import { runTests as p4util_runTests } from '../common/p4util-tests';
import { runTests as logStore_runTests } from '../common/log-store-tests';
import { runTests as logAccess_runTests } from './log-access-tests';
import { runTests as logRedact_runTests } from './log-redact-tests';
import { runTests as stompVerify_runTests } from './stomp-verify-tests';
import { runTests as p4ConnectionPool_runTests } from '../common/p4-connection-pool-tests';
import { runTests as resolveOwnCl_runTests } from './resolve-own-cl-tests';
import { runTests as resolvingChange_runTests } from './resolving-change-tests';
import { runTests as copyBinaries_runTests } from './copy-binaries-tests';
import { runTests as jsonMergeCheck_runTests } from './json-merge-check-tests';
import { runTests as structuredMerge_runTests } from './structured-merge-tests';
import { runTests as queryProcess_runTests } from './query-process-tests';
import { runTests as projection_runTests } from './projection-tests';

const unitTestsLogger = new ContextualLogger('Unit Tests')

const tests = [
	gate_runTests,
	graph_runTests,
	nodeRename_runTests,
	botMigration_runTests,
	botMigrationChain_runTests,
	sharedArgs_runTests,
	notifications_runTests,
	targets_runTests,
	macro_runTests,
	backout_restore_runTests,
	backout_runTests,
	blockage_ops_runTests,
	pauseState_runTests,
	conflicts_runTests,
	shelfSubmit_runTests,
	mcp_runTests,
	tweakables_runTests,
	integrationCollisionLog_runTests,
	ipcVisibility_runTests,
	viewMapper_runTests,
	p4util_runTests,
	sourceTags_runTests,
	trackChange_runTests,
	logStore_runTests,
	logAccess_runTests,
	logRedact_runTests,
	allowlistFilter_runTests,
	perforceGroupFilter_runTests,
	statusViews_runTests,
	caller_runTests,
	callerTimeouts_runTests,
	agentAllowlist_runTests,
	autoBranchUpdater_runTests,
	stompVerify_runTests,
	p4ConnectionPool_runTests,
	resolveOwnCl_runTests,
	resolvingChange_runTests,
	copyBinaries_runTests,
	jsonMergeCheck_runTests,
	structuredMerge_runTests,
	queryProcess_runTests,
	projection_runTests
]

async function run() {
	let failed = 0
	for (const test of /**/tests/*/tests.slice(0, 3)/**/) {
		failed += await test(unitTestsLogger)	
	}

	process.exitCode = failed
}

run()
