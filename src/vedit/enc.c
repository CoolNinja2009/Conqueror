/* enc.c: the video encoders of an encode, and the order of choice (docs/notes/video-editor.md, section "Hardware
 * export"). All are pure.
 *
 * The bundled LGPL ffmpeg has the hardware encoders of NVIDIA (NVENC), Intel (Quick Sync), AMD (AMF), Direct3D 12
 * video and Media Foundation for H.264, HEVC and AV1. A listed encoder can still fail on a PC (no such card, an old
 * driver, a card that has no encoder for the format). Thus a hardware encoder is chosen only after its test encode
 * (vedit_hw_probe) passed. On Linux, the ffmpeg of the system has VAAPI for the cards of Intel and AMD.
 * The software encoders follow them: the processor can always encode H.264 and AV1. */
#include "vedit.h"

#include <stddef.h>

static const VeditEncInfo table[VEDIT_ENC_COUNT] = {
    [VEDIT_ENC_H264_NVENC]  = { "h264_nvenc",   VEDIT_H264, VEDIT_FAM_NVENC,    "NVIDIA NVENC" },
    [VEDIT_ENC_H264_QSV]    = { "h264_qsv",     VEDIT_H264, VEDIT_FAM_QSV,      "Intel Quick Sync" },
    [VEDIT_ENC_H264_AMF]    = { "h264_amf",     VEDIT_H264, VEDIT_FAM_AMF,      "AMD AMF" },
    [VEDIT_ENC_H264_D3D12]  = { "h264_d3d12va", VEDIT_H264, VEDIT_FAM_D3D12,    "Direct3D 12" },
    [VEDIT_ENC_H264_MF_HW]  = { "h264_mf",      VEDIT_H264, VEDIT_FAM_MF_HW,    "Media Foundation" },
    [VEDIT_ENC_H264_VAAPI]  = { "h264_vaapi",   VEDIT_H264, VEDIT_FAM_VAAPI,    "VAAPI" },
    [VEDIT_ENC_HEVC_NVENC]  = { "hevc_nvenc",   VEDIT_HEVC, VEDIT_FAM_NVENC,    "NVIDIA NVENC" },
    [VEDIT_ENC_HEVC_QSV]    = { "hevc_qsv",     VEDIT_HEVC, VEDIT_FAM_QSV,      "Intel Quick Sync" },
    [VEDIT_ENC_HEVC_AMF]    = { "hevc_amf",     VEDIT_HEVC, VEDIT_FAM_AMF,      "AMD AMF" },
    [VEDIT_ENC_HEVC_D3D12]  = { "hevc_d3d12va", VEDIT_HEVC, VEDIT_FAM_D3D12,    "Direct3D 12" },
    [VEDIT_ENC_HEVC_MF_HW]  = { "hevc_mf",      VEDIT_HEVC, VEDIT_FAM_MF_HW,    "Media Foundation" },
    [VEDIT_ENC_HEVC_VAAPI]  = { "hevc_vaapi",   VEDIT_HEVC, VEDIT_FAM_VAAPI,    "VAAPI" },
    [VEDIT_ENC_AV1_NVENC]   = { "av1_nvenc",    VEDIT_AV1,  VEDIT_FAM_NVENC,    "NVIDIA NVENC" },
    [VEDIT_ENC_AV1_QSV]     = { "av1_qsv",      VEDIT_AV1,  VEDIT_FAM_QSV,      "Intel Quick Sync" },
    [VEDIT_ENC_AV1_AMF]     = { "av1_amf",      VEDIT_AV1,  VEDIT_FAM_AMF,      "AMD AMF" },
    [VEDIT_ENC_AV1_D3D12]   = { "av1_d3d12va",  VEDIT_AV1,  VEDIT_FAM_D3D12,    "Direct3D 12" },
    [VEDIT_ENC_AV1_MF_HW]   = { "av1_mf",       VEDIT_AV1,  VEDIT_FAM_MF_HW,    "Media Foundation" },
    [VEDIT_ENC_AV1_VAAPI]   = { "av1_vaapi",    VEDIT_AV1, VEDIT_FAM_VAAPI,    "VAAPI" },
    [VEDIT_ENC_X264]        = { "libx264",      VEDIT_H264, VEDIT_FAM_SOFTWARE, "x264" },
    [VEDIT_ENC_OPENH264]    = { "libopenh264",  VEDIT_H264, VEDIT_FAM_SOFTWARE, "OpenH264" },
    [VEDIT_ENC_H264_MF]     = { "h264_mf",      VEDIT_H264, VEDIT_FAM_SOFTWARE, "Media Foundation" },
    [VEDIT_ENC_MPEG4]       = { "mpeg4",        VEDIT_H264, VEDIT_FAM_SOFTWARE, "MPEG-4 Part 2" },
    [VEDIT_ENC_X265]        = { "libx265",      VEDIT_HEVC, VEDIT_FAM_SOFTWARE, "x265" },
    [VEDIT_ENC_SVTAV1]      = { "libsvtav1",    VEDIT_AV1,  VEDIT_FAM_SOFTWARE, "SVT-AV1" },
    [VEDIT_ENC_AOM]         = { "libaom-av1",   VEDIT_AV1,  VEDIT_FAM_SOFTWARE, "libaom" },
    [VEDIT_ENC_RAV1E]       = { "librav1e",     VEDIT_AV1,  VEDIT_FAM_SOFTWARE, "rav1e" },
};

const VeditEncInfo *vedit_enc_info(VeditEnc e) {
    if (e <= VEDIT_ENC_NONE || e >= VEDIT_ENC_COUNT) return NULL;
    return &table[e];
}

bool vedit_enc_hardware(VeditEnc e) {
    const VeditEncInfo *i = vedit_enc_info(e);
    return i && i->family != VEDIT_FAM_SOFTWARE;
}

const char *vedit_codec_label(VeditCodec c) {
    switch (c) {
    case VEDIT_HEVC: return "HEVC";
    case VEDIT_AV1: return "AV1";
    default: return "H.264";
    }
}

/* The -encoders list has the encoder. The first fields of VeditCaps are for the four H.264 encoders of the first
 * version (the tests set only them). */
static bool listed(const VeditCaps *c, VeditEnc e) {
    switch (e) {
    case VEDIT_ENC_X264: return c->libx264 || c->listed[e];
    case VEDIT_ENC_OPENH264: return c->libopenh264 || c->listed[e];
    case VEDIT_ENC_H264_MF: return c->h264_mf || c->listed[e];
    case VEDIT_ENC_MPEG4: return c->mpeg4 || c->listed[e];
    default: return c->listed[e];
    }
}

int vedit_pick_encoders(const VeditCaps *caps, VeditCodec codec, bool hardware, VeditEnc *out, int cap) {
    if (!caps || !out || cap <= 0) return 0;
    int n = 0;
    /* The graphics card first: NVENC, Quick Sync, AMF, Direct3D 12, Media Foundation (the table order). */
    if (hardware && caps->hw_tested)
        for (int e = VEDIT_ENC_NONE + 1; e < VEDIT_ENC_COUNT && n < cap; e++)
            if (vedit_enc_hardware((VeditEnc)e) && table[e].codec == codec && listed(caps, (VeditEnc)e) &&
                caps->works[e] == 1)
                out[n++] = (VeditEnc)e;
    /* Then the processor. */
    for (int e = VEDIT_ENC_NONE + 1; e < VEDIT_ENC_COUNT && n < cap; e++)
        if (!vedit_enc_hardware((VeditEnc)e) && table[e].codec == codec && listed(caps, (VeditEnc)e))
            out[n++] = (VeditEnc)e;
    return n;
}
