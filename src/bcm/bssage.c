/* os9lives -- BSS scan result aging; see bssage.h */

#include <stddef.h>
#include <string.h>

#include "bssage.h"

void BssAgeInit(BssAgeCtx *ctx) {
	if (ctx == NULL) return;
	memset(ctx, 0, sizeof(*ctx));
}

void BssAgeTouch(BssAgeCtx *ctx, uint8_t index, uint32_t now) {
	if (ctx == NULL || index >= kBssAgeMaxEntries) return;
	ctx->timestamps[index] = now;
}

uint8_t BssAgeExpire(BssAgeCtx *ctx, BcmBssList *list,
                     uint32_t now, uint32_t maxAge) {
	uint8_t removed = 0;
	int i;

	if (ctx == NULL || list == NULL) return 0;

	/* Iterate backwards so removal doesn't skip entries. */
	for (i = (int)list->count - 1; i >= 0; i--) {
		uint32_t age = now - ctx->timestamps[i];
		if (age > maxAge) {
			uint8_t last = (uint8_t)(list->count - 1);

			if ((uint8_t)i < last) {
				/* Shift everything above this slot down by one. */
				memmove(&list->entries[i], &list->entries[i + 1],
				        (size_t)(last - (uint8_t)i) * sizeof(list->entries[0]));
				memmove(&ctx->timestamps[i], &ctx->timestamps[i + 1],
				        (size_t)(last - (uint8_t)i) * sizeof(ctx->timestamps[0]));
			}
			list->count--;
			removed++;
		}
	}
	return removed;
}
