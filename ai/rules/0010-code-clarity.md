# Write clear and defensive code

Use modern C++20 and established project practices. Make contracts explicit and
use defensive checks. Check invariants with @ref UASSERT and @ref UASSERT_MSG
from `<userver/utils/assert.hpp>`. Configuration errors must be informative and
include hints on how to fix them where possible. Avoid no-op code, which can be misleading.
Do not conflate absent, null and empty values when they mean different things,
e.g. a missing JSON field, an explicit `null` and `""`.

Keep code simple and self-explanatory: use clear names and small, focused functions.
Replace magic numbers and strings with named `constexpr` constants or equivalents.
Code comments should clarify intent, rationale, and contracts rather than paraphrase
the implementation. Explanations of how the implementation works are appropriate
for non-obvious implementation details.

