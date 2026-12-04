# Use userver synchronization and I/O primitives

Do not use C++ standard library or libc synchronization or blocking I/O on the
main task processor. Use userver primitives instead; see
[scripts/docs/en/userver/intro.md](../../intro.md) and
[scripts/docs/en/userver/synchronization.md](../../synchronization.md).

