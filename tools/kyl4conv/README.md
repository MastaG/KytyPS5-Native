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
