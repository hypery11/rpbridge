"""Python client for rpbridge: read decoded console frames from shared memory and send controller commands.

    from rpbridge_client import FrameRingReader, CommandSender, TelemetryReceiver, Pad, CMD_AUTOPILOT

The wire format is documented in PROTOCOL.md. MIT-licensed, so you can use it from any project.
"""

from .protocol import (  # noqa: F401
    BTN_CIRCLE, BTN_CROSS, BTN_DPAD_DOWN, BTN_DPAD_LEFT, BTN_DPAD_RIGHT, BTN_DPAD_UP, BTN_L1, BTN_L3, BTN_OPTIONS,
    BTN_R1, BTN_R3, BTN_SQUARE, BTN_TRIANGLE, CMD_AUTOPILOT, CMD_ESTOP, CMD_PORT, PROTOCOL_VERSION, SHM_DEFAULT_NAME,
    TELEM_PORT, Pad, Telemetry, stick_from_float, trigger_from_float,
)
from .shm import FrameRingReader  # noqa: F401
from .types import Frame  # noqa: F401
from .udp import CommandSender, TelemetryReceiver  # noqa: F401

__version__ = "0.1.0"
