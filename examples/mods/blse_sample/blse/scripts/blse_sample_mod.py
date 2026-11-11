# The sample mod folder's BLSE script (runs after Bin/loader/blse/scripts). Python 2.1.
import blse


def cmd_sample(name, args):
    lines = []
    for mod in blse.mods():
        lines.append('mod: %s (%s)' % (mod[0], mod[1]))
    lines.append('blse_sample/hello.txt from %s: %s' % (blse.mod_file('blse_sample/hello.txt'), repr(blse.read_file('blse_sample/hello.txt'))))
    import __main__
    found = __main__.FindEntitiesByName('blse_sample_marker')
    lines.append('marker entity in this map: %d' % len(found or []))
    for line in lines:
        blse.console_print(line + '\n')


blse.add_command('sample_mod', cmd_sample, 'Shows what the BLSE sample mod folder provides.')
blse.log('blse_sample: loaded from its mod folder')
