// How LibAtrac9 splits a band's precision: at most 15 bits coarse and 15 fine. Without the second limit a loud band's fine part runs
// past the step table and its samples are read with too many bits, which spoils the rest of the frame and fails the decode job.
#include "bit_allocation.h"
#include "structures.h"

#include <stdio.h>
#include <stdlib.h>

int main(void) {
	Block* block = calloc(1, sizeof(Block));
	if (block == NULL) {
		return 1;
	}
	Channel* channel            = &block->Channels[0];
	channel->Block              = block;
	block->QuantizationUnitCount = MAX_QUANT_UNITS;

	int capped = 0;
	// Every scale factor a stream can hold (5 bits), with and without the extra bit below the gradient's boundary.
	for (int boundary = 0; boundary <= MAX_QUANT_UNITS; boundary += MAX_QUANT_UNITS) {
		block->GradientBoundary = boundary;
		for (int scale = 0; scale <= 31; scale++) {
			for (int i = 0; i < MAX_QUANT_UNITS; i++) {
				channel->ScaleFactors[i] = scale;
			}
			CalculatePrecisions(channel);
			const int bits   = (scale < 1 ? 1 : scale) + (boundary != 0);
			const int coarse = bits > 15 ? 15 : bits;
			const int fine   = bits - coarse > 15 ? 15 : bits - coarse;
			capped += bits - coarse > 15;
			for (int i = 0; i < MAX_QUANT_UNITS; i++) {
				if (channel->Precisions[i] != coarse || channel->PrecisionsFine[i] != fine) {
					fprintf(stderr, "Atrac9PrecisionTests: %d bits: %d coarse and %d fine, expected %d and %d\n", bits, channel->Precisions[i],
					        channel->PrecisionsFine[i], coarse, fine);
					free(block);
					return 1;
				}
			}
		}
	}
	free(block);
	if (capped == 0) {
		fprintf(stderr, "Atrac9PrecisionTests: no case reached the limit\n");
		return 1;
	}
	puts("Atrac9PrecisionTests: passed");
	return 0;
}
