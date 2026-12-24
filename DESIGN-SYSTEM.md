# Design System

HideIR has no graphical user interface. Its interfaces are the REST API
(JSON over HTTP), command-line output, and the terminal banners of example
programs. This document defines the design tokens, components, and
behaviors for those interfaces. Sections that only apply to graphical UIs
are marked not applicable, with the reason.

## 1. Tokens

### Naming
- JSON field names are `snake_case`: `binary_base64`, `duration_ms`,
  `cache_key`, `source_base64`. Compound words never concatenate without an
  underscore. This keeps generated clients stable and searchable.
- Environment variables use the `HIDEIR_` prefix in `SCREAMING_SNAKE_CASE`.
- Log line prefixes use one bracketed tag: `[hideir]`, `[sandboxed with
  bubblewrap]`, `PASS:`, `FAIL:`.

### Types
- API payloads use JSON Schema types only: `string`, `number`, `boolean`,
  `object`, `array`. Durations are integer milliseconds. Binary content is
  base64 in a string field, never raw bytes in JSON.
- Config booleans are explicit `enabled` flags so a missing field has one
  meaning: use the server default.

### Color (terminal palette)
The terminal palette for banners, screenshots, and example output:

| Token | Hex | Use |
|---|---|---|
| `bg` | `#181A20` | Terminal background |
| `panel` | `#1F222A` | Output panels |
| `text` | `#E6E9F0` | Primary text |
| `dim` | `#8C929E` | Secondary text, placeholders |
| `ok` | `#7EE787` | Success, obfuscated-side output |
| `warn` | `#FFD166` | Reference-side headings, cautions |
| `danger` | `#FF6B6B` | Plaintext secrets, failures |
| `info` | `#7FD8F5` | Footer annotations |

Justification: these colors come from common dark-terminal themes. The
`ok` and `danger` pair keeps success and failure distinguishable for
color-blind users (green versus red plus shape: prefixes `PASS:`/`FAIL:`).

### Type scale, spacing, radius, shadows
Not applicable. There is no rendered UI, so there is no type scale beyond
"heading, body, code" in the Markdown documentation, no spacing or radius
tokens, and no shadows. The closest analog is banner layout (section 2).

### Breakpoints
Not applicable. The API is stateless and the CLI is non-interactive; there
are no viewports.

### Motion
No motion tokens. The API returns complete responses in one request; the
CLI prints lines as they appear. Adding progress animation would add
latency for machine clients and no value. This trivially satisfies
`prefers-reduced-motion`.

## 2. Components

### 2.1 Success envelope (`POST /obfuscate`)

```json
{
  "binary_base64": "f0VMRgIBAQ...",
  "log": "",
  "duration_ms": 378,
  "cache_key": "da75dee4..."
}
```

Fields: `binary_base64` (required), `log` (required, may be empty),
`duration_ms` (required integer), `cached` (optional boolean, only present
when true), `cache_key` (optional string, only when the cache is enabled).
New optional fields may be added; existing fields are never renamed or
removed within a major version.

### 2.2 Error envelope

```json
{ "error": "compilation failed: exit status 1", "log": "<compiler output>" }
```

Rules: `error` is one sentence, plain text, no stack traces. `log` carries
the compiler output when available and is omitted otherwise. The HTTP
status code carries the machine-readable class; the body carries the
human-readable detail.

Variants by HTTP status: 400 (request shape), 401 (auth), 404 (cache miss),
405 (method), 413 (size), 422 (compile failed or timed out).

### 2.3 Banner component (terminal examples)

```
+-----------------------------------------+
|  SecureApp v3.1.4  (build 20260514)     |
|  Proprietary & Confidential             |
+-----------------------------------------+
```

Spec: ASCII box-drawing only (no Unicode), fixed 43-column width, one blank
line after the box. Code reference: `examples/main.c` (`print_banner`).
Justification: ASCII boxes render identically in every terminal, log file,
and CI output; Unicode box characters break alignment under some encodings.

### 2.4 Log prefix component

```
[hideir] /tmp/secureapp
[sandboxed with bubblewrap]
PASS: hello.rs runs correctly
```

Spec: one bracketed tag, a space, then the message. Verbose mode adds
`DEBUG:` lines. Justification: a single consistent prefix makes logs
greppable (`grep '^\[hideir\]'`) and keeps shell completion simple.

## 3. Layout grids and visual templates

Not applicable for a UI. For documentation, the Markdown templates are:
statement of purpose first (BLUF), then content. The README order is:
what it is, quick start, architecture, features, configuration, layout,
testing. Every doc starts with a one-paragraph answer to "what is this
and why would I use it".

## 4. Icons

Not applicable. There is no icon set. The ASCII banner (component 2.3) is
the visual identity in terminal contexts. Do not add emoji to CLI output;
emoji render inconsistently across terminals and break log parsing.

## 5. Interaction behavior

### Navigation
Not applicable; there are no pages.

### Form validation timing
Validation is synchronous and immediate. The API validates JSON shape,
field combinations, and path safety before any compile starts, and returns
400 with a specific message. Compile errors return 422 with the full
compiler log. There is no asynchronous job model; a request holds until
success or failure. Justification: compile times are bounded (120 s), so
polling would add complexity without benefit.

### Error surfacing
Every failure path returns the same error envelope (component 2.2). The
`log` field is the primary debugging surface; clients should display it
verbatim on 422.

### Modals
Not applicable. The CLI never prompts interactively; the API has no
confirmation flows. Destructive operations do not exist.

## 6. Accessibility

- Contrast: the terminal palette pairs `text` on `bg` and `ok` on `bg`
  exceed 7:1 contrast. `dim` on `bg` is for secondary text only.
- Focus states and keyboard support: not applicable; there is no focusable
  UI.
- ARIA: not applicable for the API. The documentation uses plain Markdown
  headings in order so screen readers can navigate it.
- Motion: none, so motion-sensitivity concerns do not apply.
- Machine clients: field names and error strings are part of the public
  contract. Changing an error sentence is a breaking change for agents that
  match on it; prefer adding fields over editing existing strings.

## 7. Logo and placement

There is no logo file. The wordmark is the plain text `HideIR`. Placement
rule: the wordmark appears as the first heading of README, API.md, AI.md,
and as the first line of CLI help output (`obfuscate.sh` prints
`HideIR - LLVM obfuscating compiler`). No other styling is applied to the
wordmark.

## 8. Microinteractions and animation

There is no animation. The only progress feedback is the CLI log stream:
`[hideir] Building passes (first run)...` then `[hideir] <output path>`.
Each stage prints one line. Justification: compiles are batch operations
driven by scripts and agents; line-based progress is machine-parsable and
adds no latency. If a future frontend exists, motion should be limited to
100-200 ms fades for state changes, matching the restraint of the CLI.
