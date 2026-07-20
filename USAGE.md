# rbxread Usage Examples

## Basic Commands

### 1. Library Summary
```bash
./rbxread /mnt/usb
```
Shows total tracks, playlists, artists, albums, genres, labels, and keys.

### 2. List All Tracks (Table Format)
```bash
./rbxread /mnt/usb tracks
```
Shows: ID | Title | Artist | Time | BPM

### 3. Export All Tracks to CSV
```bash
./rbxread /mnt/usb tracks --csv > library.csv
```
**CSV Columns:**
- ID, Title, Artist, Album, Genre, Label, Key
- Duration, BPM, Year, Rating, Bitrate
- Comment, FilePath

**Perfect for:**
- Importing into Excel/Google Sheets
- Data analysis with pandas/R
- Building custom DJ tools
- Playlist planning

### 4. Show Single Track (Full Details)
```bash
./rbxread /mnt/usb track 11
```
**Displays:**
- Title, Artist, Album, Genre, Label, Key, Comment
- Duration, BPM, Sample Rate, Bitrate, Format
- Year, Rating (0-5 stars)
- File Path, Analyze Path (ANLZ .DAT location)
- Beat grid and cue points (if ANLZ file exists)

## Playlist Commands

### 5. List All Playlists
```bash
./rbxread /mnt/usb playlists
```
Shows all playlists and folders with their IDs and parent relationships.

### 6. Show Playlist Contents (by name)
```bash
./rbxread /mnt/usb playlist "2025"
./rbxread /mnt/usb playlist "2025mix"
./rbxread /mnt/usb playlist "blast_2018"
```

### 7. Show Playlist Contents (by ID)
```bash
./rbxread /mnt/usb playlist 3
```

## Search and Filter

### 8. Search Tracks
```bash
# Search for artist with special characters
./rbxread /mnt/usb search "Marten Hørger"

# Search for title
./rbxread /mnt/usb search "Born Slippy"

# Search case-insensitive
./rbxread /mnt/usb search "jaded"
```

### 9. History Playlists
```bash
./rbxread /mnt/usb history
```
Shows auto-generated session history (tracks played in each session).

## Cue Export / Import

### 16. Export All Cues to CSV
```bash
./rbxread /mnt/usb export-cues --out ~/backups
```
Writes `~/backups/cues.csv`, one row per hot cue / memory cue across the
whole library, with enough track metadata (title, artist, file path) to
read by eye and enough identity (track id + file path) to match back up
on import. Tracks with no cues are not written.

**CSV Columns:**
- TrackID, Title, Artist, FilePath, AnalyzePath
- HotCue (0 = memory cue, 1-8 = hot cue slot A-H)
- TimeMs, IsLoop, LoopTimeMs
- ColorId, ColorR, ColorG, ColorB
- Comment

### 17. Import Cues Back Into a Library
```bash
./rbxread /mnt/usb import-cues ~/backups/cues.csv
```
Matches each row's track by TrackID (falling back to FilePath if the id
doesn't exist in this library, or points at a different file now), then
writes the cues into that track's `.DAT` and, if present, `.EXT`
analysis files.

**Before writing anything**, each file is rebuilt in memory and
re-parsed to confirm it round-trips back to the intended cues; a file is
only touched on disk if that check passes. The previous version of every
file that gets written is kept alongside it as `<file>.bak`.

**Known limitation:** the legacy `.DAT` cue format has no fields for
color or comment text at all, so those only survive on tracks whose
`.EXT` file also gets updated (present for Nexus 2+ / CDJ-3000 analyses).

**Recommended before relying on this on a live gig:** try `export-cues`
then `import-cues` on a spare/non-critical USB stick first, and confirm
the cues still look right for a `track <id>` afterwards. Several header
bytes in the on-disk cue format are documented as observed-but-unexplained
rather than fully specified, so treat this as best-effort.



### 10. Inspect ANLZ Files
```bash
./rbxread /mnt/usb anlz /PIONEER/USBANLZ/P016/0000875E/ANLZ0000.DAT
```
**Shows:**
- Beat grid (BPM changes, beat positions)
- Memory cues and hot cues (A-H)
- Loop points
- Cue comments (UTF-16LE decoded)
- Waveform preview data

### 11. Batch Export Playlists to CSV
```bash
#!/bin/bash
# Export multiple playlists to separate CSV files

for playlist in "2025" "2025mix" "blast_2018"; do
    ./rbxread /mnt/usb playlist "$playlist" > "${playlist}.txt"
done
```

### 12. Filter Tracks by BPM Range
```bash
# Export CSV, then filter with awk
./rbxread /mnt/usb tracks --csv | awk -F',' '$9 >= 123 && $9 <= 127' > tech_house.csv
```

### 13. Find Tracks Missing Metadata
```bash
# Tracks without genre
./rbxread /mnt/usb tracks --csv | awk -F',' '$5 == ""' > no_genre.csv

# Tracks without label
./rbxread /mnt/usb tracks --csv | awk -F',' '$6 == ""' > no_label.csv

# Tracks without key
./rbxread /mnt/usb tracks --csv | awk -F',' '$7 == ""' > no_key.csv
```

### 14. Group Tracks by Genre
```bash
./rbxread /mnt/usb tracks --csv | \
  awk -F',' 'NR>1 {print $5}' | \
  sort | uniq -c | sort -rn
```

### 15. Find All 5-Star Tracks
```bash
./rbxread /mnt/usb tracks --csv | awk -F',' '$11 == 5'
```

## UTF-8/UTF-16LE Special Character Support

rbxread now correctly handles all international characters:

```bash
# Norwegian/Danish
./rbxread /mnt/usb search "Marten Hørger"

# German
./rbxread /mnt/usb search "Müller"

# French  
./rbxread /mnt/usb search "Café"

# Spanish
./rbxread /mnt/usb search "Niño"

# Japanese (if in your library)
./rbxread /mnt/usb search "東京"
```

All text is properly decoded from UTF-16LE and output as UTF-8.

## CSV Import Examples

### Import into Python/pandas
```python
import pandas as pd

df = pd.read_csv('library.csv')

# Filter by BPM range
tech_house = df[(df['BPM'] >= 123) & (df['BPM'] <= 127)]

# Group by genre
genre_counts = df['Genre'].value_counts()

# Find high-energy tracks (fast BPM + high rating)
bangers = df[(df['BPM'] > 128) & (df['Rating'] >= 4)]
```

### Import into SQLite
```bash
sqlite3 rekordbox.db << EOF
.mode csv
.import library.csv tracks
.headers on
SELECT Genre, COUNT(*) as count 
FROM tracks 
GROUP BY Genre 
ORDER BY count DESC;
EOF
```

### Import into Excel/LibreOffice
1. Open Excel/Calc
2. File → Open → Select `library.csv`
3. Choose UTF-8 encoding
4. Set delimiter to comma
5. Enable filters on header row

## Performance Tips

### Fast Track Count
```bash
./rbxread /mnt/usb | grep "tracks"
```

### Extract Specific Playlist Without Full DB Load
```bash
# Use the playlist command directly (loads full DB but focused output)
./rbxread /mnt/usb playlist "2025" > set_planning.txt
```

### Pipe to less for Large Libraries
```bash
./rbxread /mnt/usb tracks | less
```

## Integration with Other Tools

### Generate M3U Playlist from rbxread
```bash
# Extract file paths from a playlist
./rbxread /mnt/usb playlist "2025" | \
  grep "File path" | \
  awk '{print $NF}' > 2025.m3u
```

### Compare Two USB Exports
```bash
./rbxread /mnt/usb1 tracks --csv > usb1.csv
./rbxread /mnt/usb2 tracks --csv > usb2.csv
diff usb1.csv usb2.csv
```

### Generate Setlist Document
```bash
./rbxread /mnt/usb playlist "Friday Night Set" | \
  awk '/^  [0-9]+/ {print NR-1". "$0}' > setlist.txt
```

## Troubleshooting

### Verify UTF-16LE Decoding
```bash
# If you see garbage like 匀甀爀爀攀渀搀攀爀, check locale
locale
export LANG=en_US.UTF-8

# Test with known special character
./rbxread /mnt/usb search "ø"
```

### Check for Missing iconv
```bash
ldd ./rbxread | grep iconv
# Should show libc.so or similar (iconv is part of glibc)
```

### Verify PDB File
```bash
file /mnt/usb/PIONEER/rekordbox/export.pdb
# Should show: data

# Check magic bytes
xxd /mnt/usb/PIONEER/rekordbox/export.pdb | head -1
# First 4 bytes should be: 0000 0000
```

## Shell Completion (Optional)

Add to `~/.bashrc`:
```bash
_rbxread_complete() {
    local cur="${COMP_WORDS[COMP_CWORD]}"
    local prev="${COMP_WORDS[COMP_CWORD-1]}"
    
    if [[ ${COMP_CWORD} -eq 2 ]]; then
        COMPREPLY=($(compgen -W "tracks playlists playlist track history search anlz" -- "$cur"))
    fi
}
complete -F _rbxread_complete rbxread
```
