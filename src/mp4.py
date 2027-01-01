"""
Record the JPEG frames of the camera as MP4 video (Motion JPEG).

The frames are written to the file as they come from the sensor, so nothing has to be encoded and the
RAM usage stays small (12 bytes per frame for the index). The index is written by close(), so a
video can only be played after it was closed.
"""
import errno
import gc
import struct
import time
from camera import PixelFormat

try:
    from camera import DMABuffer
except ImportError:
    DMABuffer = None  # Older firmware, recording works anyway

_TIMESCALE = 1000  # Units per second, so all times are in ms
_FRAMES_PER_CHUNK = 16
_BLOCK_SIZE = 4096
_FLUSH_MS = 5000
_BUFFER_SIZE = 16384  # Must be a multiple of the sector size (512)
_MAX_SIZE = 0xFFFFFFFF  # Limit of FAT32 and of the 32 bit offsets
_EFBIG = 27  # Not available in errno of all ports

_MATRIX = struct.pack(">9I", 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000)


class _Table:
    """Big-endian table, which grows in blocks to avoid copying and large allocations."""

    def __init__(self, fmt):
        self._fmt = fmt
        self._entry_size = struct.calcsize(fmt)
        self._blocks = []
        self._used = _BLOCK_SIZE  # Used bytes of the last block
        self.count = 0

    def append(self, *values):
        if self._used == _BLOCK_SIZE:
            self._blocks.append(bytearray(_BLOCK_SIZE))
            self._used = 0
        struct.pack_into(self._fmt, self._blocks[-1], self._used, *values)
        self._used += self._entry_size
        self.count += 1

    def pop(self):
        # Remove the last entry and return its first value
        self._used -= self._entry_size
        self.count -= 1
        value = struct.unpack_from(">I", self._blocks[-1], self._used)[0]
        if self._used == 0:
            self._blocks.pop()
            self._used = _BLOCK_SIZE
        return value

    def last(self):
        return struct.unpack_from(">I", self._blocks[-1], self._used - 4)[0]

    def chunks(self):
        if not self._blocks:
            return []
        return self._blocks[:-1] + [memoryview(self._blocks[-1])[: self._used]]


def _alloc_buffer():
    if DMABuffer is None:
        return None
    try:
        return DMABuffer(_BUFFER_SIZE)
    except MemoryError:
        gc.collect()  # Buffers of previous recordings are freed by the garbage collector
    try:
        return DMABuffer(_BUFFER_SIZE)
    except MemoryError:
        return None


def _box(name, *content):
    # Boxes are lists of buffers, so the tables do not need to be copied
    chunks = []
    for item in content:
        if isinstance(item, list):
            chunks.extend(item)
        else:
            chunks.append(item)
    return [struct.pack(">I4s", 8 + sum(len(chunk) for chunk in chunks), name)] + chunks


class MP4Writer:
    """Write JPEG frames to an MP4 file.

    file is a path or a new, seekable binary file. With fps, frames that come too early are skipped.
    """

    def __init__(self, file, width, height, fps=None):
        if fps is not None and fps <= 0:
            raise ValueError("fps must be >0")
        self.width = width
        self.height = height
        self.frames = 0
        self.duration_ms = 0  # Time between the first and the last frame
        self._fps = fps
        self._slot = 0  # Next frame to be written, if the frame rate is limited
        self._sizes = _Table(">I")
        self._offsets = _Table(">I")
        self._durations = _Table(">II")  # Number of frames (always 1), duration
        self._last = self._last_flush = 0
        self._pos = 0  # End of the last complete frame
        self._end = 0  # End of the data, including an incomplete frame
        self._written = 0  # The data between this position and _end is still in the buffer
        self._dma = _alloc_buffer()  # A memoryview does not keep its buffer alive
        self._buffer = self._dma and memoryview(self._dma)
        self._close_file = isinstance(file, str)
        self._file = open(file, "wb") if self._close_file else file
        try:
            header = _box(b"ftyp", b"isom", struct.pack(">I", 0x200), b"isomiso2mp41")
            # The size is set at the end. Until then 0 means, that the box extends to the end of the file
            header += [struct.pack(">I4s", 0, b"mdat")]
            for chunk in header:
                self._append(chunk)
            self._pos = self._end
            self._mdat = self._pos - 8
        except:
            if self._close_file:
                self._file.close()
            raise

    def __enter__(self):
        return self

    def __exit__(self, *args):
        self.close()

    def write(self, frame, ticks=None):
        """Add a frame, that was captured at ticks (time.ticks_ms(), default: now).

        Returns False, if the frame was skipped because of the frame rate limit.
        """
        if self._file is None:
            raise ValueError("MP4 file is closed")
        size = len(frame)
        if size < 2 or frame[0] != 0xFF or frame[1] != 0xD8:
            raise ValueError("Frame is not a JPEG image")
        if ticks is None:
            ticks = time.ticks_ms()

        delta = max(1, time.ticks_diff(ticks, self._last)) if self.frames else 0
        if self._fps:
            # Use the nearest slot, so jitter of the camera does not cause additional gaps
            slot = int(((self.duration_ms + delta) * self._fps + 500) // 1000)
            if slot < self._slot:
                return False
            self._slot = slot + 1

        # Leave some space for the index
        if self._pos + size + 12 * self.frames + _BLOCK_SIZE > _MAX_SIZE:
            raise OSError(_EFBIG, "MP4 file too large")
        try:
            self._append(frame)
        except:
            self._rewind()  # Drop the incomplete frame
            raise

        if self.frames:
            self._durations.append(1, delta)
        else:
            self._last_flush = ticks
        if self.frames % _FRAMES_PER_CHUNK == 0:
            self._offsets.append(self._pos)
        self._sizes.append(size)
        self._pos += size
        self._last = ticks
        self.duration_ms += delta
        self.frames += 1

        # FAT only updates the size of the file on a flush. Without it, everything is lost on a power failure
        if time.ticks_diff(ticks, self._last_flush) >= _FLUSH_MS:
            self._write_buffer()
            self._file.flush()
            self._last_flush = ticks
        return True

    def close(self):
        """Write the index and close the file. The video cannot be played without it."""
        if self._file is None:
            return
        try:
            try:
                self._finish()
            except OSError:
                # The disk is probably full, so replace the last frames with the index
                needed = 12 * self.frames + 1024
                end = self._file.seek(0, 2)
                while self.frames and end - self._pos < needed:
                    self._drop_frame()
                self._finish()
        finally:
            file = self._file
            self._file = self._buffer = self._dma = None
            if self._close_file:
                file.close()

    def _finish(self):
        self._rewind()
        for chunk in self._moov():
            self._append(chunk)
        self._write_buffer()
        rest = self._file.seek(0, 2) - self._end
        if rest > 0:
            # There was more data in the file, e.g. an incomplete frame
            self._file.seek(self._end)
            self._file.write(struct.pack(">I4s", max(8, rest), b"free"))
        self._file.seek(self._mdat)
        self._file.write(struct.pack(">I", self._pos - self._mdat))
        self._file.flush()

    def _append(self, data):
        # The SD card driver needs an aligned buffer in the internal RAM to write more than one sector at once.
        # So collect the data at the same offset in the buffer as in the file and only write whole blocks.
        buffer = self._buffer
        if buffer is None:
            self._file.write(data)
            self._end += len(data)
            self._written = self._end
            return
        data = memoryview(data)
        start = 0
        while start < len(data):
            offset = self._end % len(buffer)
            count = min(len(buffer) - offset, len(data) - start)
            buffer[offset : offset + count] = data[start : start + count]
            self._end += count
            start += count
            if offset + count == len(buffer):
                self._write_buffer()

    def _write_buffer(self):
        count = self._end - self._written
        if count:
            offset = self._written % len(self._buffer)
            self._file.write(self._buffer[offset : offset + count])
            self._written = self._end

    def _rewind(self):
        # Continue after the last complete frame. The part of it that is not written yet is still in the buffer
        self._end = self._pos
        self._written = min(self._written, self._pos)
        self._file.seek(self._written)

    def _drop_frame(self):
        self.frames -= 1
        self._pos -= self._sizes.pop()
        if self.frames % _FRAMES_PER_CHUNK == 0:
            self._offsets.pop()
        if self.frames:
            self.duration_ms -= self._last_duration()
            self._durations.pop()

    def _last_duration(self):
        # Duration of the last complete interval or the default for a single frame
        return self._durations.last() if self._durations.count else int(_TIMESCALE / (self._fps or 25)) or 1

    def _moov(self):
        duration = self.duration_ms
        durations = self._durations.chunks()
        if self.frames:
            # The duration of the last frame is unknown, so use the one of the previous frame
            last = self._last_duration()
            durations.append(struct.pack(">II", 1, last))
            duration += last

        full_chunks, rest = divmod(self.frames, _FRAMES_PER_CHUNK)
        chunk_map = []
        if full_chunks:
            chunk_map.append(struct.pack(">3I", 1, _FRAMES_PER_CHUNK, 1))
        if rest:
            chunk_map.append(struct.pack(">3I", full_chunks + 1, rest, 1))

        # MPEG-4 descriptors: ES (3) with decoder configuration (4) for JPEG (0x6C) video and SL configuration (6)
        esds = _box(b"esds", struct.pack(">IBBHBBBBIIIBBB", 0, 3, 21, 1, 0, 4, 13, 0x6C, 0x11 << 24, 0, 0, 6, 1, 2))
        mp4v = _box(
            b"mp4v",
            struct.pack(">6xH16xHHIIIH32xHH", 1, self.width, self.height, 0x480000, 0x480000, 0, 1, 24, 0xFFFF),
            esds,
        )
        stbl = _box(
            b"stbl",
            _box(b"stsd", struct.pack(">II", 0, 1), mp4v),
            _box(b"stts", struct.pack(">II", 0, self.frames), durations),
            _box(b"stsc", struct.pack(">II", 0, len(chunk_map)), chunk_map),
            _box(b"stsz", struct.pack(">III", 0, 0, self.frames), self._sizes.chunks()),
            _box(b"stco", struct.pack(">II", 0, self._offsets.count), self._offsets.chunks()),
        )
        minf = _box(
            b"minf",
            _box(b"vmhd", struct.pack(">I8x", 1)),
            _box(b"dinf", _box(b"dref", struct.pack(">II", 0, 1), _box(b"url ", struct.pack(">I", 1)))),
            stbl,
        )
        mdia = _box(
            b"mdia",
            _box(b"mdhd", struct.pack(">5IHH", 0, 0, 0, _TIMESCALE, duration, 0x55C4, 0)),
            _box(b"hdlr", struct.pack(">II4s12x", 0, 0, b"vide"), b"VideoHandler\0"),
            minf,
        )
        tkhd = _box(
            b"tkhd",
            struct.pack(">6I16x", 3, 0, 0, 1, 0, duration),
            _MATRIX,
            struct.pack(">II", self.width << 16, self.height << 16),
        )
        mvhd = _box(
            b"mvhd",
            struct.pack(">6IH10x", 0, 0, 0, _TIMESCALE, duration, 0x10000, 0x100),
            _MATRIX,
            struct.pack(">24xI", 2),
        )
        return _box(b"moov", mvhd, _box(b"trak", tkhd, mdia))


def open_camera(cam, file, fps=None):
    """Return an MP4Writer for the current settings of the camera."""
    if cam.pixel_format != PixelFormat.JPEG:
        raise ValueError("Recording requires PixelFormat.JPEG")
    return MP4Writer(file, cam.pixel_width, cam.pixel_height, fps)


def write_frame(video, frame):
    if frame is None:
        raise OSError(errno.ETIMEDOUT, "No frame from the camera")
    video.write(frame)


def record(cam, file, duration_ms=None, fps=None):
    """Record until duration_ms is over (None: until Ctrl-C) and return the number of frames.

    The video is also playable, if the recording ends with an exception.
    """
    with open_camera(cam, file, fps) as video:
        start = time.ticks_ms()
        while duration_ms is None or time.ticks_diff(time.ticks_ms(), start) < duration_ms:
            write_frame(video, cam.capture())
    return video.frames


__all__ = ["MP4Writer", "record"]
