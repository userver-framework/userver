---
name: uservice-gtest
description: >
  Add, run, and review C++ unit tests using gtest and userver's coroutine-aware
  UTEST helpers.
  Includes: test file placement, test data files, build and run workflow.
  Applies to userver itself and services built with userver.
  Trigger: unit test, gtest, write tests, test.cpp, add test, run tests,
  test file placement, UTEST.
---

# How to write unit tests

Choose the test type that reliably covers the behavior with the least additional
setup. Prefer extending an existing test or fixture over creating a new test harness.
Use gtest/UTEST for isolated logic that does not require starting the component
system. Prefer
[scripts/docs/en/userver/development/skills/testsuite/SKILL.md](../testsuite/SKILL.md)
when its existing fixtures make the scenario simpler to exercise and verify.

Do not start a component system inside a unit test or put assertions in component
lifecycle callbacks. `components::RunOnce` is not a test harness; use testsuite
for component wiring, caches, configuration, and external interactions.

Read and apply the test rules before writing or reviewing tests:
[scripts/docs/en/userver/development/rules/0011-tests.md](../../rules/0011-tests.md).

1. Find a related test of the same component and its target; check existing
   coverage and reuse its fixture and helpers.
2. Include `<userver/utest/utest.hpp>` directly instead of `<gtest/gtest.h>`;
   do not probe for the header's presence. Use `<gmock/gmock.h>` for mocks.
   Assume userver test headers are available.
   Use `TEST` for code without a coroutine environment, or `UTEST` and its fixture
   variants for code using userver tasks or synchronization. The `UTEST_F` fixture's
   constructor, destructor, `SetUp`, and `TearDown` run in that environment too.
   Use `_MT` variants only when the scenario requires multiple workers. Follow
   [scripts/docs/en/userver/testing.md](../../../testing.md) for setup, mocked time, synchronization, and assertions.
   For CMake projects, link the target to `userver::utest`, or
   `userver::universal-utest` when testing only the non-coroutine universal library.
   For test data, reuse the target's existing data registration and path helpers.
3. Place the new case next to related tests, then run the selected test using
   the project's documented commands. For a regression test, also verify failure
   without the fix when permitted. Review the diff against the test rules and
   report any checks that could not be completed.
