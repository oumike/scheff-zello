#include "opus_codec.h"

#include <string.h>
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mbedtls/base64.h"
#include "opus.h"
#include "audio.h"
#include "mem_caps.h"

static const char *TAG = "opus";

// Voice at 16 kHz: 24 kbit/s is transparent enough for speech and small enough
// that a 60 ms packet still fits comfortably in one WebSocket frame.
#define ENCODE_BITRATE  24000
#define ENCODE_COMPLEXITY 5

// A decoded packet can be longer than ours if the sender used a bigger frame;
// 120 ms at AUDIO_RATE is the most Opus will ever hand back.
#define DECODE_MAX_SAMPLES (AUDIO_RATE / 1000 * 120)

static OpusEncoder *s_enc;
static OpusDecoder *s_dec;
static SemaphoreHandle_t s_decoder_lock;
static char s_header[12];

#if ZELLO_LOW_MEMORY
// Without PSRAM the encoder and decoder share one block of internal RAM (the
// encoder's ~24 KB holds the decoder's ~18 KB): Zello is half duplex, so
// whichever is needed is set up afresh in it when the direction changes.
// s_decoder_lock guards the block for both.
enum { STATE_NONE, STATE_ENCODER, STATE_DECODER };
static int s_state_use = STATE_NONE;
#endif

static void encoder_configure(OpusEncoder *enc)
{
    opus_encoder_ctl(enc, OPUS_SET_BITRATE(ENCODE_BITRATE));
    opus_encoder_ctl(enc, OPUS_SET_COMPLEXITY(ENCODE_COMPLEXITY));
    opus_encoder_ctl(enc, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
    // Constant bitrate: Zello's apps interoperate with it, and it keeps the
    // packet rate steady, which matters more than a few saved bits here.
    opus_encoder_ctl(enc, OPUS_SET_VBR(0));
    // Half duplex over Wi-Fi: in-band FEC and a 5% loss hint cost a little
    // bitrate and recover single dropped packets.
    opus_encoder_ctl(enc, OPUS_SET_INBAND_FEC(1));
    opus_encoder_ctl(enc, OPUS_SET_PACKET_LOSS_PERC(5));
}

#if ZELLO_LOW_MEMORY
// Call with s_decoder_lock held.
static bool state_use(int use)
{
    if (s_state_use == use) return true;
    int err = use == STATE_ENCODER ? opus_encoder_init(s_enc, AUDIO_RATE, 1, OPUS_APPLICATION_VOIP)
                                   : opus_decoder_init(s_dec, AUDIO_RATE, 1);
    if (err != OPUS_OK) {
        s_state_use = STATE_NONE;
        return false;
    }
    if (use == STATE_ENCODER) encoder_configure(s_enc);
    s_state_use = use;
    return true;
}
#endif

esp_err_t opus_codec_init(void)
{
    s_decoder_lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_decoder_lock, ESP_ERR_NO_MEM, TAG, "decoder lock");
#if ZELLO_LOW_MEMORY
    int enc_size = opus_encoder_get_size(1);
    int dec_size = opus_decoder_get_size(1);
    size_t size = enc_size > dec_size ? enc_size : dec_size;
    void *state = heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(state, ESP_ERR_NO_MEM, TAG, "codec state (%u bytes)", (unsigned)size);
    s_enc = state;
    s_dec = state;
    // Check both set up before anything depends on them.
    ESP_RETURN_ON_FALSE(state_use(STATE_DECODER) && state_use(STATE_ENCODER), ESP_FAIL, TAG, "codec setup");
    ESP_LOGI(TAG, "encoder and decoder share %u bytes (%d + %d apart)", (unsigned)size, enc_size, dec_size);
#else
    int err;
    s_enc = opus_encoder_create(AUDIO_RATE, 1, OPUS_APPLICATION_VOIP, &err);
    ESP_RETURN_ON_FALSE(s_enc && err == OPUS_OK, ESP_FAIL, TAG, "encoder: %s", opus_strerror(err));
    encoder_configure(s_enc);

    s_dec = opus_decoder_create(AUDIO_RATE, 1, &err);
    ESP_RETURN_ON_FALSE(s_dec && err == OPUS_OK, ESP_FAIL, TAG, "decoder: %s", opus_strerror(err));
#endif

    const uint8_t header[4] = {AUDIO_RATE & 0xff, (AUDIO_RATE >> 8) & 0xff, 1, AUDIO_FRAME_MS};
    size_t written = 0;
    ESP_RETURN_ON_FALSE(mbedtls_base64_encode((unsigned char *)s_header, sizeof(s_header), &written, header,
                                              sizeof(header)) == 0,
                        ESP_FAIL, TAG, "codec header");
    s_header[written] = 0;
    ESP_LOGI(TAG, "%d Hz mono, %d ms packets, %d bit/s (header %s)", AUDIO_RATE, AUDIO_FRAME_MS, ENCODE_BITRATE,
             s_header);
    return ESP_OK;
}

int opus_codec_encode(const int16_t *pcm, uint8_t *out, size_t out_size)
{
    if (!s_enc) return -1;
#if ZELLO_LOW_MEMORY
    xSemaphoreTake(s_decoder_lock, portMAX_DELAY);
    int len = state_use(STATE_ENCODER) ? opus_encode(s_enc, pcm, AUDIO_FRAME, out, out_size) : -1;
    xSemaphoreGive(s_decoder_lock);
    return len;
#else
    return opus_encode(s_enc, pcm, AUDIO_FRAME, out, out_size);
#endif
}

int opus_codec_decode(const uint8_t *packet, size_t len, int16_t *pcm, size_t max_samples)
{
    if (!s_dec) return -1;
    if (max_samples > DECODE_MAX_SAMPLES) max_samples = DECODE_MAX_SAMPLES;
    xSemaphoreTake(s_decoder_lock, portMAX_DELAY);
#if ZELLO_LOW_MEMORY
    int samples = state_use(STATE_DECODER) ? opus_decode(s_dec, packet, len, pcm, max_samples, 0) : -1;
#else
    int samples = opus_decode(s_dec, packet, len, pcm, max_samples, 0);
#endif
    xSemaphoreGive(s_decoder_lock);
    return samples;
}

void opus_codec_reset_decoder(void)
{
    if (!s_dec) return;
    xSemaphoreTake(s_decoder_lock, portMAX_DELAY);
#if ZELLO_LOW_MEMORY
    // Holding the encoder: the next decode starts a fresh decoder anyway.
    if (s_state_use == STATE_DECODER) opus_decoder_ctl(s_dec, OPUS_RESET_STATE);
#else
    opus_decoder_ctl(s_dec, OPUS_RESET_STATE);
#endif
    xSemaphoreGive(s_decoder_lock);
}

const char *opus_codec_header_base64(void)
{
    return s_header;
}
