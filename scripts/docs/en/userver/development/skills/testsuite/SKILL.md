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
starting the component system; follow
[scripts/docs/en/userver/development/skills/gtest/SKILL.md](../gtest/SKILL.md).

Testsuite starts the application as a separate process and exercises it through
client fixtures. Use it for component wiring, caches, configuration, and external
interactions; do not replace it with `components::RunOnce` or assertions in
component lifecycle callbacks.

Read and apply the test rules before writing or reviewing tests:
[scripts/docs/en/userver/development/rules/0011-tests.md](../../rules/0011-tests.md).

1. Find a related functional test and its `conftest.py`; place the new test next
   to it and reuse the application setup, fixtures, and helpers.
2. Prepare configuration, data, and external dependencies before the action.
   Call the application through the appropriate client fixture, such as
   `service_client` for HTTP; coordinate background work with fixtures or testpoints.
   Follow [scripts/docs/en/userver/functional_testing.md](../../../functional_testing.md)
   for configuration hooks, mockserver, state updates, and testpoint registration.
3. Assert the observable result and run the selected test using the project's
   documented commands. For a regression test, also verify failure without the
   fix when permitted. Review the diff against the test rules and report any
   checks that could not be completed.

## Basic test example

Example of an HTTP endpoint test:

```py
async def test_foo(service_client):
    response = await service_client.get('/foo')
    assert response.status_code == 200
    assert response.json() == {'message': 'Hello, world!'}
```

Usually developers write minimal tests that verify request-response, for example
content-type doesn't need to be checked if the request matches the schema.


## Using mockserver

Mockserver is an HTTP server running inside pytest address space. It supports
per-test URL routing and is useful to mock external resources required by
the service being tested.

Your service might call external services. In order to mock these calls, the external
service client must have its base_url set to the mockserver address with its own prefix:

```
http://mockserver/<prefix>
```

This way all requests made by the client will be routed to mockserver with
a well-known prefix.

```py
async def test_foo(service_client, mockserver):
    @mockserver.json_handler('/<mocked-service>/handle')
    def mock(request):
        assert request.json == {...}
        return {'foo': 'bar'}

    response = await service_client.get('/foo')
    assert response.status_code == 200
    assert response.json() == {'message': 'Hello, world!'}

    # It is good practice to verify that the mock was used
    assert mock.times_called == 1
```

Here `<mocked-service>` is a name of a mocked service.
But it's also possible to have schemaless services.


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
[scripts/docs/en/userver/fixture_markers.md](../../../fixture_markers.md)
for configuration patches, dependency markers, and marker inheritance.
