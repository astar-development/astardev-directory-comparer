# Directory Comparer

A small Qt/KIO desktop utility for reviewing and reconciling two local folders on KDE Plasma.

## Requirements

- Qt 6.4 or newer
- KDE Frameworks 6 KIO development files
- CMake 3.21 or newer
- A C++20 compiler

On Fedora, install the Qt 6 and KDE Frameworks development packages, then build with:

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
./build/directory-comparer
```

## Behavior

- Compares files recursively by relative path, including hidden files.
- Runs comparisons in the background and only creates visible preview rows, keeping large folders responsive.
- Shows an indeterminate progress bar while comparing and allows an in-progress comparison to be canceled.
- Does not follow or process symbolic links.
- Moves source-only files into the destination.
- Moves the source copy of identical files to KDE Trash through KIO.
- Replaces a different destination file only when the source modification time is newer. Replacement is permanent.
- Leaves files for manual review when the destination is newer or the timestamps are equal.
- Shows a preview and requires confirmation before any operation.
- Rechecks the preview and file signatures before changing files.

Destination-only files are not changed. Source and destination folders must be separate and cannot contain one another.
