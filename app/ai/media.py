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


def _jpeg(image, side):
    image = image.convert('RGB')
    image.thumbnail((side, side))
    buffer = io.BytesIO()
    image.save(buffer, 'JPEG', quality=85)
    return buffer.getvalue()


def image_frame(path, side=IMAGE_SIDE):
    try:
        from PIL import Image, ImageOps
        with Image.open(path) as image:
            image.draft('RGB', (side, side))  # JPEGs decode straight at a reduced size.
            return _jpeg(ImageOps.exif_transpose(image), side)
    except Exception:  # Any decoder error just means "cannot describe this file".
        log.debug('Could not decode image for description: %s', path, exc_info=True)
        return None


def video_frames(path, side=IMAGE_SIDE, count=VIDEO_FRAMES):
    """Frames spread across the video, tiled in a 2x2 grid so one request covers the whole clip."""
    try:
        import av
        from PIL import Image
        frames = []
        with av.open(str(path)) as container:
            stream = container.streams.video[0]
            duration = container.duration / av.time_base if container.duration else 0
            for index in range(count):
                if duration > 0:
                    container.seek(int(duration * (index + .5) / count * av.time_base))
                frame = next(container.decode(stream), None)
                if frame is not None:
                    frames.append(frame.to_image())
        if not frames:
            return None
        tile = side // 2
        grid = Image.new('RGB', (side, side), 'black')
        for index, frame in enumerate(frames[:4]):
            frame.thumbnail((tile, tile))
            grid.paste(frame, ((index % 2) * tile + (tile - frame.width) // 2,
                               (index // 2) * tile + (tile - frame.height) // 2))
        return _jpeg(grid, side)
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
