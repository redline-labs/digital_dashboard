"""The firmware images the simulator tests run, none of them in the tree, each named on pytest's command line."""

from __future__ import annotations

from pathlib import Path

import pytest

IMAGES = {
    "--pdm32-firmware": "the PDM application image (PDM Manager's pdm.hex)",
    "--m150-image": "a raw M150 internal-flash image",
    "--m150-symbols": "its ELF files, comma-separated (kernel, application)",
    "--bd992-timg": "a BD992 .timg",
    "--grayhill3k-flash": "a raw image of a 15-key keypad's flash",
    "--grayhill3k-eeprom": "a raw image of the same keypad's EEPROM",
    "--blackbox-dump": "the directory of a Black Box's flash dump",
}


def pytest_addoption(parser):
    group = parser.getgroup("simulator images")
    for option, text in IMAGES.items():
        group.addoption(option, default="", help=text)


@pytest.fixture
def image(request):
    """image("--bd992-timg"): what was given for it. Skips the test when nothing was, or it is not there."""

    def get(option: str) -> str:
        value = request.config.getoption(option)
        if not value or not all(Path(path).exists() for path in value.split(",")):
            pytest.skip(f"no {option}")
        return value

    return get
