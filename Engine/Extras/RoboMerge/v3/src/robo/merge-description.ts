// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

import { VersionReader } from '../common/version';
import { Branch, ChangeInfo, MergeAction } from './branch-interfaces';
import { EdgeOptions } from './branchdefs';
import { RoboArgs } from './roboargs';
import { scheduledShelfLines } from './scheduled-shelves';
import { resolvedByName } from './shelf-submit';

// The description an edge writes on a merge. Track Change's projection reads it back to work out where the merge
// goes next, so the edge and the projection build it here.

const JIRA_REGEX = /^\s*#jira\s+(.*)/i
const UE_JIRA_REGEX = /(?:^|[^a-z0-9])((?:ue)-\d+)(?=$|[^a-z0-9])/gi

/** What a merge description takes from the edge */
export interface MergeDescriptionEdge {
	graphBotName: string
	botAliases: string[]
	srcName: string
	dstName: string
	incognitoMode: boolean
	// patterns for source description lines an incognito edge drops
	incognitoStripLines: string[]
	isTerminal: boolean
}

export function mergeDescriptionEdge(sourceBranch: Branch, targetBranch: Branch, options: EdgeOptions): MergeDescriptionEdge {
	return {
		graphBotName: sourceBranch.parent.botname,
		botAliases: sourceBranch.parent.config.aliases,
		srcName: sourceBranch.config.streamName || sourceBranch.name,
		dstName: targetBranch.config.streamName || targetBranch.name,
		incognitoMode: !!options.incognitoMode,
		incognitoStripLines: [...RoboArgs.incognitoStripLines, ...(sourceBranch.config.incognitoStripLines || []),
			...(options.incognitoStripLines || [])],
		isTerminal: !!options.terminal
	}
}

/** The lines the edge's implicitCommands add after the description */
export function implicitCommandsDescription(implicitCommands: string[]) {
	return implicitCommands
		.map(s => s + '\n')
		.join('')
}

export function buildMergeDescription(info: ChangeInfo, target: MergeAction, edge: MergeDescriptionEdge, additionalDescription: string) {
	let description = ''
	if (target.mergeMode === 'null') {
		description += '[NULL MERGE]\n'
	}

	// a resolver's shelf brings its own text for the merge (its description), in place of the source change's
	let sourceDescription = info.resolverShelf && info.resolverShelf.description || info.description

	// lines a scheduled shelf's caller adds, such as a second #okforgithub for the files its fix adds,
	// with @ made [at] as in the change's own text
	const addedLines = info.resolverShelf && info.resolverShelf.scheduled && info.resolverShelf.scheduled.descriptionLines
	if (addedLines) {
		const added = addedLines.join('\n').replace(/@/g, '[at]')
		sourceDescription = sourceDescription ? `${sourceDescription.replace(/\n*$/, '')}\n${added}` : added
	}

	// sanitise description for incognito mode
	if (edge.incognitoMode) {
		const stripLines = edge.incognitoStripLines.map(pattern => new RegExp(pattern, 'i'))
		for (const line of sourceDescription.split('\n')) {
			if (stripLines.some(re => re.test(line))) {
				continue
			}

			// strip non UE- Jira tags
			const jiraTagMatch = line.match(JIRA_REGEX)

			if (jiraTagMatch) {
				const ueJiras = Array.from(jiraTagMatch[1].matchAll(UE_JIRA_REGEX)).map(m => m[1])

				if (ueJiras.length > 0) {
					description += `#jira ${ueJiras.join(" ")}\n`
				}
			}
			else {
				description += line + "\n"
			}
		}
	}
	else {
		description += sourceDescription
	}
	description += '\n\n' // description has been trimmed

	// if the owner is specifically overridden (by a request or a propagated/manual tag); never the resolver
	let overriddenOwner = info.owner

	if (overriddenOwner) {
		// Need to avoid swarm notifying same named groups
		if (overriddenOwner.startsWith('@')) {
			overriddenOwner = `@ ${overriddenOwner.substring(1)}`
		}
		else if (overriddenOwner.startsWith('<')) {
			// labelled Slack group or user mention; one with no label has no name to write
			const mentionMatch = overriddenOwner.match(/<(?:!subteam\^|@)\w+\|([^>]+)>/)
			overriddenOwner = mentionMatch ? `@ ${mentionMatch[1]}` : undefined
		}
		if (overriddenOwner) {
			description += `#ROBOMERGE-OWNER: ${overriddenOwner}\n`
		}
	}

	// keep track of author in a tag in case transfering ownership of the changelist fails
	const authorTag = info.authorTag || info.author
	if (authorTag !== 'robomerge') {
		description += `#ROBOMERGE-AUTHOR: ${authorTag}\n`
	}

	if (edge.isTerminal) {
		description += '#robomerge #ignore\n'
	}

	if (!edge.incognitoMode) {
		if (info.overriddenCommand) {
			// probably no need to remove #s, but feels safer
			description += `#ROBOMERGE-COMMAND: ${info.overriddenCommand.replace(/#/g, '_')}\n`
		}
		if (info.macros.length > 0) {
			description += `#ROBOMERGE-COMMAND: ${info.macros.join(', ')}\n`
		}
	}
	let source = info.source
	if (edge.incognitoMode) {
		// e.g. #ROBOMERGE-SOURCE: CL 12740994 in //Depot/Release-1.0/... via CL 12741005 via CL 12741374
		// to 						CL 12740994 via CL 12741005 via CL 12741374
		const viaIndex = source.indexOf(' via ')
		source = 'CL ' + info.source_cl + (viaIndex === -1 ? '' : source.substring(viaIndex))
	}

	description += `#ROBOMERGE-SOURCE: ${source}\n`

	// Add Robomerge bot and version information
	if (!edge.incognitoMode) {
		description += `#ROBOMERGE-BOT: ${edge.graphBotName} (${edge.srcName} -> ${edge.dstName}) (v${VersionReader.getShortVersion()})\n`
	} else {
		description += `#ROBOMERGE-BOT: (v${VersionReader.getShortVersion()})\n`
	}

	if (info.forceStompChanges) {
		description += `#ROBOMERGE-CONFLICT stomped\n`
	}
	else if (info.forceCreateAShelf) {
		description += `#ROBOMERGE-CONFLICT from-shelf\n`
	}
	else if (info.resolverShelf && info.resolverShelf.scheduled) {
		description += scheduledShelfLines(info.resolverShelf.resolvedBy, info.resolverShelf.scheduled)
	}
	else if (info.resolverShelf) {
		// a Slack mention credits the resolver in Slack; the description gets its plain name
		description += `#ROBOMERGE-CONFLICT resolved by ${resolvedByName(info.resolverShelf.resolvedBy)}\n`
	}

	if (target.flags.has('disregardexcludedauthors')) {
		description += '#ROBOMERGE[ALL]: #DISREGARDEXCLUDEDAUTHORS\n'
	}

	if (target.flags.has('disregardassetblock')) {
		description += '#ROBOMERGE[ALL]: #DISREGARDASSETBLOCK\n'
	}

	let flags = '' // not all flags propagate, build them piecemeal

	const thisBotMergeCommands = target.furtherMerges
		.filter(target => !target.otherBot)
		.map(target => (
			target.mergeMode === 'skip'   ? '-' :
			target.mergeMode === 'null'   ? '!' :
			target.mergeMode === 'manual' ? '~' : '') + target.branchName)

	if (flags || thisBotMergeCommands.length !== 0) {
		const botAliases = edge.botAliases
		const thisBotname = edge.incognitoMode && botAliases.length > 0 ? botAliases[0] :
			edge.graphBotName

		description += `#ROBOMERGE[${thisBotname}]: ${thisBotMergeCommands.join(' ')}${flags}\n`
	}

	for (const other of target.furtherMerges) {
		// slight hack here: mergemode is always normal and branchName is all the original commands/flags unaltered
		if (other.otherBot) {
			const otherPrefix = other.mergeMode === 'skip'   ? '-' :
			                    other.mergeMode === 'null'   ? '!' :
			                    other.mergeMode === 'manual' ? '~' : ''
			description += `#ROBOMERGE[${other.otherBot}]: ${otherPrefix}${other.branchName}\n`
		}
	}

	return description + additionalDescription
}
