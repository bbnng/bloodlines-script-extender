# A module in the mod folder's python folder: BLSE puts that folder first on sys.path, so the
# game's Python (map scripts, dialogue conditions) can import it like its own modules.
def hello():
    return 'hello from the sample mod folder'
