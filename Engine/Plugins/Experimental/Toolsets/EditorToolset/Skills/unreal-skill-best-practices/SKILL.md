---
name: unreal-skill-best-practices
description: "Authoring, updating, or reviewing an Unreal Agent Skill, including how to write its description and instructions."
---

A good skill is:
- Novel: content should be things the agent doesn't already know or can't learn by using tools.
- Collegial: write like you're briefing a knowledgeable colleague, not authoring documentation.
- Flexible: use conceptual explanations, step-by-step instructions, or a mix — whichever is clearest.
- Durable: avoid embedding property names, tool names, or other details that change over time; keep a name only when it is what the user types.
- Agnostic: avoid referencing orchestration systems, role names, model names, or infrastructure specifics.
- Parsimonious: every token costs context. Cut anything that isn't essential or evergreen.
- Concise description: one or two sentences, roughly 100-200 characters — a band, not a ceiling. Name the trigger, the task or symptom that should load this skill. Workflow steps, coverage lists, and caveats belong in Instructions, not Description.
- Lead with the trigger: cut openers like "Provides guidance on" or "Covers", and never restate the first sentence.
- Gates are triggers: a condition deciding whether the skill applies, or forbidding self-triggering, stays in the Description.
- Symptoms are triggers: keep a symptom whose wording shares nothing with the skill's subject.
- Disambiguate siblings: keep the keyword separating skills that are discovered together, even at the cost of length.
- Routers advertise their family: an entry-point skill names the topics it routes to.
