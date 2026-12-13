// ztest: reads files through the patched ZArchiveReader from two archives and compares them (FNV-1a 64)
#include "zarchive/zarchivereader.h"
#include <cstdio>
#include <vector>
#include <string>
static uint64_t sum(ZArchiveReader* r, const char* p, uint64_t& size) {
	auto h = r->LookUp(p, true, false); if (h == ZARCHIVE_INVALID_NODE) { size = ~0ull; return 0; }
	size = r->GetFileSize(h); std::vector<uint8_t> b(1 << 20); uint64_t x = 1469598103934665603ull, off = 0;
	while (off < size) { uint64_t n = r->ReadFromFile(h, off, b.size(), b.data()); if (!n) break; for (uint64_t i = 0; i < n; i++) x = (x ^ b[i]) * 1099511628211ull; off += n; }
	return off == size ? x : 0; }
int main(int argc, char** argv) {
	ZArchiveReader* a = ZArchiveReader::OpenFromFile(argv[1]); ZArchiveReader* b = ZArchiveReader::OpenFromFile(argv[2]);
	if (!a || !b) { printf("open failed: %s %s\n", a ? "" : argv[1], b ? "" : argv[2]); return 1; }
	int bad = 0; for (int i = 3; i < argc; i++) { uint64_t sa, sb; uint64_t ha = sum(a, argv[i], sa), hb = sum(b, argv[i], sb);
		printf("%-60s %12llu %016llx %016llx %s\n", argv[i], (unsigned long long)sa, (unsigned long long)ha, (unsigned long long)hb, ha == hb && sa == sb && ha ? "OK" : "MISMATCH"); bad += !(ha == hb && sa == sb && ha); }
	return bad; }
