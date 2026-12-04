# Keep documentation complete and examples verifiable

Keep documentation concise and easy to understand; use `@brief` where possible.

Check that each new public method, including overloads, documents its contract.
For special-member documentation requirements, follow
[scripts/docs/en/userver/development/rules/0018-code-layout.md](0018-code-layout.md).
Check that each added or changed enum value documents its meaning. Update documentation
when contracts change. Read declarations, implementations, tests, and documentation
before reporting gaps. Accept inherited documentation or working Doxygen references
that fully cover the contract instead of requiring duplicate prose.

In added or changed Doxygen prose, reference userver entities with fully qualified
`@ref` targets, including namespaces, and verify that they resolve correctly.
Exclude identifiers in code examples and literal configuration values. In
self-referential headings such as a component's "Static options", use the fully
qualified type name as plain text to avoid Doxygen recursion warnings.

Do not use `@code` blocks. Code examples must use `@snippet` from code built and
exercised by tests; verify the file and markers. Explicitly labeled illustrative
output and pseudocode are not executable API examples.

Identify the undocumented contract, missing or incorrect reference, or untested
example, and explain the unclear behavior, missing API navigation, or risk of
example drift that the author should address.

