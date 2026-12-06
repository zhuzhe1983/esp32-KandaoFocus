#pragma once
/* Pure, allocation-free RTP payload helpers. RFC 2435 sections 3-4:
 * https://www.rfc-editor.org/rfc/rfc2435.html
 * RFC 6184 sections 5.6, 5.8 (non-interleaved packetization mode 1):
 * https://www.rfc-editor.org/rfc/rfc6184.html */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define RTP_PACKET_MAX 1200

typedef enum { RTP_OK=0, RTP_INVALID=-1, RTP_UNSUPPORTED=-2, RTP_SEND_FAILED=-3 } rtp_result_t;
typedef bool (*rtp_emit_fn)(void *context, const uint8_t *packet, size_t length);
typedef struct { uint16_t sequence; uint32_t ssrc; } rtp_sender_t;
typedef struct {
    const uint8_t *scan;
    size_t scan_length;
    unsigned width, height;
    uint8_t type; /* 0=4:2:2, 1=4:2:0; add 64 when DRI is nonzero */
    uint16_t restart_interval;
    uint8_t quantization[128]; /* two 8-bit tables, in JPEG zigzag order */
} rtp_jpeg_t;
/* Baseline, single scan, standard Huffman only. Missing DHT means the standard
 * UVC/MJPEG tables. Explicit tables are checked byte-for-byte. Q=255 sends the
 * actual DQT on every frame, with no guessed quality factor or cache dependency.
 * Width and height must be multiples of 8, in 8..2040 (RFC 2435 wire limit). */
rtp_result_t rtp_jpeg_parse(const uint8_t *jpeg, size_t length, rtp_jpeg_t *out);
rtp_result_t rtp_send_jpeg(rtp_sender_t *sender, const rtp_jpeg_t *jpeg,
                         uint32_t timestamp, rtp_emit_fn emit, void *context);
/* A frame must be one complete Annex-B access unit, not AVCC length prefixes.
 * Parameter pointers refer to input. NULL output pointers are accepted. */
rtp_result_t rtp_h264_inspect(const uint8_t *data, size_t length,
                            const uint8_t **sps, size_t *sps_length,
                            const uint8_t **pps, size_t *pps_length, bool *idr);
rtp_result_t rtp_send_h264(rtp_sender_t *sender, const uint8_t *data, size_t length,
                         uint32_t timestamp, rtp_emit_fn emit, void *context);
