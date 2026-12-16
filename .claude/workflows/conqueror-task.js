export const meta = {
  name: 'conqueror-task',
  description: 'One Conqueror task: Opus (high effort) plans, Opus or Sonnet writes the code, Opus reviews, the coder fixes',
  whenToUse: 'Run one task from TASKS.md. args: {task, slug, build, extra?, planner?: "opus"|"fable"}',
  phases: [
    { title: 'Plan', detail: 'Opus (high effort) writes docs/plans/<slug>.md', model: 'opus' },
    { title: 'Code', detail: 'Opus for hard steps, Sonnet for normal steps' },
    { title: 'Review', detail: 'Opus reviews the diff', model: 'opus' },
    { title: 'Fix', detail: 'The coder fixes confirmed findings' },
  ],
}

const a = args || {}
const TASK = a.task
const SLUG = a.slug
const BUILD = a.build || ('build-' + SLUG)
const EXTRA = a.extra || ''
const PLANNER = a.planner || 'opus'
if (!TASK || !SLUG) throw new Error('args needs task and slug')

const COMMON = `
You work in the Conqueror repository (C:\\Users\\cooln\\Documents\\Projects\\Conqueror). Bare is in ..\\Bare.
Other sessions and agents change files in this same folder at the same time. So:
- Change only the files that the plan names. Use small, exact Edit calls. Read a file again just before you edit it.
- Never revert, reformat or rewrite changes that you did not make. Never run git checkout, git stash, git reset or git clean.
- Do not commit.
- Use only your own build folder: ${BUILD}. Configure it with
  cmake -S . -B ${BUILD} -G "Visual Studio 17 2022" -A x64   (only if it does not exist), then
  cmake --build ${BUILD} --config Release   and   ctest --test-dir ${BUILD} -C Release
  If the build fails in a file that your task does not touch, another session is in the middle of a change:
  wait a minute and build again, up to five times, and report it. Do not fix that file.
- Use disposable fixture folders under %TEMP% only.
- Write all prose (plan, HANDOFF entry, comments) in ASD-STE100 Simplified Technical English.
${EXTRA}`

const PLAN_SCHEMA = {
  type: 'object',
  properties: {
    plan_file: { type: 'string' },
    summary: { type: 'string' },
    steps: {
      type: 'array',
      items: {
        type: 'object',
        properties: {
          title: { type: 'string' },
          difficulty: { type: 'string', enum: ['hard', 'normal'] },
          files: { type: 'array', items: { type: 'string' } },
          instructions: { type: 'string' },
          checks: { type: 'string' },
        },
        required: ['title', 'difficulty', 'files', 'instructions', 'checks'],
      },
    },
    blocked_on_owner: { type: 'array', items: { type: 'string' } },
  },
  required: ['plan_file', 'summary', 'steps', 'blocked_on_owner'],
}

const REVIEW_SCHEMA = {
  type: 'object',
  properties: {
    findings: {
      type: 'array',
      items: {
        type: 'object',
        properties: {
          file: { type: 'string' },
          line: { type: 'integer' },
          severity: { type: 'string', enum: ['important', 'nit'] },
          problem: { type: 'string' },
          fix: { type: 'string' },
        },
        required: ['file', 'severity', 'problem', 'fix'],
      },
    },
  },
  required: ['findings'],
}

phase('Plan')
const plan = await agent(`${COMMON}
You are the planner for this task. You make the design decisions. You do NOT write code.

Task (from TASKS.md):
${TASK}

0. If docs/plans/${SLUG}.md exists already, read it and return it as the plan. Change it only where it is incomplete
   or wrong against the current code. Do not design it again.
1. Read only what this task needs: the task in TASKS.md, the PRODUCT_SPEC.md sections that it names, the HANDOFF.md
   entries about the same subsystem, the research notes in docs/notes/ that apply, and the code that the task touches.
   Use Grep to find the code, and read only the parts that you need. Do not read the whole codebase: usage is limited.
2. Write the plan to docs/plans/${SLUG}.md: the design, the steps in order, the files of each step,
   the risks (data loss, threading, security), and the checks for each step.
3. Mark each step "hard" (threading, Win32/COM, file operations that can lose data, process isolation, installer,
   Bare internals) or "normal". Keep the steps few and large: one step is one coherent piece of work.
4. List the parts that need the owner at the machine (Narrator runs, a code-signing certificate, a clean machine)
   in blocked_on_owner. Plan the rest so that it can be done without the owner.
Return the plan.`, { label: `plan:${SLUG}`, phase: 'Plan', model: PLANNER, effort: 'high', schema: PLAN_SCHEMA })

if (!plan) return { slug: SLUG, error: 'planner failed' }
log(`${SLUG}: ${plan.steps.length} steps planned (${plan.steps.filter(s => s.difficulty === 'hard').length} hard)`)

phase('Code')
const done = []
for (const [i, step] of plan.steps.entries()) {
  const model = step.difficulty === 'hard' ? 'opus' : 'sonnet'
  const r = await agent(`${COMMON}
You are the coder for step ${i + 1} of ${plan.steps.length} of the task "${SLUG}". The full plan is in ${plan.plan_file}.
Read it first. The steps before this one are done: ${JSON.stringify(done)}

Step: ${step.title}
Files: ${step.files.join(', ')}
Instructions: ${step.instructions}
Checks: ${step.checks}

Write the code. Build and run the tests. For UI changes, take a Bare capture as AGENTS.md says.
Return a short report: what you changed, what you checked and the result, and what is not done.`,
    { label: `code:${SLUG}:${i + 1}`, phase: 'Code', model })
  done.push({ step: step.title, report: r })
}

phase('Review')
const files = [...new Set(plan.steps.flatMap(s => s.files))]
const review = await agent(`${COMMON}
You review the task "${SLUG}". Do NOT edit files. The plan is in ${plan.plan_file}. The coders reported: ${JSON.stringify(done)}
Read the current content of these files and compare them with the plan and with PRODUCT_SPEC.md: ${files.join(', ')}
(use git diff on them, but remember that other sessions also have uncommitted changes in some of them: review only what this task added).
Find real bugs: crashes, data loss, races, leaks, wrong Win32 use, security holes, missing error paths, build warnings,
and steps of the plan that are not done. Report only findings you are sure of.`,
  { label: `review:${SLUG}`, phase: 'Review', model: 'opus', schema: REVIEW_SCHEMA })

const important = (review && review.findings || []).filter(f => f.severity === 'important')
let fix = null
if (important.length) {
  phase('Fix')
  fix = await agent(`${COMMON}
You fix the confirmed review findings of the task "${SLUG}" (plan: ${plan.plan_file}).
Findings: ${JSON.stringify(important)}
Fix each one, or explain why it is not a real problem. Build and run the tests.
Then write the HANDOFF.md entry for the task (newest first, the format at the top of HANDOFF.md, agent name "claude")
and mark the task in TASKS.md: [x] if it is complete, or keep [ ] and add what is left.
Return a short report.`, { label: `fix:${SLUG}`, phase: 'Fix', model: 'opus' })
} else {
  phase('Fix')
  fix = await agent(`${COMMON}
The task "${SLUG}" (plan: ${plan.plan_file}) passed review. Build and run the tests one more time. Then write the
HANDOFF.md entry for the task (newest first, the format at the top of HANDOFF.md, agent name "claude") and mark the
task in TASKS.md: [x] if it is complete, or keep [ ] and add what is left. Coder reports: ${JSON.stringify(done)}
Return a short report.`, { label: `handoff:${SLUG}`, phase: 'Fix', model: 'sonnet' })
}

return { slug: SLUG, plan: plan.summary, blocked_on_owner: plan.blocked_on_owner, steps: done, findings: review && review.findings, fix }
