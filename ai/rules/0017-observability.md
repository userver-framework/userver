# Keep logs and metrics useful

Log a failure once, at the level that handles it, rather than on every layer it
passes through. Do not log unbounded data, personal data or secrets.
Metric labels must have bounded cardinality: no user ids, request ids or other
unbounded values. Metric names and descriptions must match what is actually measured.

