"""One small JPEG per photo, video or scanned page, for the shared model to describe, and what a
video or sound file says about itself.

Every function returns nothing when the file cannot be decoded (corrupt, unsupported codec, or the
optional imaging libraries are missing), so indexing never fails because of one bad file.
"""
import io
import logging

from app.core.api import pdf_page_picture

log = logging.getLogger(__name__)
# Long side in pixels: enough for readable screenshots and scans, small enough to stay fast.
IMAGE_SIDE = 1024
SCAN_SIDE = 1280
VIDEO_FRAMES = 4
# What a recorder or a music library wrote into the file, and the most characters told of each.
TAGS = ('title', 'artist', 'album', 'date', 'genre', 'comment')
TAG_CHARS = 80
# Pillow remains available if a native module or its pixel interface is unavailable.
_PREVIEW_ERRORS = (AttributeError, ImportError, OSError, ValueError, TypeError, BufferError, MemoryError, RuntimeError)


def _thumbnail_size(width, height, side):
    # Match Pillow's rounding by choosing the integer with the smallest aspect error.
    aspect = width / height
    if width > height:
        lower = max(1, int(side / aspect))
        return side, min(lower, lower + 1, key=lambda n: abs(aspect - side / n))
    lower = max(1, int(side * aspect))
    return min(lower, lower + 1, key=lambda n: abs(aspect - n / side)), side


def _thumbnail(image, side, *, for_jpeg=False):
    """Resize RGB previews. Pillow handles larger reductions and non-contiguous inputs."""
    from PIL import Image
    w, h = image.size
    if max(w, h) <= side:
        if image.mode == 'RGB' or (for_jpeg and image.mode == 'RGBX'):
            return image
        return image.convert('RGB')
    source = image
    if image.mode in ('RGB', 'RGBA') and side >= 32:
        try:
            from app.core import _preview
            x, y = _thumbnail_size(w, h, side)
            # Pillow's two-step thumbnail reduction uses a 2x gap. Keep its fractional-edge path.
            factor = max(1, w // (2 * x)), max(1, h // (2 * y))
            if factor != (1, 1) and w % factor[0] == 0 and h % factor[1] == 0 and image.mode == 'RGB':
                image = image.reduce(factor)
                w, h = image.size
            if x < w < 4 * x and y < h < 4 * y and h - y <= 2 * (w - x):
                schema, pixels = image.__arrow_c_array__()
                raw = _preview.thumbnail(schema, pixels, w, h, x, y)
                if raw is not None:
                    if for_jpeg:
                        # The JPEG encoder reads RGBX directly and ignores the padding channel.
                        return Image.frombuffer('RGBX', (x, y), raw, 'raw', 'RGBX', 0, 1)
                    return Image.frombytes('RGB', (x, y), raw, 'raw', 'RGBX')
        except _PREVIEW_ERRORS:
            pass
    image = source
    if image.mode != 'RGB':
        image = image.convert('RGB')
    image.thumbnail((side, side))
    return image


def _jpeg(image, side):
    image = _thumbnail(image, side, for_jpeg=True)
    buffer = io.BytesIO()
    image.save(buffer, 'JPEG', quality=85)
    return buffer.getvalue()


def _png_image(image, side):
    """Try the bounded 8-bit RGB(A) decoder, leaving Pillow positioned for a fallback."""
    if image.mode not in ('RGB', 'RGBA') or max(image.size) > 16384 or image.width * image.height > 16_000_000:
        return None
    try:
        from app.core import _pngdecode
        from PIL import Image
        stream = image.fp
        offset = stream.tell()
        try:
            size = stream.seek(0, 2)
            if size > 32 * 1024 * 1024:
                return None
            stream.seek(0)
            data = stream.read(size)
        finally:
            stream.seek(offset)
        w, h = image.size
        packed = image.mode == 'RGB' and max(w, h) > side >= 32
        pixels = _pngdecode.decode(data, w, h, len(image.mode), packed)
        if pixels is None:
            return None
        if packed:
            # PNG scanlines keep one filter byte. Expand just the row being resized.
            from app.core import _preview
            x, y = _thumbnail_size(w, h, side)
            raw = _preview.tile(memoryview(pixels)[1:], w, h, 3 * w + 1, x, y, 1)
            if raw is not None:
                return Image.frombuffer('RGBX', (x, y), raw, 'raw', 'RGBX', 0, 1)
            return Image.frombytes('RGB', (w, h), memoryview(pixels)[1:], 'raw', 'RGB', 3 * w + 1, 1)
        return Image.frombuffer('RGBA', image.size, pixels, 'raw', 'RGBA', 0, 1)
    except _PREVIEW_ERRORS:
        pass
    return None


def image_frame(path, side=IMAGE_SIDE):
    try:
        from PIL import Image, ImageOps
        with Image.open(path) as image:
            if image.format == 'PNG':
                decoded = _png_image(image, side)
                if decoded is not None:
                    return _jpeg(decoded, side)
            image.draft('RGB', (side, side))  # JPEGs decode straight at a reduced size.
            ImageOps.exif_transpose(image, in_place=True)
            return _jpeg(image, side)
    except Exception:
        log.debug('Could not decode image for description: %s', path, exc_info=True)
        return None


def _video_tile(frame, tile):
    from PIL import Image
    # Read row padding directly to avoid the intermediate copies in PyAV's to_image().
    rgb = frame.to_rgb()
    plane = rgb.planes[0]
    if plane.line_size > 0 and max(rgb.width, rgb.height) > tile >= 32:
        try:
            from app.core import _preview
            w, h = rgb.width, rgb.height
            x, y = _thumbnail_size(w, h, tile)
            fx, fy = max(1, w // (2 * x)), max(1, h // (2 * y))
            if fx == fy and fx in (1, 2):
                raw = _preview.tile(plane, w, h, plane.line_size, x, y, fx)
                if raw is not None:
                    return Image.frombytes('RGB', (x, y), raw, 'raw', 'RGBX')
        except _PREVIEW_ERRORS:
            pass
    try:
        image = Image.frombytes('RGB', (rgb.width, rgb.height), plane,
                                'raw', 'RGB', abs(plane.line_size), -1 if plane.line_size < 0 else 1)
    except (TypeError, ValueError, BufferError):
        image = rgb.to_image()
    del plane, rgb
    return _thumbnail(image, tile)


def _sample_video_tile(container, stream, tile, previous):
    # Nearby seeks in a short clip can land on the same packet. Reuse the small
    # tile only for a physical keyframe that decoded at the expected timestamp.
    key = None
    for index, packet in enumerate(container.demux(stream)):
        if index == 0 and packet.is_keyframe and (packet.pos or 0) > 0 and packet.pts is not None:
            key = (packet.pos, packet.pts, packet.dts, packet.size)
            if previous and key == previous[0]:
                return previous
        for frame in packet.decode():
            if key and (not frame.key_frame or frame.pts != key[1]):
                key = None
            return key, _video_tile(frame, tile)
    return None


def video_frames(path, side=IMAGE_SIDE, count=VIDEO_FRAMES):
    """Tile four moments of the video, releasing each full-sized image before decoding the next."""
    try:
        import av
        from PIL import Image
        tile = side // 2
        grid = Image.new('RGB', (side, side), 'black')
        placed = 0
        previous = None
        with av.open(str(path)) as container:
            stream = container.streams.video[0]
            duration = container.duration / av.time_base if container.duration else 0
            for index in range(count):
                if duration > 0:
                    container.seek(int(duration * (index + .5) / count * av.time_base))
                previous = _sample_video_tile(container, stream, tile, previous if duration > 0 else None)
                if previous is None:
                    continue
                image = previous[1]
                grid.paste(image, ((placed % 2) * tile + (tile - image.width) // 2,
                                   (placed // 2) * tile + (tile - image.height) // 2))
                placed += 1
                if placed == 4:
                    break
        return _jpeg(grid, side) if placed else None
    except Exception:
        log.debug('Could not decode video for description: %s', path, exc_info=True)
        return None


def scanned_page(path, side=SCAN_SIDE):
    """The first page of a PDF without a text layer, rendered like a scan."""
    try:
        from PIL import Image
        width, height, pixels = pdf_page_picture(path, side)
        return _jpeg(Image.frombytes('RGB', (width, height), pixels), side)
    except Exception:
        log.debug('Could not render PDF page for description: %s', path, exc_info=True)
        return None


FRAMES = {'image': image_frame, 'video': video_frames, 'scan': scanned_page}


def _length(seconds):
    seconds = int(round(seconds))
    return f'{seconds // 3600}:{seconds % 3600 // 60:02d}:{seconds % 60:02d}' if seconds >= 3600 else f'{seconds // 60}:{seconds % 60:02d}'


def recording_facts(path, video):
    """One line of facts read from the header of a video or sound file: its length, a video's size
    and its tags. The core asks for it next to the facts it reads from pictures itself."""
    try:
        import av
        with av.open(str(path)) as container:
            facts = []
            if container.duration:
                facts.append(f'{_length(container.duration / av.time_base)} long')
            if video and container.streams.video:
                stream = container.streams.video[0]
                facts.append(f'{stream.width}x{stream.height} pixels')
            tags = {key.casefold(): ' '.join(str(value).replace('\x00', ' ').split())[:TAG_CHARS]
                    for key, value in container.metadata.items()}
            facts += [f'{name}: {tags[name]}' for name in TAGS if tags.get(name)]
        return ', '.join(facts)
    except Exception:  # Any reader error only means the file says nothing about itself.
        log.debug('No media facts: %s', path, exc_info=True)
        return ''
