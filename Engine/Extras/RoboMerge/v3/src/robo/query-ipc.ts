// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import { LogFields } from '../common/log-store';
import { ContextualLogger } from '../common/logger';
import { getRunningPerforceCommands } from '../common/perforce';
import { RunningCommand } from './log-access';
import { RoboArgs } from './roboargs';
import { BranchStatus } from './status-types';
import { applyTweakable } from './tweakables';

// What the bot process and the query process tell each other through the watchdog, besides the bots' graph
// (query-graph.ts).

// A p4 command the query process is running, for the bot process's P4 Tasks list
export interface QueryProcessCommand {
	cmd: string
	start: string
	fields: LogFields
	unstored?: boolean
}

export function runningQueryProcessCommands(): QueryProcessCommand[] {
	return getRunningPerforceCommands().map(command => ({cmd: command.cmd, start: command.start.toISOString(),
		fields: command.logger.fields, unstored: command.logger.unstored}))
}

export function fromQueryProcess(command: QueryProcessCommand): RunningCommand {
	return {cmd: command.cmd, start: new Date(command.start), logger: {fields: command.fields, unstored: command.unstored}}
}

// The admin settings that change how Track Change runs. The bot process holds them; it sends them to the query
// process at startup and whenever they change, and the watchdog sends the latest to a query process that restarts.

export interface QuerySettings {
	p4ConnectionPoolSize: number
	p4ParallelCommands: number
	logVerbosity: string
}

// From the bot process, which has no watchdog to send to when it runs its own web server (-noIPC)
export function publishQuerySettings() {
	if (process.send) {
		const querySettings: QuerySettings = {
			p4ConnectionPoolSize: RoboArgs.p4ConnectionPoolSize,
			p4ParallelCommands: RoboArgs.p4ParallelCommands,
			logVerbosity: ContextualLogger.getLogLevel()
		}
		process.send({querySettings})
	}
}

// A bot's branches-page status as of the end of a tick, unredacted, for Track Change to say what a pending merge
// waits on. The watchdog keeps the latest for each bot, for a query process that restarts.
export interface BotStatusSnapshot {
	botname: string
	branches: BranchStatus[]
	takenAt: number
	running: boolean
	crashed: boolean
}

// From the bot process, when it has a watchdog to send to (not with -noIPC)
export function publishBotStatus(botStatus: BotStatusSnapshot) {
	process.send!({botStatus})
}

// In the query process: as the admin set them, or back to the deployed values
export function applyQuerySettings(settings: QuerySettings, logger: ContextualLogger) {
	for (const [key, value] of Object.entries(settings)) {
		const result = applyTweakable(key, value)
		if (!result.ok) {
			logger.warn(`Could not apply ${key}=${value} from the bot process: ${result.error}`)
		}
	}
}
