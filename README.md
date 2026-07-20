# rbxread

C library and CLI tool for inspecting Pioneer rekordbox USB library
exports, and for round-tripping hot cues / memory cues via
`export-cues` / `import-cues`. Everything else stays read-only. Targets
CDJ-900NXS / DJM-900NXS gear using the legacy **Device Library** format
(export.pdb).

No dependencies beyond libc and iconv (part of glibc). No Python, no Perl,
no scripts.

---

## USB layout

A rekordbox-exported USB stick looks like this:

```
/PIONEER/
  rekordbox/
    export.pdb          ← main library database (this tool)
    exportExt.pdb       ← extended tag database (optional, newer rb)
  USBANLZ/
    P0xx/
      <HASH>/
        ANLZ0000.DAT    ← beat grid, cues, waveform (all players)
        ANLZ0000.EXT    ← colour waveform, song structure (Nexus 2+)
        ANLZ0000.2EX    ← phrase analysis (CDJ-3000+)
  MYSETTING.DAT         ← per-player settings
  DJMMYSETTING.DAT      ← mixer settings
```

The CDJ-900NXS only uses `.DAT` files.

---

## File formats

### export.pdb — DeviceSQL

A paged binary relational database. Pages are 4096 bytes by default. The
first page is a file header with a table directory. Remaining pages belong to
one of the tables listed below. Each page has a row index growing backwards
from the end of the page; rows are accessed via 16-bit offsets.

**Tables parsed by rbxread:**

| Type | Name | Contents |
|------|------|----------|
| 0 | TRACKS | One row per track; fixed fields + 21 string slots |
| 1 | GENRES | id + name string |
| 2 | ARTISTS | id + name string |
| 3 | ALBUMS | artist_id + id + name string |
| 4 | LABELS | id + name string |
| 5 | KEYS | id + name string |
| 6 | COLORS | id + name + RGB |
| 7 | PLAYLIST_TREE | Hierarchical folder/playlist nodes |
| 8 | PLAYLIST_ENTRY | (entry_index, track_id, playlist_id) |
| 11 | HISTORY_PLAYLIST | Auto-generated session playlists |
| 12 | HISTORY_ENTRY | Tracks played per session |
| 13 | ARTWORK | id + file path |

**DeviceSQL string encoding:**

Every variable-length string begins with a type byte:

| Byte | Encoding | Length field |
|------|----------|-------------|
| 0x40 | Single-byte (ASCII/Latin-1) | 1 byte (chars) |
| 0x90 | Double-byte (UTF-16LE) | 2 bytes (bytes) |
| 0x00 | Empty | — |

rbxread uses `iconv(3)` to convert UTF-16LE strings to UTF-8.

**Track row string slots (0-based, 16-bit offsets at byte 0x5e):**

| Slot | Field |
|------|-------|
| 2 | title |
| 4 | artist |
| 6 | album |
| 9 | comment |
| 15 | file_path |
| 19 | analyze_path |

Note: Slots are extracted from the 21-entry offset table at 0x5e. Each offset
is 2 bytes (little-endian) pointing to a DeviceSQL string in the row data.

---

### ANLZ files — PMAI tagged format

Starts with a `PMAI` magic header. The rest of the file is a sequence of
tagged sections, each with a 4-char type code, header length, and total tag
length.

**Sections parsed by rbxread:**

| Tag | Contents |
|-----|----------|
| PQTZ | Beat grid (array of beat entries: beat-within-bar, BPM×100, ms offset) |
| PCOB | Cue list v1 (memory cues + hot cues A–H, time, loop point) |
| PCO2 | Cue list v2 / extended (adds colour, UTF-16BE comment) |
| PPTH | Track file path (UTF-16BE) |
| PWAV | Monochrome waveform preview (400 bytes, 1 byte per column) |

The CDJ-900NXS reads from `.DAT` only. `.EXT` sections (PWV4, PWV5, PSSI)
require Nexus 2 or later hardware.

`export-cues` / `import-cues` can also *write* PCOB/PCO2 back into
existing `.DAT`/`.EXT` files (see Usage below); every other section is
copied through byte-for-byte.

---

## Build

```sh
make
```

Requires gcc and glibc (iconv included). Tested on Linux x86-64.

---

## Usage

```sh
# library summary
./rbxread /mnt/usb/PIONEER/rekordbox/export.pdb

# list all tracks (table format)
./rbxread /mnt/usb/PIONEER/rekordbox/export.pdb tracks

# export all tracks to CSV with full metadata
./rbxread /mnt/usb/PIONEER/rekordbox/export.pdb tracks --csv > library.csv

# list all playlists
./rbxread /mnt/usb/PIONEER/rekordbox/export.pdb playlists

# show one track by id
./rbxread /mnt/usb/PIONEER/rekordbox/export.pdb track 42

# list tracks in a playlist (by name or id)
./rbxread /mnt/usb/PIONEER/rekordbox/export.pdb playlist "My Techno Set"
./rbxread /mnt/usb/PIONEER/rekordbox/export.pdb playlist 3

# show session history playlists
./rbxread /mnt/usb/PIONEER/rekordbox/export.pdb history

# search tracks by title or artist
./rbxread /mnt/usb/PIONEER/rekordbox/export.pdb search "Marten Hørger"

# inspect an ANLZ analysis file
./rbxread /mnt/usb/PIONEER/rekordbox/export.pdb anlz \
  /mnt/usb/PIONEER/USBANLZ/P016/0000875E/ANLZ0000.DAT

# export every track's cues to CSV
./rbxread /mnt/usb export-cues --out ~/backups

# write cues from a CSV back into the matching tracks (keeps .bak files)
./rbxread /mnt/usb import-cues ~/backups/cues.csv
```

---

## Source layout

```
include/
  pdb.h       format structs and public API for export.pdb
  anlz.h      format structs and public API for ANLZ files
src/
  pdb.c       DeviceSQL page walker and row parsers
  anlz.c      PMAI section walker and beat/cue parsers
  rbxread.c   CLI entry point and display logic
Makefile
```

---

## Known limitations

- `exportExt.pdb` (used by rekordbox 6 for coloured tags) is not yet parsed.
- Colour waveform sections (PWV4/PWV5 in `.EXT`) are detected but not stored.
- Song structure / phrase analysis (PSSI) is skipped; CDJ-900NXS ignores it.
- Track row field offsets are derived from community reverse-engineering and
  may be incorrect for unusual rekordbox versions. Always mount the USB
  read-only when testing.
- `import-cues` writes real analysis files. It self-verifies each rebuilt
  file by re-parsing it before touching disk, and keeps a `.bak` of
  whatever it replaces, but several bytes in the on-disk cue format are
  documented upstream as observed-but-unexplained rather than fully
  specified. Test on a spare USB stick before relying on it for a gig.
- The legacy `.DAT` cue entry format has no fields for color or comment
  text; those only round-trip through a track's `.EXT` file.

---

## References

- Deep Symmetry DJ Link Ecosystem Analysis:
  https://djl-analysis.deepsymmetry.org/rekordbox-export-analysis/
- crate-digger (Java + Kaitai Struct definitions):
  https://github.com/Deep-Symmetry/crate-digger
- rekordcrate (Rust implementation):
  https://github.com/Holzhaus/rekordcrate
- Henry Betts original decoding notes:
  https://github.com/henrybetts/Rekordbox-Decoding

---

### MYSETTING.DAT / MYSETTING2.DAT / DJMMYSETTING.DAT / DEVSETTING.DAT

Setting files live in `PIONEER/` on the USB root (same directory as `rekordbox/`).

**File structure:**

| Offset | Size | Field |
|--------|------|-------|
| 0 | 4 | `len_strings` (always 0x60) + 3 zero bytes |
| 4 | 32 | `brand` — null-terminated ASCII |
| 36 | 32 | `software` — null-terminated ASCII |
| 68 | 32 | `version` — null-terminated ASCII |
| 100 | 4 | `len_data` — LE uint32, body byte count |
| 104 | N | data body (varies per file type) |
| 104+N | 2 | CRC16-XMODEM checksum (LE) |
| 106+N | 2 | zero padding |

**Data body sizes:**

| File | Bytes | Contents |
|------|-------|----------|
| `MYSETTING.DAT` | 40 | CDJ player settings |
| `MYSETTING2.DAT` | 40 | CDJ extended settings |
| `DJMMYSETTING.DAT` | 52 | DJM mixer settings |
| `DEVSETTING.DAT` | 32 | Device/firmware settings (not fully decoded) |

All enum values are offset from `0x80`. `0x00` is treated as the default/off state
on hardware that does not implement a given feature (observed on CDJ-900NXS).

**Usage:**

```sh
./rbxread /mnt/usb settings
```

**References:**

- pyrekordbox setting format: https://pyrekordbox.readthedocs.io/en/stable/formats/mysetting.html
- rekordcrate Setting struct: https://holzhaus.github.io/rekordcrate/rekordcrate/setting/struct.Setting.html
