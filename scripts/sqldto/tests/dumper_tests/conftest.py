import pytest


def pytest_addoption(parser: pytest.Parser) -> None:
    parser.addoption('--postgresql', help='Injected by the local postgres recipe.')
