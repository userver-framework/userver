# Check behavior on errors, cancellation and concurrency

For added or changed code paths, check that:
- task cancellation and deadline expiration are observed, do not hang the code,
  and leave the state consistent;
- shared state is properly synchronized, and data read before a suspension
  point is not assumed to be still valid after it;
- an error or exception in the middle of an operation does not leave partially
  applied changes unless the contract allows it;
- retries do not repeat a non-idempotent side effect.

