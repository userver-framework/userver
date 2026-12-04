# Follow the PR style guide

Check the title and description against the conventions below, distinguishing
requirements from recommendations. Do not report personal wording preferences.
Explain a violation's consequence for reviewers or public release notes.

@anchor pr-titles-and-descriptions
## PR titles and descriptions

Write titles and descriptions in English for public readers and release notes.
Use public issue links for context; omit private identifiers, private links, and
organization-specific tooling details, and do not request them in review.

### Title

Use `type component: message`. Prefer at most 72 characters for readable GitHub
listings; clarity takes precedence over this recommendation.

| Type | Use for |
| ---- | ------- |
| `bug` | Fixing a noticeable bug. |
| `fix` | Fixing a bug. |
| `feat` | Adding publicly visible functionality. |
| `refactor` | Substantially changing code without adding functionality. |
| `typo` | Trivial typos or minor corrections that do not belong in release notes. |
| `cc` | Coding conventions, comments, documentation, or userver's own tests. |

Choose the component primarily affected:

- a public include directory, such as `logging`, `cache`, `tracing`, or `engine`;
- `statistics` for `utils/statistics`;
- `core` for changes spanning several directories in `core`;
- a driver, such as `postgres`, `mongo`, or `redis`;
- `scripts`, `cmake`, or `docs` for those areas;
- `userver` for changes spanning several categories.

Describe the PR's result in the imperative (`fix`, `add`, `remove`, not `fixes`,
`added`, `removed`), completing "If applied, this change would ...".

Bad: `logging: fixed message formatting` omits the change type and uses a
past-tense message.

Good: `fix logging: correct message formatting` identifies the change type
and component and describes the change in the imperative.

### Description

Explain the problem and resulting behavior; a linked public issue that fully
explains the change can replace the description. Separate the description from
the title, and optional trailers from the description, with blank lines.

Put any needed `Changelog entry:` and `Migration guide:` sections first.
Omit unneeded sections entirely, without placeholders or no-entry statements.
Keep the text consistent with the final diff and include the same sections in
the integration commit message: the release tool reads commit messages. When
updating a PR, preserve author-written text unless the final change makes it
inaccurate.

Separate these sections from the detailed description with a standalone `---`,
surrounded by blank lines. If neither section is needed, start directly with the
description.

Write the detailed description after `---` in Markdown. When the optional sections
are omitted, use Markdown for the entire description:

- Use bullet lists to enumerate distinct changes, with one change per item.
- Wrap code fragments and names of C++ entities in backticks. Use fully qualified
  entity names, including namespaces, such as `utils::statistics::VisitMetrics`.
- Markdown links may point to userver source code in the
  [GitHub repository](https://github.com/userver-framework/userver) or to external
  sources.

Add context, rationale, or implementation explanations in paragraphs when they
are not evident from the diff. Keep the prescribed Doxygen syntax in the
`Changelog entry:` and `Migration guide:` sections.

Do not edit release changelog files or run release-wide generation just to
prepare a PR description.

Prefer public issue links over `Relates:` trailers; this trailer is not required.
Do not add a `Validation` section or another "how tested" section to PR
descriptions. Report performed checks and material limitations in the handover
chat instead.

