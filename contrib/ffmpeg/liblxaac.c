/*
 * AAC encoder using LX-AAC
 *
 * This file may be used under the terms of the MIT license (SPDX-License-Identifier: MIT).
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 */

/**
 * @file
 * Interface to liblxaac for AAC-LC encoding
 */

#include <string.h>

#include <lxaac.h>

#include "libavutil/channel_layout.h"
#include "libavutil/common.h"
#include "libavutil/mem.h"
#include "libavutil/opt.h"
#include "avcodec.h"
#include "audio_frame_queue.h"
#include "codec_internal.h"
#include "encode.h"

typedef struct LXAACContext {
    const AVClass *class;
    lxaac_encoder *enc;
    int slow;
    int eof;
    AudioFrameQueue afq;
} LXAACContext;

static av_cold int lxaac_error(AVCodecContext *avctx, int err)
{
    av_log(avctx, AV_LOG_ERROR, "%s\n", lxaac_strerror(err));
    return err == LXAAC_ERR_MEMORY ? AVERROR(ENOMEM) : AVERROR(EINVAL);
}

static av_cold int lxaac_encode_close(AVCodecContext *avctx)
{
    LXAACContext *s = avctx->priv_data;

    lxaac_close(s->enc);
    s->enc = NULL;
    ff_af_queue_close(&s->afq);
    return 0;
}

static av_cold int lxaac_open_encoder(AVCodecContext *avctx, lxaac_info *info)
{
    LXAACContext *s = avctx->priv_data;
    lxaac_config cfg;
    int err = 0;

    lxaac_config_init(&cfg, avctx->sample_rate, avctx->ch_layout.nb_channels);
    switch (avctx->sample_fmt) {
    case AV_SAMPLE_FMT_S16: cfg.format = LXAAC_S16; break;
    case AV_SAMPLE_FMT_S32: cfg.format = LXAAC_S32; break;
    default:                cfg.format = LXAAC_F32; break;
    }
    if (avctx->flags & AV_CODEC_FLAG_QSCALE)
        cfg.quality = av_clipf(avctx->global_quality / (float)FF_QP2LAMBDA, 1, 5);
    else if (avctx->bit_rate > 0)
        cfg.bitrate = FFMIN(avctx->bit_rate, INT_MAX);
    cfg.slow    = s->slow;
    cfg.lowpass = avctx->cutoff;

    s->enc = lxaac_open(&cfg, &err);
    if (!s->enc)
        return lxaac_error(avctx, err);
    s->eof = 0;
    lxaac_get_info(s->enc, info);
    return 0;
}

static av_cold int lxaac_encode_init(AVCodecContext *avctx)
{
    LXAACContext *s = avctx->priv_data;
    lxaac_info info;
    int ret = lxaac_open_encoder(avctx, &info);

    if (ret < 0)
        return ret;

    avctx->frame_size      = LXAAC_FRAME_SIZE;
    avctx->initial_padding = LXAAC_DELAY;
    avctx->profile         = AV_PROFILE_AAC_LOW;
    avctx->bit_rate        = info.bitrate;
    ff_af_queue_init(avctx, &s->afq);

    /* always raw AAC plus AudioSpecificConfig, like the native encoder; the muxers add ADTS headers where needed */
    avctx->extradata = av_mallocz(info.asc_size + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!avctx->extradata)
        return AVERROR(ENOMEM);
    memcpy(avctx->extradata, info.asc, info.asc_size);
    avctx->extradata_size = info.asc_size;
    return 0;
}

static int lxaac_encode_frame(AVCodecContext *avctx, AVPacket *avpkt,
                              const AVFrame *frame, int *got_packet_ptr)
{
    LXAACContext *s = avctx->priv_data;
    lxaac_packet pkt;
    int ret;

    if (!s->enc)            /* reopening after a flush failed */
        return AVERROR(ENOMEM);
    if (frame) {
        if ((ret = ff_af_queue_add(&s->afq, frame)) < 0)
            return ret;
        if ((ret = lxaac_send(s->enc, frame->data[0], frame->nb_samples)) < 0)
            return lxaac_error(avctx, ret);
    } else if (!s->eof) {
        if ((ret = lxaac_send(s->enc, NULL, 0)) < 0)
            return lxaac_error(avctx, ret);
        s->eof = 1;
    }

    ret = lxaac_receive(s->enc, &pkt);
    if (ret < 0)
        return lxaac_error(avctx, ret);
    if (!ret)
        return 0;

    if ((ret = ff_alloc_packet(avctx, avpkt, pkt.size)) < 0)
        return ret;
    memcpy(avpkt->data, pkt.data, pkt.size);
    if ((ret = ff_af_queue_remove(&s->afq, avctx->frame_size, avpkt)) < 0)
        return ret;
    avpkt->flags   |= AV_PKT_FLAG_KEY;
    *got_packet_ptr = 1;
    return 0;
}

static av_cold void lxaac_encode_flush(AVCodecContext *avctx)
{
    LXAACContext *s = avctx->priv_data;
    lxaac_info info;

    lxaac_close(s->enc);
    s->enc = NULL;
    ff_af_queue_remove(&s->afq, s->afq.frame_count, NULL);
    ff_af_queue_close(&s->afq);
    ff_af_queue_init(avctx, &s->afq);
    lxaac_open_encoder(avctx, &info);
}

#define OFFSET(x) offsetof(LXAACContext, x)
#define AE AV_OPT_FLAG_AUDIO_PARAM | AV_OPT_FLAG_ENCODING_PARAM
static const AVOption options[] = {
    { "slow", "Better quality at the same bitrate, about three times slower", OFFSET(slow), AV_OPT_TYPE_BOOL, { .i64 = 0 }, 0, 1, AE },
    { NULL },
};

static const AVClass lxaac_class = {
    .class_name = "liblxaac",
    .item_name  = av_default_item_name,
    .option     = options,
    .version    = LIBAVUTIL_VERSION_INT,
};

static const FFCodecDefault lxaac_defaults[] = {
    { "b", "0" },
    { NULL },
};

static const AVChannelLayout lxaac_ch_layouts[] = {
    AV_CHANNEL_LAYOUT_MONO,
    AV_CHANNEL_LAYOUT_STEREO,
    AV_CHANNEL_LAYOUT_SURROUND,
    AV_CHANNEL_LAYOUT_4POINT0,
    AV_CHANNEL_LAYOUT_5POINT0_BACK,
    AV_CHANNEL_LAYOUT_5POINT1_BACK,
    { 0 },
};

static const int lxaac_sample_rates[] = {
    96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350, 0,
};

const FFCodec ff_liblxaac_encoder = {
    .p.name         = "liblxaac",
    CODEC_LONG_NAME("LX-AAC (Advanced Audio Coding)"),
    .p.type         = AVMEDIA_TYPE_AUDIO,
    .p.id           = AV_CODEC_ID_AAC,
    .p.capabilities = AV_CODEC_CAP_DR1 | AV_CODEC_CAP_DELAY |
                      AV_CODEC_CAP_SMALL_LAST_FRAME | AV_CODEC_CAP_ENCODER_FLUSH,
    .caps_internal  = FF_CODEC_CAP_INIT_CLEANUP,
    .priv_data_size = sizeof(LXAACContext),
    .init           = lxaac_encode_init,
    FF_CODEC_ENCODE_CB(lxaac_encode_frame),
    .flush          = lxaac_encode_flush,
    .close          = lxaac_encode_close,
    .defaults       = lxaac_defaults,
    CODEC_SAMPLEFMTS(AV_SAMPLE_FMT_FLT, AV_SAMPLE_FMT_S32, AV_SAMPLE_FMT_S16),
    CODEC_SAMPLERATES_ARRAY(lxaac_sample_rates),
    CODEC_CH_LAYOUTS_ARRAY(lxaac_ch_layouts),
    .p.priv_class   = &lxaac_class,
    .p.wrapper_name = "liblxaac",
};
