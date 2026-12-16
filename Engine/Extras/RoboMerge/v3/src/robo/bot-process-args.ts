// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import * as os from 'os';
import * as path from 'path';
import { Arg } from '../common/args';
import { DEFAULT_SOURCE_TAGS } from './source-tags';
import { SHARED_ARGS } from './shared-args';

// A bad list stops startup rather than failing each incognito merge
export function parseIncognitoStripLines(str: string): string[] {
	if (!str.trim()) {
		return []
	}
	const what = 'incognitoStripLines (ROBO_INCOGNITO_STRIP_LINES)'
	let patterns: unknown
	try {
		patterns = JSON.parse(str)
	}
	catch (err) {
		throw new Error(`Invalid ${what}: ${(err as Error).message}`)
	}
	if (!Array.isArray(patterns) || patterns.some(pattern => typeof pattern !== 'string')) {
		throw new Error(`Invalid ${what}: must be a JSON list of regex strings`)
	}
	for (const pattern of patterns) {
		try {
			new RegExp(pattern, 'i')
		}
		catch (err) {
			throw new Error(`Invalid ${what}: ${(err as Error).message}`)
		}
	}
	return patterns
}

// Boot args of the bot process (robo.ts), also read by the query process so both run with the same settings
export const BOT_PROCESS_ARGS: {[param: string]: Arg<any>} = {
	...SHARED_ARGS,
	botname: {
		match: /^-botname=([a-zA-Z0-9_,]+)$/,
		parse: (str: string) => str.split(','),
		env: 'BOTNAME',
		dflt: ["TEST"]
	},
	runbots: {
		match: /^-runbots=(.+)$/,
		parse: (str: string) => {
			if (str === "yes")
				return true;
			if (str === "no")
				return false;
			throw new Error(`Invalid -runbots=${str}`);
		},
		env: 'ROBO_RUNBOTS',
		dflt: true
	},

	hostInfo: {
		match: /^-hostInfo=(.+)$/,
		env: 'ROBO_HOST_INFO',
		dflt: os.hostname()
	},

	externalUrl: {
		match: /^-externalUrl=(.+)$/,
		env: 'ROBO_EXTERNAL_URL',
		dflt: 'https://127.0.0.1'
	},

	branchSpecsRootPath: {
		match: /^-bs_root=(.*)$/,
		env: 'ROBO_BRANCHSPECS_ROOT_PATH',
		dflt: '//GamePlugins/Main/Programs/RoboMerge/data'
	},

	// Merge tags robomerge follows but does not write, as JSON (see SourceTagDefinition in
	// source-tags.ts for the fields). Setting this replaces DEFAULT_SOURCE_TAGS; robomerge's
	// own #ROBOMERGE-SOURCE is built in and always followed. Pass '[]' to follow only that --
	// an empty value reads as unset and keeps the defaults.
	sourceTags: {
		match: /^-sourceTags=(.*)$/,
		env: 'ROBO_SOURCE_TAGS',
		dflt: JSON.stringify(DEFAULT_SOURCE_TAGS)
	},

	nonBotLogTags: {
		match: /^-nonBotLogTags=(.*)$/,
		env: 'ROBO_NON_BOT_LOG_TAGS',
		dflt: 'admin'
	},

	branchSpecsWorkspace: {
		match: /^-bs_workspace=(.+)$/,
		env: 'ROBO_BRANCHSPECS_WORKSPACE',
		dflt: 'robomerge-branchspec-' + os.hostname()
	},

	branchSpecsDirectory: {
		match: /^-bs_directory=(.+)$/,
		env: 'ROBO_BRANCHSPECS_DIRECTORY',
		dflt: './data'
	},

	gateUpdateWorkspacePrefix: {
		match: /^-gate_update_workspace_prefix=(.+)$/,
		env: 'ROBO_GATE_UPDATE_WORKSPACE_PREFIX',
		dflt: 'robomerge-gateupdate-' + os.hostname()
	},

	gateUpdatesDirectory: {
		match: /^-gate_updates_directory=(.+)$/,
		env: 'ROBO_GATE_UPDATES_DIRECTORY',
		dflt: './gateupdates'
	},

	noIPC: {
		match: /^(-noIPC)$/,
		parse: _str => true,
		env: 'ROBO_NO_IPC',
		dflt: false
	},

	noMail: {
		match: /^(-noMail)$/,
		parse: _str => true,
		env: 'ROBO_NO_MAIL',
		dflt: false
	},

	noTLS: {
		match: /^(-noTLS)$/,
		parse: _str => true,
		env: 'ROBO_NO_TLS',
		dflt: false
	},


	useSlackInDev: {
		match: /^(-useSlackInDev)$/,
		parse: _str => true,
		env: 'ROBO_USE_SLACK_IN_DEV',
		dflt: false
	},

	vault: {
		match: /^-vault_path=(.+)$/,
		env: 'ROBO_VAULT_PATH',
		dflt: '/vault'
	},




	exclusiveLockOpenedsToRun: {
		match: /^-exclusiveLockOpenedsToRun=([0-9]+)$/,
		env: 'ROBO_EXCLUSIVE_LOCK_OPENEDS_TO_RUN',
		parse: (str: string) => {
			return parseInt(str)
		},
		dflt: 100
	},

	p4ConnectionPoolSize: {
		match: /^-p4ConnectionPoolSize=([0-9]+)$/,
		env: 'ROBO_P4_CONNECTION_POOL_SIZE',
		parse: (str: string) => {
			return parseInt(str)
		},
		dflt: 0
	},

	p4ParallelCommands: {
		match: /^-p4ParallelCommands=([0-9]+)$/,
		env: 'ROBO_P4_PARALLEL_COMMANDS',
		parse: (str: string) => {
			return parseInt(str)
		},
		dflt: 10
	},

	maxStompFileCount: {
		match: /^-maxStompFileCount=([0-9]+)$/,
		env: 'ROBO_MAX_STOMP_FILE_COUNT',
		parse: (str: string) => {
			return parseInt(str)
		},
		dflt: 20000
	},

	stompBackoutRestoreMaxFiles: {
		match: /^-stompBackoutRestoreMaxFiles=([0-9]+)$/,
		env: 'ROBO_STOMP_BACKOUT_RESTORE_MAX_FILES',
		parse: (str: string) => {
			return parseInt(str)
		},
		dflt: 20000
	},

	stompVerifyBatchSize: {
		match: /^-stompVerifyBatchSize=([0-9]+)$/,
		env: 'ROBO_STOMP_VERIFY_BATCH_SIZE',
		parse: (str: string) => {
			return parseInt(str)
		},
		dflt: 1000
	},

	maxReconsiderFiles: {
		match: /^-maxReconsiderFiles=([0-9]+)$/,
		env: 'ROBO_MAX_RECONSIDER_FILES',
		parse: (str: string) => {
			return parseInt(str)
		},
		dflt: 50000
	},

	slowMergeNoRetrySeconds: {
		match: /^-slowMergeNoRetrySeconds=([0-9]+)$/,
		env: 'ROBO_SLOW_MERGE_NO_RETRY_SECONDS',
		parse: (str: string) => {
			return parseInt(str)
		},
		dflt: 600
	},

	// Comma-separated p4 users that submit changes and then reassign them to the real owner
	waitForOwnerChangeUsers: {
		match: /^-waitForOwnerChangeUsers=(.*)$/,
		env: 'ROBO_WAIT_FOR_OWNER_CHANGE_USERS',
		parse: (str: string) => str.split(',').map(user => user.trim().toLowerCase()).filter(user => user),
		dflt: []
	},

	runningFunctionalTests: {
		match: /^(-runningFunctionalTests)$/,
		parse: str => str === "false" ? false : true,
		env: 'ROBO_RUNNING_FUNCTIONAL_TESTS',
		dflt: false
	},

	stompBackoutRestoreGloballyDisabled: {
		match: /^(-stompBackoutRestoreGloballyDisabled)$/,
		parse: str => str === "false" ? false : true,
		env: 'ROBO_STOMP_BACKOUT_RESTORE_GLOBALLY_DISABLED',
		dflt: false
	},

	disableIntegrationCollisionSwallow: {
		match: /^(-disableIntegrationCollisionSwallow)$/,
		parse: str => str === "false" ? false : true,
		env: 'ROBO_DISABLE_INTEGRATION_COLLISION_SWALLOW',
		dflt: false
	},

	disableCopyFastPath: {
		match: /^(-disableCopyFastPath)$/,
		parse: str => str === "false" ? false : true,
		env: 'ROBO_DISABLE_COPY_FAST_PATH',
		dflt: false
	},

	disableJsonMergeCheck: {
		match: /^(-disableJsonMergeCheck)$/,
		parse: str => str === "false" ? false : true,
		env: 'ROBO_DISABLE_JSON_MERGE_CHECK',
		dflt: false
	},

	disableStructuredMerge: {
		match: /^(-disableStructuredMerge)$/,
		parse: str => str === "false" ? false : true,
		env: 'ROBO_DISABLE_STRUCTURED_MERGE',
		dflt: false
	},

	// JSON list of regexes (case-insensitive); every incognito edge drops source description lines matching any
	incognitoStripLines: {
		match: /^-incognitoStripLines=(.*)$/,
		parse: parseIncognitoStripLines,
		env: 'ROBO_INCOGNITO_STRIP_LINES',
		dflt: [] as string[]
	},

	autoUnlockExclusiveCheckouts: {
		match: /^(-autoUnlockExclusiveCheckouts)$/,
		parse: str => str === "false" ? false : true,
		env: 'ROBO_AUTO_UNLOCK_EXCLUSIVE_CHECKOUTS',
		dflt: false
	},

	autoUnlockMaxFiles: {
		match: /^-autoUnlockMaxFiles=([0-9]+)$/,
		env: 'ROBO_AUTO_UNLOCK_MAX_FILES',
		parse: (str: string) => {
			return parseInt(str)
		},
		dflt: 0
	},


	// Sentry environment designation -- use 'PROD' to enable Sentry bug tracking
	epicEnv: {
		match: /^(-epicEnv)$/,
		env: 'EPIC_ENV',
		parse: (str: string) => {
			return str.toLowerCase()
		},
		dflt: 'dev'
	},
	nodeEnv: {
		match: /^(-nodeEnv)$/,
		env: 'NODE_ENV',
		parse: (str: string) => {
			return str.toLowerCase()
		},
		dflt: 'development'
	},
	epicDeployment: {
		match: /^(-epicDeployment)$/,
		env: 'EPIC_DEPLOYMENT',
		parse: (str: string) => {
			return str.toLowerCase()
		},
		dflt: 'unknown'
	},
	sentryDsn: {
		match: /^-sentryDsn=(.+)$/,
		env: 'SENTRY_DSN',
		dflt: 'https://f68a5bce117743a595d871f3ddac26bf@sentry.io/1432517' // Robomerge sentry project: https://sentry.io/organizations/to/issues/?project=1432517
	},
	slackDomain: {
		match: /^-slackDomain=(.+)$/,
		env: 'ROBO_SLACK_DOMAIN',
		dflt: 'https://slack.com'
	},
	slackAlertChannel: {
		match: /^-slackAlertChannel=(.+)$/,
		env: 'ROBO_SLACK_ALERT_CHANNEL',
		dflt: 'C044ZUSS71S' // #dt-robomerge-alert-ext
	},
	slackAdminChannel: {
		match: /^-slackAdminChannel=(.+)$/,
		env: 'ROBO_SLACK_ADMIN_CHANNEL',
		dflt: 'C044ZUSS71S' // #dt-robomerge-alert-ext
	},
	mongoDB_URI: {
		match: /^-mongoDB_URI=(.+)$/,
		env: 'ROBO_MONGODB_URI',
		dflt: ''
	},
	alwaysPersistToFile: {
		match: /^(-alwaysPersistToFile)$/,
		parse: str => str === "false" ? false : true,
		env: 'ROBO_ALWAYS_PERSIST_TO_FILE',
		dflt: false
	},
	persistenceDir: {
		match: /^-persistenceDir=(.+)$/,
		env: 'ROBO_PERSISTENCE_DIR',
		dflt: process.platform === 'win32' ? 'D:/ROBO' : path.resolve(process.env.HOME || '/root', '.robomerge')
	},
	persistenceBackupPath: {
		match: /^-persistenceBackupPath=(.*)$/,
		env: 'ROBO_PERSISTENCE_BACKUP_PATH',
		dflt: '//GamePlugins/RobomergePersistence'
	},
	persistenceBackupWorkspace: {
		match: /^-bs_workspace=(.+)$/,
		env: 'ROBO_PERSISTENCE_BACKUP_WORKSPACE',
		dflt: 'robomerge-persistence-' + os.hostname()
	},
	persistenceBackupFrequency: {
		match: /^-persistenceBackupFrequency=([0-9]+)$/,
		env: 'ROBO_PERSISTENCE_BACKUP_FREQUENCY',
		parse: (str: string) => {
			return parseInt(str)
		},
		dflt: 60
	},
	webserverPort: {
		match: /^-webServerPort=(\d+)$/,
		env: 'ROBO_WEB_SERVER_PORT',
		parse: (str: string) => {
			const val = parseInt(str)
			return isNaN(val) ? -1 : val
		},
		dflt: -1
	}
};
