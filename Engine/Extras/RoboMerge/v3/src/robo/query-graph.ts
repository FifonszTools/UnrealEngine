// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import { ContextualLogger } from '../common/logger';
import { NodeBotInterface } from './bot-interfaces';
import { BotConfig, BranchGraphDefinition } from './branchdefs';
import { BranchGraph } from './branchgraph';
import { addBranchGraph, Graph } from './graph';

// The query process answers Track Change from the bots' graph without running any bots. The bot process sends it,
// through the watchdog, what each bot's graph was built from, whenever it rebuilds the graph.

export interface PublishedBranchmap {
	botname: string
	config: BotConfig
	definition: BranchGraphDefinition | null // null: no branches
}

// A copy, taken before the bot builds its graph: building changes the definition it is given
export function publishBranchmap(botname: string, config: BotConfig, definition: BranchGraphDefinition | null): PublishedBranchmap {
	return JSON.parse(JSON.stringify({botname, config, definition}))
}

export interface QueryGraph {
	graph: Graph
	branchGraphs: BranchGraph[]
}

// The graph the bot process built from these branchmaps. A bot whose branchmap won't build here has no nodes,
// so it can't hold up the others.
export function buildQueryGraph(published: PublishedBranchmap[], logger: ContextualLogger): QueryGraph {
	const graph = new Graph
	const branchGraphs: BranchGraph[] = []
	for (const bot of published) {
		let branchGraph = new BranchGraph(bot.botname)
		// as parsed, with no inherited keys, so a macro can be called 'constructor'
		const config = {...bot.config, macros: Object.assign(Object.create(null), bot.config.macros)}
		branchGraph.config = config
		try {
			branchGraph._initFromBranchDefInternal(bot.definition)
		}
		catch (err) {
			logger.printException(err, `Track Change can't build ${bot.botname}'s nodes; leaving them out until its branchmap changes`)
			branchGraph = new BranchGraph(bot.botname)
			branchGraph.config = config
			branchGraph._initFromBranchDefInternal(null)
		}
		for (const branch of branchGraph.branches) {
			// the bot process runs a bot for each of these; a query reads only its node and its bot's config
			if (branch.enabled) {
				branch.bot = {branch, branchGraph} as unknown as NodeBotInterface
			}
		}
		addBranchGraph(graph, branchGraph)
		branchGraphs.push(branchGraph)
	}
	return {graph, branchGraphs}
}
