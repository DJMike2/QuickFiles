"""What the backend asks of the program it runs in: the Trash.

It is an operating-system service the window already has through Qt, so the window supplies it
(see provide). Without a host, as in a plain script, the Trash is unavailable."""

_trash = None


def provide(*, trash):
    """trash(path) sends one file or folder to the system Trash and returns whether it did."""
    global _trash
    _trash = trash


def move_to_trash(path):
    """True when the file or folder went to the system Trash / Recycle Bin."""
    return bool(_trash and _trash(str(path)))

