# Keep public headers minimal and self-contained

Check whether implementation details in public headers can move to `src/`,
including those in `impl` or `detail` namespaces. Keep definitions visible only
when required by templates, `constexpr` evaluation, inline behavior, or type
completeness.

Prefer @ref utils::FastPimpl when hiding implementation details.

Check affected includes against declarations, inline definitions, templates,
macros, and complete-type requirements. Include direct dependencies; never rely
on transitive includes. Dependencies needed only out of line belong in the source.
Respect intentional, documented umbrella headers; preserve the public API and behavior.

Name each unnecessary exposed detail or include, explain its added dependency
or exposure and why consumers do not need it, and request extraction to `src/`
or removal while preserving a self-contained header.

