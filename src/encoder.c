/* src/encoder.c */
#include "encoder.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <libavutil/error.h>
#include <libavutil/imgutils.h>
#include <libavutil/channel_layout.h>
#include <libavutil/samplefmt.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>

#define VIDEO_BIT_RATE 400000
// DEFAULT_AUDIO_BIT_RATE is defined in encoder.h

// Helper: Generate a filename based on current time.
static void generate_filename(char* buffer, size_t size) {
    time_t t = time(NULL);
    struct tm *tm_info = localtime(&t);
    strftime(buffer, size, "screenrecording_%Y%m%d_%H%M%S.mp4", tm_info);
}

// Helper: create a directory and its parents (like `mkdir -p`).
static int mkdir_p(const char *path) {
    char tmp[1024];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof(tmp))
        return -1;
    memcpy(tmp, path, len + 1);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
                return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
        return -1;
    return 0;
}

/* Pull every packet the encoder has ready and hand it to the muxer. */
static int write_packets(EncoderContext *ctx, AVCodecContext *enc, AVStream *st) {
    AVPacket *pkt = av_packet_alloc();
    if (!pkt)
        return AVERROR(ENOMEM);
    int ret;
    for (;;) {
        ret = avcodec_receive_packet(enc, pkt);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
            ret = 0;
            break;
        }
        if (ret < 0)
            break;
        av_packet_rescale_ts(pkt, enc->time_base, st->time_base);
        pkt->stream_index = st->index;
        pthread_mutex_lock(&ctx->write_lock);
        ret = av_interleaved_write_frame(ctx->fmt_ctx, pkt);
        pthread_mutex_unlock(&ctx->write_lock);
        if (ret < 0)
            break;
    }
    av_packet_free(&pkt);
    return ret;
}

static int setup_video_stream(EncoderContext* ctx, int width, int height, int fps) {
    const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (!codec) {
        fprintf(stderr, "H.264 codec not found\n");
        return -1;
    }
    ctx->video_stream = avformat_new_stream(ctx->fmt_ctx, NULL);
    if (!ctx->video_stream) {
        fprintf(stderr, "Could not allocate video stream\n");
        return -1;
    }
    ctx->video_enc_ctx = avcodec_alloc_context3(codec);
    if (!ctx->video_enc_ctx) {
        fprintf(stderr, "Could not allocate video codec context\n");
        return -1;
    }
    ctx->video_enc_ctx->codec_id = AV_CODEC_ID_H264;
    ctx->video_enc_ctx->bit_rate = VIDEO_BIT_RATE;
    ctx->video_enc_ctx->width = width;
    ctx->video_enc_ctx->height = height;
    ctx->video_enc_ctx->time_base = (AVRational){1, fps};
    ctx->video_enc_ctx->framerate = (AVRational){fps, 1};
    ctx->video_enc_ctx->gop_size = 12;
    ctx->video_enc_ctx->max_b_frames = 2;
    ctx->video_enc_ctx->pix_fmt = AV_PIX_FMT_YUV420P;
    if (ctx->fmt_ctx->oformat->flags & AVFMT_GLOBALHEADER)
        ctx->video_enc_ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    int ret = avcodec_open2(ctx->video_enc_ctx, codec, NULL);
    if (ret < 0) {
        char errbuf[128];
        av_strerror(ret, errbuf, sizeof(errbuf));
        fprintf(stderr, "Could not open video codec: %s\n", errbuf);
        return ret;
    }
    ret = avcodec_parameters_from_context(ctx->video_stream->codecpar, ctx->video_enc_ctx);
    if (ret < 0) {
        fprintf(stderr, "Could not copy video codec parameters\n");
        return ret;
    }
    ctx->video_stream->time_base = ctx->video_enc_ctx->time_base;
    ctx->sws_ctx = sws_getContext(width, height, AV_PIX_FMT_RGB24,
                                  width, height, AV_PIX_FMT_YUV420P,
                                  SWS_BICUBIC, NULL, NULL, NULL);
    if (!ctx->sws_ctx) {
        fprintf(stderr, "Could not initialize the scaling context\n");
        return -1;
    }
    return 0;
}

/* First sample format the encoder supports (FFmpeg 7.1 replaced AVCodec.sample_fmts). */
static enum AVSampleFormat pick_sample_fmt(const AVCodec *codec) {
    const enum AVSampleFormat *fmts = NULL;
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(61, 13, 100)
    if (avcodec_get_supported_config(NULL, codec, AV_CODEC_CONFIG_SAMPLE_FORMAT, 0,
                                     (const void **)&fmts, NULL) < 0)
        fmts = NULL;
#else
    fmts = codec->sample_fmts;
#endif
    return (fmts && fmts[0] != AV_SAMPLE_FMT_NONE) ? fmts[0] : AV_SAMPLE_FMT_FLTP;
}

static int setup_audio_stream(EncoderContext* ctx, int sample_rate, int channels, AudioCodec audio_codec, int audio_bitrate) {
    const AVCodec *codec = NULL;
    switch(audio_codec) {
        case AUDIO_CODEC_AAC:
            codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
            break;
        case AUDIO_CODEC_PCM:
            codec = avcodec_find_encoder(AV_CODEC_ID_PCM_S16LE);
            break;
        case AUDIO_CODEC_OPUS:
            codec = avcodec_find_encoder(AV_CODEC_ID_OPUS);
            break;
        default:
            codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
            break;
    }
    if (!codec) {
        fprintf(stderr, "Audio codec not found for selected option\n");
        return -1;
    }
    ctx->audio_stream = avformat_new_stream(ctx->fmt_ctx, NULL);
    if (!ctx->audio_stream) {
        fprintf(stderr, "Could not allocate audio stream\n");
        return -1;
    }
    ctx->audio_enc_ctx = avcodec_alloc_context3(codec);
    if (!ctx->audio_enc_ctx) {
        fprintf(stderr, "Could not allocate audio codec context\n");
        return -1;
    }
    if(audio_codec == AUDIO_CODEC_PCM) {
        /* For PCM, bitrate is not used. */
        ctx->audio_enc_ctx->bit_rate = 0;
    } else {
        ctx->audio_enc_ctx->bit_rate = audio_bitrate;
    }
    /* The capture rate stays as given; only the encoder's rate may change. */
    int in_sample_rate = sample_rate;
    int out_sample_rate = sample_rate;
    if(audio_codec == AUDIO_CODEC_OPUS && out_sample_rate != 48000) {
        fprintf(stderr, "Opus codec requires a sample rate of 48000 Hz, resampling to 48000\n");
        out_sample_rate = 48000;
    }
    ctx->in_channels = channels;
    ctx->audio_enc_ctx->sample_fmt = pick_sample_fmt(codec);
    ctx->audio_enc_ctx->sample_rate = out_sample_rate;
    av_channel_layout_default(&ctx->audio_enc_ctx->ch_layout, channels);
    ctx->audio_enc_ctx->time_base = (AVRational){1, out_sample_rate};
    if (ctx->fmt_ctx->oformat->flags & AVFMT_GLOBALHEADER)
        ctx->audio_enc_ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    int ret = avcodec_open2(ctx->audio_enc_ctx, codec, NULL);
    if (ret < 0) {
        fprintf(stderr, "Could not open audio codec\n");
        return ret;
    }
    ret = avcodec_parameters_from_context(ctx->audio_stream->codecpar, ctx->audio_enc_ctx);
    if (ret < 0) {
        fprintf(stderr, "Could not copy audio codec parameters\n");
        return ret;
    }
    ctx->audio_stream->time_base = ctx->audio_enc_ctx->time_base;

    /* Initialize resampling context: S16 interleaved capture -> encoder format */
    AVChannelLayout in_layout;
    av_channel_layout_default(&in_layout, channels);
    ret = swr_alloc_set_opts2(&ctx->swr_ctx,
                              &ctx->audio_enc_ctx->ch_layout, ctx->audio_enc_ctx->sample_fmt, out_sample_rate,
                              &in_layout, AV_SAMPLE_FMT_S16, in_sample_rate,
                              0, NULL);
    av_channel_layout_uninit(&in_layout);
    if (ret < 0 || !ctx->swr_ctx) {
        fprintf(stderr, "Could not allocate resampling context\n");
        return ret < 0 ? ret : -1;
    }
    ret = swr_init(ctx->swr_ctx);
    if (ret < 0) {
        fprintf(stderr, "Failed to initialize the resampling context\n");
        return ret;
    }
    ctx->audio_fifo = av_audio_fifo_alloc(ctx->audio_enc_ctx->sample_fmt,
                                          ctx->audio_enc_ctx->ch_layout.nb_channels, 1);
    if (!ctx->audio_fifo) {
        fprintf(stderr, "Could not allocate audio FIFO\n");
        return -1;
    }
    return 0;
}

EncoderContext* encoder_init(Quality quality, int width, int height, int fps, int sample_rate, int channels, AudioCodec audio_codec, int audio_bitrate) {
    EncoderContext* ctx = calloc(1, sizeof(EncoderContext));
    if (!ctx) return NULL;
    if (pthread_mutex_init(&ctx->write_lock, NULL) != 0) {
        free(ctx);
        return NULL;
    }
    ctx->write_lock_ready = 1;
    ctx->quality = quality;
    ctx->frame_index = 0;
    ctx->audio_pts = 0;  // initialize audio pts

    char filepath[1024];
    const char *home = getenv("HOME");
    if (!home) home = ".";
    snprintf(filepath, sizeof(filepath), "%s/Videos/Screenrecords/", home);
    if (mkdir_p(filepath) != 0) {
        fprintf(stderr, "Could not create output directory '%s'\n", filepath);
        encoder_cleanup(ctx);
        return NULL;
    }
    generate_filename(ctx->filename, sizeof(ctx->filename));
    /* If PCM is selected, change extension from .mp4 to .mov */
    if (audio_codec == AUDIO_CODEC_PCM) {
        char *dot = strrchr(ctx->filename, '.');
        if (dot)
            strcpy(dot, ".mov");
    }
    snprintf(ctx->fullpath, sizeof(ctx->fullpath), "%s%s", filepath, ctx->filename);

    /* For PCM, force MOV container; otherwise use default */
    int ret;
    if (audio_codec == AUDIO_CODEC_PCM)
        ret = avformat_alloc_output_context2(&ctx->fmt_ctx, NULL, "mov", ctx->fullpath);
    else
        ret = avformat_alloc_output_context2(&ctx->fmt_ctx, NULL, NULL, ctx->fullpath);
    if (ret < 0 || !ctx->fmt_ctx) {
        fprintf(stderr, "Could not create output context\n");
        encoder_cleanup(ctx);
        return NULL;
    }

    if (setup_video_stream(ctx, width, height, fps) < 0 ||
        setup_audio_stream(ctx, sample_rate, channels, audio_codec, audio_bitrate) < 0) {
        encoder_cleanup(ctx);
        return NULL;
    }
    if (!(ctx->fmt_ctx->oformat->flags & AVFMT_NOFILE)) {
        ret = avio_open(&ctx->fmt_ctx->pb, ctx->fullpath, AVIO_FLAG_WRITE);
        if (ret < 0) {
            fprintf(stderr, "Could not open output file '%s'\n", ctx->fullpath);
            encoder_cleanup(ctx);
            return NULL;
        }
    }
    ret = avformat_write_header(ctx->fmt_ctx, NULL);
    if (ret < 0) {
        fprintf(stderr, "Error occurred when opening output file\n");
        encoder_cleanup(ctx);
        return NULL;
    }
    printf("Encoder initialized, output file: %s\n", ctx->fullpath);
    return ctx;
}

int encoder_encode_video_frame(EncoderContext* ctx, uint8_t* data, int src_width, int src_height) {
    if (!ctx || !data || src_width <= 0 || src_height <= 0) return -1;
    int ret;
    /* The captured size can change (window capture follows the window), so
       scale whatever arrives to the size the encoder was opened with. */
    ctx->sws_ctx = sws_getCachedContext(ctx->sws_ctx, src_width, src_height, AV_PIX_FMT_RGB24,
                                        ctx->video_enc_ctx->width, ctx->video_enc_ctx->height,
                                        AV_PIX_FMT_YUV420P, SWS_BICUBIC, NULL, NULL, NULL);
    if (!ctx->sws_ctx) {
        fprintf(stderr, "Could not initialize the scaling context\n");
        return -1;
    }
    AVFrame *frame = av_frame_alloc();
    if (!frame) return -1;
    frame->format = AV_PIX_FMT_YUV420P;
    frame->width  = ctx->video_enc_ctx->width;
    frame->height = ctx->video_enc_ctx->height;
    ret = av_frame_get_buffer(frame, 0);
    if (ret < 0) {
        fprintf(stderr, "Could not allocate frame data\n");
        av_frame_free(&frame);
        return ret;
    }
    uint8_t *src_data[4];
    int src_linesize[4];
    ret = av_image_fill_arrays(src_data, src_linesize, data,
                               AV_PIX_FMT_RGB24, src_width, src_height, 1);
    if (ret < 0) {
        fprintf(stderr, "Could not fill RGB frame\n");
        av_frame_free(&frame);
        return ret;
    }
    sws_scale(ctx->sws_ctx, (const uint8_t* const*)src_data, src_linesize, 0,
              src_height, frame->data, frame->linesize);
    frame->pts = ctx->frame_index++;
    ret = avcodec_send_frame(ctx->video_enc_ctx, frame);
    av_frame_free(&frame);
    if (ret < 0) {
        fprintf(stderr, "Error sending video frame\n");
        return ret;
    }
    return write_packets(ctx, ctx->video_enc_ctx, ctx->video_stream);
}

/* Send nb_samples from the FIFO to the audio encoder. */
static int send_audio_samples(EncoderContext *ctx, int nb_samples) {
    AVCodecContext *enc = ctx->audio_enc_ctx;
    AVFrame *frame = av_frame_alloc();
    if (!frame) return AVERROR(ENOMEM);
    frame->nb_samples = nb_samples;
    frame->format = enc->sample_fmt;
    frame->sample_rate = enc->sample_rate;
    int ret = av_channel_layout_copy(&frame->ch_layout, &enc->ch_layout);
    if (ret >= 0)
        ret = av_frame_get_buffer(frame, 0);
    if (ret >= 0 && av_audio_fifo_read(ctx->audio_fifo, (void **)frame->data, nb_samples) < nb_samples)
        ret = AVERROR(EIO);
    if (ret < 0) {
        av_frame_free(&frame);
        return ret;
    }
    frame->pts = ctx->audio_pts;
    ctx->audio_pts += nb_samples;
    ret = avcodec_send_frame(enc, frame);
    av_frame_free(&frame);
    if (ret < 0)
        return ret;
    return write_packets(ctx, enc, ctx->audio_stream);
}

int encoder_encode_audio_frame(EncoderContext* ctx, uint8_t* data, int size) {
    if (!ctx || !data || size <= 0) return -1;
    AVCodecContext *enc = ctx->audio_enc_ctx;

    /* Determine number of input samples based on S16 input format */
    int in_samples = size / (ctx->in_channels * (int)sizeof(int16_t));
    if (in_samples <= 0)
        return 0;

    /* Convert input S16 to the encoder's sample format and rate */
    int max_out = swr_get_out_samples(ctx->swr_ctx, in_samples);
    if (max_out < 0)
        return max_out;
    if (max_out == 0)
        max_out = 1;
    uint8_t **converted_data = NULL;
    int ret = av_samples_alloc_array_and_samples(&converted_data, NULL, enc->ch_layout.nb_channels,
                                                 max_out, enc->sample_fmt, 0);
    if (ret < 0)
        return ret;
    const uint8_t *in[1] = { data };
    int converted = swr_convert(ctx->swr_ctx, converted_data, max_out, in, in_samples);
    if (converted < 0) {
        fprintf(stderr, "Error while converting audio samples\n");
        ret = converted;
    } else if (converted > 0 &&
               av_audio_fifo_write(ctx->audio_fifo, (void **)converted_data, converted) < converted) {
        ret = AVERROR(ENOMEM);
    } else {
        ret = 0;
    }
    av_freep(&converted_data[0]);
    av_freep(&converted_data);
    if (ret < 0)
        return ret;

    /* Fixed-frame-size encoders (AAC, Opus) need exactly frame_size samples
       per frame; PCM (frame_size 0) takes whatever is available. */
    int frame_size = enc->frame_size > 0 ? enc->frame_size : av_audio_fifo_size(ctx->audio_fifo);
    while (frame_size > 0 && av_audio_fifo_size(ctx->audio_fifo) >= frame_size) {
        ret = send_audio_samples(ctx, frame_size);
        if (ret < 0)
            return ret;
    }
    return 0;
}

int encoder_finalize(EncoderContext* ctx) {
    if (!ctx || !ctx->fmt_ctx) return -1;
    /* Push out leftover audio if the encoder accepts a short last frame */
    if (ctx->audio_enc_ctx && ctx->audio_fifo) {
        int left = av_audio_fifo_size(ctx->audio_fifo);
        int caps = ctx->audio_enc_ctx->codec->capabilities;
        if (left > 0 && (ctx->audio_enc_ctx->frame_size == 0 ||
                         (caps & (AV_CODEC_CAP_SMALL_LAST_FRAME | AV_CODEC_CAP_VARIABLE_FRAME_SIZE))))
            send_audio_samples(ctx, left);
    }
    /* Drain the encoders so delayed frames (B-frames, audio priming) are written */
    if (ctx->video_enc_ctx && avcodec_send_frame(ctx->video_enc_ctx, NULL) >= 0)
        write_packets(ctx, ctx->video_enc_ctx, ctx->video_stream);
    if (ctx->audio_enc_ctx && avcodec_send_frame(ctx->audio_enc_ctx, NULL) >= 0)
        write_packets(ctx, ctx->audio_enc_ctx, ctx->audio_stream);
    int ret = av_write_trailer(ctx->fmt_ctx);
    if (ret < 0)
        fprintf(stderr, "Error writing trailer\n");
    return ret;
}

void encoder_cleanup(EncoderContext* ctx) {
    if (!ctx) return;
    if (ctx->swr_ctx) {
        swr_free(&ctx->swr_ctx);
    }
    if (ctx->audio_fifo) av_audio_fifo_free(ctx->audio_fifo);
    if (ctx->sws_ctx) sws_freeContext(ctx->sws_ctx);
    if (ctx->video_enc_ctx) avcodec_free_context(&ctx->video_enc_ctx);
    if (ctx->audio_enc_ctx) avcodec_free_context(&ctx->audio_enc_ctx);
    if (ctx->fmt_ctx) {
        if (!(ctx->fmt_ctx->oformat->flags & AVFMT_NOFILE))
            avio_closep(&ctx->fmt_ctx->pb);
        avformat_free_context(ctx->fmt_ctx);
    }
    if (ctx->write_lock_ready)
        pthread_mutex_destroy(&ctx->write_lock);
    free(ctx);
}
