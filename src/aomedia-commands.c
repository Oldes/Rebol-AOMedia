//   ____  __   __        ______        __
//  / __ \/ /__/ /__ ___ /_  __/__ ____/ /
// / /_/ / / _  / -_|_-<_ / / / -_) __/ _ \
// \____/_/\_,_/\__/___(@)_/  \__/\__/_// /
//  ~~~ oldes.huhuman at gmail.com ~~~ /_/
//
// Project: Rebol/AOMedia extension
// SPDX-License-Identifier: MIT
// =============================================================================
// Command implementations of the AV1 encoder.
//
// One function per command; the enum, the declarations, the dispatch table
// and the `_init` handler are all generated from aomedia.reb.
//

#include "gen-aomedia.h"
#include <stdio.h>
#include <stdlib.h> // free

#define ARG_Is_None(n)           (RXA_TYPE(frm,n) == RXT_NONE)
#define ARG_Is_AV1Encoder(n)     (FRM_IS_HANDLE(n, Handle_AV1Encoder) && IS_USED_HOB(RXA_HANDLE_CONTEXT(frm, n)))
#define ARG_AV1Encoder(n)        ((AOMEncoderContext*)HOB_DATA(RXA_HANDLE_CONTEXT(frm, n)))
#define ARG_AV1Encoder_Series(n) (RXA_HANDLE_CONTEXT(frm, n)->series)

static const char *ERR_INVALID_ENCODER = "Expected an active handle of type: AV1Encoder";
static const char *ERR_NO_HANDLE       = "Failed to make an AV1Encoder handle";
static const char *ERR_UNKNOWN_OPTION  = "Unknown encoder option (see `config-options`)";
static const char *ERR_INVALID_VALUE   = "Encoder option value must be an integer in range 0 - 4294967295";
static const char *ERR_FINISHED        = "The stream of this encoder is already finished";
static const char *ERR_FRAME_SIZE      = "The image does not have the size of the encoder";
static const char *ERR_NO_IMAGE        = "aom_img_alloc failed";
static const char *ERR_WRITE           = "Failed to write the encoded stream into the file";

// Returns libaom's description of the last error of `codec` (or of `res`).
// The message is read by the host after the command returned, so it must
// not be on the stack.
static int Return_Codec_Error(RXIFRM *frm, aom_codec_ctx_t *codec, aom_codec_err_t res) {
	static char msg[256];
	const char *detail = codec ? aom_codec_error_detail(codec) : NULL;
	snprintf(msg, sizeof(msg), "%s%s%s",
		aom_codec_err_to_string(res), detail ? ": " : "", detail ? detail : "");
	RETURN_ERROR(msg);
}


//== handle callbacks =========================================================

int AV1Encoder_free(void* hndl) {
	REBHOB *hob = (REBHOB *)hndl;
	AOMEncoderContext *context;

	if (!hob) return 0;
	context = (AOMEncoderContext*)HOB_DATA(hob);
	if (context && context->initialized) {
		aom_codec_destroy(&context->codec);
		context->initialized = FALSE;
	}
	// An unfinished stream: the file keeps the frames written so far.
	if (context && context->file) {
		fclose(context->file);
		context->file = NULL;
	}
	// The buffer is a Rebol series - it is left to the GC.
	hob->series = NULL;
	UNMARK_HOB(hob);
	return 0;
}

int AV1Encoder_get_path(REBHOB *hob, REBCNT word, REBCNT *type, RXIARG *arg) {
	AOMEncoderContext *context = (AOMEncoderContext*)HOB_DATA(hob);

	switch (RL_FIND_WORD(Aomedia_arg_words, word)) {
	case W_AOMEDIA_ARG_BUFFER:
		if (hob->series) {
			arg->series = hob->series;
			arg->index  = 0;
			*type = RXT_BINARY;
		}
		else *type = RXT_NONE;
		return PE_USE;

	case W_AOMEDIA_ARG_HEADER: {  // obu_sequence_header
		// Allocated by libaom; the caller frees the buffer and the struct.
		aom_fixed_buf_t *header = context->initialized
			? aom_codec_get_global_headers(&context->codec) : NULL;
		if (header) {
			REBSER *bin = RL_MAKE_STRING((REBLEN)header->sz, FALSE);
			memcpy(SERIES_DATA(bin), header->buf, header->sz);
			SERIES_TAIL(bin) = (REBLEN)header->sz;
			free(header->buf);
			free(header);
			arg->series = bin;
			arg->index  = 0;
			*type = RXT_BINARY;
		}
		else *type = RXT_NONE;
		return PE_USE;
	}
	}
	return PE_BAD_SELECT;
}

int AV1Encoder_mold(REBHOB *hob, REBSER *str) {
	int len;
	AOMEncoderContext *context;

	if (!str || !hob || !(context = (AOMEncoderContext*)HOB_DATA(hob))) return 0;
	SERIES_TAIL(str) = 0;
	APPEND_STRING(str, "%ux%u frames: %u%s%s",
		context->cfg.g_w, context->cfg.g_h, context->frame_index,
		context->file ? " (file)" : "",
		context->finished ? " (finished)" : "");
	return len;
}


//== options ==================================================================

// Reads the option at `*index` of the /with block, moving the index past
// its value. Returns NULL, or the message of a refused option.
static const char* Read_Option(REBSER *args, REBCNT *index, REBCNT *option, u32 *value) {
	RXIARG arg;
	REBCNT type = RL_GET_VALUE(args, (*index)++, &arg);

	if (!(type == RXT_WORD || type == RXT_SET_WORD)
		|| !(*option = RL_FIND_WORD(Aomedia_arg_words, arg.int32a))
		|| *option >= W_AOMEDIA_ARG_BUFFER   // the handle's fields are no options
	) return ERR_UNKNOWN_OPTION;

	type = RL_GET_VALUE_RESOLVED(args, (*index)++, &arg);
	if (type != RXT_INTEGER || arg.int64 < 0 || arg.int64 > 0xFFFFFFFFLL)
		return ERR_INVALID_VALUE;
	*value = (u32)arg.int64;
	return NULL;
}

// Applies one option to the configuration. `cpu-used` is not a part of it -
// it is set on the initialized codec.
static void Apply_Option(aom_codec_enc_cfg_t *cfg, REBCNT option, u32 v) {
	switch (option) {
	case W_AOMEDIA_ARG_USAGE:
	case W_AOMEDIA_ARG_G_USAGE:           cfg->g_usage = v; break;
	case W_AOMEDIA_ARG_RATE_CONTROL:
	case W_AOMEDIA_ARG_RC_END_USAGE:      cfg->rc_end_usage = (enum aom_rc_mode)v; break;
	case W_AOMEDIA_ARG_CONSTANT_QUALITY:
		cfg->rc_end_usage      = AOM_Q;
		cfg->rc_min_quantizer  = v;
		cfg->rc_max_quantizer  = v;
		cfg->rc_target_bitrate = 0;
		break;
	case W_AOMEDIA_ARG_G_THREADS:         cfg->g_threads = v; break;
	case W_AOMEDIA_ARG_G_PROFILE:         cfg->g_profile = v; break;
	case W_AOMEDIA_ARG_G_BIT_DEPTH:       cfg->g_bit_depth = (aom_bit_depth_t)v; break;
	case W_AOMEDIA_ARG_G_INPUT_BIT_DEPTH: cfg->g_input_bit_depth = v; break;
	case W_AOMEDIA_ARG_G_TIMEBASE_NUM:    cfg->g_timebase.num = (int)v; break;
	case W_AOMEDIA_ARG_G_TIMEBASE_DEN:    cfg->g_timebase.den = (int)v; break;
	case W_AOMEDIA_ARG_G_ERROR_RESILIENT: cfg->g_error_resilient = v; break;
	case W_AOMEDIA_ARG_G_PASS:            cfg->g_pass = (enum aom_enc_pass)v; break;
	case W_AOMEDIA_ARG_G_LAG_IN_FRAMES:   cfg->g_lag_in_frames = v; break;
	case W_AOMEDIA_ARG_RC_DROPFRAME_THRESH:        cfg->rc_dropframe_thresh = v; break;
	case W_AOMEDIA_ARG_RC_RESIZE_MODE:             cfg->rc_resize_mode = v; break;
	case W_AOMEDIA_ARG_RC_RESIZE_DENOMINATOR:      cfg->rc_resize_denominator = v; break;
	case W_AOMEDIA_ARG_RC_RESIZE_KF_DENOMINATOR:   cfg->rc_resize_kf_denominator = v; break;
	case W_AOMEDIA_ARG_RC_SUPERRES_MODE:           cfg->rc_superres_mode = (aom_superres_mode)v; break;
	case W_AOMEDIA_ARG_RC_SUPERRES_DENOMINATOR:    cfg->rc_superres_denominator = v; break;
	case W_AOMEDIA_ARG_RC_SUPERRES_KF_DENOMINATOR: cfg->rc_superres_kf_denominator = v; break;
	case W_AOMEDIA_ARG_RC_SUPERRES_QTHRESH:        cfg->rc_superres_qthresh = v; break;
	case W_AOMEDIA_ARG_RC_SUPERRES_KF_QTHRESH:     cfg->rc_superres_kf_qthresh = v; break;
	case W_AOMEDIA_ARG_RC_TARGET_BITRATE:          cfg->rc_target_bitrate = v; break;
	case W_AOMEDIA_ARG_RC_MIN_QUANTIZER:           cfg->rc_min_quantizer = v; break;
	case W_AOMEDIA_ARG_RC_MAX_QUANTIZER:           cfg->rc_max_quantizer = v; break;
	case W_AOMEDIA_ARG_RC_UNDERSHOOT_PCT:          cfg->rc_undershoot_pct = v; break;
	case W_AOMEDIA_ARG_RC_OVERSHOOT_PCT:           cfg->rc_overshoot_pct = v; break;
	case W_AOMEDIA_ARG_RC_BUF_SZ:                  cfg->rc_buf_sz = v; break;
	case W_AOMEDIA_ARG_RC_BUF_INITIAL_SZ:          cfg->rc_buf_initial_sz = v; break;
	case W_AOMEDIA_ARG_RC_BUF_OPTIMAL_SZ:          cfg->rc_buf_optimal_sz = v; break;
	case W_AOMEDIA_ARG_RC_2PASS_VBR_BIAS_PCT:      cfg->rc_2pass_vbr_bias_pct = v; break;
	case W_AOMEDIA_ARG_RC_2PASS_VBR_MINSECTION_PCT: cfg->rc_2pass_vbr_minsection_pct = v; break;
	case W_AOMEDIA_ARG_RC_2PASS_VBR_MAXSECTION_PCT: cfg->rc_2pass_vbr_maxsection_pct = v; break;
	case W_AOMEDIA_ARG_FWD_KF_ENABLED:    cfg->fwd_kf_enabled = (int)v; break;
	case W_AOMEDIA_ARG_KF_MODE:           cfg->kf_mode = (enum aom_kf_mode)v; break;
	case W_AOMEDIA_ARG_KF_MIN_DIST:       cfg->kf_min_dist = v; break;
	case W_AOMEDIA_ARG_KF_MAX_DIST:       cfg->kf_max_dist = v; break;
	case W_AOMEDIA_ARG_SFRAME_DIST:       cfg->sframe_dist = v; break;
	case W_AOMEDIA_ARG_SFRAME_MODE:       cfg->sframe_mode = v; break;
	case W_AOMEDIA_ARG_LARGE_SCALE_TILE:  cfg->large_scale_tile = v; break;
	case W_AOMEDIA_ARG_MONOCHROME:        cfg->monochrome = v; break;
	}
}

#ifdef USE_TRACES
static void Show_Stream_Config(aom_codec_enc_cfg_t *cfg) {
#define SHOW(field) fprintf(stderr, "    %-28s = %d\n", #field, (int)cfg->field)
	fprintf(stderr, "Encoder parameters:\n");
	SHOW(g_usage);           SHOW(g_threads);         SHOW(g_profile);
	SHOW(g_w);               SHOW(g_h);               SHOW(g_bit_depth);
	SHOW(g_input_bit_depth); SHOW(g_timebase.num);    SHOW(g_timebase.den);
	SHOW(g_error_resilient); SHOW(g_pass);            SHOW(g_lag_in_frames);
	SHOW(rc_dropframe_thresh);       SHOW(rc_resize_mode);
	SHOW(rc_resize_denominator);     SHOW(rc_resize_kf_denominator);
	SHOW(rc_superres_mode);          SHOW(rc_superres_denominator);
	SHOW(rc_superres_kf_denominator);SHOW(rc_superres_qthresh);
	SHOW(rc_superres_kf_qthresh);    SHOW(rc_end_usage);
	SHOW(rc_target_bitrate);         SHOW(rc_min_quantizer);
	SHOW(rc_max_quantizer);          SHOW(rc_undershoot_pct);
	SHOW(rc_overshoot_pct);          SHOW(rc_buf_sz);
	SHOW(rc_buf_initial_sz);         SHOW(rc_buf_optimal_sz);
	SHOW(rc_2pass_vbr_bias_pct);     SHOW(rc_2pass_vbr_minsection_pct);
	SHOW(rc_2pass_vbr_maxsection_pct);
	SHOW(fwd_kf_enabled); SHOW(kf_mode); SHOW(kf_min_dist); SHOW(kf_max_dist);
	SHOW(sframe_dist); SHOW(sframe_mode); SHOW(large_scale_tile);
#undef SHOW
}
#endif


//== commands =================================================================

COMMAND cmd_aomedia_make_encoder(RXIFRM *frm, void *ctx) {
	REBHOB *hob;
	AOMEncoderContext *context;
	aom_codec_err_t res;
	aom_codec_enc_cfg_t cfg;
	aom_codec_iface_t *const iface = aom_codec_av1_cx();
	REBSER *args   = NULL;
	REBCNT  start  = 0, index, option;
	u32     value, usage = AOM_USAGE_GOOD_QUALITY;
	int     cpu_used = -1;
	FILE   *file = NULL;
	const char *error;
	int width  = (int)RXA_PAIR(frm, 1).x;
	int height = (int)RXA_PAIR(frm, 1).y;

	if (width <= 0 || height <= 0) RETURN_BAD_ARGS("The size must be positive");

	// The options are read twice. First all of them are checked, and the
	// usage is found - the defaults of all the other options depend on it,
	// so it must be known before they are made.
	if (RXA_REF(frm, 2)) {
		args  = RXA_SERIES(frm, 3);
		start = RXA_INDEX(frm, 3);
		for (index = start; index < SERIES_TAIL(args); ) {
			if ((error = Read_Option(args, &index, &option, &value))) RETURN_BAD_ARGS(error);
			if (option == W_AOMEDIA_ARG_USAGE || option == W_AOMEDIA_ARG_G_USAGE) usage = value;
		}
	}

	res = aom_codec_enc_config_default(iface, &cfg, usage);
	if (res != AOM_CODEC_OK) return Return_Codec_Error(frm, NULL, res);

	cfg.g_threads = 8;
	cfg.g_w = width;
	cfg.g_h = height;
	cfg.g_forced_max_frame_width  = width;
	cfg.g_forced_max_frame_height = height;

	// Then they are applied, in the order they were given.
	if (args) {
		for (index = start; index < SERIES_TAIL(args); ) {
			Read_Option(args, &index, &option, &value);
			if (option == W_AOMEDIA_ARG_CPU_USED) cpu_used = (int)value;
			else Apply_Option(&cfg, option, value);
		}
	}

#ifdef USE_TRACES
	Show_Stream_Config(&cfg);
#endif

	// The file is opened before the handle is made: the converted path is a
	// series which nothing references, so it is used before any allocation.
	if (RXA_REF(frm, 4)) {
		REBSER *path;
#ifdef TO_WINDOWS
		path = RL_TO_LOCAL_PATH(&RXA_ARG(frm, 5), TRUE, FALSE);  // wide chars
		if (path) file = _wfopen((const wchar_t*)SERIES_DATA(path), L"wb");
#else
		path = RL_TO_LOCAL_PATH(&RXA_ARG(frm, 5), TRUE, TRUE);   // UTF-8
		if (path) file = fopen((const char*)SERIES_DATA(path), "wb");
#endif
		if (!file) RETURN_ERROR_ID("access", "cannot-open", 5);
	}

	hob = RL_MAKE_HANDLE_CONTEXT(Handle_AV1Encoder);
	if (hob == NULL) {
		if (file) fclose(file);
		RETURN_ERROR(ERR_NO_HANDLE);
	}
	context = (AOMEncoderContext*)HOB_DATA(hob);
	context->cfg  = cfg;
	context->file = file;  // closed by the free callback from now on

	// On a failure the handle is left to the GC; its free callback skips
	// the codec, which was not initialized.
	res = aom_codec_enc_init(&context->codec, iface, &context->cfg, 0);
	if (res != AOM_CODEC_OK) return Return_Codec_Error(frm, &context->codec, res);
	context->initialized = TRUE;

	if (cpu_used >= 0) {
		res = aom_codec_control(&context->codec, AOME_SET_CPUUSED, cpu_used);
		if (res != AOM_CODEC_OK) return Return_Codec_Error(frm, &context->codec, res);
	}

	// With /file there is no buffer.
	if (!file) hob->series = RL_MAKE_STRING(1000, FALSE);

	RETURN_HANDLE(hob);
}

// Converts Rebol image pixels (B,G,R,A bytes) into the I420 planes, with the
// BT.601 studio range. A chroma sample is the average of its 2x2 pixels.
static void BGRA_To_I420(const REBYTE *bgra, aom_image_t *img, int width, int height) {
	REBYTE *y_plane = img->planes[AOM_PLANE_Y];
	REBYTE *u_plane = img->planes[AOM_PLANE_U];
	REBYTE *v_plane = img->planes[AOM_PLANE_V];
	int y_stride = img->stride[AOM_PLANE_Y];
	int u_stride = img->stride[AOM_PLANE_U];
	int v_stride = img->stride[AOM_PLANE_V];
	int i, j, di, dj;

	for (j = 0; j < height; j++) {
		const REBYTE *p = bgra + (size_t)j * width * 4;
		for (i = 0; i < width; i++, p += 4) {
			y_plane[j * y_stride + i] = (REBYTE)(((66 * p[2] + 129 * p[1] + 25 * p[0] + 128) >> 8) + 16);
		}
	}
	for (j = 0; j < height; j += 2) {
		for (i = 0; i < width; i += 2) {
			int r = 0, g = 0, b = 0, n = 0;
			for (dj = 0; dj < 2 && j + dj < height; dj++) {
				for (di = 0; di < 2 && i + di < width; di++) {
					const REBYTE *p = bgra + ((size_t)(j + dj) * width + (i + di)) * 4;
					b += p[0]; g += p[1]; r += p[2]; n++;
				}
			}
			r /= n; g /= n; b /= n;
			u_plane[(j / 2) * u_stride + (i / 2)] = (REBYTE)(((-38 * r -  74 * g + 112 * b + 128) >> 8) + 128);
			v_plane[(j / 2) * v_stride + (i / 2)] = (REBYTE)(((112 * r -  94 * g -  18 * b + 128) >> 8) + 128);
		}
	}
}

// Appends the encoded packets waiting in the codec to the output buffer,
// or writes them into the output file. Returns how many there were, or -1
// when writing into the file failed.
static int Collect_Packets(AOMEncoderContext *context, REBSER *ser) {
	const aom_codec_cx_pkt_t *pkt;
	aom_codec_iter_t iter = NULL;
	int count = 0;

	while ((pkt = aom_codec_get_cx_data(&context->codec, &iter)) != NULL) {
		if (pkt->kind == AOM_CODEC_CX_FRAME_PKT) {
			size_t len = pkt->data.frame.sz;
			if (context->file) {
				if (fwrite(pkt->data.frame.buf, 1, len, context->file) != len) return -1;
			} else {
				// Moves the tail by len (and may move the data).
				RL_EXPAND_SERIES(ser, AT_TAIL, (REBLEN)len);
				memcpy(SERIES_DATA(ser) + SERIES_TAIL(ser) - len, pkt->data.frame.buf, len);
			}
			count++;
		}
	}
	return count;
}

COMMAND cmd_aomedia_encode_frame(RXIFRM *frm, void *ctx) {
	AOMEncoderContext *context;
	aom_codec_err_t res;
	aom_image_t raw;
	REBSER *ser;
	int count;

	if (!ARG_Is_AV1Encoder(1)) RETURN_ERROR(ERR_INVALID_ENCODER);
	context = ARG_AV1Encoder(1);
	ser     = ARG_AV1Encoder_Series(1);
	if (!context->initialized) RETURN_ERROR(ERR_INVALID_ENCODER);
	if (context->finished) RETURN_ERROR(ERR_FINISHED);
	if (!(ser || context->file)) RETURN_ERROR(ERR_INVALID_ENCODER);

	if (ARG_Is_None(2)) {
		// Flush: with a lag the encoder holds frames back, so it is asked
		// again until it has nothing more to give.
		do {
			res = aom_codec_encode(&context->codec, NULL, 0, 0, 0);
			if (res != AOM_CODEC_OK) return Return_Codec_Error(frm, &context->codec, res);
		} while ((count = Collect_Packets(context, ser)) > 0);
		if (count < 0) RETURN_ERROR(ERR_WRITE);

		context->finished = TRUE;
		if (context->file) {
			// The stream is complete: the file is closed and nothing is returned.
			int failed = fclose(context->file) != 0;
			context->file = NULL;
			if (failed) RETURN_ERROR(ERR_WRITE);
			return RXR_TRUE;
		}
		RXA_TYPE(frm, 1)   = RXT_BINARY;
		RXA_SERIES(frm, 1) = ser;
		RXA_INDEX(frm, 1)  = 0;
		return RXR_VALUE;
	}
	else {
		int width  = (int)RXA_IMAGE_WIDTH(frm, 2);
		int height = (int)RXA_IMAGE_HEIGHT(frm, 2);
		aom_enc_frame_flags_t flags = context->frame_index == 0 ? AOM_EFLAG_FORCE_KF : 0;

		if ((unsigned)width != context->cfg.g_w || (unsigned)height != context->cfg.g_h)
			RETURN_BAD_ARGS(ERR_FRAME_SIZE);

		if (!aom_img_alloc(&raw, AOM_IMG_FMT_I420, width, height, 1)) RETURN_ERROR(ERR_NO_IMAGE);
		BGRA_To_I420(SERIES_DATA((REBSER *)RXA_IMAGE(frm, 2)), &raw, width, height);

		res = aom_codec_encode(&context->codec, &raw, context->frame_index++, 1, flags);
		aom_img_free(&raw);
		if (res != AOM_CODEC_OK) return Return_Codec_Error(frm, &context->codec, res);

		if (Collect_Packets(context, ser) < 0) RETURN_ERROR(ERR_WRITE);
		return RXR_TRUE;
	}
}
