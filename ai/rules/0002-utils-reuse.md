# Search for existing APIs before implementing

Before implementing new functionality, search source code and documentation in
userver and the module's dependencies for a public API that already provides it.
Search by capability and underlying technology, since the API may use a
different name. For general-purpose helpers, start with
`universal/include/userver/utils/` and `core/include/userver/utils/`, relative
to the userver repository root.

Read candidates' declarations, implementations, and tests to verify their
contracts. Reuse a suitable API, or briefly state where you searched and what
was missing.

Suggest reuse only when it preserves semantics and simplifies code. Check
missing-value and error handling, constness, ownership, lifetime, copies,
allocations, complexity, and module availability. Do not add a higher-layer
dependency solely for reuse or suggest deprecated, `impl`, or `detail` entities.
Name the function and public include header and explain why they fit. Do not
report unsuitable alternatives or request changes to unchanged code outside the diff.

