<p align="center"><img src="assets/icon-256.png" width="96" alt="Parallel File Compressor icon"></p>

# Parallel File Compressor by Alif

A Windows desktop and command-line tool that compresses files and folders with **many threads working on the same file at once**. It also has a lossless image mode for BMP pictures. Built in C++17 on the Win32 API as an Operating Systems course project.

![Main window](docs/screenshots/main-window.png)

## Features

- Compress and decompress files and whole folders (`.alifz`)
- Lossless BMP image mode (`.alifp`) with an in-app preview
- Choose the number of threads for every file separately (1 to 32), or use the shared top setting
- Several files at the same time, each with its own progress, time and thread information
- **Threads** tab: block map coloured by worker thread, plus a table of Windows thread IDs
- **Benchmark** tab: compares thread counts on a chosen file
- **Contents** tab: see what is inside an archive and extract only some files or folders
- Never overwrites existing files, checks every block with a CRC32, removes partial output on errors
- Optional file type linking: `.alifz` and `.alifp` get an icon and open on double-click

![Threads tab](docs/screenshots/threads-view.png)

## How it works

```
                 +-- worker 1: block 1 --+
file --- reader -+-- worker 2: block 2 --+--- writer --- file.alifz
                 +-- worker N: block N --+   (keeps the order)
```

- The input is cut into **1 MB blocks**. The calling thread reads, **N worker threads** compress blocks in parallel, and **one writer thread** writes them back in file order.
- The threads hand blocks over through a **bounded ring buffer** (2 x workers slots) protected by a Windows critical section and condition variable, so memory use stays small.
- Each worker has its own Windows Compression API handle (XPRESS Huffman). A block that does not get smaller is stored as it is.
- Folders are joined into one continuous stream, preceded by a checked file table.
- The output is byte-for-byte identical whatever the thread count (tested with 1, 8 and 12 threads).

### Image mode (`.alifp`)

For uncompressed 24-bit and 32-bit BMP files, the worker threads first replace each byte with its difference from a prediction (Paeth predictor from the left, upper and upper-left neighbours), and store blue and red as differences from green. The result is then compressed with the same parallel pipeline. It is fully lossless.

![Image preview](docs/screenshots/image-preview.png)

### Extracting only some files

The table at the start of the archive gives the file list. To extract chosen files, the program reads only the block headers, jumps over the data it does not need with `SetFilePointerEx`, and decompresses just the blocks that hold the chosen files.

![Contents tab](docs/screenshots/contents-tab.png)

## Operating system concepts used

| Concept | Where |
|---|---|
| Threads | `CreateThread` for coordinators, workers, writer and the benchmark |
| Synchronisation | Critical section, condition variable, SRW lock, atomics |
| File system calls | `CreateFileW`, `ReadFile`, `WriteFile`, `SetFilePointerEx`, `GetFileSizeEx`, `FindFirstFileW` |
| Timing | `QueryPerformanceCounter` |
| Registry | `RegSetKeyValueW`, `RegDeleteTreeW` (file type linking, current user only) |
| Shell | `SHChangeNotify`, common file dialogs |

## Benchmarks

Measured on one PC with 12 logical processors, 3-run averages. The files were most likely cached in memory, so disk speed is not included. The very short times (about 0.02 s) can be affected by noise.

**256 MB generated test file, compression** (`benchmarks/phase2_results.csv`)

| Threads | Seconds | MB/s | Speedup |
|---|---|---|---|
| 1 | 1.325 | 193.2 | 1.00x |
| 2 | 0.657 | 389.5 | 2.02x |
| 4 | 0.343 | 745.6 | 3.86x |
| 8 | 0.220 | 1161.9 | 6.02x |
| 12 | 0.173 | 1476.9 | 7.65x |

**Files assembled from Windows system files** (`benchmarks/real_results.csv`), compress / decompress seconds

| File | Size | Saved | 1 thread | 4 threads | 12 threads |
|---|---|---|---|---|---|
| programs (`.dll` files joined) | 116 MB | 57.8% | 0.643 / 0.389 | 0.176 / 0.109 | 0.089 / 0.068 |
| text (`.inf` files joined) | 38.5 MB | 90.8% | 0.104 / 0.080 | 0.032 / 0.025 | 0.024 / 0.025 |
| already compressed (ZIP) | 43.8 MB | 0.8% | 0.169 / 0.113 | 0.048 / 0.035 | 0.042 / 0.031 |

**Image mode**, one large map-style graphic saved as BMP

| Format | Size in bytes | Saved |
|---|---|---|
| BMP | 136,891,254 | |
| `.alifz` | 63,171,684 | 53.9% |
| `.alifp` | 54,396,234 | 60.3% |

On this image `.alifp` is about 13.9% smaller than `.alifz`. The gain depends on the picture: on some artificial test images the colour step made the file slightly larger.

![Benchmark tab](docs/screenshots/benchmark.png)

*The window benchmark above shows 7.39x because it is a separate run on the same PC; the table uses the command-line script (7.65x). Small differences between runs are normal.*

## Build

### Requirements

- Windows 10 or 11 (64-bit).
- **Visual Studio Build Tools** with the **Desktop development with C++** workload. It includes the C++ compiler (`cl`), the resource compiler (`rc`) and the Windows SDK. Download it from the Visual Studio website; the full Visual Studio is not needed. Tested with Visual Studio 2026 Build Tools (MSVC x64).
- **Git** to clone the repository, or use **Code > Download ZIP** on GitHub.
- No other packages: the program uses only Windows' own libraries, so there is nothing to install with a package manager.
- To run the tests: Windows PowerShell, which is already part of Windows.

### Steps

```powershell
git clone https://github.com/rahiqul-alif/parallel-file-compressor.git
cd parallel-file-compressor
.\build.bat
```

`build.bat` finds the Build Tools by itself, so a normal PowerShell window is enough. Expected output: `BUILD OK` and `GUI BUILD OK`. This creates `build\alifz.exe` (command line) and `build\ParallelFileCompressor.exe` (window).

## Project structure

```text
include/      header files
src/          engine, GUI, image mode, extraction
tests/        5 test scripts (51 checks) and a setup check
benchmarks/   benchmark scripts and CSV results
tools/        icon generator
assets/       app icon
docs/         README screenshots
app.rc        icon and version information
build.bat     builds both programs
```

## Use

```text
alifz c <file or folder> <output.alifz> [-t N]          compress
alifz d <input.alifz> <new file or folder> [-t N]       decompress
alifz l <archive>                                       list what is inside
alifz x <archive> <new folder> [-t N] <path>...         extract chosen files or folders
```

`N` is the number of worker threads (1 to 32). A `.bmp` saved as `.alifp` uses image mode. Output names must not exist yet.

In the window: add files or folders (or drag them in), set the threads, press **Compress** or **Decompress**. Right-click a file for more actions (preview an image, browse an archive, show in folder). **Link file types** gives `.alifz` and `.alifp` their icon and opens them on double-click; **Unlink file types** removes it again.

![File types in Explorer](docs/screenshots/explorer-icons.png)

## Tests

```powershell
foreach ($n in 1,2,3,4,5) { powershell -NoProfile -ExecutionPolicy Bypass -File "tests\test_phase$n.ps1" }
```

51 automated checks: round trips, identical output for different thread counts, corrupted and cut-off files, unsafe paths, folders, images and partial extraction. Each script ends with `Failed tests: 0`.

## Limitations

- Windows only. The compression algorithm comes from the Windows Compression API; the parallel pipeline, file format and image filter are this project's own work.
- Image mode supports only uncompressed 24-bit and 32-bit BMP files.
- File dates and attributes are not restored. Links and junctions are skipped.
- No encryption or passwords.
- Benchmarks come from one computer and were not repeated on other hardware.
- `.alifz` and `.alifp` are this project's own formats, not compatible with ZIP or RAR.