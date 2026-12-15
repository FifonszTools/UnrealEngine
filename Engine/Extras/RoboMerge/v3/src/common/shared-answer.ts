// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// One p4 answer, shared: an answer younger than the caller's maxAgeMs (counted from when it was asked for) is
// reused, so 0 always asks, and a caller that asks while the query runs waits for it rather than running its own
export class SharedAnswer<T> {
	private answer: {value: T, at: number} | null = null
	private running: Promise<T> | null = null

	constructor(private readonly query: () => Promise<T>, private readonly now: () => number = Date.now) {}

	// The last answer, without asking
	get latest(): T | null {
		return this.answer ? this.answer.value : null
	}

	get(maxAgeMs: number): Promise<T> {
		if (this.answer && this.now() - this.answer.at < maxAgeMs) {
			return Promise.resolve(this.answer.value)
		}
		if (!this.running) {
			const asked = this.now()
			this.running = this.query()
				.then(value => {
					this.answer = {value, at: asked}
					return value
				})
				.finally(() => {
					this.running = null
				})
		}
		return this.running
	}
}
