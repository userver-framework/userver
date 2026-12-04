# Prefer meaningful enums and structs to ambiguous parameters

Avoid `bool` function parameters where possible: boolean arguments make call sites
hard to read because their meaning is hidden in the function declaration.
Use enums with meaningful values instead. As an illustrative example, replace
`Call(true, false)` with `Call(kHighPriority, kReadOnly)`, where `kHighPriority`
and `kReadOnly` are enum values describing the requested behavior.

If a function, a method or a constructor takes parameters that tune its behavior,
pass them as one struct with named fields. Then a call site names every value,
for example `Connect(host, {.timeout = 1s, .max_retries = 3})`.

