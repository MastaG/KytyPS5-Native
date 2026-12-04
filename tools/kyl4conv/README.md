# kyl4conv

Converts a ZArchive (`.zar`, zstd blocks) into KYL4: the same layout with LZ4 blocks, which Kyty reads with
`KYTY_ZARCHIVE_LZ4` (on by default on Linux). Every block is decoded, LZ4-HC encoded, decoded again and compared before
it is written; names, file tree and metadata are copied unchanged; the footer says "KYL4" and carries a SHA-256 over the
output, as ZArchiveWriter writes it.

Build (with Kyty's build tree for the ZArchive headers):

    Z=_Build/linux-no-qt/_deps/zarchive_source-src
    g++ -O2 -std=c++20 -I$Z/include tools/kyl4conv/kyl4conv.cpp -o kyl4conv -lzstd -llz4 -lcrypto -lpthread
    g++ -O2 -std=c++20 -I$Z/include tools/kyl4conv/ztest.cpp _Build/linux-no-qt/3rdparty/libzarchive.a \
        $(find _Build/linux-no-qt -name libzstd.a | head -1) -llz4 -lpthread -o ztest

Use:

    ./kyl4conv GAME.zar GAME.lz4.zar [hc_level=6] [threads=10]
    ./ztest GAME.zar GAME.lz4.zar eboot.bin some/large/file.rpf    # reads both and compares

GTA VI on a BC-250: 243.6 GB zstd -> 272.5 GB KYL4 (580.7 GB raw) in 29 min. Quiet spawn, scripted camera spin,
1080p: zstd 34.2 ms, KYL4 29.4 ms, unpacked folder 29.9 ms a frame; no difference standing still.
