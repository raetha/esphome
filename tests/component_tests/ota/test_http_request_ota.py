"""Tests for the http_request OTA platform."""

from __future__ import annotations

from collections.abc import Callable
from pathlib import Path

import pytest

from esphome.core import CORE

CONFIG = """
esphome:
  name: test
{platform}
wifi:
  ssid: SomeNetwork
  password: SomePassword
http_request:
  verify_ssl: false
ota:
  - platform: http_request
"""


@pytest.mark.parametrize(
    ("platform", "inflates"),
    [
        ("esp32:\n  variant: esp32\n  framework:\n    type: esp-idf", True),
        # These store a gzip file and inflate it at reboot
        ("esp8266:\n  board: nodemcuv2", False),
        ("rp2040:\n  board: rpipicow", False),
    ],
)
def test_gzip_inflater_only_where_the_backend_cannot_store_gzip(
    generate_main: Callable[[str | Path], str],
    tmp_path: Path,
    platform: str,
    inflates: bool,
) -> None:
    config = tmp_path / "test.yaml"
    config.write_text(CONFIG.format(platform=platform), encoding="utf-8")
    generate_main(config)
    defines = {define.name for define in CORE.defines}
    assert ("USE_OTA_DEFLATE" in defines) is inflates
