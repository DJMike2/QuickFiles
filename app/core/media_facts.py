"""What a picture, video or sound file says about itself besides what it shows or plays.

A camera writes when and with what a photo was taken; a recorder writes a clip's length and often
its own name; a music file carries its title, artist and album. These are read from the file's
header only, never by decoding it, and a file that cannot be read simply has no facts."""
import logging

from app.constants import SEARCH_KINDS

log = logging.getLogger(__name__)
# EXIF: camera maker, camera model, last change, the block of camera settings, and inside it the moment of exposure.
_MAKE, _MODEL, _CHANGED, _CAMERA_BLOCK, _TAKEN = 0x010F, 0x0110, 0x0132, 0x8769, 0x9003
_TAGS = ('title', 'artist', 'album', 'date', 'genre', 'comment')
TAG_CHARS = 80


def _clean(value):
    return ' '.join(str(value).replace('\x00', ' ').split())[:TAG_CHARS]


def _length(seconds):
    seconds = int(round(seconds))
    return f'{seconds // 3600}:{seconds % 3600 // 60:02d}:{seconds % 60:02d}' if seconds >= 3600 else f'{seconds // 60}:{seconds % 60:02d}'


def _picture(path):
    from PIL import Image
    with Image.open(path) as image:
        facts = [f'{image.width}x{image.height} pixels']
        exif = image.getexif()
        taken = exif.get_ifd(_CAMERA_BLOCK).get(_TAKEN) or exif.get(_CHANGED)
        make, model = _clean(exif.get(_MAKE, '')), _clean(exif.get(_MODEL, ''))
    # "NIKON CORPORATION" and "NIKON D3500": the model already says the maker.
    camera = model if make and model.casefold().startswith(make.split()[0].casefold()) else f'{make} {model}'.strip()
    if taken:
        facts.append('taken ' + _clean(taken)[:16].replace(':', '-', 2))
    facts.append(f'camera: {camera}' if camera else 'no camera data')
    return ', '.join(facts)


def _recording(path, video):
    import av
    with av.open(str(path)) as container:
        facts = []
        if container.duration:
            facts.append(f'{_length(container.duration / av.time_base)} long')
        if video and container.streams.video:
            stream = container.streams.video[0]
            facts.append(f'{stream.width}x{stream.height} pixels')
        tags = {key.casefold(): _clean(value) for key, value in container.metadata.items()}
        facts += [f'{name}: {tags[name]}' for name in _TAGS if tags.get(name)]
    return ', '.join(facts)


def media_facts(path, extension):
    """One line of facts for a picture, video or sound file; '' for any other file or none found."""
    extension = extension.lower()
    try:
        if extension in SEARCH_KINDS['image']:
            return _picture(path)
        if extension in SEARCH_KINDS['video']:
            return _recording(path, True)
        if extension in SEARCH_KINDS['audio']:
            return _recording(path, False)
    except Exception:  # Any reader error only means the file says nothing about itself.
        log.debug('No media facts: %s', path, exc_info=True)
    return ''
