@AGENTS.md

# Writing rules for Claude

Write all English text in ASD-STE100 Simplified Technical English (STE). This applies to replies to the
owner, HANDOFF.md entries, TASKS.md items, documents under `docs/`, README.md, code comments and commit
messages. For UI text, the wording notes under `docs/notes/` decide the words, and STE decides the
sentence structure.

The most important STE rules:

- Use approved words with their approved meaning only. Use one word for one meaning, and use the same
  term for the same thing every time (for example, always "folder", never "folder" and "directory" mixed).
- Technical names (Win32 functions, file names, UI labels, product names) are allowed as they are.
- Write short sentences: 20 words or fewer in procedures, 25 words or fewer in descriptions.
- Write one instruction in one sentence. Write procedures as numbered steps, with the verb first
  (imperative mood): "Build the Conqueror target", not "The Conqueror target should be built".
- Use the active voice. Use the passive voice in descriptions only when the doer is not known or not
  important.
- Use only simple verb tenses: simple present, simple past, simple future. Do not use "-ing" forms as verbs.
- Do not use phrasal verbs when a single verb is available ("remove", not "take out").
- Write paragraphs of six sentences or fewer, with one topic in each paragraph.
- Use articles ("the", "a") and do not leave them out to make text shorter.
- Use no more than three nouns in a noun cluster. Break longer clusters with "of" or "for".
- Write warnings and cautions as clear commands, and put the reason after the command.

See also: `docs/agents/claude-models.md` for how Claude divides work between Opus and Sonnet (and Fable, for difficult design).
