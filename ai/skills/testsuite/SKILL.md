---
name: uservice-testsuite
description: >
  Add, run, and review functional tests for userver applications using pytest-based
  testsuite.
  Includes: basic HTTP endpoint tests, mocking external services with mockserver,
  implicit pattern matching via testsuite.matching, available fixtures and markers.
  Applies to userver itself and services built with userver.
  Trigger: testsuite, functional test, service_client, mockserver, mock external service,
  testsuite.matching, test fixtures, test markers, write integration test.
---

# How to write testsuite tests

Choose the test type that reliably covers the behavior with the least additional
setup. Prefer extending an existing test or fixture over creating a new test harness.
Use this workflow when existing testsuite fixtures make the scenario simpler to
exercise and verify. Use gtest/UTEST for isolated logic that does not require
starting the component system. Follow userver's `ai/skills/gtest/SKILL.md`.

Testsuite starts the application as a separate process and exercises it through
client fixtures. Use it for component wiring, caches, configuration, and external
interactions; do not replace it with `components::RunOnce` or assertions in
component lifecycle callbacks.

Read and apply `ai/rules/0011-tests.md`
before writing or reviewing tests.

1. Find a related functional test and its `conftest.py`; place the new test next
   to it and reuse the application setup, fixtures, and helpers.
2. Prepare configuration, data, and external dependencies before the action.
   Call the application through the appropriate client fixture, such as
   `service_client` for HTTP; coordinate background work with fixtures or testpoints.
   Follow `scripts/docs/en/userver/functional_testing.md`
   for configuration hooks, mockserver, state updates, and testpoint registration.
3. Assert the observable result and run the selected test using the project's
   documented commands. For a regression test, also verify failure without the
   fix when permitted. Review the diff against the test rules and report any
   checks that could not be completed.

## Basic test example

Use `service_client` to call the endpoint and check the response properties
relevant to the behavior. See `test_config` in
`samples/config_service/tests/test_config.py` for an example that checks the
response status and a JSON field.

## Using mockserver

Register the mock in the test before the action that triggers the outbound call.
See `test_log_action` in `samples/easy/4_custom_dependency/testsuite/test_basic.py`
for an example that checks the outbound request body.
The `userver_actions_service` fixture in
`samples/easy/4_custom_dependency/testsuite/conftest.py` points the client at mockserver.

## Implicit Pattern matching using testsuite.matching

In order to compare an object sent from your service you can use the standard equality operator:

```py
assert response.json() == {'order_id': '1234'}
```

Testsuite provides a tool for implicit pattern matching, which might be useful when the value:
- Is not deterministic (random, depends on unknown data)
- Contains parts you don't need to verify

Use `testsuite.matching` utility in this case:

```py
from testsuite import matching

assert {'foo': 'bar'} == {'foo': matching.any_string}
assert {'foo': 'foobar'} == {'foo': matching.RegexString('^foo.*')}

assert {'foo': 'bar', 'xxx': 'yyy'} == matching.PartialDict(foo='bar')
```


## Fixtures and markers

Inspect the test's `conftest.py` and enabled pytest plugins before choosing a
fixture. Search their declarations and examples; a fixture found in source is
not necessarily registered in the current test environment. Follow
`scripts/docs/en/userver/fixture_markers.md`
for configuration patches, dependency markers, and marker inheritance.
