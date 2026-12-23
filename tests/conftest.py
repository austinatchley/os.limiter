import pytest

import binaries


def pytest_addoption(parser):
    parser.addoption("--skip-unbuilt", action="store_true",
                     help="skip the tests whose programs are not built (they fail otherwise)")


def pytest_configure(config):
    if config.getoption("--skip-unbuilt"):
        binaries.on_missing = pytest.skip
