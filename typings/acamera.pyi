from typing import BinaryIO
from camera import Camera as _Camera
from camera import FrameSize, PixelFormat, GainCeiling, GrabMode

class Camera(_Camera):
    async def acapture(self, timeout_ms: int = 4000) -> memoryview | None:
        """Asynchronously capture a frame and return it as a memoryview.
        
        Yields control back to the event loop while waiting for a frame to become available.
        Returns None, if there is no frame within timeout_ms.
        """
        ...

    async def arecord(self, file: str | BinaryIO, duration_ms: int | None = None, fps: float | None = None) -> int:
        """Record an MP4 video until duration_ms is over (None: until the task is cancelled).

        Returns the number of frames. The camera must use PixelFormat.JPEG.
        """
        ...

__all__ = ['Camera', 'FrameSize', 'PixelFormat', 'GainCeiling', 'GrabMode']
