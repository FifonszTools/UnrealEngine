// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// p4's line merge of a JSON file can come out clean but broken: a comma goes missing, or a key both sides added
// ends up twice. A .uproject or .uplugin is worse off, being long runs of near-identical lines, so an entry both
// sides added ends up listed twice, or lines land in the wrong entry.
// After RoboMerge's own resolve, each such file p4 merged is read from the workspace and checked. A defect the
// merge has and neither yours nor theirs had makes the file a conflict, for a person to merge by hand.

import { promises as fs } from 'fs'
import { ConflictedResolveNFile } from '../common/perforce'

export const CHECKED_FILE = /\.(json|uproject|uplugin)$/i
export const DESCRIPTOR_FILE = /\.(uproject|uplugin)$/i

// arrays of entries told apart by "Name"
const NAMED_ARRAYS = ['Plugins', 'Modules']

class JsonParseError extends Error {
	constructor(message: string, readonly pos: number) { super(message) }
}

type Value = { kind: 'object', entries: [string, Value][] } | { kind: 'array', items: Value[] } | { kind: 'literal', text: string }

// As UE's JSON reader takes it: a comma before ']' is allowed, one before '}' and comments are not.
// Objects and arrays are kept only for a descriptor; a plain JSON file is only checked for repeated keys.
function parse(text: string, descriptor: boolean): { root: Value, repeatedKeys: string[] } {
	let i = text.charCodeAt(0) === 0xFEFF ? 1 : 0
	const repeatedKeys: string[] = []
	const fail = (message: string): never => { throw new JsonParseError(message, i) }
	const keyPath = (path: string, key: string) => path ? `${path}.${key}` : key
	const space = () => { while (i < text.length && ' \t\r\n'.includes(text[i])) ++i }
	const string = () => {
		const start = i++
		while (i < text.length && text[i] !== '"') {
			if (text[i] === '\n') fail('line break in a string')
			i += text[i] === '\\' ? 2 : 1
		}
		if (i >= text.length) fail('unterminated string')
		++i
		try {
			return JSON.parse(text.slice(start, i)) as string
		}
		catch {
			return fail('bad escape in a string')
		}
	}
	const value = (path: string): Value => {
		space()
		if (text[i] === '{') {
			++i
			const entries: [string, Value][] = []
			const seen = new Set<string>()
			for (space(); text[i] !== '}'; space()) {
				if (seen.size > 0) {
					if (text[i] !== ',') fail("expected ',' or '}'")
					++i
					space()
				}
				if (text[i] !== '"') fail('expected a key')
				const key = string()
				if (seen.has(key)) repeatedKeys.push(keyPath(path, key))
				seen.add(key)
				space()
				if (text[i] !== ':') fail("expected ':'")
				++i
				const child = value(keyPath(path, key))
				if (descriptor) entries.push([key, child])
			}
			++i
			return { kind: 'object', entries }
		}
		if (text[i] === '[') {
			++i
			const items: Value[] = []
			// a descriptor's plugin or module is known by its Name rather than its place, so a key repeated in
			// it is the same defect wherever the entry moves
			const named = descriptor && NAMED_ARRAYS.includes(path)
			let count = 0
			for (space(); text[i] !== ']'; space()) {
				if (count++ > 0) {
					if (text[i] !== ',') fail("expected ',' or ']'")
					++i
					space()
					if (text[i] === ']') break
				}
				const at = repeatedKeys.length
				const item = value(`${path}[]`)
				if (descriptor) items.push(item)
				const name = named && item.kind === 'object' && item.entries.find(([key]) => key === 'Name')
				if (name && name[1].kind === 'literal') {
					for (let k = at; k < repeatedKeys.length; ++k) {
						repeatedKeys[k] = `${path}[${name[1].text}]` + repeatedKeys[k].slice(`${path}[]`.length)
					}
				}
			}
			++i
			return { kind: 'array', items }
		}
		if (text[i] === '"') {
			const start = i
			string()
			return { kind: 'literal', text: text.slice(start, i) }
		}
		const literal = /^(-?\d+(\.\d+)?([eE][+-]?\d+)?|true|false|null)/.exec(text.slice(i, i + 64))
		if (!literal) fail(i < text.length ? `unexpected ${JSON.stringify(text[i])}` : 'unexpected end of file')
		i += literal![0].length
		return { kind: 'literal', text: literal![0] }
	}
	const root = value('')
	space()
	if (i < text.length) fail('text after the end')
	return { root, repeatedKeys }
}

// What is wrong with a file: each defect once per occurrence, the same text for the same defect in any version
// of the file. A file that doesn't parse has only that, with where it fails. Only a descriptor's Plugins and
// Modules are checked for entries listed twice or with no Name.
export function jsonDefects(text: string, descriptor: boolean): { invalid?: string, defects: string[] } {
	let parsed
	try {
		parsed = parse(text, descriptor)
	}
	catch (err) {
		if (!(err instanceof JsonParseError)) {
			throw err
		}
		return { invalid: `is not valid JSON (line ${text.slice(0, err.pos).split('\n').length}: ${err.message})`, defects: [] }
	}
	const defects = parsed.repeatedKeys.map(key => `repeats the key ${key}`)
	if (descriptor && parsed.root.kind === 'object') {
		for (const [key, array] of parsed.root.entries) {
			if (!NAMED_ARRAYS.includes(key) || array.kind !== 'array') {
				continue
			}
			// UE matches names ignoring case; a repeat is named as first spelled
			const seen = new Map<string, string>()
			for (const item of array.items) {
				if (item.kind !== 'object') {
					continue
				}
				const name = item.entries.find(([field]) => field === 'Name')
				if (!name) {
					defects.push(`has an entry in ${key} with no Name`)
				}
				else if (name[1].kind === 'literal') {
					const folded = name[1].text.toLowerCase()
					const first = seen.get(folded)
					if (first) {
						defects.push(`lists ${first} in ${key} more than once`)
					}
					else {
						seen.set(folded, name[1].text)
					}
				}
			}
		}
	}
	return { defects }
}

// The defects of a merge that neither side had (as many times as it has them, past the most either side has).
// Nothing when yours or theirs doesn't parse: what either had can't be told.
export function newDefects(merged: string, yours: string, theirs: string, descriptor: boolean): string[] {
	const result = jsonDefects(merged, descriptor)
	const sides = [jsonDefects(yours, descriptor), jsonDefects(theirs, descriptor)]
	if (sides.some(side => side.invalid)) {
		return []
	}
	if (result.invalid) {
		return [result.invalid]
	}
	const count = (defects: string[]) => defects.reduce((counts, defect) => counts.set(defect, (counts.get(defect) || 0) + 1), new Map<string, number>())
	const had = sides.map(side => count(side.defects))
	const found = new Map<string, number>()
	return result.defects.filter(defect => {
		found.set(defect, (found.get(defect) || 0) + 1)
		return found.get(defect)! > Math.max(...had.map(counts => counts.get(defect) || 0))
	})
}

export interface MergedJsonFile {
	clientFile: string	// where the resolve wrote the merge
	toFile: string		// the target, in client syntax
	fromFile: string
	startFromRev: number
	endFromRev: number
}

// The JSON files resolve -am -ztag says it merged: each file's fields with clientFile, then those with how.
// A copy is theirs as it is, so only a merge can add a defect.
export function mergedJsonFiles(resolveOutput: any[] | null): MergedJsonFile[] {
	const merged: MergedJsonFile[] = []
	let file: any = null
	for (const record of resolveOutput || []) {
		if (!record || typeof record !== 'object' || Array.isArray(record)) {
			continue
		}
		// parseZTag puts both in one object, as p4 prints no blank line between them
		if (record.clientFile) {
			file = record
		}
		if (record.how && file) {
			if (record.how === 'merge from' && record.fromFile === file.fromFile && CHECKED_FILE.test(record.toFile || '')
				&& file.resolveType === 'content') {
				merged.push({
					clientFile: file.clientFile, toFile: record.toFile, fromFile: file.fromFile,
					startFromRev: file.startFromRev === 'none' ? 1 : Number(file.startFromRev), endFromRev: Number(file.endFromRev)
				})
			}
			file = null
		}
	}
	return merged
}

export interface JsonMergeConflicts {
	conflicts: ConflictedResolveNFile[]
	explanation: string
}

// UE saves a file as UTF-16 when it has characters outside ANSI; anything else is read as UTF-8
export function decode(bytes: Buffer): string {
	if (bytes[0] === 0xFF && bytes[1] === 0xFE) {
		return bytes.subarray(2).toString('utf16le')
	}
	if (bytes[0] === 0xFE && bytes[1] === 0xFF) {
		return Buffer.from(bytes.subarray(2)).swap16().toString('utf16le')
	}
	return bytes.toString('utf8')
}

// Checks the merged files; print fetches a revision's text, only for a merge that has a defect.
// A file goes in unchecked, as it would without the check: with a warning when it can't be read or fetched,
// silently when yours or theirs doesn't parse (as with a JSON file that has comments).
export async function checkMergedJson(merged: MergedJsonFile[], print: (path: string) => Promise<string>,
	warn: (message: string) => void): Promise<JsonMergeConflicts | null> {
	const conflicts: ConflictedResolveNFile[] = []
	const lines: string[] = []
	for (const file of merged) {
		const descriptor = DESCRIPTOR_FILE.test(file.toFile)
		let added: string[]
		try {
			const result = decode(await fs.readFile(file.clientFile))
			const found = jsonDefects(result, descriptor)
			if (!found.invalid && found.defects.length === 0) {
				continue
			}
			// integrate -v opens the target at head, without syncing it
			const [yours, theirs] = await Promise.all([print(`${file.toFile}#head`), print(`${file.fromFile}#${file.endFromRev}`)])
			added = newDefects(result, yours, theirs, descriptor)
		}
		catch (err) {
			warn(`Could not check the merge of ${file.toFile}, so it goes in unchecked: ${err}`)
			continue
		}
		if (added.length === 0) {
			continue
		}
		conflicts.push({
			clientFile: file.clientFile, fromFile: file.fromFile, startFromRev: file.startFromRev, endFromRev: file.endFromRev,
			resolveType: 'content', resolveFlag: 'c', contentResolveType: '3waytext'
		})
		// the path under the workspace root, which is the path in the target stream or branch
		const name = file.toFile.replace(/^\/\/[^/]+\//, '')
		lines.push(`${name}: DON'T ACCEPT PERFORCE'S MERGE OF THIS FILE, merge it by hand; Perforce merges it the same way each time. `
			+ `Perforce merged it without a conflict, but the result ${added.join(' and ')}, which neither side's version does.`)
	}
	return conflicts.length > 0 ? { conflicts, explanation: lines.join('\n') } : null
}
