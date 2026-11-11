BLSE sample mod folder: copy the folder blse_sample into Bin\loader\blse\mods\ (BLSE needed).
It shows each part of a mod folder; nothing in it changes how the game plays:
  blse_sample\hello.txt                         a new game file (blse.read_file('blse_sample/hello.txt'))
  mod.ini                                       its name, version and what it needs (optional)
  blse\merge\vdata\system\mapnames_localized.txt  one save name changed by a merge, not a replaced file
  blse\merge\dlg\santa monica\nurse.dlg         one line of the clinic nurse changed (a line merge)
  blse\maps\sm_apartment_1.txt                  an invisible marker entity added to the map sm_apartment_1
  blse\scripts\blse_sample_mod.py               a BLSE Python script: the console command sample_mod
  python\blse_sample_module.py                  a module the game's own Python can import
Delete the folder to remove it.
