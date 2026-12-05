#ifndef INSTDATA_H
#define INSTDATA_H

/*
 *   The installer's data, which mksetup appends to the installer program
 *   (setupstub.dat):
 *
 *     [installer program]
 *     [the files' contents, each compressed with zlib]
 *     [index]
 *     [trailer]
 *
 *   index:   u32 setup info length, the setup info (UTF-8 text),
 *            u32 file count, and per file: u16 name length, the name (UTF-8,
 *            the path relative to the program directory), u64 offset of the
 *            compressed data from the file's start, u64 size, u64 compressed
 *            size
 *   trailer: u64 offset of the index, u64 size of the installer program,
 *            the magic bytes kInstMagic
 *
 *   The numbers are little endian.  The setup info has the original
 *   SETUP.DAT's lines:
 *
 *     appname=<display name>
 *     game
 *     progdir=<default program directory>
 *     startfolder=<default Start Menu folder>
 *     mainexe=<the game's .exe>
 *     savesuffix=<saved game extension>
 *     license=<license file> | nolicense
 *     readme=<readme file>                    (optional)
 *     readme_title=<readme's Start Menu title> (optional)
 *     startmenu="<title>"<file>               (any number; or startmenu=<file>)
 *
 *   The file names in it are names in the installed file set.
 */

#include <cstdint>

const char kInstMagic[8] = {'T', 'A', 'D', 'S', 'I', 'N', 'S', '1'};
const size_t kInstTrailerSize = 8 + 8 + sizeof(kInstMagic);

#endif
