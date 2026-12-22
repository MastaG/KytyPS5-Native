# kyl4conv

Converts a ZArchive (`.zar`, zstd blocks) into KYL4: the same layout with LZ4 blocks, which Kyty reads with
`KYTY_ZARCHIVE_LZ4` (on by default). Every block is decoded, LZ4-HC encoded, decoded again and compared before
it is written; names, file tree and metadata are copied unchanged; the footer says "KYL4" and carries a SHA-256 over the
output, as ZArchiveWriter writes it.

Build: kyl4conv and kyl4-ztest are CMake targets of Kyty (with `KYTY_ZARCHIVE_LZ4`, the default, on Linux and other
Unix systems) and are built with `kyty_emulator`; kyl4conv is installed next to it. They use the zstd and LZ4 that Kyty
builds from source and ZArchive's own SHA-256, so no system library is needed:

    cmake --build <build dir> --target kyl4conv kyl4-ztest

Use:

    ./kyl4conv GAME.zar GAME.lz4.zar [hc_level=6] [threads=10]
    ./kyl4-ztest GAME.zar GAME.lz4.zar eboot.bin some/large/file.rpf    # reads both and compares

A large open-world title on a BC-250: 243.6 GB zstd -> 272.5 GB KYL4 (580.7 GB raw) in 29 min. Quiet spawn, scripted camera spin,
1080p: zstd 34.2 ms, KYL4 29.4 ms, unpacked folder 29.9 ms a frame; no difference standing still.

# kyl4pack

Writes a KYL4 archive from a tar stream, in one pass and without seeking, so the input and the output can both be
pipes and no intermediate archive or unpacked copy is needed:

    tar -C DUMP -cf - . | ./kyl4pack - GAME.zar [hc_level=6] [threads=all]
    <something that writes tar> | ./kyl4pack - - | <something that stores the bytes>     # messages go to stderr

Every file's payload is appended to one stream, cut into 64 KiB blocks, LZ4-HC encoded, decoded again and compared
before it is written; then come the offset records, the name table, the file tree and the footer ("KYL4", SHA-256
over the whole output), laid out as ZArchiveWriter does. It reads ustar, pax (path, size) and GNU (long names,
base-256 sizes) headers. The tar must end with its zero blocks: a stream that just stops is an error and the output
file is removed, so a reader that died upstream cannot leave a valid-looking archive. Duplicate paths and paths with
`..` are refused. Memory stays near 1 GB whatever the size of the input (bounded queues between the stages).

It is a CMake target next to kyl4conv (`cmake --build <build dir> --target kyl4pack`) and is installed with it.

Sources it has been fed from: a dump folder through `tar`; a debug package through Packwright (itsmemac, GPL-3.0)
with a patch of ours that adds `extract <pkg> --tar` (the package's files as a tar stream on standard output, read in
image order with a parallel read-ahead). Packwright and kyl4pack are separate programs that meet only over the pipe.

Measured on a Ryzen 5 5600 (12 threads), package on a disk array, archive sent over 2.5 Gb/s Ethernet to a BC-250:

| raw | KYL4 | files | time | raw MB/s |
|---|---|---|---|---|
| 580.7 GB | 272.5 GB | 120 | 51 min | 189 |
| 303.1 GB | 180.2 GB | 95,403 | 43 min | 118 |
| 167.1 GB | 101.5 GB | 324 | 27 min | 104 |
| 159.8 GB | 57.7 GB | 166,720 | 12.5 min | 213 |

The last one was checked file by file: SHA-256 of all 166,720 files read back from the archive equals the package's.
Not measured: Windows or macOS builds (the target is Unix only, as kyl4conv is).
