"""Tests for the modem.power_off action's code generation."""

from collections.abc import Callable
from pathlib import Path

import pytest

from esphome.core import CORE


@pytest.mark.parametrize(
    ("config", "used"), [("power_off.yaml", True), ("no_power_off.yaml", False)]
)
def test_power_off_is_compiled_only_when_used(
    generate_main: Callable[[str | Path], str],
    component_config_path: Callable[[str], Path],
    config: str,
    used: bool,
) -> None:
    main_cpp = generate_main(component_config_path(config))

    assert ("power_off()" in main_cpp) is used
    assert any(d.name == "USE_MODEM_POWER_OFF" for d in CORE.defines) is used
