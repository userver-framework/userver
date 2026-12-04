# Preserve the public API

Apply compatibility checks to public interfaces of userver and libraries.
The header layout below describes userver; for other libraries, identify their
public interfaces from their documentation and project layout.

Check backward compatibility even when there are no callers in this repository.
Public headers live under `*/include/userver/` and are included as `<userver/...>`;
`impl` and `detail` are internal.
Use documentation to identify other user-facing interfaces. Compare old and new
contracts for:

- removed or renamed headers, types, and functions;
- signatures, return types, defaults, template constraints, and extension points;
- overloads that make existing calls ambiguous or required interface methods that
  break user implementations;
- documented lifetime, ownership, errors, results, and configuration, including defaults.

A private implementation change alone is not an API violation. For each finding,
show a previously valid call, interface implementation, or configuration that
breaks, and explain why. Request restored compatibility or, for intentional
breakage, a migration guide identifying the affected API and user migration steps.
Do not choose the new API or design compatibility wrappers for the author.
Respect migrations documented in the change description and the deprecation
policy; do not require preservation beyond that policy or assume ABI guarantees
without evidence.

