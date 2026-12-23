from camera import Camera as _Camera
from camera import FrameSize, PixelFormat, GainCeiling, GrabMode

class Camera(_Camera):
    async def acapture(self, timeout_ms: int = 4000) -> memoryview | None:
        """Asynchronously capture a frame and return it as a memoryview.
        
        Yields control back to the event loop while waiting for a frame to become available.
        Returns None, if there is no frame within timeout_ms.
        """
        ...

__all__ = ['Camera', 'FrameSize', 'PixelFormat', 'GainCeiling', 'GrabMode']
