---
name: skill-authoring
description: Write or improve an Agent Skill (a folder with SKILL.md plus optional scripts and references) for the user, in their user or project skills folder. Use when the user asks to create, save, teach or package a skill, workflow or reusable instructions.
---

# Writing a skill

A skill is a folder with a `SKILL.md`. Its name and description sit in every system prompt (the skills index); the
body is loaded only when a task matches. The same format works in multi-acc-ade, Claude Code, Codex and Antigravity.

## Where it goes

Ask the user which scope they want if it isn't clear:

- Project (shared with the repository): `<project>/.ade/skills/<name>/` (or `.agents/skills/`, `.claude/skills/` if the
  project already uses one of those).
- User (all projects): `%APPDATA%/multi-acc-ade/skills/<name>/` (or `~/.agents/skills/`, `~/.claude/skills/` to share
  with other agents).

A project skill overrides a user skill of the same name, which overrides a bundled one. Never edit the bundled skills
next to the app's exe: updates replace them; copy one to the user folder and change the copy.

## SKILL.md

```markdown
---
name: my-skill
description: What it does and when to use it, in one or two sentences with the words a user would say.
---

# Title

Instructions for the model ...
```

- `name`: lower case letters, digits and hyphens, at most 64 characters, the same as the folder name.
- `description`: at most 1024 characters. This is all the model sees before loading the skill, so say both *what* and
  *when* ("Use when ..."). Concrete trigger words beat adjectives.
- Keep the frontmatter to `name` and `description` (others are ignored here); quote the value if it contains `: ` or
  starts with a special character.

## The body

- Write for a capable model, not a beginner: the steps, commands, conventions and pitfalls that are specific to this
  task or project. Skip what any good engineer knows.
- Imperative and concrete: exact commands, paths, file names, expected output, how to verify the result.
- Short: aim for under 200 lines. Put long reference material in separate files in the folder (`reference.md`,
  `examples/`) and say in the body when to read them; they are loaded with the skill tool's `file` argument.
- Scripts go in `scripts/` and are run from the shell (bash or python with the standard library). Prefer a tested
  script over long instructions for anything mechanical.
- No secrets, tokens or personal data in a skill.

## Process

1. Clarify with the user what the skill should achieve and two or three example requests that should trigger it.
2. Check the existing skills (the Skills list in your prompt) to avoid duplicates; extend one if it fits.
3. Write the folder and `SKILL.md` with the write tool; add scripts and test them.
4. Check the description against the example requests: would it be picked from the index alone?
5. Tell the user where the skill lives. New skills are found on the next skill call or session.
