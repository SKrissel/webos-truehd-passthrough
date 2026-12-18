/*
 * test_matpack - native test for matpack.c
 *
 *   test_matpack IN.thd OUT.bin IEC61937(0|1) BYTESWAP(0|1) [TSMODE]
 *
 * IN.thd: raw TrueHD stream (concatenated access units, e.g. from mkvextract).
 * TSMODE: none  - no timestamps at all
 *         first - only the first AU gets ts 0, the rest is extrapolated (default)
 *         every - every 8th AU carries an exact timestamp derived from input_timing
 * Prints statistics and the PTS/duration of the first frames to stdout.
 */
#include "../src/matpack.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    FILE *fi, *fo;
    uint8_t *data;
    long size;
    size_t pos = 0, outsize;
    int iec, swap, tsmode = 1, n_frames_print = 6;
    MatPacker *p;
    uint8_t *obuf;
    uint64_t n_au = 0, n_out = 0, bad = 0;
    int64_t prev_pts = MATPACK_TS_NONE, max_dev = 0;
    uint64_t samples = 0;
    unsigned prev_it = 0;
    int have_it = 0;

    if (argc < 5) {
        fprintf(stderr, "usage: %s IN.thd OUT.bin IEC61937 BYTESWAP [none|first|every]\n", argv[0]);
        return 2;
    }
    iec = atoi(argv[3]);
    swap = atoi(argv[4]);
    if (argc > 5)
        tsmode = !strcmp(argv[5], "none") ? 0 : !strcmp(argv[5], "every") ? 2 : 1;

    fi = fopen(argv[1], "rb");
    if (!fi) { perror(argv[1]); return 1; }
    fseek(fi, 0, SEEK_END); size = ftell(fi); fseek(fi, 0, SEEK_SET);
    data = malloc(size);
    if (fread(data, 1, size, fi) != (size_t)size) { perror("read"); return 1; }
    fclose(fi);

    fo = fopen(argv[2], "wb");
    if (!fo) { perror(argv[2]); return 1; }
    p = calloc(1, sizeof(*p));
    matpack_reset(p);
    outsize = matpack_output_size(iec);
    obuf = malloc(outsize);

    while (pos + 4 <= (size_t)size) {
        size_t len = matpack_au_length(data + pos, size - pos);
        MatFrame fr;
        int64_t ts = MATPACK_TS_NONE;
        unsigned it;
        int r;

        if (!len || pos + len > (size_t)size) {
            fprintf(stderr, "invalid AU length at offset %zu\n", pos);
            bad++;
            break;
        }
        it = (data[pos + 2] << 8) | data[pos + 3];
        if (have_it)
            samples += (uint16_t)(it - prev_it);
        prev_it = it;
        have_it = 1;
        if (tsmode == 1 && n_au == 0)
            ts = 0;
        else if (tsmode == 2 && (n_au % 8) == 0)
            ts = (int64_t)(samples * 1000000000ULL / 48000);   /* sample stream is 48 kHz */

        r = matpack_push_au(p, data + pos, len, ts, &fr);
        n_au++;
        if (r == 1) {
            matpack_format(fr.frame, obuf, iec, swap);
            fwrite(obuf, 1, outsize, fo);
            if (n_out < (uint64_t)n_frames_print)
                printf("frame %llu: pts=%lld ns dur=%lld ns\n", (unsigned long long)n_out,
                       (long long)fr.pts, (long long)fr.duration);
            if (prev_pts != MATPACK_TS_NONE && fr.pts != MATPACK_TS_NONE) {
                int64_t dev = (fr.pts - prev_pts) - fr.duration;
                if (dev < 0) dev = -dev;
                if (dev > max_dev) max_dev = dev;
            }
            prev_pts = fr.pts;
            n_out++;
        }
        pos += len;
    }
    fclose(fo);
    printf("AUs read=%llu packed=%llu dropped(no sync)=%llu invalid=%llu timing_anomalies=%llu frames=%llu\n",
           (unsigned long long)n_au, (unsigned long long)p->au_in,
           (unsigned long long)p->au_dropped_no_sync, (unsigned long long)p->au_invalid,
           (unsigned long long)p->timing_anomalies, (unsigned long long)n_out);
    printf("rate=%d samples_per_frame=%d frame_duration=%lld ns, max |pts step - duration| = %lld ns\n",
           p->rate, p->samples_per_frame, (long long)matpack_frame_duration(p), (long long)max_dev);
    printf("stream length by input_timing: %.3f s, by frames: %.3f s\n",
           samples / 48000.0, n_out * matpack_frame_duration(p) / 1e9);
    free(obuf); free(p); free(data);
    return bad ? 1 : 0;
}
