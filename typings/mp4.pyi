from __future__ import annotations
from typing import BinaryIO
from camera import Camera

class MP4Writer:
    width: int
    height: int
    frames: int
    """Number of frames written so far."""
    duration_ms: int
    """Time between the first and the last frame."""

    def __init__(self, file: str | BinaryIO, width: int, height: int, fps: float | None = None) -> None:
        """Write JPEG frames to an MP4 file (Motion JPEG).

        file is a path or a new, seekable binary file. With fps, frames that come too early are skipped.
        """
        ...

    def __enter__(self) -> MP4Writer: ...
    def __exit__(self, *args) -> None: ...

    def write(self, frame: bytes | bytearray | memoryview, ticks: int | None = None) -> bool:
        """Add a frame, that was captured at ticks (time.ticks_ms(), default: now).

        Returns False, if the frame was skipped because of the frame rate limit.
        """
        ...

    def close(self) -> None:
        """Write the index and close the file. The video cannot be played without it."""
        ...

def record(cam: Camera, file: str | BinaryIO, duration_ms: int | None = None, fps: float | None = None) -> int:
    """Record until duration_ms is over (None: until Ctrl-C) and return the number of frames.

    The camera must use PixelFormat.JPEG. The video is also playable, if the recording ends with an exception.
    """
    ...

__all__ = ['MP4Writer', 'record']
