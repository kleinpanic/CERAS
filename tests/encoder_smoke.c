/* Offline smoke test for the FFmpeg encoder path: no X server or sound card.
 * Encodes synthetic RGB frames and S16 audio with each audio codec, including
 * frames whose size differs from the output size (as window capture produces),
 * then checks that a non-empty file was written. Run via `make check`. */
#include "encoder.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int run(AudioCodec codec, const char *name) {
    const int w = 320, h = 240, fps = 30, rate = 44100, ch = 2;
    EncoderContext *enc = encoder_init(QUALITY_MEDIUM, w, h, fps, rate, ch, codec, DEFAULT_AUDIO_BIT_RATE);
    if (!enc) {
        fprintf(stderr, "%s: encoder_init failed\n", name);
        return 1;
    }
    uint8_t *rgb = malloc((size_t)401 * 299 * 3);
    if (!rgb) {
        encoder_cleanup(enc);
        return 1;
    }
    static int16_t pcm[700 * 2]; /* deliberately not a multiple of the AAC/Opus frame size */
    int rc = 0;
    for (int f = 0; f < 45 && rc == 0; f++) {
        int fw = (f >= 30) ? 401 : w, fh = (f >= 30) ? 299 : h; /* odd sizes after a "resize" */
        for (int i = 0; i < fw * fh * 3; i++)
            rgb[i] = (uint8_t)(i + f);
        if (encoder_encode_video_frame(enc, rgb, fw, fh) < 0) {
            fprintf(stderr, "%s: video frame %d failed\n", name, f);
            rc = 1;
            break;
        }
        for (int i = 0; i < 700 * 2; i++)
            pcm[i] = (int16_t)((i * 37 + f) % 2000 - 1000);
        if (encoder_encode_audio_frame(enc, (uint8_t *)pcm, (int)sizeof(pcm)) < 0) {
            fprintf(stderr, "%s: audio frame %d failed\n", name, f);
            rc = 1;
        }
    }
    free(rgb);
    if (rc == 0 && encoder_finalize(enc) < 0) {
        fprintf(stderr, "%s: finalize failed\n", name);
        rc = 1;
    }
    if (rc == 0) {
        struct stat st;
        if (stat(enc->fullpath, &st) != 0 || st.st_size <= 1000) {
            fprintf(stderr, "%s: output file missing or empty\n", name);
            rc = 1;
        } else {
            printf("%s: %s (%lld bytes)\n", name, enc->fullpath, (long long)st.st_size);
        }
    }
    encoder_cleanup(enc);
    return rc;
}

int main(void) {
    int fails = 0;
    fails += run(AUDIO_CODEC_AAC, "aac");
    fails += run(AUDIO_CODEC_PCM, "pcm");
    fails += run(AUDIO_CODEC_OPUS, "opus");
    return fails ? 1 : 0;
}
