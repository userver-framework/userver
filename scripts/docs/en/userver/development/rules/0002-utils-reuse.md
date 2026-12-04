# Reuse existing utils functions

The paths below are relative to the userver repository root.

Avoid duplicating logic. For added or changed helpers and repeated logic, look for
suitable public `userver::utils` functions in `universal/include/userver/utils/`,
`core/include/userver/utils/`, then the module's dependencies. Read candidates'
declarations, implementations, and tests; similar names do not imply equivalence.

Suggest reuse only when it preserves semantics and simplifies code. Check
missing-value and error handling, constness, ownership, lifetime, copies,
allocations, complexity, and module availability. Do not add a higher-layer
dependency solely for reuse or suggest deprecated, `impl`, or `detail` entities.
Name the function and public include header and explain why they fit. Do not
report unsuitable alternatives or request changes to unchanged code outside the diff.

