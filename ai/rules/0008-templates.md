# Extract template-independent implementation

For large template classes, identify state and methods independent of template
parameters. Where behavior is preserved, extract them into a non-template `impl`
class stored as a member of the original class, with method definitions in a
`.cpp` file to avoid repeated parsing and instantiation by consumers.

Check ownership, lifetime, layout requirements, and dependencies. Keep definitions
visible when required by template instantiation or `constexpr` evaluation, and
preserve the public API and semantics. Identify the state or methods that can be
extracted and explain why they can move out of the header.

